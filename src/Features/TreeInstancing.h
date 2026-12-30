#pragma once

#include "Buffer.h"
#include "Features/TreeInstancing/LightingBreakdown.h"
#include "State.h"

#include <d3d11_1.h>

// C4324: the 16-byte-aligned scratch arrays pad TreeInstancing.
#pragma warning(push)
#pragma warning(disable: 4324)

/**
 * @brief Draws trees that share a mesh with one instanced draw per group: in the sun shadow cascades, the shadow maps
 * of local lights and the main depth prepass (Utility shader), and in the main deferred pass (Lighting shader).
 * Static objects that share a mesh group the same way in the Utility views.
 *
 * Inside one of those renders each pass is queued before the engine sets it up, under a key of everything the setup
 * reads. When the render returns, the queue draws group by group: the engine sets up the first member, whose draw is
 * swapped for an instanced one with a vertex shader variant that reads the other members' constants per instance. A
 * Utility member's constants are worked out here and checked against the first member's, so the engine does not run for
 * it; a Lighting member still runs the engine's setup, with its constants sent to scratch. Whatever does not fit its
 * group is replayed through the engine as a normal pass. All of these passes are opaque and depth-tested, so the later
 * draw order gives the same result.
 *
 * In the main pass, large leaf meshes are also split into chunks, and a compute shader drops the chunks that the depth
 * prepass hides.
 */
struct TreeInstancing : Feature
{
public:
	virtual inline std::string GetName() override { return "Tree Instancing"; }
	virtual std::string GetDisplayName() override { return T("feature.tree_instancing.name", "Tree Instancing"); }
	virtual inline std::string GetShortName() override { return "TreeInstancing"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kGrassAndFoliage; }

	/** @brief Returns a description and list of key features for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.tree_instancing.description", "Draws trees that share a mesh with one draw call instead of one per tree."),
			{ T("feature.tree_instancing.key_feature_1", "Fewer draw calls in forests, in shadows, the depth prepass and the main pass"),
				T("feature.tree_instancing.key_feature_2", "Every tree keeps its own position, wind and motion vectors"),
				T("feature.tree_instancing.key_feature_3", "Anything that cannot be grouped is drawn as the game draws it") } };
	}

	struct Settings
	{
		bool Enabled = true;
		bool Shadows = true;           // the sun shadow cascades
		bool LightShadows = true;      // the shadow maps of local lights: torches, fires and spotlights
		bool AllStatics = true;        // every repeated static object in the shadow maps, not only solid ones that repeat a lot
		bool DepthPrepass = true;      // the main depth prepass
		bool MainPass = true;          // the main deferred pass
		bool MainPassStatics = false;  // repeated static objects in the main deferred pass
	};

	Settings settings;

	/** @brief Draws the settings panel. */
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	/** @brief Shows the last frame's counts, and GPU and CPU times averaged while the section is open. */
	virtual void DrawDebugSection() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Creates the instance and chunk buffers and installs the draw and map hooks on the immediate context. */
	virtual void SetupResources() override;
	/** @brief Publishes this frame's counts and clears them for the next. */
	virtual void Reset() override;
	/** @brief Forgets shaders that were unavailable so they are tried again. */
	virtual void ClearShaderCache() override;
	/** @brief Installs the view, scope, pass and geometry hooks. Not supported on Skyrim VR. */
	virtual void PostPostLoad() override;

	struct Hooks;

private:
	// The renders this feature groups passes in
	enum class View : std::uint8_t
	{
		Shadow,       // a sun shadow cascade (Utility)
		LightShadow,  // a local light's shadow map: a spotlight frustum or an omni light paraboloid (Utility)
		Depth,        // the main depth prepass (Utility)
		World,        // the main deferred pass (Lighting)
		Count
	};
	static constexpr std::size_t kViewCount = static_cast<std::size_t>(View::Count);

	static constexpr std::uint32_t kNone = ~0u;
	static constexpr std::size_t kKeyWords = 16;
	static constexpr std::size_t kTableSize = 8192;  // a power of two: the group table masks its hash
	static constexpr std::size_t kSkipSize = 1024;
	static constexpr std::size_t kRepeatSize = 4096;
	static constexpr std::size_t kWindCacheSize = 8192;
	static constexpr std::size_t kStaticCacheSize = 16384;
	static constexpr std::uint32_t kWindowRows = 4096;  // the most a shader sees at once. Mirrors Rows in TreeInstancing.hlsli
	static constexpr std::uint32_t kRingRows = kWindowRows * 16;

