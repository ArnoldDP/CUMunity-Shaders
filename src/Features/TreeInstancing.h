#pragma once

#include "Buffer.h"
#include "State.h"

// C4324: the 16-byte-aligned scratch arrays pad TreeInstancing.
#pragma warning(push)
#pragma warning(disable: 4324)

/**
 * @brief Draws trees that share a mesh with one instanced draw per group: in the sun shadow cascades, the shadow maps
 * of local lights and the main depth prepass (Utility shader), and in the main deferred pass (Lighting shader).
 * Static objects that share a mesh batch the same way in the Utility views.
 *
 * Inside one of those renders, each tree pass runs the engine's own setup while its state commit and draw are held
 * back, and the per-tree constants the engine writes are kept: World and TreeParams for Utility; World,
 * PreviousWorld, TreeParams, WindTimers and TextureProj for Lighting. Passes that share a mesh, shaders, material,
 * pixel constants and render state then draw as one instanced draw when the render returns, with a vertex shader
 * variant that reads those constants per instance. All of these passes are opaque and depth-tested, so the later
 * draw order gives the same result. Anything it cannot batch is replayed through the engine as a normal pass.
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
		return { T("feature.tree_instancing.description", "Draws trees with one instanced draw per tree mesh instead of one draw per tree, in the sun and light shadows, the depth prepass and the main pass. Static objects that share a mesh are batched the same way in the shadow maps and the depth prepass."),
			{ T("feature.tree_instancing.key_feature_1", "Groups trees that share a mesh, material and render state into instanced draws"),
				T("feature.tree_instancing.key_feature_2", "Keeps each tree's own transform, wind animation and motion vectors"),
				T("feature.tree_instancing.key_feature_3", "Falls back to the engine's draws for anything it cannot group") } };
	}

	struct Settings
	{
		bool Enabled = true;
		// Groups with fewer trees than this draw as normal passes
		std::uint32_t MinInstances = 2;
		bool Shadows = true;        // the sun shadow cascades
		bool LightShadows = true;   // the shadow maps of local lights: torches, fires and spotlights
		bool DepthPrepass = true;   // the main depth prepass
		bool MainPass = true;       // the main deferred pass
		bool StaticObjects = true;  // static objects that share a mesh, in the shadow maps and the depth prepass
	};

	Settings settings;

	/** @brief The renders this feature batches trees in. */
	enum class View : std::uint8_t
	{
		Shadow,       // a sun shadow cascade (Utility)
		LightShadow,  // a local light's shadow map: a spotlight frustum or an omni light paraboloid (Utility)
		Depth,        // the main depth prepass (Utility)
		World,        // the main deferred pass (Lighting)
		Count
	};
	static constexpr std::size_t kViewCount = static_cast<std::size_t>(View::Count);

	/** @brief One view's counts from the last finished frame, in filter order. */
	struct ViewStats
	{
		std::uint32_t renders = 0;                 // cascade, depth prepass or world renders
		std::uint32_t scopes = 0;                  // accumulator, batch and persistent list renders inside them
		std::uint32_t passes = 0;                  // passes drawn inside them
		std::uint32_t scopedPasses = 0;            // of those, inside a render scope
		std::uint32_t shaderPasses = 0;            // of those, drawn with the view's shader
		std::uint32_t treeFlagPasses = 0;          // of those, with a tree shader property
		std::uint32_t staticPasses = 0;            // of those, static objects this feature may batch
		std::uint32_t staticUnrepeated = 0;        // of the static objects, whose mesh did not repeat lately
		std::uint32_t skinnedPasses = 0;           // of those, skinned
		std::uint32_t otherGeometryPasses = 0;     // of those, not a tri shape or mesh LOD tri shape
		std::uint32_t blendedPasses = 0;           // of those, in an alpha-blended pass list
		std::uint32_t rejectedPasses = 0;          // of those, whose shader setup this feature does not cover
		std::uint32_t rejectedNoCustomShader = 0;  // of the rejected, with no CS vertex shader bound
		std::uint32_t rejectedForward = 0;         // of the rejected, drawn forward or into reflections
		std::uint32_t rejectedDescriptor = 0;      // of the rejected, with a vertex descriptor the instanced shader lacks
		std::uint32_t lastRejectedDescriptor = 0;  // the last such vertex descriptor
		std::uint32_t treePasses = 0;              // captured
		std::uint32_t batches = 0;                 // groups drawn with one instanced draw
		std::uint32_t instances = 0;               // trees drawn by those draws
		std::uint32_t nativePasses = 0;            // captured passes replayed as normal passes
		std::uint32_t droppedPasses = 0;           // captured passes another hook chose not to draw
		std::uint32_t shaderFallbacks = 0;         // groups replayed as normal passes because their instanced shader was not ready
	};

	/** @brief Counts from the last finished frame. */
	struct Stats
	{
		std::array<ViewStats, kViewCount> views{};
		std::uint32_t flushes = 0;            // render scopes that had tree passes
		std::uint32_t peakInstances = 0;      // most trees uploaded by one flush
		std::uint32_t otherGeometryType = 0;  // the last geometry type left alone
	};

	/** @brief Draws the settings panel. */
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	/** @brief Shows the last frame's counts for each view. */
	virtual void DrawDebugSection() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Creates the batch constant buffer and installs the draw and map hooks on the immediate context. */
	virtual void SetupResources() override;
	/** @brief Publishes this frame's counts and clears them for the next. */
	virtual void Reset() override;
	/** @brief Forgets a shader that was unavailable so the instanced variants are tried again. */
	virtual void ClearShaderCache() override;
	/** @brief Installs the view, scope, pass and geometry hooks. Not supported on Skyrim VR. */
	virtual void PostPostLoad() override;

	/** @brief True while a captured tree pass runs: the engine's state commit is held back until the pass is replayed. */
	[[nodiscard]] bool IsHoldingStateCommit() const { return capture.active; }

	struct Hooks;

