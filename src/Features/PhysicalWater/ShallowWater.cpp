#include "ShallowWater.h"

#include "Features/Skylighting.h"
#include "Features/UnifiedWater.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

namespace
{
	constexpr float kUnitsPerMetre = 70.0f;
	/** @brief Substep, seconds: at the fastest current, 6 m/s, water crosses a quarter of a cell in one, and the fastest wave, on 4 m of water, half a cell. */
	constexpr float kSubstep = 1.0f / 240.0f;
	/** @brief Substeps a frame at most; slower frames simulate less time than passed. */
	constexpr uint32_t kMaxSubsteps = 12;
	/** @brief Level samples the camera may stray from the window's centre before the window follows it. */
	constexpr int32_t kRecentreSamples = 4;
	/** @brief Rate a new riverbed reading is taken at, 1/s: a quarter of it each frame at 60 frames a second. */
	constexpr float kBedBlendRate = 17.26f;
	/** @brief Seconds over which whitewater fades to a third as its bubbles rise and burst. */
	constexpr float kWhitewaterLifetime = 4.0f;
	/** @brief Whitewater coverage a second per unit of turbulence: 1/s of convergence or strain past its onset. */
	constexpr float kWhitewaterGain = 0.6f;
	/** @brief Fastest movement of a body the water follows, m/s. Mirrors kMaxSpeed in ShallowWaterCS.hlsl. */
	constexpr float kMaxSpeed = 6.0f;
	/** @brief An actor is in the water from this far above the water level ... */
	constexpr float kWadingAbove = 2.0f;
	/** @brief ... to this far below it, game units. */
	constexpr float kSwimmingBelow = 300.0f;
	/** @brief Radius of the disc an actor pushes the water with, game units. */
	constexpr float kMinBodyRadius = 8.0f;
	constexpr float kMaxBodyRadius = 150.0f;
	/** @brief Seconds after which the clock the rapids' eddies turn with starts over. */
	constexpr float kClockPeriod = 1024.0f;
}

void ShallowWater::SetupResources()
{
	auto create = [](uint32_t a_size, DXGI_FORMAT a_format, bool a_unordered, const char* a_name) {
		const D3D11_TEXTURE2D_DESC desc{
			.Width = a_size,
			.Height = a_size,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | (a_unordered ? static_cast<UINT>(D3D11_BIND_UNORDERED_ACCESS) : 0u),
			.CPUAccessFlags = 0,
			.MiscFlags = 0
		};
		auto texture = eastl::make_unique<Texture2D>(desc, a_name);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{ .Format = a_format };
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D = { .MostDetailedMip = 0, .MipLevels = 1 };
		texture->CreateSRV(srvDesc);
		if (a_unordered) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{ .Format = a_format };
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D = { .MipSlice = 0 };
			texture->CreateUAV(uavDesc);
		}
		return texture;
	};

	texState[0] = create(kSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true, "PhysicalWater::ShallowState0");
	texState[1] = create(kSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true, "PhysicalWater::ShallowState1");
	texTerrain[0] = create(kSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true, "PhysicalWater::ShallowTerrain0");
	texTerrain[1] = create(kSize, DXGI_FORMAT_R32G32B32A32_FLOAT, true, "PhysicalWater::ShallowTerrain1");
	texLevels = create(kLevelSize, DXGI_FORMAT_R32G32_FLOAT, false, "PhysicalWater::ShallowLevels");
	texSurface = create(kSize, DXGI_FORMAT_R16G16B16A16_FLOAT, true, "PhysicalWater::ShallowSurface");
	texCover = create(kSize, DXGI_FORMAT_R16G16B16A16_FLOAT, true, "PhysicalWater::ShallowCover");
	texDebug = create(kSize, DXGI_FORMAT_R8G8B8A8_UNORM, true, "PhysicalWater::ShallowDebug");

	// The water shader reads nothing from the simulation until it first runs
	const float zero[4] = {};
	globals::d3d::context->ClearUnorderedAccessViewFloat(texSurface->uav.get(), zero);
	globals::d3d::context->ClearUnorderedAccessViewFloat(texCover->uav.get(), zero);

	simulationCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<SimulationCB>(), "PhysicalWater::ShallowWaterCB");

	const D3D11_SAMPLER_DESC samplerDesc{
		.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
		.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
		.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
		.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
		.MipLODBias = 0.0f,
		.MaxAnisotropy = 1,
		.ComparisonFunc = D3D11_COMPARISON_NEVER,
		.BorderColor = { 0.0f, 0.0f, 0.0f, 0.0f },
		.MinLOD = 0.0f,
		.MaxLOD = D3D11_FLOAT32_MAX
	};
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&samplerDesc, linearClamp.put()));
	Util::SetResourceName(linearClamp.get(), "PhysicalWater::ShallowLinearClamp");

	levels.assign(kLevelSize * kLevelSize, LevelSample{});
	CompileShaders();
}