	using Row = std::array<float, 4>;
	using Key = std::array<std::uint64_t, kKeyWords>;

	// Render state the batch renderers set for a group outside RenderPassImmediately. Read when a pass is queued and set
	// again before it is replayed, so the pass's own setup starts from what it started from in the engine.
	struct EntryState
	{
		std::uint32_t alphaTestEnabled = 0;
		std::uint32_t cullMode = 0;
		std::uint32_t fillMode = 0;
		std::uint32_t depthBiasMode = 0;
		std::uint32_t depthMode = 0;
		std::uint32_t stencilMode = 0;
		std::uint32_t stencilRef = 0;
		std::uint32_t alphaBlendMode = 0;
		std::uint32_t alphaToCoverage = 0;
		std::uint32_t alphaBlendWriteMode = 0;
	};

	struct Queued
	{
		RE::BSRenderPass* pass = nullptr;
		std::uint32_t next = kNone;  // the group's next pass in the queue
	};

	// Passes with the same key, drawn as one instanced draw where they fit
	struct Group
	{
		Key key{};
		EntryState entry;
		std::uint64_t meshHash = 0;
		std::uint64_t hash = 0;  // of the key
		std::uint32_t technique = 0;
		std::uint32_t renderFlags = 0;
		std::uint32_t noBlend = 0;  // Terrain Blending's TerrainNoBlend bit, as it was when the passes were queued
		bool alphaTest = false;
		bool isStatic = false;  // a rock, wall or other object that is not part of a tree
		std::uint32_t first = kNone;
		std::uint32_t last = kNone;
		std::uint32_t count = 0;
	};

	// An entry of the group table, empty unless its generation is the current one
	struct Slot
	{
		std::uint32_t generation = 0;
		std::uint32_t group = 0;
	};

	// A mesh whose passes did not fit a group, left to the engine for a while
	struct Skip
	{
		std::uint64_t mesh = 0;
		std::uint32_t untilFrame = 0;
		LightingBreakdown::Reason reason = LightingBreakdown::Reason::Few;  // why
	};

	// How often a static mesh repeats in one view, so meshes that do not are left to the engine
	struct Repeat
	{
		std::uint64_t mesh = 0;
		std::uint32_t scope = 0;
		std::uint32_t count = 0;
		std::uint32_t repeatFrame = 0;  // the last frame it repeated often enough
		std::uint32_t restFrame = 0;    // the first frame it may be queued again
	};

	// A tree's wind constants as the engine worked them out this frame, for the views that draw it after the first
	struct WindEntry
	{
		const RE::BSLeafAnimNode* node = nullptr;
		std::uint32_t frame = 0;
		std::array<float, 4> inputs{};
		Row row{};
	};

	// What the engine and the features inside its setup left set for a Lighting pass. Members have to match the first.
	struct Signature
	{
		State::PermutationCB permutation{};
		std::array<const void*, 16> textures{};
		std::array<std::uint32_t, 16> samplers{};
		std::uint64_t pixelConstants = 0;
		std::uint32_t cullMode = 0;
		std::uint32_t depthMode = 0;
		std::uint32_t alphaBlendMode = 0;
		float alphaTestRef = 0.0f;
		std::int32_t roomIndex = -1;
		std::uint32_t shadowBitMask = 0;
		std::uint32_t firstPerson = 0;
	};

	// What the engine's Lighting setup last gave a static object. Objects whose signatures matched share a token, and
	// until an entry is due for another check they draw together without the engine setting each one up.
	struct StaticEntry
	{
		const RE::BSGeometry* geometry = nullptr;
		std::uint64_t key = 0;                                                    // hash of the group key it was checked with
		RE::NiTransform world;                                                    // where it stood then
		std::uint32_t token = 0;                                                  // zero when it has not matched a group
		std::uint32_t frame = 0;                                                  // when it was checked
		std::uint32_t restFrame = 0;                                              // the first frame it may be queued again after it did not fit
		LightingBreakdown::Reason restReason = LightingBreakdown::Reason::Moved;  // why it did not
		std::array<Row, 3> textureProj{};
		RE::NiPoint3 textureProjEye;     // the eye position textureProj was read with
		bool textureProjStable = false;  // read again from another eye position, textureProj came out the same
	};

	struct Member
	{
		RE::BSRenderPass* pass = nullptr;
		std::optional<float> previousTimer;                                   // its node's wind timer before the engine set the pass up
		LightingBreakdown::Reason reason = LightingBreakdown::Reason::Moved;  // why it did not fit, for a leftover
	};

