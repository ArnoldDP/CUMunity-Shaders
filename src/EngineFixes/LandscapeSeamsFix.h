#pragma once

#include "EngineFix.h"

#include <array>
#include <memory>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>
#include <vector>

/** @brief Blends landscape textures across the borders of loaded and LOD land quads and lifts the six textures per quad limit. */
struct LandscapeSeamsFix : EngineFix
{
	std::string GetName() override { return "Landscape Seams Fix"; }

	void Install() override;

	static LandscapeSeamsFix& GetInstance();

	static constexpr uint32_t GridSize = 17;
	static constexpr uint32_t GridVertices = GridSize * GridSize;
	static constexpr uint32_t PerimeterVertices = 64;
	static constexpr uint32_t EngineLayers = 6;
	static constexpr uint32_t MaxExtraLayers = 2;
	static constexpr uint32_t MaxLayers = EngineLayers + MaxExtraLayers;
	static constexpr uint32_t TexturesPerExtra = 3;
	static constexpr uint32_t FirstPSTexture = 117;
	static constexpr uint32_t NumPSTextures = 2 + MaxExtraLayers * TexturesPerExtra;

	static constexpr uint32_t BlendRadius = 3;
	/// A quad's blend depends on the registered quads up to this many away: its neighbours, and what those borrow.
	static constexpr int32_t InfluenceRadius = 2;
	/// Every MaxQuads more, unloaded quads farther than KeptRadius (LodTerrain's window) from the last one added are dropped.
	static constexpr size_t MaxQuads = 8192;
	static constexpr int32_t KeptRadius = 80;
	/// Loaded quads blended anew a frame when distant land appears beside them.
	static constexpr size_t RebuildsPerFrame = 2;

	struct QuadKey
	{
		uint32_t worldSpace = 0;
		int32_t x = 0;
		int32_t y = 0;

		bool operator==(const QuadKey&) const = default;
	};

	struct QuadKeyHash
	{
		size_t operator()(const QuadKey& a_key) const noexcept
		{
			uint64_t hash = a_key.worldSpace;
			hash = hash * 0x9E3779B97F4A7C15ull + static_cast<uint32_t>(a_key.x);
			hash = hash * 0x9E3779B97F4A7C15ull + static_cast<uint32_t>(a_key.y);
			return static_cast<size_t>(hash ^ (hash >> 32));
		}
	};

	using WeightGrid = std::array<std::array<uint8_t, GridVertices>, EngineLayers>;
	using Border = std::array<std::array<uint8_t, PerimeterVertices>, EngineLayers>;
	/// Layer noise ids of the terrain height blend (BreakUpTerrainWeights).
	using LayerIds = std::array<uint16_t, MaxLayers>;

	struct alignas(16) QuadData
	{
		float2 Origin;
		uint32_t Flags;
		uint32_t ExtraCount;
		float2 IsSnow;
		float2 SpecPower;
		float4 PBRParams[MaxExtraLayers];
		float4 GlintParams[MaxExtraLayers];
	};
	static_assert(sizeof(QuadData) == 96);

	struct Resources
	{
		winrt::com_ptr<ID3D11ShaderResourceView> weights;
		winrt::com_ptr<ID3D11ShaderResourceView> data;
		std::array<std::array<RE::NiSourceTexturePtr, TexturesPerExtra>, MaxExtraLayers> extras;
		std::array<RE::NiSourceTexturePtr, MaxExtraLayers> displacements;
		LayerIds layerIds{};
	};

	struct Quad
	{
		std::array<RE::TESLandTexture*, EngineLayers> slots{};
		Border border{};
		std::unique_ptr<WeightGrid> grid;
		RE::BSGeometry* geometry = nullptr;
		std::shared_ptr<Resources> resources;
		uint64_t generation = 0;
		size_t blendHash = 0;  // Healed::hash last applied, 0 before the first
		LayerIds layerIds{};
		bool pbr = false;

		/** @brief Completes a quad whose slots and additional layers' weights are read: the base weights, the border and the layer ids. */
		void FinishRead();
	};

	/// The blended layers of a quad: the engine's six, then the borrowed ones.
	struct Healed
	{
		std::array<RE::TESLandTexture*, MaxLayers> layers{};
		std::array<std::array<uint8_t, GridVertices>, MaxLayers> weights{};
		LayerIds layerIds{};
		size_t hash = 0;
		bool active = false;  // false when the quad's own weights already meet its neighbours'
		bool pbr = false;
	};