private:
	// The shaders a view draws trees with, each with its own instanced variant
	enum class Kind : std::uint8_t
	{
		Utility,
		Lighting,
		Count
	};
	static constexpr std::size_t kKindCount = static_cast<std::size_t>(Kind::Count);

	using Row = std::array<float, 4>;
	static constexpr std::size_t kMaxRows = 11;  // rows per tree for Lighting, the larger of the two
	static constexpr std::size_t kKeyedTextures = 8;

	// Render state the batch renderers set for a group outside RenderPassImmediately. Read at pass entry and set
	// again before the pass is replayed, so the pass's own setup starts from what it started from in the engine.
	struct EntryState
	{
		bool alphaTestEnabled = false;
		std::uint32_t cullMode = 0;
		std::uint32_t fillMode = 0;
		std::uint32_t depthBiasMode = 0;
		std::uint32_t depthMode = 0;
		std::uint32_t stencilMode = 0;
		std::uint32_t stencilRef = 0;
		std::uint32_t alphaBlendMode = 0;
		std::uint32_t alphaToCoverage = 0;
		std::uint32_t alphaBlendWriteMode = 0;

		bool operator==(const EntryState&) const = default;
	};

	// What makes two captured passes drawable as one: same view, mesh and draw range, same shaders and material,
	// same per-pass constants other than the per-tree ones, same group and draw state. Compared field by field, so
	// padding never matters.
	struct BatchKey
	{
		View view = View::Shadow;
		RE::BSShader* shader = nullptr;
		std::uint32_t technique = 0;
		std::uint32_t renderFlags = 0;
		std::uint32_t vertexDescriptor = 0;  // CS's lookup descriptors for the pass's shaders
		std::uint32_t pixelDescriptor = 0;
		bool alphaTest = false;
		EntryState entry;               // at pass entry
		bool alphaTestEnabled = false;  // at the draw, as are the fields below
		std::uint32_t topology = 0;
		std::uint32_t cullMode = 0;
		std::uint32_t depthBiasMode = 0;
		std::uint32_t depthMode = 0;
		std::uint32_t stencilMode = 0;
		std::uint32_t stencilRef = 0;
		std::uint32_t alphaBlendMode = 0;
		float alphaTestRef = 0.0f;
		RE::BSGraphics::VertexShader* vertexShader = nullptr;       // the engine's, which per-pass constants are written through
		RE::BSGraphics::VertexShader* boundVertexShader = nullptr;  // CS's, bound to the device in its place
		RE::BSGraphics::PixelShader* pixelShader = nullptr;
		void* boundPixelShader = nullptr;  // what the device has, after any per-pass variant swap
		RE::BSShaderMaterial* material = nullptr;
		RE::BSGraphics::TriShape* triShape = nullptr;
		std::uint64_t vertexDesc = 0;
		std::array<REX::W32::ID3D11ShaderResourceView*, kKeyedTextures> textures{};
		std::array<std::uint32_t, kKeyedTextures> samplerModes{};  // address mode << 8 | filter mode
		std::uint32_t indexCount = 0;
		std::uint32_t startIndex = 0;
		std::int32_t baseVertex = 0;
		std::uint64_t pixelConstants = 0;  // hash of the per-geometry pixel constants the engine wrote
		State::PermutationCB permutation{};
		// Light Limit Fix's per-pass data, uploaded while the engine sets the pass up
		std::uint32_t strictLights = 0;
		std::int32_t roomIndex = -1;
		std::uint32_t shadowBitMask = 0;
		std::uint32_t firstPerson = 0;

		bool operator==(const BatchKey&) const = default;
	};

	struct BatchKeyHash
	{
		std::size_t operator()(const BatchKey& a_key) const noexcept;
	};

	struct CapturedPass
	{
		RE::BSRenderPass* pass = nullptr;
		BatchKey key;
		std::array<Row, kMaxRows> rows{};  // the per-tree constants, as the instanced shader reads them
		bool native = false;               // replayed as a normal pass: it drew more than once, or its constants were not all seen
	};

	struct Batch
	{
		BatchKey key;
		RE::BSRenderPass* pass = nullptr;   // drawn through the engine to set up the batch's state
		std::vector<std::uint32_t> passes;  // indices into captured
		std::uint32_t firstRow = 0;
		std::uint32_t rowsPerTree = 0;
	};

	// State of the tree pass currently running in capture mode
	struct Capture
	{
		bool active = false;       // from pass entry to pass exit
		bool geometrySet = false;  // the engine ran SetupGeometry for the pass
		bool drawn = false;        // the engine issued its draw, which was held back
		bool rejected = false;     // SetupGeometry found it is not a pass this feature can batch
		// Lighting: while the engine sets the pass up, maps of its per-geometry buffers are sent to scratch
		bool intercepting = false;
		bool vertexMapped = false;
		bool pixelMapped = false;
		ID3D11Resource* vertexBuffer = nullptr;
		ID3D11Resource* pixelBuffer = nullptr;
		std::uint32_t vertexFloats = 0;
		std::uint32_t pixelFloats = 0;
		CapturedPass pending;
	};

	// The batch whose representative pass is drawing during a flush
	struct Replay
	{
		const Batch* batch = nullptr;
		RE::BSGraphics::VertexShader* vertexShader = nullptr;  // the batch's instanced variant
		bool drawn = false;                                    // drew as one instanced draw
		bool drawnNative = false;                              // drew as a normal pass
	};

	bool hooksInstalled = false;
	std::array<bool, kKindCount> shaderUnavailable{};
	std::array<std::uint32_t, kKindCount> unavailableFlushes{};

	std::uint32_t cascadeDepth = 0;      // nested sun cascade RenderMap calls
	std::uint32_t lightShadowDepth = 0;  // nested local light RenderMap calls
	std::uint32_t depthPassDepth = 0;    // nested main depth prepass calls
	std::uint32_t worldDepth = 0;        // nested main world render calls
	std::uint32_t scopeDepth = 0;        // nested accumulator, batch and persistent list renders inside a view
	std::uint32_t persistentDepth = 0;   // of those, persistent pass list renders, which hold the alpha-blended groups
	View scopeView = View::Shadow;       // the view the outermost scope opened in
	DWORD renderThread = 0;

	// Static objects are captured only while their mesh and material keep repeating inside one render scope
	std::unordered_map<std::uint64_t, std::uint32_t> scopeMeshCounts;  // passes per mesh in the open outermost scope
	std::unordered_map<std::uint64_t, std::uint32_t> repeatedMeshes;   // frame each mesh last repeated in
	std::uint32_t frameIndex = 0;

	Capture capture;
	Replay replay;
	std::vector<CapturedPass> captured;
	std::vector<Batch> batches;
	std::unordered_map<BatchKey, std::uint32_t, BatchKeyHash> batchIndex;
	std::vector<Row> instanceData;

	// Scratch the engine writes the captured pass's per-geometry constants into, in place of the mapped buffers.
	// Constant tables hold 8-bit float offsets, so any write lands inside 1024 floats.
	alignas(16) std::array<float, 1024> vertexScratch{};
	alignas(16) std::array<float, 1024> pixelScratch{};

	std::unique_ptr<StructuredBuffer> instanceBuffer;
	std::uint32_t instanceCapacity = 0;  // in rows
	std::unique_ptr<ConstantBuffer> batchCB;

	Stats frameStats;
	Stats lastStats;

	[[nodiscard]] static Kind KindOf(View a_view) { return a_view == View::World ? Kind::Lighting : Kind::Utility; }
	[[nodiscard]] ViewStats& StatsOf(View a_view) { return frameStats.views[static_cast<std::size_t>(a_view)]; }
	/** @brief True when the feature may capture in a_view now. */
	[[nodiscard]] bool ShouldCapture(View a_view) const;
	/** @brief The view the calling thread is drawing, if it is one this feature batches in. */
	[[nodiscard]] std::optional<View> CurrentView() const;
	/** @brief True inside any render this feature batches in, on whatever thread. */
	[[nodiscard]] bool InAnyView() const { return cascadeDepth || lightShadowDepth || depthPassDepth || worldDepth; }
	/** @brief Shadow maps keep no draw order worth preserving, so their alpha-blended lists batch too. */
	[[nodiscard]] static bool IsShadowView(View a_view) { return a_view == View::Shadow || a_view == View::LightShadow; }
	/**
	 * @brief Captures a_pass when it is an unskinned tree shape drawn with the view's shader inside a render scope, or
	 * in a Utility view a static object whose mesh keeps repeating, counting where every other pass of the view
	 * stopped. Returns true when it was captured.
	 */
	bool TryCapture(View a_view, RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags);

	void OnViewEnter(View a_view, std::uint32_t& a_depth);
	void OnViewExit(std::uint32_t& a_depth);
	/** @brief Enters an accumulator, batch or persistent list render inside a view. */
	void OnScopeEnter(View a_view, bool a_persistent);
	/** @brief Leaves one; the outermost exit draws everything captured inside it. */
	void OnScopeExit(bool a_persistent);
	/** @brief Marks the static meshes that repeated in the closing render scope, and forgets the scope's counts. */
	void RecordRepeatedMeshes();

	/** @brief Runs one tree pass through the engine with its state commit and draw held back, and keeps what it set up. */
	void CapturePass(View a_view, RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags);
	/** @brief Utility SetupGeometry during a capture: sends the engine's per-geometry constants to scratch and reads them back. */
	void CaptureUtilityGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags);
	/** @brief Lighting SetupGeometry during a capture: maps the engine's per-geometry buffers to scratch and reads them back. */
	void CaptureLightingGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags);
	/** @brief Rejects the pass being captured: it sets up, commits and draws in place as the game does. */
	void RejectCapture();
	/** @brief Map during a Lighting capture. Returns true when it was sent to scratch. */
	bool OnMap(ID3D11Resource* a_resource, D3D11_MAPPED_SUBRESOURCE* a_mapped);
	/** @brief Unmap during a Lighting capture. Returns true when it matched a map sent to scratch. */
	bool OnUnmap(ID3D11Resource* a_resource) const;
	/** @brief DrawIndexed during a capture or a replay. Returns true when the call was handled here. */
	bool OnDrawIndexed(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation);

	/** @brief Draws everything captured in this render scope: instanced groups first, then the rest as normal passes. */
	void Flush();
	/** @brief Draws a pass through the engine with the descriptor bits it was captured with. */
	static void DrawPass(RE::BSRenderPass* a_pass, const BatchKey& a_key);
	/** @brief Replays one captured pass through the engine as a normal draw. */
	void ReplayNative(const CapturedPass& a_pass);
	/** @brief Reads the group render state as it is now. */
	[[nodiscard]] static EntryState ReadEntryState();
	/** @brief Sets the group render state, marking what changed dirty for the next commit. */
	static void ApplyEntryState(const EntryState& a_state);
	/** @brief Grows the instance buffer to hold a_rows rows. Returns false if it could not. */
	bool EnsureInstanceCapacity(std::uint32_t a_rows);
};

#pragma warning(pop)