void ShallowWater::ClearShaderCache()
{
	terrainCS = nullptr;
	momentumCS = nullptr;
	continuityCS = nullptr;
	foamCS = nullptr;
	debugCS = nullptr;
	CompileShaders();
}

void ShallowWater::CompileShaders()
{
	std::vector<std::pair<const char*, const char*>> terrainDefines = { { "TERRAIN", nullptr } };
	// The riverbed comes from Skylighting's top-down capture where it is loaded
	if (globals::features::skylighting.loaded)
		terrainDefines.push_back({ "SKYLIGHTING", nullptr });

	struct ShaderInfo
	{
		winrt::com_ptr<ID3D11ComputeShader>* shader;
		std::vector<std::pair<const char*, const char*>> defines;
	};
	const ShaderInfo shaders[] = {
		{ &terrainCS, terrainDefines },
		{ &momentumCS, { { "MOMENTUM", nullptr } } },
		{ &continuityCS, { { "CONTINUITY", nullptr } } },
		{ &foamCS, { { "FOAM", nullptr } } },
		{ &debugCS, { { "DEBUG", nullptr } } },
	};
	constexpr auto path = L"Data\\Shaders\\PhysicalWater\\ShallowWaterCS.hlsl";
	for (const auto& info : shaders) {
		if (auto shader = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(path, info.defines, "cs_5_0")))
			info.shader->attach(shader);
		else
			logger::error("[Physical Water] Failed to compile the {} pass of the flow simulation; rivers keep their flowmap current", info.defines.front().first);
	}
}

bool ShallowWater::ShadersReady() const
{
	return terrainCS && momentumCS && continuityCS && foamCS && texState[0] && simulationCB;
}

void ShallowWater::Deactivate()
{
	rapids.Clear();
	active = false;
	windowValid = false;
	status = Status::Off;
}

float4 ShallowWater::GetWindow() const
{
	return { static_cast<float>(cornerX) * kLevelUnits, static_cast<float>(cornerY) * kLevelUnits, 1.0f / (kSize * kCellUnits), active ? 1.0f : 0.0f };
}

ID3D11ShaderResourceView* ShallowWater::GetSurfaceSRV() const
{
	return texSurface ? texSurface->srv.get() : nullptr;
}

ID3D11ShaderResourceView* ShallowWater::GetCoverSRV() const
{
	return texCover ? texCover->srv.get() : nullptr;
}

ShallowWater::LevelSample ShallowWater::SampleLevel(RE::TES* a_tes, int32_t a_cornerX, int32_t a_cornerY, uint32_t a_x, uint32_t a_y, float a_cameraZ) const
{
	LevelSample sample;
	RE::NiPoint3 point{
		(static_cast<float>(a_cornerX + static_cast<int32_t>(a_x)) + 0.5f) * kLevelUnits,
		(static_cast<float>(a_cornerY + static_cast<int32_t>(a_y)) + 0.5f) * kLevelUnits,
		a_cameraZ
	};
	float land = 0.0f;
	if (!a_tes->GetLandHeight(point, land) || !std::isfinite(land))
		return sample;
	sample.land = land / kUnitsPerMetre;

	// The water the cell has at that point, if it lies above the ground there
	point.z = land;
	float water = 0.0f;
	if (auto cell = a_tes->GetCell(point); cell && cell->GetWaterHeight(point, water) && std::isfinite(water) && water > land)
		sample.level = water / kUnitsPerMetre;
	return sample;
}

