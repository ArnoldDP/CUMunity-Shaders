#pragma once

#include "Buffer.h"
#include "Features/LightLimitFix.h"

// C4324: Slot holds the 16-byte-aligned LightData, which pads it.
#pragma warning(push)
#pragma warning(disable: 4324)

// interior cell voxelised once its references are loaded, lit every frame; sizes mirror Voxels.hlsli
class InteriorVoxels : public RE::BSTEventSink<RE::TESOpenCloseEvent>
{
public:
	static constexpr uint kBrickVoxels = 8;
	static constexpr float kVoxelSize = 16.0f;
	static constexpr float kBrickSize = kVoxelSize * kBrickVoxels;
	static constexpr uint kBrickWords = 16;
	static constexpr uint kBrickCells = 64;
	static constexpr uint kCellFaces = 6;
	static constexpr uint kMaxBricksPerAxis = 128;
	static constexpr uint kBrickCap = 16384;
	static constexpr uint kMaxLights = 1024;
	static constexpr uint kBrickLights = 32;
	static constexpr uint kVisibilityWords = 4;  // Voxels.hlsli: per cell, each brick light's arriving share in four bits
	static constexpr uint kSlotBits = 11;
	static constexpr uint kMaxTextures = 4096;
	static constexpr uint kNoTexture = 0xFFFFFFFFu;
	static constexpr uint kNoMap = 0xFFFFFFFFu;
	static constexpr uint kKeepFrames = 4;  // a light missing from the engine's list for fewer frames keeps its slot and its traced light
	static constexpr uint kBlockBricks = 4;
	static constexpr uint kMipWords = 9;
	static constexpr uint kMaxBlocks = (kMaxBricksPerAxis / kBlockBricks) * (kMaxBricksPerAxis / kBlockBricks) * (kMaxBricksPerAxis / kBlockBricks);
	static constexpr float kRetraceDistance = kVoxelSize * 0.5f;  // a light that moved less than half a voxel reaches the same voxels; flicker stays under it
	static constexpr uint kSpreadRounds = 4;      // rounds along the surfaces after the gather
	static constexpr uint kHitSlices = 4;         // frames each recording pass is spread over
	static constexpr float kSunRetraceCos = 0.99985f;  // the sun traced again once it has moved a degree
	static constexpr float kAlbedo = 0.2f;  // RadianceCascades::Settings::FarBounce default, until the diffuse textures are read
	static constexpr uint kStatSlots = 8;  // Voxels.hlsli kStat*: four totals, then reach, visible, lit cells per slot
	static constexpr uint kStatCount = kStatSlots + 3 * kMaxLights;
	static constexpr uint kStatTotals = 4;
	static constexpr uint kStatStaging = 3;
	static constexpr uint kDoorStillFrames = 2;  // a door built again once it has not moved for this many frames

	struct alignas(16) VoxelCB
	{
		float GridOrigin[3];
		uint Stage;
		uint GridDims[3];
		uint BrickCap;
		uint InstanceCount;
		uint TriangleCount;
		uint GroupsX;
		uint LightCount;
		uint Warm;
		float Albedo;
		uint JobCount;
		uint CellCount;
		uint TextureIndex;
		uint TextureFlags;
		uint NoSpotCone;
		uint Stats;
		float CameraPosition[3];
		float BounceScale;
		uint BlockDims[3];
		uint OldLeaks;
		uint VoxelDirect;
		uint SunOn;
		uint HitSlice;
		uint HitWrite;
		float SunDirection[3];
		uint FixedCones;
		uint RegionMin[3];
		uint InstanceBase;
		uint RegionMax[3];
		uint RegionBuild;
		float SunWindowRows[12][4];
		uint SunWindows;
		uint SunWindowPad[3];
	};
	static_assert(sizeof(VoxelCB) % 16 == 0);

	void SetupResources();
	void CompileShaders();
	bool ShadersReady() const { return voxelizeCS && visibilityCS && lightCS && albedoCS && mipCS && gatherCS && spreadCS && collectCS && listArgsCS && gatherListCS && spreadListCS && linksCS && sunCS && recordHitsCS && gatherHitsCS; }