	// The group whose first member is drawing
	struct Active
	{
		const Group* group = nullptr;
		RE::BSRenderPass* pass = nullptr;
		RE::BSGraphics::VertexShader* variant = nullptr;  // the instanced vertex shader
		ID3D11VertexShader* boundVertexShader = nullptr;  // the one it stands in for
		std::uint32_t rowsPerInstance = 0;
		std::uint32_t instances = 0;
		bool geometrySet = false;  // the engine ran SetupGeometry for the pass
		bool ready = false;        // rows holds the constants of every instance
		bool drawn = false;        // drew as one instanced draw
		bool waiting = false;      // the instanced shader is not compiled yet
	};

	// While active, maps of these two buffers go to scratch
	struct Intercept
	{
		bool active = false;
		bool vertexMapped = false;
		bool pixelMapped = false;
		ID3D11Resource* vertexBuffer = nullptr;
		ID3D11Resource* pixelBuffer = nullptr;
		std::uint32_t vertexBytes = 0;
		std::uint32_t pixelBytes = 0;
	};

	// One view's counts from the last finished frame
	struct ViewStats
	{
		std::uint32_t queued = 0;      // passes taken from the engine
		std::uint32_t draws = 0;       // groups drawn with one instanced draw
		std::uint32_t instances = 0;   // passes drawn by those draws
		std::uint32_t single = 0;      // passes replayed as normal passes
		std::uint32_t setups = 0;      // passes in those draws the engine still set up one by one
		std::uint32_t mismatched = 0;  // of those, whose constants or state did not fit their group
	};

	bool hooksInstalled = false;
	bool resourcesReady = false;
	std::array<bool, 2> shaderUnavailable{};  // by KindOf, as is the next
	std::array<std::uint32_t, 2> waitingFlushes{};

	std::uint32_t cascadeDepth = 0;      // nested sun cascade RenderMap calls
	std::uint32_t lightShadowDepth = 0;  // nested local light RenderMap calls
	std::uint32_t depthPassDepth = 0;    // nested main depth prepass calls
	std::uint32_t worldDepth = 0;        // nested main world render calls
	std::uint32_t scopeDepth = 0;        // nested accumulator, batch and persistent list renders inside a view
	std::uint32_t persistentDepth = 0;   // of those, persistent pass list renders, which hold the alpha-blended groups
	View scopeView = View::Shadow;       // the view the outermost scope opened in
	bool scopeEnabled = false;           // passes may be queued in it
	bool scopeStatics = false;           // every repeated static object may be, not only solid ones that repeat a lot
	DWORD renderThread = 0;
	std::uint32_t frameIndex = 0;

	bool replaying = false;        // the queue is drawing: passes go straight to the engine
	std::uint32_t generation = 1;  // of the group table
	std::vector<Queued> queue;
	std::vector<Group> groups;
	std::vector<Slot> table;
	std::vector<Skip> skips;
	std::vector<Repeat> repeats;
	const void* viewSource = nullptr;  // the shadow map being drawn, so each counts its own repeats
	std::uint32_t scopeIndex = 0;
	std::vector<Member> members;    // of the active group, the one the engine draws first
	std::vector<Member> leftovers;  // of those, the ones that did not fit
	std::vector<Row> rows;          // the members' constants, as the instanced shader reads them
	std::vector<Signature> signatures;
	std::vector<std::uint8_t> usable;                      // per member, whether it fits
	std::vector<LightingBreakdown::Reason> misfits;        // per member, why it does not
	std::vector<std::array<float, 1024>> memberConstants;  // per member, its pixel constants while the breakdown records
	std::vector<WindEntry> windCache;
	std::vector<StaticEntry> staticCache;
	std::uint32_t nextToken = 0;
	bool staticsQueued = false;           // the queue holds static objects of the main pass
	bool staticPredictionFailed = false;  // the engine's World did not come out as predicted, so every object is set up by it

	LightingBreakdown breakdown;
	LightingBreakdown::Reason rejection{};  // why TryQueue left the last pass to the engine

	Active active;
	Intercept intercept;

	// Scratch the engine writes per-geometry constants into, in place of the mapped buffers. Constant tables hold 8-bit
	// float offsets, so any write lands inside 1024 floats.
	alignas(16) std::array<float, 1024> vertexScratch{};
	alignas(16) std::array<float, 1024> pixelScratch{};