void ShallowWater::PlaceWindow(RE::TES* a_tes, const RE::NiPoint3& a_camera, SimulationCB& a_data)
{
	const RE::TESWorldSpace* currentWorld = a_tes->GetRuntimeData2().worldSpace;
	constexpr int32_t size = static_cast<int32_t>(kLevelSize);
	int32_t newCornerX = static_cast<int32_t>(std::floor(a_camera.x / kLevelUnits)) - size / 2;
	int32_t newCornerY = static_cast<int32_t>(std::floor(a_camera.y / kLevelUnits)) - size / 2;

	const bool kept = windowValid && worldSpace == currentWorld && levels.size() == kLevelSize * kLevelSize;
	int32_t shiftX = 0;
	int32_t shiftY = 0;
	if (kept) {
		shiftX = newCornerX - cornerX;
		shiftY = newCornerY - cornerY;
		// The window stays put until the camera has strayed a few samples, so it moves rarely and in whole samples
		if (std::max(std::abs(shiftX), std::abs(shiftY)) < kRecentreSamples) {
			shiftX = 0;
			shiftY = 0;
			newCornerX = cornerX;
			newCornerY = cornerY;
		}
	}
	const bool overlaps = kept && std::abs(shiftX) < size && std::abs(shiftY) < size;

	lastSampled = 0;
	if (!overlaps || shiftX != 0 || shiftY != 0) {
		std::vector<LevelSample> moved(kLevelSize * kLevelSize);
		for (int32_t y = 0; y < size; ++y) {
			for (int32_t x = 0; x < size; ++x) {
				const int32_t fromX = x + shiftX;
				const int32_t fromY = y + shiftY;
				auto& sample = moved[static_cast<size_t>(y * size + x)];
				if (overlaps && fromX >= 0 && fromX < size && fromY >= 0 && fromY < size) {
					sample = levels[static_cast<size_t>(fromY * size + fromX)];
				} else {
					sample = SampleLevel(a_tes, newCornerX, newCornerY, static_cast<uint32_t>(x), static_cast<uint32_t>(y), a_camera.z);
					++lastSampled;
				}
			}
		}
		levels = std::move(moved);
	}
	// One row a frame is sampled again, for water that changes level and land that loads in after the window moved
	if (overlaps) {
		for (uint32_t x = 0; x < kLevelSize; ++x)
			levels[refreshRow * kLevelSize + x] = SampleLevel(a_tes, newCornerX, newCornerY, x, refreshRow, a_camera.z);
		lastSampled += kLevelSize;
		refreshRow = (refreshRow + 1) % kLevelSize;
	}

	cornerX = newCornerX;
	cornerY = newCornerY;
	worldSpace = currentWorld;
	static_assert(sizeof(LevelSample) == 2 * sizeof(float), "texLevels is R32G32_FLOAT");
	globals::d3d::context->UpdateSubresource(texLevels->resource.get(), 0, nullptr, levels.data(), kLevelSize * sizeof(LevelSample), 0);

	a_data.Origin = { static_cast<float>(cornerX) * kLevelUnits, static_cast<float>(cornerY) * kLevelUnits };
	a_data.Shift[0] = shiftX * static_cast<int32_t>(kLevelCells);
	a_data.Shift[1] = shiftY * static_cast<int32_t>(kLevelCells);
	a_data.Reset = overlaps ? 0u : 1u;
}

float ShallowWater::LevelAt(float a_x, float a_y) const
{
	const int32_t x = static_cast<int32_t>(std::floor(a_x / kLevelUnits)) - cornerX;
	const int32_t y = static_cast<int32_t>(std::floor(a_y / kLevelUnits)) - cornerY;
	constexpr int32_t size = static_cast<int32_t>(kLevelSize);
	if (x < 0 || x >= size || y < 0 || y >= size || levels.size() != kLevelSize * kLevelSize)
		return kNoLevel;
	return levels[static_cast<size_t>(y * size + x)].level;
}