	// builds the grid once the cell's references are loaded; true while the grid belongs to a_cell
	bool Update(RE::TESObjectCELL* a_cell);
	// doors and lids opening or closing are built again where they moved
	void RegisterEvents();
	RE::BSEventNotifyControl ProcessEvent(const RE::TESOpenCloseEvent* a_event, RE::BSTEventSource<RE::TESOpenCloseEvent>* a_source) override;
	// uploads this frame's lights, traces the ones that are new or moved, and relights every surface cell with last frame's gathered light
	void Relight(float a_multiBounce, bool a_sunOn);
	// rebuilds the prefiltered levels from the lit cells, then every surface cell gathers the light arriving over its hemisphere
	void Gather();
	// forgets the grid, so the next cell starts over
	void Reset();
	// frees the per-cell buffers and forgets the grid; the next build makes them again
	void Release();

	// half rate runs both steps when the grid changed, or when the engine just drew a shadow map a light waits for
	bool NeedsFullUpdate() const;
	bool Built() const { return built; }
	ID3D11Buffer* CB() const { return voxelCB->CB(); }
	ID3D11ShaderResourceView* BrickMapSRV() const { return brickMap ? brickMap->srv.get() : nullptr; }
	ID3D11ShaderResourceView* OccupancySRV() const { return occupancy->SRV(); }
	ID3D11ShaderResourceView* CellInfoSRV() const { return cellInfo->SRV(); }
	ID3D11ShaderResourceView* RadianceSRV() const { return radiance->SRV(); }
	ID3D11ShaderResourceView* BrickMipSRV() const { return brickMip->SRV(); }
	ID3D11ShaderResourceView* BlockMipSRV() const { return blockMip->SRV(); }
	ID3D11ShaderResourceView* CellBounceSRV() const { return cellBounce->SRV(); }

	struct LightStat
	{
		uint slot = 0;
		float radius = 0.0f;
		float fade = 0.0f;
		float distance = 0.0f;
		float height = 0.0f;
		bool shadow = false;
		bool spot = false;
		uint reach = 0;
		uint visible = 0;
		uint lit = 0;
	};

	struct Stats
	{
		uint grid[3] = { 0, 0, 0 };
		float origin[3] = { 0.0f, 0.0f, 0.0f };
		uint bricks = 0;
		uint surfaceCells = 0;
		uint defaultAlbedo = 0;
		uint unlitCells = 0;
		uint claimFails = 0;
		uint instances = 0;
		uint triangles = 0;
		uint pendingTextures = 0;
		uint taken = 0;
		uint hidden = 0;
		uint outside = 0;
		uint dropped = 0;
		std::vector<LightStat> lights;
	};

	// counted on the gpu only on frames after a request; the debug section asks every frame it is open
	void RequestStats() { statsWanted = true; }
	const Stats& GetStats() const { return stats; }

private:
	struct Mesh
	{
		uint vertexOffset;
		uint indexOffset;
		uint stride;
		uint flags;
	};
	static_assert(sizeof(Mesh) == 16);

	struct Instance
	{
		float rows[3][4];
		uint mesh;
		uint triangleStart;
		uint flags;
		uint pad;
	};
	static_assert(sizeof(Instance) == 64);

	struct Source
	{
		ID3D11Buffer* vertexBuffer;
		ID3D11Buffer* indexBuffer;
		uint vertexBytes;
		uint indexBytes;
		uint triangleCount;
	};

	// LightCone in Voxels.hlsli
	struct Cone
	{
		float forward[4];
		float right[4];
		float up[4];
	};
	static_assert(sizeof(Cone) == 48);

	// a mesh's emit colour, and its glow map's index into textureAlbedo
	struct Emit
	{
		float color[3];
		uint glow;
	};
	static_assert(sizeof(Emit) == 16);

	// a light's place in the gpu tables; the key changes whenever the slot passes to another light
	struct Slot
	{
		const RE::BSLight* light = nullptr;
		LightLimitFix::LightData data{};
		Cone cone{};
		RE::NiPoint3 traced{};
		float tracedRadius = 0.0f;
		uint generation = 0;
		uint key = 0;
		bool seen = false;
		bool shadow = false;
		REX::W32::XMFLOAT4X4 mapTransform{};
		uint mapSlice = kNoMap;
		float mapBias = 0.0f;
		bool mapTraced = false;
		bool retracePending = false;
		uint missed = 0;
	};