	/** @brief Releases land geometry the engine has dropped. Runs every frame, also outside the world or with the shader cache off. */
	void Reset();
	/** @brief True when this land quad geometry has blend resources and its passes should carry the seams bit. */
	bool IsBlended(RE::BSGeometry* a_geometry);
	/** @brief Binds the quad's weights, quad data and borrowed textures to t117-t124 when blended, and takes its layer ids. Render thread only, before the draw. */
	void Bind(RE::BSGeometry* a_geometry, bool a_blended);
	/** @brief Binds the last bound quad's borrowed height maps for a terrain page bake (LandscapeSeams.hlsli, EM_VT_BAKE). */
	void BindDisplacements(ID3D11DeviceContext* a_context, uint32_t a_slot) const;
	/** @brief Layer ids of the last bound quad. */
	const LayerIds& GetLayerIds() const { return boundLayerIds; }
	/** @brief Reads a newly set up land record's quads and rebuilds them and the quads they influence. */
	void TESObjectLAND_SetupMaterial(RE::TESObjectLAND* a_land);

	/** @brief True once the hooks are in; without them no land is blended. */
	bool IsInstalled() const { return installed; }
	/** @brief True when all four quads of a cell are registered. */
	bool HasCell(uint32_t a_worldSpace, int32_t a_cellX, int32_t a_cellY);
	/** @brief Registers a cell's quads (south-west, south-east, north-west, north-east) from its LAND record; loaded quads keep their data. */
	void AddDistantCell(uint32_t a_worldSpace, int32_t a_cellX, int32_t a_cellY, const std::array<Quad, 4>& a_quads);
	/** @brief Drops the quads that are not loaded: another season can make their cells True PBR land or legacy again. */
	void ForgetDistant();
	/** @brief Blends a distant quad with the registered ones around it. */
	Healed HealDistant(const QuadKey& a_key, const Quad& a_quad);
	/** @brief The quads whose blend changed while they were on screen, since the last call. */
	std::vector<QuadKey> TakeChangedQuads();

	/** @brief Noise id of a land texture, the same in every quad that draws it. */
	static uint16_t LayerId(const RE::TESLandTexture* a_texture);

private:
	struct Hooks;

	/// The registered quads around one, null where there is none: [(dy + 1) * 3 + dx + 1], itself at [4].
	using Neighbourhood = std::array<const Quad*, 9>;
	using Extras = std::array<RE::TESLandTexture*, MaxExtraLayers>;
	/// Borrowed textures by quad, while the registry does not change.
	using ExtrasCache = std::unordered_map<QuadKey, Extras, QuadKeyHash>;

	Neighbourhood FindNeighbours(const QuadKey& a_key) const;
	/** @brief The textures a registered quad borrows, from the borders around it alone, so every quad knows what its neighbours draw. */
	static Extras PickExtras(const Neighbourhood& a_around);
	/** @brief Blends a quad's weights so its border takes the mean of the registered quads that share it. */
	Healed Heal(const QuadKey& a_key, const Quad& a_quad, ExtrasCache& a_cache) const;
	static std::shared_ptr<Resources> CreateResources(const QuadKey& a_key, const Healed& a_healed);
	void Rebuild(const std::vector<QuadKey>& a_keys);
	/** @brief Drops the other worldspaces' unloaded quads. */
	void EnterWorldSpace(uint32_t a_worldSpace);

	/** @brief Calls a_visit for each loaded quad within InfluenceRadius of a_key. */
	template <class Visit>
	void ForEachInfluenced(const QuadKey& a_key, Visit&& a_visit) const;

	std::shared_mutex mutex;
	std::unordered_map<QuadKey, Quad, QuadKeyHash> quads;
	std::unordered_map<RE::BSGeometry*, QuadKey> loadedQuads;
	std::vector<RE::BSGeometry*> retiredGeometry;
	std::unordered_set<QuadKey, QuadKeyHash> pendingQuads;  // loaded, to blend anew: distant land appeared beside them
	std::vector<QuadKey> changedQuads;
	uint32_t currentWorldSpace = 0;
	size_t pruneAt = MaxQuads;
	bool installed = false;

	// Render thread: the last bound quad.
	std::shared_ptr<Resources> bound;
	LayerIds boundLayerIds{ 0, 1, 2, 3, 4, 5, 6, 7 };
};
