#include "InteriorVoxels.h"

#include "Features/Effects11.h"
#include "Features/InteriorSun.h"
#include "Features/GrassOptimizations/GrassMeshLibrary.h"
#include "Features/LinearLighting.h"
#include "Features/RemoteControl/DevFlags.h"
#include "Globals.h"
#include "TruePBR.h"
#include "TruePBR/BSLightingShaderMaterialPBR.h"
#include "Utils/D3D.h"

namespace
{
	constexpr uint kStageMark = 0;
	constexpr uint kStageCompact = 1;
	constexpr uint kStageArgs = 2;
	constexpr uint kStageFill = 3;
	constexpr uint kStageTint = 4;
	constexpr uint kStageTintResolve = 5;
	constexpr uint kStageRegionClear = 6;
	constexpr uint kStageTextureAverage = 0;
	constexpr uint kStageCellAlbedo = 1;
	constexpr uint kStageMipBrick = 0;
	constexpr uint kStageMipBlock = 1;
	constexpr uint kMaxGroupsX = 65535;

	// a raw view over a gpu buffer the meshes are copied into
	eastl::unique_ptr<Buffer> MakeRawBuffer(uint a_bytes, D3D11_SUBRESOURCE_DATA* a_init, const char* a_name)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = std::max(16u, (a_bytes + 15) & ~15u);
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		auto buffer = eastl::make_unique<Buffer>(desc, a_init, a_name);
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
		srvDesc.BufferEx.NumElements = desc.ByteWidth / 4;
		srvDesc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
		buffer->CreateSRV(srvDesc);
		return buffer;
	}

	template <class T>
	eastl::unique_ptr<Buffer> MakeTable(const std::vector<T>& a_rows, const char* a_name, D3D11_USAGE a_usage = D3D11_USAGE_IMMUTABLE)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = static_cast<UINT>(sizeof(T) * a_rows.size());
		desc.Usage = a_usage;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(T);
		D3D11_SUBRESOURCE_DATA init{ a_rows.data(), 0, 0 };
		auto buffer = eastl::make_unique<Buffer>(desc, &init, a_name);
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.NumElements = static_cast<UINT>(a_rows.size());
		buffer->CreateSRV(srvDesc);
		return buffer;
	}

	// uav-only uints the debug counters go into, copied out to a staging buffer of the same stride
	eastl::unique_ptr<Buffer> MakeCounters(uint a_count, const char* a_name)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = static_cast<UINT>(a_count * sizeof(uint));
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(uint);
		auto buffer = eastl::make_unique<Buffer>(desc, nullptr, a_name);
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = DXGI_FORMAT_UNKNOWN;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.NumElements = a_count;
		buffer->CreateUAV(uavDesc);
		return buffer;
	}

	// the recorded hits, raw words both ways
	eastl::unique_ptr<Buffer> MakeHits(uint a_words)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = std::max(a_words, 4u) * static_cast<UINT>(sizeof(uint));
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		auto buffer = eastl::make_unique<Buffer>(desc, nullptr, "RadianceCascades::VoxelHits");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_R32_TYPELESS;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
		srvDesc.BufferEx.NumElements = desc.ByteWidth / 4;
		srvDesc.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
		buffer->CreateSRV(srvDesc);
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = DXGI_FORMAT_R32_TYPELESS;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.NumElements = desc.ByteWidth / 4;
		uavDesc.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
		buffer->CreateUAV(uavDesc);
		return buffer;
	}

	eastl::unique_ptr<StructuredBuffer> MakeGpuBuffer(uint a_count, const char* a_name)
	{
		auto buffer = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<uint>((uint64_t)a_count, true, false), a_count, a_name);
		buffer->CreateSRV();
		buffer->CreateUAV();
		return buffer;
	}
}

void InteriorVoxels::SetupResources()
{
	voxelCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<VoxelCB>(), "RadianceCascades::VoxelCB");
	lights = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<LightLimitFix::LightData>((uint64_t)kMaxLights, false, true), kMaxLights, "RadianceCascades::VoxelLights");
	lights->CreateSRV();
	slotKeys = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<uint>((uint64_t)kMaxLights, false, true), kMaxLights, "RadianceCascades::VoxelSlotKeys");
	slotKeys->CreateSRV();
	cones = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<Cone>((uint64_t)kMaxLights, false, true), kMaxLights, "RadianceCascades::VoxelLightCones");
	cones->CreateSRV();
	jobs = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<Job>((uint64_t)kMaxLights, false, true), kMaxLights, "RadianceCascades::VoxelVisibilityJobs");
	jobs->CreateSRV();
	textureAlbedo = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<float4>((uint64_t)kMaxTextures, true, false), kMaxTextures, "RadianceCascades::VoxelTextureAlbedo");
	textureAlbedo->CreateSRV();
	textureAlbedo->CreateUAV();
	hitWords = MakeCounters(1, "RadianceCascades::VoxelHitWords");

	// brick count for the light pass's indirect dispatch
	D3D11_BUFFER_DESC argsDesc{};
	argsDesc.ByteWidth = 16;
	argsDesc.Usage = D3D11_USAGE_DEFAULT;
	argsDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	argsDesc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
	args = eastl::make_unique<Buffer>(argsDesc, nullptr, "RadianceCascades::VoxelArgs");
	D3D11_UNORDERED_ACCESS_VIEW_DESC argsUAV{};
	argsUAV.Format = DXGI_FORMAT_R32_TYPELESS;
	argsUAV.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	argsUAV.Buffer.NumElements = 4;
	argsUAV.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
	args->CreateUAV(argsUAV);

	// the listed surface sides: gather groups, spread groups, then the count
	D3D11_BUFFER_DESC listDesc = argsDesc;
	listDesc.ByteWidth = 32;
	listDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
	listArgs = eastl::make_unique<Buffer>(listDesc, nullptr, "RadianceCascades::VoxelListArgs");
	D3D11_UNORDERED_ACCESS_VIEW_DESC listUAV = argsUAV;
	listUAV.Buffer.NumElements = 8;
	listArgs->CreateUAV(listUAV);
	D3D11_SHADER_RESOURCE_VIEW_DESC listSRV{};
	listSRV.Format = DXGI_FORMAT_R32_TYPELESS;
	listSRV.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
	listSRV.BufferEx.NumElements = 8;
	listSRV.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
	listArgs->CreateSRV(listSRV);

	statsFrame = MakeCounters(kStatCount, "RadianceCascades::VoxelStats");
	statsTotal = MakeCounters(kStatTotals, "RadianceCascades::VoxelStatTotals");
	D3D11_BUFFER_DESC stagingDesc{};
	stagingDesc.ByteWidth = static_cast<UINT>((kStatCount + kStatTotals) * sizeof(uint));
	stagingDesc.Usage = D3D11_USAGE_STAGING;
	stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
	stagingDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	stagingDesc.StructureByteStride = sizeof(uint);
	for (auto& staging : statsStaging) {
		DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&stagingDesc, nullptr, staging.put()));
	}
	stagingDesc.ByteWidth = sizeof(uint);
	DX::ThrowIfFailed(globals::d3d::device->CreateBuffer(&stagingDesc, nullptr, hitStaging.put()));
	Reset();
}

bool InteriorVoxels::EnsureCellBuffers()
{
	if (blockMip)
		return true;
	if (cellBuffersFailed)
		return false;
	try {
		occupancy = MakeGpuBuffer(kBrickCap * kBrickWords, "RadianceCascades::VoxelOccupancy");
		cellInfo = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelCellInfo");
		radiance = MakeGpuBuffer(kBrickCap * kBrickCells * kCellFaces, "RadianceCascades::VoxelRadiance");
		brickCoords = MakeGpuBuffer(kBrickCap, "RadianceCascades::VoxelBrickCoords");
		brickLights = MakeGpuBuffer(kBrickCap * kBrickLights, "RadianceCascades::VoxelBrickLights");
		cellVisibility = MakeGpuBuffer(kBrickCap * kBrickCells * kVisibilityWords, "RadianceCascades::VoxelCellVisibility");
		cellInstance = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelCellInstance");
		cellTint = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelCellTint");
		cellAlbedo = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelCellAlbedo");
		cellBounce = MakeGpuBuffer(kBrickCap * kBrickCells * 2, "RadianceCascades::VoxelCellBounce");  // kCellSides
		cellSpread = MakeGpuBuffer(kBrickCap * kBrickCells * 2, "RadianceCascades::VoxelCellSpread");
		sideList = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelSideList");
		sideLinks = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelSideLinks");
		hitSpans = eastl::make_unique<StructuredBuffer>(StructuredBufferDesc<uint64_t>((uint64_t)kBrickCap * kBrickCells, true, false), kBrickCap * kBrickCells, "RadianceCascades::VoxelHitSpans");
		hitSpans->CreateSRV();
		hitSpans->CreateUAV();
		cellSun = MakeGpuBuffer(kBrickCap * kBrickCells, "RadianceCascades::VoxelCellSun");
		brickMip = MakeGpuBuffer(kBrickCap * kMipWords, "RadianceCascades::VoxelBrickMip");
		blockMip = MakeGpuBuffer(kMaxBlocks * kMipWords, "RadianceCascades::VoxelBlockMip");
	} catch (const std::exception& e) {
		logger::warn("[RadianceCascades] Interior voxel buffers could not be created ({}); the interior layer stays off for this cell.", e.what());
		ReleaseCellBuffers();
		cellBuffersFailed = true;
		return false;
	}
	return true;
}