	struct Job
	{
		uint slot;
		uint key;
		uint groupStart;
		uint brickMin;
		uint brickDims;
		uint mapSlice;
		float mapBias;
		uint pad;
		REX::W32::XMFLOAT4X4 mapTransform;
	};
	static_assert(sizeof(Job) == 96);

	// a mesh whose diffuse was still the engine's placeholder when the cell was built
	struct PendingTexture
	{
		RE::NiPointer<RE::BSShaderProperty> property;
		const RE::NiSourceTexture* current;
		uint instance;
		bool pbr;
		uint alphaRef;
	};

	struct Collection
	{
		std::unordered_map<const void*, uint> meshIndex;
		std::vector<Source> sources;
		std::vector<Mesh> meshes;
		std::vector<Instance> instances;
		std::vector<RE::NiPointer<RE::BSShaderProperty>> properties;
		std::vector<uint8_t> pbr;
		std::vector<uint> alphaRef;
		uint vertexBytes = 0;
		uint indexBytes = 0;
		uint triangleCount = 0;
		RE::NiPoint3 boundsMin{ FLT_MAX, FLT_MAX, FLT_MAX };
		RE::NiPoint3 boundsMax{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
		std::vector<std::pair<RE::ObjectRefHandle, RE::NiBound>> doors;
		bool region = false;  // only geometry overlapping regionMin to regionMax
		RE::NiPoint3 regionMin{};
		RE::NiPoint3 regionMax{};
	};

	// a door or lid that sent an open or close event, until it stops
	struct DoorWatch
	{
		RE::ObjectRefHandle handle;
		RE::NiBound last{};
		uint still = 0;
	};

	// how far the gather's hits are recorded
	enum class HitStage
	{
		kCount,
		kRead,
		kWrite,
		kReady
	};

	static bool IsVoxelSource(RE::TESObjectREFR* a_ref);
	static bool InRegion(const RE::NiBound& a_bound, const Collection& a_collection);
	static bool IsHidden(RE::NiAVObject* a_object, RE::NiAVObject* a_root);
	static RE::BSVisit::BSVisitControl CollectGeometry(RE::BSGeometry* a_geometry, RE::NiAVObject* a_root, Collection& a_collection);
	static RE::BSContainer::ForEachResult CollectReference(RE::TESObjectREFR* a_ref, Collection& a_collection);
	void TakeLight(RE::BSLight* a_light, bool a_shadow, std::vector<Job>& a_jobs, uint& a_groups);
	void QueueJob(uint a_slot, std::vector<Job>& a_jobs, uint& a_groups) const;
	void TakeShadowMap(RE::BSShadowLight* a_light, Slot& a_slot) const;
	void ForgetLights();
	static const RE::NiSourceTexture* DiffuseOf(RE::BSShaderProperty* a_property);
	static bool TextureReady(const RE::NiSourceTexture* a_texture);
	uint TextureIndex(const RE::NiSourceTexture* a_texture, bool a_pbr, bool a_glow = false, uint a_alphaRef = 0);
	void ResolveAlbedo();
	void CheckPendingTextures();
	void Build(RE::TESObjectCELL* a_cell);
	void Voxelize(const Collection& a_collection);
	void RebuildRegion(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_min, const RE::NiPoint3& a_max);
	void WatchDoors(RE::TESObjectCELL* a_cell);
	bool SettleDoor(RE::TESObjectCELL* a_cell, DoorWatch& a_watch);
	void Dispatch(uint a_stage, uint a_groups);
	void ListSides();
	void RecordHits();
	void SpreadRound(StructuredBuffer* a_source, StructuredBuffer* a_dest, bool a_listed);
	void TraceSun();
	void CopyStats();
	void ReadStats();
	bool EnsureCellBuffers();
	void ReleaseCellBuffers();