	winrt::com_ptr<ID3D11DeviceContext1> context1;
	winrt::com_ptr<ID3D11Buffer> ring;  // kRingRows of instance rows, bound a window at a time
	std::uint32_t ringRow = 0;          // the next free row

	std::array<ViewStats, kViewCount> frameStats{};
	std::array<ViewStats, kViewCount> lastStats{};

	/** @brief Shadow maps keep no draw order worth preserving, so their alpha-blended lists group too. */
	[[nodiscard]] static bool IsShadowView(View a_view) { return a_view == View::Shadow || a_view == View::LightShadow; }
	/** @brief The shader a view draws with: 0 for Utility, 1 for Lighting. */
	[[nodiscard]] static std::size_t KindOf(View a_view) { return a_view == View::World ? 1 : 0; }
	[[nodiscard]] ViewStats& StatsOf(View a_view) { return frameStats[static_cast<std::size_t>(a_view)]; }
	/** @brief True inside any render this feature groups in, on whatever thread. */
	[[nodiscard]] bool InAnyView() const { return (cascadeDepth | lightShadowDepth | depthPassDepth | worldDepth) != 0; }
	/** @brief The view the calling thread is drawing, if it is one this feature groups in. */
	[[nodiscard]] std::optional<View> CurrentView() const;
	/** @brief True when passes may be queued in a_view now. */
	[[nodiscard]] bool IsViewEnabled(View a_view) const;

	void OnViewEnter(std::uint32_t& a_depth);
	static void OnViewExit(std::uint32_t& a_depth);
	/** @brief Enters an accumulator, batch or persistent list render inside a view. */
	void OnScopeEnter(View a_view, bool a_persistent);
	/** @brief Leaves one; the outermost exit draws everything queued inside it. */
	void OnScopeExit(bool a_persistent);

	/** @brief Queues a pass this feature may group. Returns false when the engine should draw it now. */
	bool TryQueue(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags);
	/** @brief A static mesh in the view, and for shadows the shadow map, being drawn. */
	[[nodiscard]] std::uint64_t RepeatKey(std::uint64_t a_meshHash) const;
	/** @brief Counts a static mesh, and returns true while it repeats often enough to queue. */
	[[nodiscard]] bool IsRepeated(std::uint64_t a_meshHash);
	/** @brief Leaves static meshes to the engine for a while when their groups came out too small to draw instanced. */
	void RestShortGroups();
	/** @brief Splits static groups in the shadow maps by distance from the light, so near ones hide far ones. */
	void SplitGroups();
	/** @brief Draws the queue, nearest group first where order is free. */
	void Flush();
	/** @brief Culls the leaf chunks of the main pass's groups against the depth prepass. */
	void PrepareChunks();
	/** @brief Draws the active group's visible chunks. Returns false when the group has to draw whole. */
	bool DrawChunks(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation);
	void ClearQueue();
	/** @brief Draws a group instanced, then its leftovers as normal passes. */
	void ReplayGroup(const Group& a_group);
	/** @brief Draws a pass through the engine with the state and descriptor bits it was queued with. */
	static void DrawPass(const Group& a_group, RE::BSRenderPass* a_pass);
	/** @brief True for a Lighting pass the breakdown records now. */
	[[nodiscard]] bool IsBrokenDown(const RE::BSRenderPass* a_pass) const;
	/** @brief Draws a pass that was not queued, and records it. */
	void DrawBrokenDown(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags);
	/** @brief Replays one pass through the engine as a normal draw. */
	void ReplayNative(const Group& a_group, RE::BSRenderPass* a_pass, LightingBreakdown::Reason a_reason);
	/** @brief Replays a member the engine may have set up already. */
	void ReplayMember(const Group& a_group, const Member& a_member, LightingBreakdown::Reason a_reason);