void InteriorVoxels::ReleaseCellBuffers()
{
	occupancy = nullptr;
	cellInfo = nullptr;
	radiance = nullptr;
	brickCoords = nullptr;
	brickLights = nullptr;
	cellVisibility = nullptr;
	cellInstance = nullptr;
	cellTint = nullptr;
	cellAlbedo = nullptr;
	cellBounce = nullptr;
	cellSpread = nullptr;
	sideList = nullptr;
	sideLinks = nullptr;
	hitSpans = nullptr;
	cellSun = nullptr;
	brickMip = nullptr;
	blockMip = nullptr;
	brickMap = nullptr;
	instanceEmit = nullptr;
	instanceTexture = nullptr;
}

void InteriorVoxels::Release()
{
	if (!occupancy && !brickMap && !hits)
		return;
	ReleaseCellBuffers();
	Reset();
}

void InteriorVoxels::CompileShaders()
{
	voxelizeCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorVoxelizeCS.hlsl", {}, "cs_5_0")));
	visibilityCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorVisibilityCS.hlsl", {}, "cs_5_0")));
	lightCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorLightCS.hlsl", {}, "cs_5_0")));
	albedoCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorAlbedoCS.hlsl", {}, "cs_5_0")));
	mipCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorMipCS.hlsl", {}, "cs_5_0")));
	gatherCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorGatherCS.hlsl", {}, "cs_5_0")));
	spreadCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorFacesCS.hlsl", {}, "cs_5_0")));
	collectCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorGatherCS.hlsl", {}, "cs_5_0", "collect")));
	listArgsCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorGatherCS.hlsl", {}, "cs_5_0", "args")));
	gatherListCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorGatherCS.hlsl", {}, "cs_5_0", "gatherList")));
	spreadListCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorFacesCS.hlsl", {}, "cs_5_0", "spreadList")));
	linksCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorFacesCS.hlsl", {}, "cs_5_0", "links")));
	sunCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorVisibilityCS.hlsl", {}, "cs_5_0", "sun")));
	recordHitsCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorGatherCS.hlsl", {}, "cs_5_0", "recordHits")));
	gatherHitsCS.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\RadianceCascades\\InteriorGatherCS.hlsl", {}, "cs_5_0", "gatherHits")));
	Reset();
}

void InteriorVoxels::Reset()
{
	builtCell = nullptr;
	built = false;
	warm = false;
	sidesDirty = true;
	hitStage = HitStage::kCount;
	hits = nullptr;
	cellBuffersFailed = false;
	ForgetLights();
	pending.clear();
	watched.clear();
	doorBounds.clear();
}

// generations carry on, so a key from before never matches again
void InteriorVoxels::ForgetLights()
{
	for (auto& slot : slots) {
		slot.light = nullptr;
		slot.data = {};
		slot.key = 0;
		slot.seen = false;
	}
	slotOf.clear();
}

bool InteriorVoxels::Update(RE::TESObjectCELL* a_cell)
{
	warm = false;
	try {
		if (built && builtCell == a_cell) {
			CheckPendingTextures();
			WatchDoors(a_cell);
			return true;
		}
		built = false;
		builtCell = a_cell;
		// the engine sends TESCellFullyLoadedEvent as it sets this, once every reference's 3D is in
		const auto* loaded = a_cell ? a_cell->GetRuntimeData().loadedData : nullptr;
		if (!loaded || !loaded->refsFullyLoaded) {
			return false;
		}
		if (!EnsureCellBuffers()) {
			return false;
		}
		Build(a_cell);
	} catch (const std::exception& e) {
		logger::warn("[RadianceCascades] Interior voxel grid could not be built ({}); the interior layer stays off for this cell.", e.what());
		ReleaseCellBuffers();
		cellBuffersFailed = true;
		built = false;
		return false;
	}
	built = true;
	warm = true;
	return true;
}

bool InteriorVoxels::IsVoxelSource(RE::TESObjectREFR* a_ref)
{
	if (!a_ref || a_ref->IsDisabled() || a_ref->IsDeleted()) {
		return false;
	}
	const auto* base = a_ref->GetBaseObject();
	if (!base) {
		return false;
	}
	switch (base->GetFormType()) {
	case RE::FormType::Static:
	case RE::FormType::MovableStatic:
	case RE::FormType::Furniture:
	case RE::FormType::Door:
	case RE::FormType::Container:
	case RE::FormType::Activator:
	case RE::FormType::TalkingActivator:
	case RE::FormType::Light:
	case RE::FormType::Tree:
	case RE::FormType::Flora:
		return true;
	default:
		return false;
	}
}

// markers and switched-off parts are culled somewhere between the shape and the reference's root
bool InteriorVoxels::IsHidden(RE::NiAVObject* a_object, RE::NiAVObject* a_root)
{
	for (auto* object = a_object; object; object = object->parent) {
		if (object->GetAppCulled()) {
			return true;
		}
		if (object == a_root) {
			break;
		}
	}
	return false;
}

// lit, opaque, unskinned static triangles only; the engine's own rule for its static index lists (se 0x12de880 / ae 0x14c7fb0 / 1.7.104 0x15343e0) plus skinning
RE::BSVisit::BSVisitControl InteriorVoxels::CollectGeometry(RE::BSGeometry* a_geometry, RE::NiAVObject* a_root, Collection& a_collection)
{
	constexpr auto next = RE::BSVisit::BSVisitControl::kContinue;
	const auto type = a_geometry->GetType().get();
	if (type != RE::BSGeometry::Type::kTriShape && type != RE::BSGeometry::Type::kMultiIndexTriShape) {
		return next;
	}
	const auto& data = a_geometry->GetGeometryRuntimeData();
	if (data.skinInstance || !data.rendererData || !data.rendererData->vertexBuffer || !data.rendererData->indexBuffer) {
		return next;
	}
	auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(data.shaderProperty.get());
	if (!property) {
		return next;
	}
	// alpha tested counts as solid, as in the engine's own shadow maps; only blended is skipped
	if (auto* alpha = data.alphaProperty.get(); alpha && alpha->GetAlphaBlending()) {
		return next;
	}
	if (IsHidden(a_geometry, a_root)) {
		return next;
	}
	if (a_collection.region && !InRegion(a_geometry->worldBound, a_collection)) {
		return next;
	}

	const void* key = data.rendererData;
	auto [entry, added] = a_collection.meshIndex.try_emplace(key, static_cast<uint>(a_collection.meshes.size()));
	if (added) {
		auto* vertexBuffer = reinterpret_cast<ID3D11Buffer*>(data.rendererData->vertexBuffer);
		auto* indexBuffer = reinterpret_cast<ID3D11Buffer*>(data.rendererData->indexBuffer);
		D3D11_BUFFER_DESC vertexDesc{};
		vertexBuffer->GetDesc(&vertexDesc);
		D3D11_BUFFER_DESC indexDesc{};
		indexBuffer->GetDesc(&indexDesc);
		// the engine reads the stride from the desc's low nibble; clib's GetSize counts every position as full precision
		const auto desc = data.rendererData->vertexDesc;
		const uint stride = VertexStrideFromDesc(std::bit_cast<uint64_t>(desc));
		const auto& counts = a_geometry->AsTriShape()->GetTrishapeRuntimeData();
		const uint vertexCount = stride ? std::min<uint>(counts.vertexCount, vertexDesc.ByteWidth / stride) : 0;
		const uint triangleCount = std::min<uint>(counts.triangleCount, indexDesc.ByteWidth / (3 * sizeof(uint16_t)));
		if (vertexCount == 0 || triangleCount == 0) {
			a_collection.meshIndex.erase(entry);
			return next;
		}
		Mesh mesh{};
		mesh.vertexOffset = a_collection.vertexBytes;
		mesh.indexOffset = a_collection.indexBytes;
		mesh.stride = stride;
		if (desc.HasFlag(RE::BSGraphics::Vertex::VF_NORMAL)) {
			mesh.flags |= 2u | (desc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_NORMAL) << 8);
		}
		if (desc.HasFlag(RE::BSGraphics::Vertex::VF_COLORS)) {
			mesh.flags |= 4u | (desc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_COLOR) << 16);
		}
		const uint vertexBytes = vertexCount * stride;
		const uint indexBytes = triangleCount * 3 * static_cast<uint>(sizeof(uint16_t));
		a_collection.sources.push_back({ vertexBuffer, indexBuffer, vertexBytes, indexBytes, triangleCount });
		a_collection.meshes.push_back(mesh);
		a_collection.vertexBytes += (vertexBytes + 15) & ~15u;
		a_collection.indexBytes += (indexBytes + 15) & ~15u;
	}

	const uint meshIndex = entry->second;
	const auto& world = a_geometry->world;
	Instance instance{};
	for (int r = 0; r < 3; ++r) {
		for (int c = 0; c < 3; ++c) {
			instance.rows[r][c] = world.rotate.entry[r][c] * world.scale;
		}
	}
	instance.rows[0][3] = world.translate.x;
	instance.rows[1][3] = world.translate.y;
	instance.rows[2][3] = world.translate.z;
	instance.mesh = meshIndex;
	instance.triangleStart = a_collection.triangleCount;
	// true pbr keeps its base colour in the diffuse slot and ignores vertex colour (Lighting.hlsl, vertexColor)
	const bool pbr = IsMaterialOfType<BSLightingShaderMaterialPBR>(property->material);
	instance.flags = property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kTwoSided) ? 1u : 0u;
	if (!pbr && property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kVertexColors)) {
		instance.flags |= 2u;
	}
	a_collection.instances.push_back(instance);
	a_collection.properties.emplace_back(property);
	a_collection.pbr.push_back(pbr ? 1 : 0);
	// an alpha tested mesh lets light through where its texture is cut away
	auto* alpha = data.alphaProperty.get();
	a_collection.alphaRef.push_back(alpha && alpha->GetAlphaTesting() ? alpha->alphaThreshold : 0u);
	a_collection.triangleCount += a_collection.sources[meshIndex].triangleCount;

	const auto& bound = a_geometry->worldBound;
	a_collection.boundsMin.x = std::min(a_collection.boundsMin.x, bound.center.x - bound.radius);
	a_collection.boundsMin.y = std::min(a_collection.boundsMin.y, bound.center.y - bound.radius);
	a_collection.boundsMin.z = std::min(a_collection.boundsMin.z, bound.center.z - bound.radius);
	a_collection.boundsMax.x = std::max(a_collection.boundsMax.x, bound.center.x + bound.radius);
	a_collection.boundsMax.y = std::max(a_collection.boundsMax.y, bound.center.y + bound.radius);
	a_collection.boundsMax.z = std::max(a_collection.boundsMax.z, bound.center.z + bound.radius);
	return next;
}