void ShallowWater::GatherActors(SimulationCB& a_data) const
{
	uint32_t count = 0;
	auto add = [&](RE::Actor* a_actor) {
		if (count >= kMaxActors || !a_actor || !a_actor->Is3DLoaded())
			return;
		const RE::NiPoint3 position = a_actor->GetPosition();
		const float level = LevelAt(position.x, position.y);
		if (level <= kNoLevel * 0.5f)
			return;
		const float levelUnits = level * kUnitsPerMetre;
		if (position.z > levelUnits + kWadingAbove || position.z < levelUnits - kSwimmingBelow)
			return;

		// A disc as wide as the actor's bounds on average
		const RE::NiPoint3 boundMin = a_actor->GetBoundMin();
		const RE::NiPoint3 boundMax = a_actor->GetBoundMax();
		const float radius = std::clamp(0.25f * ((boundMax.x - boundMin.x) + (boundMax.y - boundMin.y)) * a_actor->GetScale(), kMinBodyRadius, kMaxBodyRadius);

		RE::NiPoint3 velocity;
		a_actor->GetLinearVelocity(velocity);
		float2 speed = { velocity.x / kUnitsPerMetre, velocity.y / kUnitsPerMetre };
		if (!std::isfinite(speed.x) || !std::isfinite(speed.y))
			speed = { 0.0f, 0.0f };
		if (const float length = std::sqrt(speed.x * speed.x + speed.y * speed.y); length > kMaxSpeed)
			speed = { speed.x * kMaxSpeed / length, speed.y * kMaxSpeed / length };

		a_data.Actors[2 * count] = { position.x, position.y, std::isfinite(radius) ? radius : kMinBodyRadius, 0.0f };
		a_data.Actors[2 * count + 1] = { speed.x, speed.y, 0.0f, 0.0f };
		++count;
	};

	auto player = RE::PlayerCharacter::GetSingleton();
	add(player);
	if (auto lists = RE::ProcessLists::GetSingleton()) {
		for (auto& handle : lists->highActorHandles) {
			auto actor = handle.get();
			if (actor && actor.get() != player)
				add(actor.get());
		}
	}
	a_data.ActorCount = count;
}

void ShallowWater::Dispatch(ID3D11ComputeShader* a_shader, std::initializer_list<ID3D11ShaderResourceView*> a_resources, std::initializer_list<ID3D11UnorderedAccessView*> a_targets)
{
	auto context = globals::d3d::context;
	context->CSSetShaderResources(0, static_cast<UINT>(a_resources.size()), a_resources.begin());
	context->CSSetUnorderedAccessViews(0, static_cast<UINT>(a_targets.size()), a_targets.begin(), nullptr);
	context->CSSetShader(a_shader, nullptr, 0);
	context->Dispatch(kSize / 8, kSize / 8, 1);

	// Unbound after every pass, so the next can read what this one wrote
	constexpr size_t kMaxViews = 8;
	const std::array<ID3D11ShaderResourceView*, kMaxViews> noResources{};
	const std::array<ID3D11UnorderedAccessView*, kMaxViews> noTargets{};
	context->CSSetShaderResources(0, static_cast<UINT>(std::min(a_resources.size(), kMaxViews)), noResources.data());
	context->CSSetUnorderedAccessViews(0, static_cast<UINT>(std::min(a_targets.size(), kMaxViews)), noTargets.data(), nullptr);
}