	eastl::unique_ptr<ConstantBuffer> voxelCB = nullptr;
	eastl::unique_ptr<Texture3D> brickMap = nullptr;
	eastl::unique_ptr<StructuredBuffer> occupancy = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellInfo = nullptr;
	eastl::unique_ptr<StructuredBuffer> radiance = nullptr;
	eastl::unique_ptr<StructuredBuffer> brickCoords = nullptr;
	eastl::unique_ptr<StructuredBuffer> lights = nullptr;
	eastl::unique_ptr<StructuredBuffer> slotKeys = nullptr;
	eastl::unique_ptr<StructuredBuffer> cones = nullptr;
	eastl::unique_ptr<StructuredBuffer> jobs = nullptr;
	eastl::unique_ptr<StructuredBuffer> brickLights = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellVisibility = nullptr;
	eastl::unique_ptr<StructuredBuffer> textureAlbedo = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellInstance = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellTint = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellAlbedo = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellBounce = nullptr;
	eastl::unique_ptr<StructuredBuffer> cellSpread = nullptr;
	eastl::unique_ptr<StructuredBuffer> sideList = nullptr;
	eastl::unique_ptr<StructuredBuffer> sideLinks = nullptr;
	eastl::unique_ptr<StructuredBuffer> hitSpans = nullptr;
	eastl::unique_ptr<Buffer> hitWords = nullptr;
	eastl::unique_ptr<Buffer> hits = nullptr;  // sized once counted
	winrt::com_ptr<ID3D11Buffer> hitStaging;
	eastl::unique_ptr<StructuredBuffer> cellSun = nullptr;
	eastl::unique_ptr<StructuredBuffer> brickMip = nullptr;
	eastl::unique_ptr<StructuredBuffer> blockMip = nullptr;
	eastl::unique_ptr<Buffer> instanceEmit = nullptr;
	eastl::unique_ptr<Buffer> instanceTexture = nullptr;
	eastl::unique_ptr<Buffer> args = nullptr;
	eastl::unique_ptr<Buffer> listArgs = nullptr;
	eastl::unique_ptr<Buffer> statsFrame = nullptr;
	eastl::unique_ptr<Buffer> statsTotal = nullptr;
	std::array<winrt::com_ptr<ID3D11Buffer>, kStatStaging> statsStaging;
	std::array<Stats, kStatStaging> statsSnapshot{};
	std::array<uint, kStatStaging> statsCopyIndex{};
	std::array<bool, kStatStaging> statsPending{};
	Stats stats{};
	uint statsNext = 0;
	uint statsCopies = 0;
	uint statsShown = 0;
	bool statsWanted = false;
	uint takenCount = 0;
	uint hiddenCount = 0;
	uint outsideCount = 0;
	uint droppedCount = 0;
	winrt::com_ptr<ID3D11ComputeShader> voxelizeCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> visibilityCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> lightCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> albedoCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> mipCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> gatherCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> spreadCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> collectCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> listArgsCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> gatherListCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> spreadListCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> linksCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> sunCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> recordHitsCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> gatherHitsCS = nullptr;
	VoxelCB cb{};
	std::array<Slot, kMaxLights> slots{};
	std::unordered_map<const RE::BSLight*, uint> slotOf;
	std::unordered_map<std::uintptr_t, uint> textureIndex;  // texture pointer, low bit set for a glow map
	std::vector<uint> instanceTextures;
	std::vector<Emit> emits;
	std::vector<PendingTexture> pending;
	const RE::TESObjectCELL* builtCell = nullptr;
	std::vector<DoorWatch> watched;
	std::unordered_map<RE::ObjectRefHandle::native_handle_type, RE::NiBound> doorBounds;  // each door's bound as last voxelised
	std::mutex doorLock;
	std::vector<RE::ObjectRefHandle> doorEvents;
	bool built = false;
	bool cellBuffersFailed = false;  // the per-cell buffers could not be made; cleared with the grid
	bool warm = false;
	bool conesDirty = false;
	bool retraceAll = false;
	bool sidesDirty = true;  // the grid changed
	bool sidesOldLeaks = false;
	bool sidesFixedCones = false;
	HitStage hitStage = HitStage::kCount;
	uint hitSlice = 0;
	bool sunDirty = true;
	bool sunWasOn = false;
	bool sunOldLeaks = false;
	RE::NiPoint3 sunTraced{};
	uint shadowSlices = 0;
};

#pragma warning(pop)