bool InteriorVoxels::InRegion(const RE::NiBound& a_bound, const Collection& a_collection)
{
	const auto lo = a_bound.center - a_bound.radius;
	const auto hi = a_bound.center + a_bound.radius;
	return lo.x <= a_collection.regionMax.x && lo.y <= a_collection.regionMax.y && lo.z <= a_collection.regionMax.z && hi.x >= a_collection.regionMin.x && hi.y >= a_collection.regionMin.y && hi.z >= a_collection.regionMin.z;
}

RE::BSContainer::ForEachResult InteriorVoxels::CollectReference(RE::TESObjectREFR* a_ref, Collection& a_collection)
{
	constexpr auto next = RE::BSContainer::ForEachResult::kContinue;
	auto* root = IsVoxelSource(a_ref) ? a_ref->Get3D() : nullptr;
	if (!root) {
		return next;
	}
	if (a_collection.region && !InRegion(root->worldBound, a_collection)) {
		return next;
	}
	RE::BSVisit::TraverseScenegraphGeometries(root, [&a_collection, root](RE::BSGeometry* a_geometry) { return CollectGeometry(a_geometry, root, a_collection); });
	// the forms that send open and close events: where each is now, so a rebuild clears where it was
	const auto type = a_ref->GetBaseObject()->GetFormType();
	if (type == RE::FormType::Door || type == RE::FormType::Container) {
		a_collection.doors.emplace_back(a_ref->GetHandle(), root->worldBound);
	}
	return next;
}

void InteriorVoxels::Dispatch(uint a_stage, uint a_groups)
{
	cb.Stage = a_stage;
	cb.GroupsX = std::min(a_groups, kMaxGroupsX);
	voxelCB->Update(cb);
	globals::d3d::context->Dispatch(cb.GroupsX, (a_groups + kMaxGroupsX - 1) / kMaxGroupsX, 1);
}

void InteriorVoxels::Build(RE::TESObjectCELL* a_cell)
{
	Collection collection;
	a_cell->ForEachReference([&collection](RE::TESObjectREFR* a_ref) { return CollectReference(a_ref, collection); });
	watched.clear();
	{
		std::scoped_lock lock(doorLock);
		doorEvents.clear();
	}
	doorBounds.clear();
	for (const auto& [handle, bound] : collection.doors) {
		doorBounds[handle.native_handle()] = bound;
	}

	auto context = globals::d3d::context;
	const uint zero[4] = { 0, 0, 0, 0 };
	context->ClearUnorderedAccessViewUint(occupancy->UAV(), zero);
	context->ClearUnorderedAccessViewUint(cellInfo->UAV(), zero);
	context->ClearUnorderedAccessViewUint(args->uav.get(), zero);
	context->ClearUnorderedAccessViewUint(brickLights->UAV(), zero);
	context->ClearUnorderedAccessViewUint(cellVisibility->UAV(), zero);
	context->ClearUnorderedAccessViewUint(cellSun->UAV(), zero);
	sidesDirty = true;
	sunDirty = true;
	context->ClearUnorderedAccessViewUint(radiance->UAV(), zero);
	context->ClearUnorderedAccessViewUint(cellInstance->UAV(), zero);
	context->ClearUnorderedAccessViewUint(cellAlbedo->UAV(), zero);
	context->ClearUnorderedAccessViewUint(cellBounce->UAV(), zero);
	context->ClearUnorderedAccessViewUint(statsTotal->uav.get(), zero);
	ForgetLights();
	pending.clear();
	textureIndex.clear();
	instanceTexture = nullptr;
	instanceEmit = nullptr;

	// the grid snaps to whole bricks around everything collected, at most kMaxBricksPerAxis per axis about its middle
	int origin[3] = { 0, 0, 0 };
	uint dims[3] = { 1, 1, 1 };
	if (!collection.instances.empty()) {
		const float lo[3] = { collection.boundsMin.x, collection.boundsMin.y, collection.boundsMin.z };
		const float hi[3] = { collection.boundsMax.x, collection.boundsMax.y, collection.boundsMax.z };
		for (int a = 0; a < 3; ++a) {
			const int first = static_cast<int>(std::floor(lo[a] / kBrickSize));
			const int lastBrick = static_cast<int>(std::floor(hi[a] / kBrickSize));
			const int span = std::clamp(lastBrick - first + 1, 1, static_cast<int>(kMaxBricksPerAxis));
			origin[a] = (first + lastBrick + 1) / 2 - span / 2;
			dims[a] = static_cast<uint>(span);
		}
	}
	for (int a = 0; a < 3; ++a) {
		cb.GridOrigin[a] = origin[a] * kBrickSize;
		cb.GridDims[a] = dims[a];
		cb.BlockDims[a] = (dims[a] + kBlockBricks - 1) / kBlockBricks;
		cb.RegionMin[a] = 0;
		cb.RegionMax[a] = dims[a];
	}
	cb.RegionBuild = 0;
	cb.InstanceBase = 0;
	instanceTextures.clear();
	emits.clear();
	cb.BrickCap = kBrickCap;
	cb.Albedo = kAlbedo;
	cb.CellCount = kBrickCap * kBrickCells;

	D3D11_TEXTURE3D_DESC mapDesc = {
		.Width = dims[0],
		.Height = dims[1],
		.Depth = dims[2],
		.MipLevels = 1,
		.Format = DXGI_FORMAT_R32_UINT,
		.Usage = D3D11_USAGE_DEFAULT,
		.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
	};
	brickMap = eastl::make_unique<Texture3D>(mapDesc, "RadianceCascades::VoxelBrickMap");
	brickMap->CreateSRV({ .Format = mapDesc.Format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D, .Texture3D = { .MostDetailedMip = 0, .MipLevels = 1 } });
	brickMap->CreateUAV({ .Format = mapDesc.Format, .ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D, .Texture3D = { .MipSlice = 0, .FirstWSlice = 0, .WSize = mapDesc.Depth } });
	context->ClearUnorderedAccessViewUint(brickMap->uav.get(), zero);
	if (collection.instances.empty()) {
		voxelCB->Update(cb);
		return;
	}
	Voxelize(collection);
}