void ShallowWater::Update(float a_deltaTime, float a_whitewater, float a_riverSpeed, bool a_rapids)
{
	auto tes = globals::game::tes;
	if (!ShadersReady() || !tes || Util::IsInterior()) {
		Deactivate();
		status = ShadersReady() ? Status::Interior : Status::ShadersFailed;
		return;
	}

	const RE::NiPoint3 camera = Util::GetEyePosition();
	SimulationCB data{};
	PlaceWindow(tes, camera, data);
	// Without water in the window every pass would write none, so they rest until some comes into it
	if (std::ranges::none_of(levels, [](const LevelSample& a_sample) { return a_sample.level > kNoLevel * 0.5f; })) {
		rapids.Clear();
		windowValid = true;
		active = false;
		stateStale = true;
		status = Status::NoWater;
		return;
	}
	if (std::exchange(stateStale, false))
		data.Reset = 1u;
	GatherActors(data);

	if (a_rapids) {
		constexpr float side = kSize * kCellUnits;
		rapids.Update(a_deltaTime, data.Origin, { data.Origin.x + side, data.Origin.y + side }, camera);
	} else {
		rapids.Clear();
	}
	const auto sources = rapids.GetSources();
	data.SourceCount = static_cast<uint32_t>(std::min<size_t>(sources.size(), Rapids::kMaxSources));
	for (uint32_t index = 0; index < data.SourceCount; ++index) {
		data.Sources[3 * index] = sources[index].placement;
		data.Sources[3 * index + 1] = sources[index].extent;
		data.Sources[3 * index + 2] = sources[index].effect;
	}

	accumulator = std::min(accumulator + std::max(a_deltaTime, 0.0f), kSubstep * kMaxSubsteps);
	const uint32_t substeps = static_cast<uint32_t>(accumulator / kSubstep);
	accumulator -= static_cast<float>(substeps) * kSubstep;
	lastSubsteps = substeps;

	data.DeltaTime = kSubstep;
	data.FrameTime = static_cast<float>(substeps) * kSubstep;
	data.BedBlend = 1.0f - std::exp(-kBedBlendRate * std::max(a_deltaTime, 0.0f));
	ID3D11ShaderResourceView* flowmap = nullptr;
	if (auto& unifiedWater = globals::features::unifiedWater; unifiedWater.loaded) {
		float offsetX = 0.0f, offsetY = 0.0f, width = 0.0f, height = 0.0f;
		flowmap = unifiedWater.GetFlowmapSRV();
		if (flowmap && unifiedWater.GetFlowmapMapping(offsetX, offsetY, width, height)) {
			data.FlowOffset = { offsetX, offsetY };
			data.FlowSize = { width, height };
		} else {
			flowmap = nullptr;
		}
	}
	flowmapAvailable = flowmap != nullptr;
	data.FoamGain = kWhitewaterGain * a_whitewater;
	data.FoamDecay = std::exp(-data.FrameTime / kWhitewaterLifetime);
	data.ActorCount = std::min(data.ActorCount, kMaxActors);
	data.DebugView = static_cast<uint32_t>(debugView);
	data.Camera = { camera.x, camera.y };
	// Water levels are handed to the water shader in half floats, so relative to a height near them
	levelBase = std::round(camera.z / kUnitsPerMetre);
	data.LevelBase = levelBase;
	data.RiverSpeed = std::clamp(a_riverSpeed, 0.0f, kMaxSpeed);
	clock = std::fmod(clock + data.FrameTime, kClockPeriod);
	data.Clock = clock;
	simulationCB->Update(data);
	lastData = data;

	auto& skylighting = globals::features::skylighting;
	ID3D11ShaderResourceView* zenith = skylighting.loaded && skylighting.texZenithOcclusion ? skylighting.texZenithOcclusion->srv.get() : nullptr;
	zenithAvailable = zenith != nullptr;

	auto context = globals::d3d::context;
	globals::profiler->BeginPass("PhysicalWater::ShallowWater");

	ID3D11Buffer* cb = simulationCB->CB();
	ID3D11Buffer* sharedBuffers[2] = { globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	ID3D11Buffer* perFrame = *globals::game::perFrame.get();
	ID3D11SamplerState* sampler = linearClamp.get();
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetConstantBuffers(5, 2, sharedBuffers);
	context->CSSetConstantBuffers(12, 1, &perFrame);
	context->CSSetSamplers(0, 1, &sampler);

	Dispatch(terrainCS.get(),
		{ texState[stateIndex]->srv.get(), texTerrain[terrainIndex]->srv.get(), texLevels->srv.get(), zenith, flowmap },
		{ texState[stateIndex ^ 1]->uav.get(), texTerrain[terrainIndex ^ 1]->uav.get() });
	stateIndex ^= 1;
	terrainIndex ^= 1;

	for (uint32_t step = 0; step < substeps; ++step) {
		Dispatch(momentumCS.get(), { texState[stateIndex]->srv.get(), texTerrain[terrainIndex]->srv.get() }, { texState[stateIndex ^ 1]->uav.get() });
		stateIndex ^= 1;
		Dispatch(continuityCS.get(), { texState[stateIndex]->srv.get(), texTerrain[terrainIndex]->srv.get() }, { texState[stateIndex ^ 1]->uav.get() });
		stateIndex ^= 1;
	}

	Dispatch(foamCS.get(), { texState[stateIndex]->srv.get(), texTerrain[terrainIndex]->srv.get() },
		{ texState[stateIndex ^ 1]->uav.get(), nullptr, texSurface->uav.get(), texCover->uav.get() });
	stateIndex ^= 1;

	ID3D11Buffer* noBuffers[2] = {};
	ID3D11SamplerState* noSampler = nullptr;
	context->CSSetConstantBuffers(0, 1, noBuffers);
	context->CSSetConstantBuffers(5, 2, noBuffers);
	context->CSSetConstantBuffers(12, 1, noBuffers);
	context->CSSetSamplers(0, 1, &noSampler);
	context->CSSetShader(nullptr, nullptr, 0);
	globals::profiler->EndPass();

	windowValid = true;
	active = true;
	status = Status::Running;
}

void ShallowWater::RenderDebugView()
{
	if (!debugCS || !texDebug || !active)
		return;

	SimulationCB data = lastData;
	data.DebugView = static_cast<uint32_t>(debugView);
	simulationCB->Update(data);

	auto context = globals::d3d::context;
	ID3D11Buffer* cb = simulationCB->CB();
	context->CSSetConstantBuffers(0, 1, &cb);
	Dispatch(debugCS.get(), { texState[stateIndex]->srv.get(), texTerrain[terrainIndex]->srv.get() }, { texDebug->uav.get() });
	ID3D11Buffer* noBuffer = nullptr;
	context->CSSetConstantBuffers(0, 1, &noBuffer);
	context->CSSetShader(nullptr, nullptr, 0);
}

#define I18N_KEY_PREFIX "feature.physical_water."

void ShallowWater::DrawDebug()
{
	const char* statusText = T(TKEY("debug_shallow_off"), "off");
	switch (status) {
	case Status::Interior:
		statusText = T(TKEY("debug_shallow_interior"), "paused, interiors keep the plain surface");
		break;
	case Status::NoWater:
		statusText = T(TKEY("debug_shallow_no_water"), "resting, no water near the camera");
		break;
	case Status::ShadersFailed:
		statusText = T(TKEY("debug_status_failed"), "shaders failed to compile");
		break;
	case Status::Running:
		statusText = T(TKEY("debug_status_running"), "running");
		break;
	default:
		break;
	}
	ImGui::Text(T(TKEY("debug_shallow_status"), "Flow simulation: %s"), statusText);
	if (!active)
		return;

	ImGui::Text(T(TKEY("debug_shallow_window"), "Window corner: %.0f, %.0f; %u substeps last frame"), lastData.Origin.x, lastData.Origin.y, lastSubsteps);
	ImGui::Text(T(TKEY("debug_shallow_inputs"), "Actors in the water: %u; water level samples taken last frame: %u"), lastData.ActorCount, lastSampled);
	ImGui::Text(T(TKEY("debug_shallow_rapids"), "Rapids meshes taken over: %u of %u in the window"), lastData.SourceCount, rapids.GetFoundCount());
	ImGui::Text(T(TKEY("debug_shallow_sources"), "Riverbed: %s; current: %s"),
		zenithAvailable ? T(TKEY("debug_shallow_bed_capture"), "Skylighting's top-down capture, else the terrain") : T(TKEY("debug_shallow_bed_terrain"), "the terrain"),
		flowmapAvailable ? T(TKEY("debug_shallow_current_flowmap"), "Unified Water's flowmap") : T(TKEY("debug_shallow_current_none"), "none, still water"));

	const char* views[] = {
		T(TKEY("shallow_view_current"), "Current"),
		T(TKEY("shallow_view_depth"), "Depth"),
		T(TKEY("shallow_view_whitewater"), "Whitewater"),
		T(TKEY("shallow_view_rise"), "Rise Above the Water Level"),
	};
	ImGui::Combo(T(TKEY("shallow_debug_view"), "Flow View"), &debugView, views, IM_ARRAYSIZE(views));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("shallow_debug_view_tooltip"), "Top-down view of the simulated water, north up; the white dot is the camera.\nDark grey has no water in the game, brown is riverbed above the water.\nCurrent: brightness is speed up to 3 m/s, colour is direction (east cyan, north purple, west red, south yellow-green). Depth: up to 3 m. Rise: red up to 10 cm above the water level, blue down to 10 cm below."));

	RenderDebugView();
	const float side = ImGui::GetFontSize() * 24.0f;
	ImGui::Image(texDebug->srv.get(), { side, side });
}

#undef I18N_KEY_PREFIX