	/** @brief Utility SetupGeometry for a group's first member: gathers every member's constants. */
	void SetupUtilityGroup(RE::BSShader* a_shader, std::uint32_t a_renderFlags);
	/** @brief Lighting SetupGeometry for a group's first member: runs every member's, and gathers their constants. */
	void SetupLightingGroup(RE::BSShader* a_shader, std::uint32_t a_renderFlags);
	/** @brief Lighting SetupGeometry for a static group's first member: runs the engine's setup only for members due a check. */
	void SetupStaticLighting(RE::BSShader* a_shader, std::uint32_t a_renderFlags, bool a_projected);
	/** @brief Runs the engine's Lighting setup for a member into scratch, and stores its rows and signature. */
	void RunLightingSetup(RE::BSShader* a_shader, std::uint32_t a_renderFlags, std::size_t a_member, bool a_projected);
	/** @brief Fills a static member's Lighting rows without the engine. */
	void PredictStaticRows(std::size_t a_member, const RE::NiPoint3& a_previousEye, bool a_projected);
	/** @brief The cache slot of a static object, which may hold another object's entry. */
	[[nodiscard]] StaticEntry& StaticEntryOf(const RE::BSGeometry* a_geometry);
	/** @brief True while a static object's last check still stands for a group with this key. */
	[[nodiscard]] bool IsStaticEntryCurrent(const StaticEntry& a_entry, const RE::BSGeometry* a_geometry, std::uint64_t a_key, bool a_projected) const;
	/** @brief The smallest static group worth an instanced draw in the current view, outside the all-statics mode. */
	[[nodiscard]] std::uint32_t MinStaticInstances() const;
	/** @brief What sets a member's signature apart from the first member's, or Grouped when nothing does. */
	[[nodiscard]] LightingBreakdown::Reason CompareToFirst(std::size_t a_member);
	/** @brief Everything a pass has to share with the others of its group. */
	[[nodiscard]] Key MakeKey(const RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags, const EntryState& a_entry, bool a_isStatic) const;
	/** @brief What a Lighting pass draws, for the breakdown. */
	[[nodiscard]] LightingBreakdown::Kind KindOfPass(const RE::BSRenderPass* a_pass) const;
	/** @brief The World rows the engine writes for a pass. */
	[[nodiscard]] static std::array<Row, 3> PredictWorld(const RE::BSRenderPass* a_pass);
	/** @brief What the engine works a tree's wind constants out from. */
	[[nodiscard]] static std::array<float, 4> ReadWindInputs(const RE::BSLeafAnimNode* a_node);
	/** @brief A tree's wind row, if the engine worked it out this frame from the same inputs. */
	[[nodiscard]] const Row* FindWind(const RE::BSRenderPass* a_pass) const;
	void StoreWind(const RE::BSRenderPass* a_pass, const Row& a_row);
	/** @brief Fills a member's Utility rows without the engine. Returns false when its wind is not known yet. */
	bool PredictUtilityRows(std::size_t a_member);
	/** @brief Runs the engine's Utility setup into scratch for the members not filled yet, or for all but the first. */
	void ReadUtilityRows(RE::BSShader* a_shader, std::uint32_t a_renderFlags, bool a_all);
	/** @brief Fills a member's Utility rows from scratch. Returns false when its World is not affine. */
	bool StoreUtilityRows(std::size_t a_member, const RE::BSGraphics::VertexShader* a_vertexShader);
	/** @brief Fills a member's Lighting rows from scratch. Returns false when they do not describe it fully. */
	bool StoreLightingRows(std::size_t a_member, const RE::BSGraphics::VertexShader* a_vertexShader, bool a_projected);
	/** @brief Moves members that do not fit to leftovers and closes the gaps in rows. */
	void CompactRows();
	[[nodiscard]] Signature ReadSignature() const;

	/** @brief Sends maps of the two shaders' per-geometry buffers to scratch. */
	void BeginIntercept(RE::BSGraphics::VertexShader* a_vertexShader, RE::BSGraphics::PixelShader* a_pixelShader);
	/** @brief Stops, and with a_upload writes scratch to the real buffers. Utility's vertex constants wait for UploadHeldRows. */
	void EndIntercept(bool a_upload);
	/** @brief Writes the Utility vertex constants an instanced draw would not have needed. */
	void UploadHeldRows();
	static void UploadIntercepted(ID3D11Resource* a_buffer, const std::array<float, 1024>& a_scratch, std::uint32_t a_bytes);
	/** @brief Map during an intercept. Returns true when it was sent to scratch. */
	bool OnMap(ID3D11Resource* a_resource, D3D11_MAPPED_SUBRESOURCE* a_mapped);
	/** @brief Unmap during an intercept. Returns true when it matched a map sent to scratch. */
	[[nodiscard]] bool OnUnmap(ID3D11Resource* a_resource) const;
	/** @brief DrawIndexed for a group's first member. Returns true when the group drew instanced. */
	bool OnDrawIndexed(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation);

	/** @brief Reads the group render state as it is now. */
	[[nodiscard]] static EntryState ReadEntryState();
	/** @brief Sets the group render state, marking what changed dirty for the next commit. */
	static void ApplyEntryState(const EntryState& a_state);
};

#pragma warning(pop)