// the collected triangles into the region's bricks (the whole grid on a full build), their textures and emit colours appended to the instance tables
void InteriorVoxels::Voxelize(const Collection& a_collection)
{
	auto context = globals::d3d::context;
	cb.InstanceCount = static_cast<uint>(a_collection.instances.size());
	cb.TriangleCount = a_collection.triangleCount;
	const uint regionBricks = (cb.RegionMax[0] - cb.RegionMin[0]) * (cb.RegionMax[1] - cb.RegionMin[1]) * (cb.RegionMax[2] - cb.RegionMin[2]);
	ID3D11UnorderedAccessView* uavs[] = { brickMap->uav.get(), occupancy->UAV(), cellInfo->UAV(), brickCoords->UAV(), args->uav.get(), radiance->UAV(), cellInstance->UAV(), cellTint->UAV() };
	ID3D11Buffer* cbs[] = { voxelCB->CB() };
	ID3D11ShaderResourceView* nullSRVs[4] = {};
	ID3D11UnorderedAccessView* nullUAVs[8] = {};
	context->CSSetConstantBuffers(2, 1, cbs);
	context->CSSetShader(voxelizeCS.get(), nullptr, 0);
	if (cb.RegionBuild != 0) {
		context->CSSetUnorderedAccessViews(0, 8, uavs, nullptr);
		Dispatch(kStageRegionClear, regionBricks);
		context->CSSetUnorderedAccessViews(0, 8, nullUAVs, nullptr);
	}
	if (a_collection.instances.empty()) {
		return;
	}

	// each distinct mesh once; kit pieces share their renderer data
	auto vertices = MakeRawBuffer(a_collection.vertexBytes, nullptr, "RadianceCascades::VoxelVertices");
	auto indices = MakeRawBuffer(a_collection.indexBytes, nullptr, "RadianceCascades::VoxelIndices");
	for (size_t i = 0; i < a_collection.sources.size(); ++i) {
		const auto& source = a_collection.sources[i];
		const auto& mesh = a_collection.meshes[i];
		const D3D11_BOX vertexBox{ 0, 0, 0, source.vertexBytes, 1, 1 };
		context->CopySubresourceRegion(vertices->resource.get(), 0, mesh.vertexOffset, 0, 0, source.vertexBuffer, 0, &vertexBox);
		const D3D11_BOX indexBox{ 0, 0, 0, source.indexBytes, 1, 1 };
		context->CopySubresourceRegion(indices->resource.get(), 0, mesh.indexOffset, 0, 0, source.indexBuffer, 0, &indexBox);
	}
	auto meshes = MakeTable(a_collection.meshes, "RadianceCascades::VoxelMeshes");
	auto instances = MakeTable(a_collection.instances, "RadianceCascades::VoxelInstances");

	ID3D11ShaderResourceView* srvs[] = { vertices->srv.get(), indices->srv.get(), meshes->srv.get(), instances->srv.get() };
	// the radiance buffer holds the vertex colour sums until the first relight overwrites every lit face
	context->CSSetShaderResources(0, 4, srvs);
	context->CSSetUnorderedAccessViews(0, 8, uavs, nullptr);
	const uint triangleGroups = (a_collection.triangleCount + 63) / 64;
	Dispatch(kStageMark, triangleGroups);
	Dispatch(kStageCompact, (regionBricks + 63) / 64);
	Dispatch(kStageArgs, 1);
	Dispatch(kStageFill, triangleGroups);
	Dispatch(kStageTint, triangleGroups);
	Dispatch(kStageTintResolve, cb.RegionBuild != 0 ? regionBricks : (cb.CellCount + 63) / 64);
	context->CSSetShaderResources(0, 4, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 8, nullUAVs, nullptr);

	// each mesh's diffuse once; a mesh still on the placeholder is watched until its texture lands
	for (size_t i = 0; i < a_collection.instances.size(); ++i) {
		const auto* diffuse = DiffuseOf(a_collection.properties[i].get());
		const bool pbr = a_collection.pbr[i] != 0;
		const uint alphaRef = a_collection.alphaRef[i];
		const uint instance = static_cast<uint>(instanceTextures.size());
		instanceTextures.push_back(TextureIndex(diffuse, pbr, false, alphaRef));
		if (!TextureReady(diffuse)) {
			pending.push_back({ a_collection.properties[i], diffuse, instance, pbr, alphaRef });
		}
	}
	instanceTexture = MakeTable(instanceTextures, "RadianceCascades::VoxelInstanceTexture", D3D11_USAGE_DEFAULT);
	ResolveAlbedo();

	// each mesh's emit colour as linear lighting uploads it (LightingGeometryUpload), times its glow map; true pbr's emissive is left out
	auto& linearLighting = globals::features::linearLighting;
	for (size_t i = 0; i < a_collection.instances.size(); ++i) {
		auto& emit = emits.emplace_back();
		emit.glow = kNoTexture;
		auto* property = static_cast<RE::BSLightingShaderProperty*>(a_collection.properties[i].get());
		if (a_collection.pbr[i] != 0 || !linearLighting.IsLinearLightingActive() || !property->emissiveColor) {
			continue;
		}
		const auto color = linearLighting.EmissiveToWorking(*property);
		emit.color[0] = color.red;
		emit.color[1] = color.green;
		emit.color[2] = color.blue;
		auto* material = property->material;
		if (material && material->GetFeature() == RE::BSShaderMaterial::Feature::kGlowMap) {
			emit.glow = TextureIndex(static_cast<RE::BSLightingShaderMaterialGlowmap*>(material)->glowTexture.get(), false, true);
		}
	}
	instanceEmit = MakeTable(emits, "RadianceCascades::VoxelInstanceEmit");
}

// the bricks a moved door covers, built again from what overlaps them now; the lights reaching them and the sun trace again
void InteriorVoxels::RebuildRegion(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_min, const RE::NiPoint3& a_max)
{
	const float lo[3] = { a_min.x, a_min.y, a_min.z };
	const float hi[3] = { a_max.x, a_max.y, a_max.z };
	int first[3] = { 0, 0, 0 };
	int end[3] = { 0, 0, 0 };
	for (int a = 0; a < 3; ++a) {
		const float gridEnd = cb.GridOrigin[a] + cb.GridDims[a] * kBrickSize;
		if (hi[a] < cb.GridOrigin[a] || lo[a] >= gridEnd) {
			return;
		}
		const int lastCell = static_cast<int>(cb.GridDims[a]) - 1;
		first[a] = std::clamp(static_cast<int>(std::floor((lo[a] - cb.GridOrigin[a]) / kBrickSize)), 0, lastCell);
		end[a] = std::clamp(static_cast<int>(std::floor((hi[a] - cb.GridOrigin[a]) / kBrickSize)), 0, lastCell) + 1;
	}
	float regionLo[3] = { 0.0f, 0.0f, 0.0f };
	float regionHi[3] = { 0.0f, 0.0f, 0.0f };
	for (int a = 0; a < 3; ++a) {
		cb.RegionMin[a] = static_cast<uint>(first[a]);
		cb.RegionMax[a] = static_cast<uint>(end[a]);
		regionLo[a] = cb.GridOrigin[a] + first[a] * kBrickSize;
		regionHi[a] = cb.GridOrigin[a] + end[a] * kBrickSize;
	}
	Collection collection;
	collection.region = true;
	collection.regionMin = { regionLo[0], regionLo[1], regionLo[2] };
	collection.regionMax = { regionHi[0], regionHi[1], regionHi[2] };
	a_cell->ForEachReference([&collection](RE::TESObjectREFR* a_ref) { return CollectReference(a_ref, collection); });
	for (const auto& [handle, bound] : collection.doors) {
		doorBounds[handle.native_handle()] = bound;
	}
	cb.RegionBuild = 1;
	cb.InstanceBase = static_cast<uint>(instanceTextures.size());
	Voxelize(collection);

	const RE::NiPoint3 boxLo = collection.regionMin;
	const RE::NiPoint3 boxHi = collection.regionMax;
	for (auto& slot : slots) {
		if (slot.key == 0) {
			continue;
		}
		const float dx = std::max({ boxLo.x - slot.traced.x, 0.0f, slot.traced.x - boxHi.x });
		const float dy = std::max({ boxLo.y - slot.traced.y, 0.0f, slot.traced.y - boxHi.y });
		const float dz = std::max({ boxLo.z - slot.traced.z, 0.0f, slot.traced.z - boxHi.z });
		if (dx * dx + dy * dy + dz * dz < slot.tracedRadius * slot.tracedRadius) {
			slot.retracePending = true;
		}
	}
	sidesDirty = true;
	sunDirty = true;

	for (int a = 0; a < 3; ++a) {
		cb.RegionMin[a] = 0;
		cb.RegionMax[a] = cb.GridDims[a];
	}
	cb.RegionBuild = 0;
	cb.InstanceBase = 0;
	voxelCB->Update(cb);
}

void InteriorVoxels::RegisterEvents()
{
	if (auto* events = RE::ScriptEventSourceHolder::GetSingleton()) {
		events->AddEventSink<RE::TESOpenCloseEvent>(this);
	}
}

RE::BSEventNotifyControl InteriorVoxels::ProcessEvent(const RE::TESOpenCloseEvent* a_event, RE::BSTEventSource<RE::TESOpenCloseEvent>*)
{
	auto* ref = a_event ? a_event->ref.get() : nullptr;
	if (ref) {
		std::scoped_lock lock(doorLock);
		doorEvents.push_back(ref->GetHandle());
	}
	return RE::BSEventNotifyControl::kContinue;
}

// nothing to do while no door has sent an event; a watched door costs a bound compare a frame until it settles
void InteriorVoxels::WatchDoors(RE::TESObjectCELL* a_cell)
{
	{
		std::scoped_lock lock(doorLock);
		for (const auto& handle : doorEvents) {
			const bool known = std::ranges::any_of(watched, [&handle](const DoorWatch& a_watch) { return a_watch.handle == handle; });
			if (!known) {
				watched.push_back({ handle });
			}
		}
		doorEvents.clear();
	}
	for (auto it = watched.begin(); it != watched.end();) {
		if (SettleDoor(a_cell, *it)) {
			it = watched.erase(it);
		} else {
			++it;
		}
	}
}

// true once the door is gone or built again: its bound unchanged for kDoorStillFrames and the engine no longer opening or closing it (BGSOpenCloseForm::GetOpenState se 14180 / ae 14288)
bool InteriorVoxels::SettleDoor(RE::TESObjectCELL* a_cell, DoorWatch& a_watch)
{
	const auto ref = a_watch.handle.get();
	auto* root = ref ? ref->Get3D() : nullptr;
	if (!root) {
		return true;
	}
	const auto& bound = root->worldBound;
	const bool moved = !(bound.center == a_watch.last.center) || bound.radius != a_watch.last.radius;
	a_watch.last = bound;
	a_watch.still = moved ? 0 : a_watch.still + 1;
	const auto state = RE::BGSOpenCloseForm::GetOpenState(ref.get());
	if (a_watch.still < kDoorStillFrames || state == RE::BGSOpenCloseForm::OPEN_STATE::kOpening || state == RE::BGSOpenCloseForm::OPEN_STATE::kClosing) {
		return false;
	}
	auto lo = bound.center - bound.radius;
	auto hi = bound.center + bound.radius;
	if (const auto it = doorBounds.find(a_watch.handle.native_handle()); it != doorBounds.end()) {
		const auto oldLo = it->second.center - it->second.radius;
		const auto oldHi = it->second.center + it->second.radius;
		lo = { std::min(lo.x, oldLo.x), std::min(lo.y, oldLo.y), std::min(lo.z, oldLo.z) };
		hi = { std::max(hi.x, oldHi.x), std::max(hi.y, oldHi.y), std::max(hi.z, oldHi.z) };
	}
	RebuildRegion(a_cell, lo, hi);
	return true;
}

const RE::NiSourceTexture* InteriorVoxels::DiffuseOf(RE::BSShaderProperty* a_property)
{
	auto* material = a_property ? static_cast<RE::BSLightingShaderMaterialBase*>(a_property->material) : nullptr;
	return material ? material->diffuseTexture.get() : nullptr;
}

// the engine gives a material its placeholder until the queued texture loads, then swaps the pointer in (BSLightingShaderMaterialBase::OnLoadTextureSet se 0x12cf480 / ae 0x14b7920 / 1.7.104 0x1523d20)
bool InteriorVoxels::TextureReady(const RE::NiSourceTexture* a_texture)
{
	static REL::Relocation<RE::NiTexture**> placeholder{ RELOCATION_ID(525021, 411503) };  // diffuse placeholder
	return a_texture && a_texture != *placeholder && a_texture->rendererTexture && a_texture->rendererTexture->resourceView;
}

// a texture's colour, averaged once from its smallest mip; the placeholder counts too, it is what the game draws
uint InteriorVoxels::TextureIndex(const RE::NiSourceTexture* a_texture, bool a_pbr, bool a_glow, uint a_alphaRef)
{
	if (!a_texture || !a_texture->rendererTexture || !a_texture->rendererTexture->resourceView) {
		return kNoTexture;
	}
	const auto key = reinterpret_cast<std::uintptr_t>(a_texture) | (a_glow ? 1u : 0u) | (static_cast<std::uintptr_t>(a_alphaRef) << 56);
	if (const auto it = textureIndex.find(key); it != textureIndex.end()) {
		return it->second;
	}
	if (textureIndex.size() >= kMaxTextures) {
		return kNoTexture;
	}
	auto* view = REX::W32::AsReal(a_texture->rendererTexture->resourceView);
	D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
	view->GetDesc(&viewDesc);
	if (viewDesc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2D) {
		return kNoTexture;
	}
	const uint index = static_cast<uint>(textureIndex.size());
	textureIndex.emplace(key, index);

	auto context = globals::d3d::context;
	ID3D11ShaderResourceView* srvs[] = { view };
	ID3D11UnorderedAccessView* uavs[] = { textureAlbedo->UAV() };
	ID3D11Buffer* cbs[] = { voxelCB->CB() };
	context->CSSetShaderResources(0, 1, srvs);
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
	context->CSSetConstantBuffers(2, 1, cbs);
	context->CSSetShader(albedoCS.get(), nullptr, 0);
	cb.TextureIndex = index;
	cb.TextureFlags = (a_pbr ? 1u : 0u) | (a_glow ? 2u : 0u) | (a_alphaRef << 8);
	Dispatch(kStageTextureAverage, 1);
	ID3D11ShaderResourceView* nullSRVs[1] = {};
	ID3D11UnorderedAccessView* nullUAVs[1] = {};
	context->CSSetShaderResources(0, 1, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);
	return index;
}

void InteriorVoxels::ResolveAlbedo()
{
	auto context = globals::d3d::context;
	ID3D11ShaderResourceView* srvs[] = { nullptr, cellInstance->SRV(), cellTint->SRV(), instanceTexture ? instanceTexture->srv.get() : nullptr, textureAlbedo->SRV() };
	ID3D11UnorderedAccessView* uavs[] = { nullptr, cellAlbedo->UAV(), cellInfo->UAV() };
	ID3D11Buffer* cbs[] = { voxelCB->CB() };
	context->CSSetShaderResources(0, 5, srvs);
	context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
	context->CSSetConstantBuffers(2, 1, cbs);
	context->CSSetShader(albedoCS.get(), nullptr, 0);
	Dispatch(kStageCellAlbedo, (cb.CellCount + 63) / 64);
	sidesDirty = true;  // a cutout's opening changes what cones hit
	ID3D11ShaderResourceView* nullSRVs[5] = {};
	ID3D11UnorderedAccessView* nullUAVs[3] = {};
	context->CSSetShaderResources(0, 5, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);
}

// one pointer compare per waiting mesh a frame; only a landed texture costs a dispatch
void InteriorVoxels::CheckPendingTextures()
{
	bool changed = false;
	for (auto it = pending.begin(); it != pending.end();) {
		const auto* diffuse = DiffuseOf(it->property.get());
		const bool ready = TextureReady(diffuse);
		if (!ready && diffuse == it->current) {
			++it;
			continue;
		}
		it->current = diffuse;
		instanceTextures[it->instance] = TextureIndex(diffuse, it->pbr, false, it->alphaRef);
		changed = true;
		if (ready) {
			it = pending.erase(it);
		} else {
			++it;
		}
	}
	if (!changed || !instanceTexture) {
		return;
	}
	globals::d3d::context->UpdateSubresource(instanceTexture->resource.get(), 0, nullptr, instanceTextures.data(), 0, 0);
	ResolveAlbedo();
	// a landed texture can open a cutout: every light and the sun trace again
	retraceAll = true;
	sunDirty = true;
}

// every light in the cell, unlike llf's list: no distance dimming and no shadow-mask drop, so light off screen stays; llf's own hidden test
void InteriorVoxels::TakeLight(RE::BSLight* a_light, bool a_shadow, std::vector<Job>& a_jobs, uint& a_groups)
{
	auto* niLight = a_light ? a_light->light.get() : nullptr;
	if (!niLight || niLight->GetFlags().any(RE::NiAVObject::Flag::kHidden)) {
		++hiddenCount;
		return;
	}
	auto light = globals::features::lightLimitFix.ProcessLight(a_light, niLight);
	const auto& p = niLight->world.translate;
	const float dx = std::max({ cb.GridOrigin[0] - p.x, 0.0f, p.x - cb.GridOrigin[0] - cb.GridDims[0] * kBrickSize });
	const float dy = std::max({ cb.GridOrigin[1] - p.y, 0.0f, p.y - cb.GridOrigin[1] - cb.GridDims[1] * kBrickSize });
	const float dz = std::max({ cb.GridOrigin[2] - p.z, 0.0f, p.z - cb.GridOrigin[2] - cb.GridDims[2] * kBrickSize });
	if (dx * dx + dy * dy + dz * dz >= light.radius * light.radius) {
		++outsideCount;
		return;
	}
	auto& effects11 = globals::features::effects11;
	if (effects11.enableEffect) {
		effects11.OverridePointLightColor(light.color);
	}
	light.positionWS.data = { p.x, p.y, p.z };

	auto [entry, added] = slotOf.try_emplace(a_light, kMaxLights);
	if (added) {
		uint index = 0;
		while (index < kMaxLights && slots[index].key != 0) {
			++index;
		}
		if (index == kMaxLights) {
			slotOf.erase(entry);
			++droppedCount;
			return;
		}
		auto& fresh = slots[index];
		fresh.light = a_light;
		fresh.generation = (fresh.generation + 1) & ((1u << (32 - kSlotBits)) - 1);
		fresh.key = (fresh.generation << kSlotBits) | (index + 1);
		fresh.mapTraced = false;
		fresh.retracePending = false;
		fresh.missed = 0;
		entry->second = index;
	}
	auto& slot = slots[entry->second];
	if (slot.seen) {
		return;
	}
	slot.seen = true;
	slot.shadow = a_shadow;
	slot.data = light;
	slot.mapSlice = kNoMap;
	if (a_shadow) {
		TakeShadowMap(static_cast<RE::BSShadowLight*>(a_light), slot);
	}
	++takenCount;
	// visibility is traced once per light and again only once it moves; shadow lights count as dynamic in the engine even when placed (se 0x21efb0 / ae 0x26ec50 / 1.7.104 0x274390)
	// a shadow light traces again once its map is first there, so the engine's own shadow test replaces the voxel walk
	if (added || retraceAll || slot.retracePending || (slot.mapSlice != kNoMap && !slot.mapTraced) || p.GetDistance(slot.traced) > kRetraceDistance || std::abs(light.radius - slot.tracedRadius) > kRetraceDistance) {
		// a light traced with its map never falls back to the voxel walk: it keeps its light until the map is drawn again
		if (slot.mapTraced && slot.mapSlice == kNoMap) {
			slot.retracePending = true;
			return;
		}
		slot.retracePending = false;
		slot.traced = p;
		slot.mapTraced = slot.mapSlice != kNoMap;
		slot.tracedRadius = light.radius;
		slot.cone = {};
		// spot shadow lights only; the camera takes the light's world rotation (BSShadowFrustumLight::UpdateCamera se 0x132d1d0 / ae 0x151ac50 / 1.7.104 0x1587bc0)
		if (a_shadow && static_cast<RE::BSShadowLight*>(a_light)->GetIsFrustumLight()) {
			const auto& frustum = static_cast<RE::BSShadowFrustumLight*>(a_light)->GetShadowFrustumLightRuntimeData();
			const auto& r = niLight->world.rotate;
			slot.cone = { { r.entry[0][0], r.entry[1][0], r.entry[2][0], frustum.falloff }, { r.entry[0][2], r.entry[1][2], r.entry[2][2], 1.0f / frustum.semiWidth }, { r.entry[0][1], r.entry[1][1], r.entry[2][1], 1.0f / frustum.semiHeight } };
		}
		conesDirty = true;
		QueueJob(entry->second, a_jobs, a_groups);
	}
}

// a spot shadow light whose map the engine drew this frame: its slice and transform (BSShadowFrustumLight::Render se 0x132d040 / ae 0x151aac0 / 1.7.104 0x1587a30)
void InteriorVoxels::TakeShadowMap(RE::BSShadowLight* a_light, Slot& a_slot) const
{
	auto* shadowSceneNode = globals::game::smState->shadowSceneNode[0];
	if (!a_light->GetIsFrustumLight() || !LightLimitFix::IsShadowMapRendered(shadowSceneNode, a_light)) {
		return;
	}
	auto& runtimeData = a_light->GetRuntimeData();
	if (runtimeData.shadowmapDescriptors.empty()) {
		return;
	}
	const auto& descriptor = runtimeData.shadowmapDescriptors[0];
	if (static_cast<uint>(descriptor.renderTarget) != static_cast<uint>(RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS) || descriptor.shadowmapIndex >= shadowSlices) {
		return;
	}
	a_slot.mapSlice = descriptor.shadowmapIndex;
	a_slot.mapBias = runtimeData.shadowBiasScale * LightLimitFix::LOCAL_SHADOW_DEPTH_BIAS;
	a_slot.mapTransform = descriptor.lightTransform;
}

bool InteriorVoxels::NeedsFullUpdate() const
{
	if (sidesDirty) {
		return true;
	}
	for (const auto& light : globals::game::smState->shadowSceneNode[0]->GetRuntimeData().activeShadowLights) {
		const auto entry = slotOf.find(light.get());
		if (entry == slotOf.end()) {
			continue;
		}
		const auto& slot = slots[entry->second];
		if (slot.mapTraced && !slot.retracePending) {
			continue;
		}
		Slot drawn{};
		TakeShadowMap(light.get(), drawn);
		if (drawn.mapSlice != kNoMap) {
			return true;
		}
	}
	return false;
}

// one group per brick in the box around the light's reach
void InteriorVoxels::QueueJob(uint a_slot, std::vector<Job>& a_jobs, uint& a_groups) const
{
	const auto& slot = slots[a_slot];
	const float centre[3] = { slot.traced.x, slot.traced.y, slot.traced.z };
	uint first[3] = { 0, 0, 0 };
	uint span[3] = { 1, 1, 1 };
	for (int a = 0; a < 3; ++a) {
		const int lastCell = static_cast<int>(cb.GridDims[a]) - 1;
		const int lo = std::clamp(static_cast<int>(std::floor((centre[a] - slot.tracedRadius - cb.GridOrigin[a]) / kBrickSize)), 0, lastCell);
		const int hi = std::clamp(static_cast<int>(std::floor((centre[a] + slot.tracedRadius - cb.GridOrigin[a]) / kBrickSize)), 0, lastCell);
		first[a] = static_cast<uint>(lo);
		span[a] = static_cast<uint>(hi - lo + 1);
	}
	Job job{};
	job.slot = a_slot;
	job.key = slot.key;
	job.groupStart = a_groups;
	job.brickMin = first[0] | (first[1] << 8) | (first[2] << 16);
	job.brickDims = span[0] | (span[1] << 8) | (span[2] << 16);
	job.mapSlice = slot.mapSlice;
	job.mapBias = slot.mapBias;
	job.mapTransform = slot.mapTransform;
	a_jobs.push_back(job);
	a_groups += span[0] * span[1] * span[2];
}

void InteriorVoxels::Relight(float a_multiBounce, bool a_sunOn)
{
	ReadStats();
	const bool statsOn = statsWanted;
	statsWanted = false;
	takenCount = 0;
	hiddenCount = 0;
	outsideCount = 0;
	droppedCount = 0;
	for (auto& slot : slots) {
		slot.seen = false;
	}
	std::vector<Job> queued;
	uint groups = 0;
	// the engine's shadow maps are all drawn before the deferred passes this runs in
	auto& shadowMaps = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS];
	shadowSlices = 0;
	if (shadowMaps.texture && shadowMaps.depthSRV) {
		D3D11_TEXTURE2D_DESC shadowDesc{};
		REX::W32::AsReal(shadowMaps.texture)->GetDesc(&shadowDesc);
		shadowSlices = shadowDesc.ArraySize;
	}
	auto* shadowSceneNode = globals::game::smState->shadowSceneNode[0];
	for (auto& light : shadowSceneNode->GetRuntimeData().activeLights) {
		TakeLight(light.get(), false, queued, groups);
	}
	for (auto& light : shadowSceneNode->GetRuntimeData().activeShadowLights) {
		TakeLight(light.get(), true, queued, groups);
	}
	retraceAll = false;

	// lights gone from the scene free their slot; the brick entries they leave behind stop matching its key
	uint count = 0;
	for (uint i = 0; i < kMaxLights; ++i) {
		auto& slot = slots[i];
		if (slot.seen) {
			slot.missed = 0;
		} else if (slot.key != 0) {
			++slot.missed;
		}
		if (slot.key != 0 && slot.missed > kKeepFrames) {
			slotOf.erase(slot.light);
			slot.light = nullptr;
			slot.data = {};
			slot.key = 0;
		}
		if (slot.key != 0) {
			count = i + 1;
		}
	}
	std::vector<LightLimitFix::LightData> data(count);
	std::vector<uint> keys(count);
	for (uint i = 0; i < count; ++i) {
		data[i] = slots[i].data;
		keys[i] = slots[i].key;
	}

	cb.LightCount = count;
	cb.JobCount = static_cast<uint>(queued.size());
	cb.GroupsX = std::min(groups, kMaxGroupsX);
	cb.Warm = warm ? 1u : 0u;
	cb.NoSpotCone = DEV_FLAG("tmp::noSpotCone") ? 1u : 0u;
	cb.OldLeaks = DEV_FLAG("tmp::oldLeaks") ? 1u : 0u;
	cb.VoxelDirect = DEV_FLAG("tmp::voxelDirect") ? 1u : 0u;
	cb.FixedCones = DEV_FLAG("tmp::fixedCones") ? 1u : 0u;
	// Interior Sun's directional light, toward the sun as State's DirLightDirection; traced again when it turns on, moves a degree or the side normals change
	const bool sunOn = a_sunOn;
	RE::NiPoint3 sunDirection{};
	if (sunOn) {
		auto* sunLight = globals::game::smState->shadowSceneNode[0]->GetRuntimeData().sunLight;
		auto* dirLight = sunLight ? skyrim_cast<RE::NiDirectionalLight*>(sunLight->light.get()) : nullptr;
		if (dirLight) {
			sunDirection = -dirLight->GetWorldDirection();
			sunDirection.Unitize();
		}
	}
	if (sunOn && (sunDirty || !sunWasOn || sunOldLeaks != (cb.OldLeaks != 0) || sunDirection.Dot(sunTraced) < kSunRetraceCos)) {
		sunTraced = sunDirection;
		sunOldLeaks = cb.OldLeaks != 0;
		sunDirty = false;
		cb.SunDirection[0] = sunTraced.x;
		cb.SunDirection[1] = sunTraced.y;
		cb.SunDirection[2] = sunTraced.z;
		voxelCB->Update(cb);
		TraceSun();
	}
	sunWasOn = sunOn;
	cb.SunOn = sunOn ? 1u : 0u;
	ID3D11ShaderResourceView* windowEntries[3]{};
	cb.SunWindows = 0;
	// a cascade without a transform maps every point to (-1, -1), outside the test
	std::memset(cb.SunWindowRows, 0, sizeof(cb.SunWindowRows));
	for (uint i = 0; i < 3; ++i) {
		cb.SunWindowRows[i * 4 + 3][0] = -1.0f;
		cb.SunWindowRows[i * 4 + 3][1] = -1.0f;
	}
	if (sunOn) {
		globals::features::interiorSun.GetWindowEntries(windowEntries);
		auto* sunShadow = globals::game::smState->shadowSceneNode[0]->GetRuntimeData().sunShadowDirLight;
		if (sunShadow && windowEntries[0]) {
			const auto& descriptors = sunShadow->GetRuntimeData().shadowmapDescriptors;
			const uint mapCount = std::min({ static_cast<uint>(sunShadow->shadowMapCount), static_cast<uint>(descriptors.size()), 3u });
			for (uint i = 0; i < mapCount; ++i) {
				static_assert(sizeof(descriptors[i].lightTransform) == sizeof(float) * 16);
				std::memcpy(cb.SunWindowRows[i * 4], &descriptors[i].lightTransform, sizeof(float) * 16);
				cb.SunWindows |= windowEntries[i] ? (1u << i) : 0u;
			}
		}
		if (cb.SunWindows & 1u) {
			constexpr UINT kEntrySlots[3] = { 58, 59, 68 };
			for (uint i = 0; i < 3; ++i)
				globals::d3d::context->CSSetShaderResources(kEntrySlots[i], 1, &windowEntries[i]);
		}
	}
	const auto& camera = globals::game::frameBufferCached.GetCameraPosAdjust();
	cb.CameraPosition[0] = camera.x;
	cb.CameraPosition[1] = camera.y;
	cb.CameraPosition[2] = camera.z;
	cb.BounceScale = a_multiBounce;
	cb.Stats = statsOn ? 1u : 0u;
	voxelCB->Update(cb);
	if (count != 0) {
		lights->UpdatePartial(data.data(), data.size() * sizeof(LightLimitFix::LightData));
		slotKeys->UpdatePartial(keys.data(), keys.size() * sizeof(uint));
	}
	// cones only change when a light is new or moves
	if (conesDirty && count != 0) {
		std::vector<Cone> coneData(count);
		for (uint i = 0; i < count; ++i) {
			coneData[i] = slots[i].cone;
		}
		cones->UpdatePartial(coneData.data(), coneData.size() * sizeof(Cone));
		conesDirty = false;
	}

	auto context = globals::d3d::context;
	ID3D11Buffer* cbs[] = { voxelCB->CB() };
	context->CSSetConstantBuffers(2, 1, cbs);
	if (!queued.empty()) {
		jobs->UpdatePartial(queued.data(), queued.size() * sizeof(Job));
		ID3D11ShaderResourceView* srvs[] = { brickMap->srv.get(), occupancy->SRV(), cellInfo->SRV(), lights->SRV(), jobs->SRV(), slotKeys->SRV(), shadowSlices ? REX::W32::AsReal(shadowMaps.depthSRV) : nullptr, nullptr, cellInstance->SRV() };
		ID3D11UnorderedAccessView* uavs[] = { brickLights->UAV(), cellVisibility->UAV(), statsTotal->uav.get() };
		context->CSSetShaderResources(0, 9, srvs);
		context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
		context->CSSetShader(visibilityCS.get(), nullptr, 0);
		context->Dispatch(cb.GroupsX, (groups + kMaxGroupsX - 1) / kMaxGroupsX, 1);
		ID3D11ShaderResourceView* nullSRVs[9] = {};
		ID3D11UnorderedAccessView* nullUAVs[3] = {};
		context->CSSetShaderResources(0, 9, nullSRVs);
		context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);
	}

	ID3D11ShaderResourceView* srvs[] = { brickCoords->SRV(), cellInfo->SRV(), lights->SRV(), slotKeys->SRV(), brickLights->SRV(), cellVisibility->SRV(), cellAlbedo->SRV(), cones->SRV(), cellBounce->SRV(), cellInstance->SRV(), instanceEmit ? instanceEmit->srv.get() : nullptr, textureAlbedo->SRV(), cellSun->SRV() };
	const uint zero[4] = { 0, 0, 0, 0 };
	if (statsOn) {
		context->ClearUnorderedAccessViewUint(statsFrame->uav.get(), zero);
	}
	ID3D11UnorderedAccessView* uavs[] = { radiance->UAV(), statsOn ? statsFrame->uav.get() : nullptr };
	context->CSSetShaderResources(0, 13, srvs);
	context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
	context->CSSetShader(lightCS.get(), nullptr, 0);
	context->DispatchIndirect(args->resource.get(), 0);
	ID3D11ShaderResourceView* nullSRVs[13] = {};
	ID3D11UnorderedAccessView* nullUAVs[2] = {};
	context->CSSetShaderResources(0, 13, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);
	if (statsOn) {
		CopyStats();
	}
}

// bricks then blocks from the cells just lit, then every surface cell's six cones through them
void InteriorVoxels::Gather()
{
	auto context = globals::d3d::context;
	ID3D11Buffer* cbs[] = { voxelCB->CB() };
	context->CSSetConstantBuffers(2, 1, cbs);

	ID3D11ShaderResourceView* mipSRVs[] = { cellInfo->SRV(), radiance->SRV(), brickMap->srv.get() };
	ID3D11UnorderedAccessView* mipUAVs[] = { brickMip->UAV(), blockMip->UAV() };
	context->CSSetShaderResources(0, 3, mipSRVs);
	context->CSSetUnorderedAccessViews(0, 2, mipUAVs, nullptr);
	context->CSSetShader(mipCS.get(), nullptr, 0);
	cb.Stage = kStageMipBrick;
	voxelCB->Update(cb);
	context->DispatchIndirect(args->resource.get(), 0);
	// the 512 blocks only for the dev flag's old cones
	if (cb.OldLeaks) {
		cb.Stage = kStageMipBlock;
		voxelCB->Update(cb);
		context->Dispatch(cb.BlockDims[0] * cb.BlockDims[1] * cb.BlockDims[2], 1, 1);
	}
	ID3D11ShaderResourceView* nullSRVs[6] = {};
	ID3D11UnorderedAccessView* nullUAVs[2] = {};
	context->CSSetShaderResources(0, 3, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);

	// recorded hits, or the cones themselves until they are; tmp::oldGather runs a thread per cell as before
	const bool listed = !DEV_FLAG("tmp::oldGather");
	if (listed) {
		if (sidesDirty || sidesOldLeaks != (cb.OldLeaks != 0) || sidesFixedCones != (cb.FixedCones != 0)) {
			ListSides();
		}
		const bool recorded = hitStage == HitStage::kReady;
		ID3D11ShaderResourceView* gatherSRVs[] = { brickCoords->SRV(), cellInfo->SRV(), radiance->SRV(), brickMap->srv.get(), brickMip->SRV(), blockMip->SRV(), listArgs->srv.get(), sideList->SRV(), recorded ? hits->srv.get() : nullptr, recorded ? hitSpans->SRV() : nullptr };
		ID3D11UnorderedAccessView* gatherUAVs[] = { cellBounce->UAV() };
		context->CSSetShaderResources(0, 10, gatherSRVs);
		context->CSSetUnorderedAccessViews(0, 1, gatherUAVs, nullptr);
		context->CSSetShader(recorded ? gatherHitsCS.get() : gatherListCS.get(), nullptr, 0);
		context->DispatchIndirect(listArgs->resource.get(), recorded ? 12 : 0);
		ID3D11ShaderResourceView* nullGatherSRVs[10] = {};
		context->CSSetShaderResources(0, 10, nullGatherSRVs);
		context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);
		if (!recorded && !cb.OldLeaks) {
			RecordHits();
		}
	} else {
		ID3D11ShaderResourceView* gatherSRVs[] = { brickCoords->SRV(), cellInfo->SRV(), radiance->SRV(), brickMap->srv.get(), brickMip->SRV(), blockMip->SRV() };
		ID3D11UnorderedAccessView* gatherUAVs[] = { cellBounce->UAV() };
		context->CSSetShaderResources(0, 6, gatherSRVs);
		context->CSSetUnorderedAccessViews(0, 1, gatherUAVs, nullptr);
		context->CSSetShader(gatherCS.get(), nullptr, 0);
		context->DispatchIndirect(args->resource.get(), 0);
		context->CSSetShaderResources(0, 6, nullSRVs);
		context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);
	}

	// rounds along the surfaces, bounce to spread and back
	if (!cb.OldLeaks) {
		context->CSSetShader(listed ? spreadListCS.get() : spreadCS.get(), nullptr, 0);
		for (uint round = 0; round < kSpreadRounds / 2; ++round) {
			SpreadRound(cellBounce.get(), cellSpread.get(), listed);
			SpreadRound(cellSpread.get(), cellBounce.get(), listed);
		}
	}
}

// the surface sides and their neighbours, only when the grid changed; the hits are recorded again after
void InteriorVoxels::ListSides()
{
	auto context = globals::d3d::context;
	const uint zero[4] = { 0, 0, 0, 0 };
	context->ClearUnorderedAccessViewUint(listArgs->uav.get(), zero);
	context->ClearUnorderedAccessViewUint(hitWords->uav.get(), zero);
	ID3D11ShaderResourceView* collectSRVs[] = { cellInfo->SRV() };
	ID3D11UnorderedAccessView* collectUAVs[] = { nullptr, listArgs->uav.get(), sideList->UAV() };
	context->CSSetShaderResources(1, 1, collectSRVs);
	context->CSSetUnorderedAccessViews(0, 3, collectUAVs, nullptr);
	context->CSSetShader(collectCS.get(), nullptr, 0);
	context->DispatchIndirect(args->resource.get(), 0);
	context->CSSetShader(listArgsCS.get(), nullptr, 0);
	context->Dispatch(1, 1, 1);
	ID3D11ShaderResourceView* nullSRVs[6] = {};
	ID3D11UnorderedAccessView* nullUAVs[3] = {};
	context->CSSetShaderResources(1, 1, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 3, nullUAVs, nullptr);

	ID3D11ShaderResourceView* linkSRVs[] = { brickCoords->SRV(), cellInfo->SRV(), brickMap->srv.get(), nullptr, listArgs->srv.get(), sideList->SRV() };
	ID3D11UnorderedAccessView* linkUAVs[] = { nullptr, sideLinks->UAV() };
	context->CSSetShaderResources(0, 6, linkSRVs);
	context->CSSetUnorderedAccessViews(0, 2, linkUAVs, nullptr);
	context->CSSetShader(linksCS.get(), nullptr, 0);
	context->DispatchIndirect(listArgs->resource.get(), 12);
	context->CSSetShaderResources(0, 6, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 2, nullUAVs, nullptr);

	sidesDirty = false;
	sidesOldLeaks = cb.OldLeaks != 0;
	sidesFixedCones = cb.FixedCones != 0;
	hitStage = HitStage::kCount;
	hitSlice = 0;
}

// one slice a frame: count the hits, read the total back, make the buffer, write them
void InteriorVoxels::RecordHits()
{
	auto context = globals::d3d::context;
	if (hitStage == HitStage::kRead) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(hitStaging.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
			return;
		}
		const uint words = *static_cast<const uint*>(mapped.pData);
		context->Unmap(hitStaging.get(), 0);
		hits = MakeHits(words);
		hitStage = HitStage::kWrite;
	}
	const bool write = hitStage == HitStage::kWrite;
	cb.HitSlice = hitSlice;
	cb.HitWrite = write ? 1u : 0u;
	voxelCB->Update(cb);
	ID3D11ShaderResourceView* srvs[] = { brickCoords->SRV(), cellInfo->SRV(), nullptr, brickMap->srv.get(), brickMip->SRV(), nullptr, listArgs->srv.get(), sideList->SRV() };
	ID3D11UnorderedAccessView* uavs[] = { nullptr, nullptr, nullptr, hitSpans->UAV(), hitWords->uav.get(), write ? hits->uav.get() : nullptr };
	context->CSSetShaderResources(0, 8, srvs);
	context->CSSetUnorderedAccessViews(0, 6, uavs, nullptr);
	context->CSSetShader(recordHitsCS.get(), nullptr, 0);
	context->DispatchIndirect(listArgs->resource.get(), 12);
	ID3D11ShaderResourceView* nullSRVs[8] = {};
	ID3D11UnorderedAccessView* nullUAVs[6] = {};
	context->CSSetShaderResources(0, 8, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 6, nullUAVs, nullptr);

	++hitSlice;
	if (hitSlice < kHitSlices) {
		return;
	}
	hitSlice = 0;
	if (write) {
		hitStage = HitStage::kReady;
	} else {
		context->CopyResource(hitStaging.get(), hitWords->resource.get());
		hitStage = HitStage::kRead;
	}
}

// the sun's share at every surface side, one group per brick
void InteriorVoxels::TraceSun()
{
	auto context = globals::d3d::context;
	ID3D11Buffer* cbs[] = { voxelCB->CB() };
	context->CSSetConstantBuffers(2, 1, cbs);
	ID3D11ShaderResourceView* srvs[] = { brickMap->srv.get(), occupancy->SRV(), cellInfo->SRV(), nullptr, nullptr, nullptr, nullptr, brickCoords->SRV(), cellInstance->SRV() };
	ID3D11UnorderedAccessView* uavs[] = { nullptr, nullptr, nullptr, cellSun->UAV() };
	context->CSSetShaderResources(0, 9, srvs);
	context->CSSetUnorderedAccessViews(0, 4, uavs, nullptr);
	context->CSSetShader(sunCS.get(), nullptr, 0);
	context->DispatchIndirect(args->resource.get(), 0);
	ID3D11ShaderResourceView* nullSRVs[9] = {};
	ID3D11UnorderedAccessView* nullUAVs[4] = {};
	context->CSSetShaderResources(0, 9, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 4, nullUAVs, nullptr);
}

void InteriorVoxels::SpreadRound(StructuredBuffer* a_source, StructuredBuffer* a_dest, bool a_listed)
{
	auto context = globals::d3d::context;
	ID3D11ShaderResourceView* srvs[] = { brickCoords->SRV(), cellInfo->SRV(), brickMap->srv.get(), a_source->SRV(), listArgs->srv.get(), sideList->SRV(), sideLinks->SRV() };
	ID3D11UnorderedAccessView* uavs[] = { a_dest->UAV() };
	const UINT srvCount = a_listed ? 7 : 4;
	context->CSSetShaderResources(0, srvCount, srvs);
	context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
	if (a_listed) {
		context->DispatchIndirect(listArgs->resource.get(), 12);
	} else {
		context->DispatchIndirect(args->resource.get(), 0);
	}
	ID3D11ShaderResourceView* nullSRVs[7] = {};
	ID3D11UnorderedAccessView* nullUAVs[1] = {};
	context->CSSetShaderResources(0, srvCount, nullSRVs);
	context->CSSetUnorderedAccessViews(0, 1, nullUAVs, nullptr);
}

// this frame's counters into a free staging buffer, with the cpu side as it stood
void InteriorVoxels::CopyStats()
{
	const uint index = statsNext;
	if (statsPending[index]) {
		return;
	}
	auto context = globals::d3d::context;
	context->CopySubresourceRegion(statsStaging[index].get(), 0, 0, 0, 0, statsFrame->resource.get(), 0, nullptr);
	context->CopySubresourceRegion(statsStaging[index].get(), 0, static_cast<UINT>(kStatCount * sizeof(uint)), 0, 0, statsTotal->resource.get(), 0, nullptr);

	auto& snapshot = statsSnapshot[index];
	for (int a = 0; a < 3; ++a) {
		snapshot.grid[a] = cb.GridDims[a];
		snapshot.origin[a] = cb.GridOrigin[a];
	}
	snapshot.instances = cb.InstanceCount;
	snapshot.triangles = cb.TriangleCount;
	snapshot.pendingTextures = static_cast<uint>(pending.size());
	snapshot.taken = takenCount;
	snapshot.hidden = hiddenCount;
	snapshot.outside = outsideCount;
	snapshot.dropped = droppedCount;
	snapshot.lights.clear();
	const RE::NiPoint3 camera{ cb.CameraPosition[0], cb.CameraPosition[1], cb.CameraPosition[2] };
	for (uint i = 0; i < kMaxLights; ++i) {
		const auto& slot = slots[i];
		if (slot.key == 0) {
			continue;
		}
		LightStat light{};
		light.slot = i;
		light.radius = slot.data.radius;
		light.fade = slot.data.fade;
		light.distance = camera.GetDistance(slot.traced);
		light.height = slot.traced.z;
		light.shadow = slot.shadow;
		light.spot = slot.cone.right[3] != 0.0f;
		snapshot.lights.push_back(light);
	}
	std::ranges::sort(snapshot.lights, std::greater{}, &LightStat::radius);
	statsCopyIndex[index] = ++statsCopies;
	statsPending[index] = true;
	statsNext = (index + 1) % kStatStaging;
}

// the newest copy the gpu has finished, without waiting on it
void InteriorVoxels::ReadStats()
{
	auto context = globals::d3d::context;
	for (uint i = 0; i < kStatStaging; ++i) {
		if (!statsPending[i]) {
			continue;
		}
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(statsStaging[i].get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped))) {
			continue;
		}
		statsPending[i] = false;
		if (statsCopyIndex[i] > statsShown) {
			statsShown = statsCopyIndex[i];
			const auto* counts = static_cast<const uint*>(mapped.pData);
			stats = statsSnapshot[i];
			stats.bricks = counts[0];
			stats.surfaceCells = counts[1];
			stats.defaultAlbedo = counts[2];
			stats.unlitCells = counts[3];
			stats.claimFails = counts[kStatCount];
			for (auto& light : stats.lights) {
				light.reach = counts[kStatSlots + light.slot * 3];
				light.visible = counts[kStatSlots + light.slot * 3 + 1];
				light.lit = counts[kStatSlots + light.slot * 3 + 2];
			}
		}
		context->Unmap(statsStaging[i].get(), 0);
	}
}
