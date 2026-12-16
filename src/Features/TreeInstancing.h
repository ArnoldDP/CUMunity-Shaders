#pragma once

#include "Buffer.h"

/**
 * @brief Draws the trees of each sun shadow cascade with one instanced draw per mesh.
 *
 * Inside a cascade's batch render, each tree pass runs the engine's own setup while its state commit and draw are
 * held back, and the per-tree constants the engine writes (World, TreeParams) are kept. Passes that share a mesh,
 * shaders, material and render state then draw as one instanced draw at the end of the batch render, with a vertex
 * shader variant that reads those constants per instance. Shadow maps hold depth only, so the later draw order gives
 * the same result. Anything it cannot batch is replayed through the engine as a normal pass.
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
		return { T("feature.tree_instancing.description", "Draws trees into the sun shadow cascades with one instanced draw per tree mesh instead of one draw per tree."),
			{ T("feature.tree_instancing.key_feature_1", "Groups trees that share a mesh, material and render state into instanced draws"),
				T("feature.tree_instancing.key_feature_2", "Keeps each tree's own transform and wind animation"),
				T("feature.tree_instancing.key_feature_3", "Falls back to the engine's draws for anything it cannot group") } };
	}

	struct Settings
	{
		bool Enabled = true;
		// Groups with fewer trees than this draw as normal passes
		std::uint32_t MinInstances = 2;
	};

	Settings settings;

	/** @brief One tree's per-geometry constants, as the instanced shader reads them. Mirrors TreeInstancing::Instance in TreeInstancing.hlsli. */
	struct Instance
	{
		float World[4][4];
		float TreeParams[4];
	};
	static_assert(sizeof(Instance) == 80);

	/** @brief Counts from the last finished frame. */
	struct Stats
	{
		std::uint32_t treePasses = 0;       // tree passes captured in sun cascades
		std::uint32_t batches = 0;          // groups drawn with one instanced draw
		std::uint32_t instances = 0;        // trees drawn by those draws
		std::uint32_t nativePasses = 0;     // captured passes replayed as normal passes
		std::uint32_t droppedPasses = 0;    // captured passes another hook chose not to draw
		std::uint32_t shaderFallbacks = 0;  // groups replayed as normal passes because their instanced shader was not ready
		std::uint32_t flushes = 0;          // render scopes that had tree passes
		std::uint32_t peakInstances = 0;    // most trees uploaded by one flush

		// Where the passes of the sun cascades went, in filter order
		std::uint32_t cascades = 0;             // sun cascade renders
		std::uint32_t accumulatorScopes = 0;    // BSShaderAccumulator::RenderBatches calls inside them
		std::uint32_t batchScopes = 0;          // BSBatchRenderer::RenderBatches calls inside them
		std::uint32_t persistentScopes = 0;     // persistent pass list renders inside them
		std::uint32_t cascadePasses = 0;        // passes drawn inside them
		std::uint32_t scopedPasses = 0;         // of those, inside one of the three render scopes
		std::uint32_t utilityPasses = 0;        // of those, drawn with the Utility shader
		std::uint32_t treeFlagPasses = 0;       // of those, with a tree shader property
		std::uint32_t skinnedPasses = 0;        // of those, skinned
		std::uint32_t otherGeometryPasses = 0;  // of those, not a tri shape or mesh LOD tri shape
		std::uint32_t otherGeometryType = 0;    // the last such geometry type
		std::uint32_t rejectedPasses = 0;       // of those, whose shader setup this feature does not cover
		std::uint32_t rejectedDescriptor = 0;   // the last such vertex descriptor
		std::uint32_t rejectedNoCustomShader = 0;
		std::uint32_t rejectedNoTreeAnim = 0;
		std::uint32_t rejectedNoShadowmap = 0;
		std::uint32_t rejectedFlags = 0;
	};

	/** @brief Draws the settings panel. */
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	/** @brief Shows the last frame's batch, instance and draw counts. */
	virtual void DrawDebugSection() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Creates the batch constant buffer and installs the draw hook on the immediate context. */
	virtual void SetupResources() override;
	/** @brief Publishes this frame's counts and clears them for the next. */
	virtual void Reset() override;
	/** @brief Forgets a shader that was unavailable so the instanced variant is tried again. */
	virtual void ClearShaderCache() override;
	/** @brief Installs the cascade, batch, pass and geometry hooks. Not supported on Skyrim VR. */
	virtual void PostPostLoad() override;

	/** @brief True while a captured tree pass runs: the engine's state commit is held back until the pass is replayed. */
	[[nodiscard]] bool IsHoldingStateCommit() const { return capture.active; }

	struct Hooks;

private:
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

	// What makes two captured passes drawable as one: same mesh and draw range, same shaders and material,
	// same group and per-pass render state. Compared field by field, so padding never matters.
	struct BatchKey
	{
		RE::BSShader* shader = nullptr;
		std::uint32_t technique = 0;
		std::uint32_t renderFlags = 0;
		std::uint32_t vertexDescriptor = 0;  // CS's lookup descriptor for the pass's vertex shader
		bool alphaTest = false;
		EntryState entry;               // at pass entry
		bool alphaTestEnabled = false;  // at the draw, as are the fields below
		std::uint32_t topology = 0;
		std::uint32_t cullMode = 0;
		std::uint32_t depthBiasMode = 0;
		std::uint32_t depthMode = 0;
		std::uint32_t stencilMode = 0;
		float alphaTestRef = 0.0f;
		RE::BSGraphics::VertexShader* vertexShader = nullptr;       // the engine's, which per-pass constants are written through
		RE::BSGraphics::VertexShader* boundVertexShader = nullptr;  // CS's, bound to the device in its place
		RE::BSGraphics::PixelShader* pixelShader = nullptr;
		RE::BSShaderMaterial* material = nullptr;
		RE::BSGraphics::TriShape* triShape = nullptr;
		std::uint64_t vertexDesc = 0;
		REX::W32::ID3D11ShaderResourceView* baseTexture = nullptr;
		std::uint32_t baseAddressMode = 0;
		std::uint32_t baseFilterMode = 0;
		std::uint32_t indexCount = 0;
		std::uint32_t startIndex = 0;
		std::int32_t baseVertex = 0;
		std::array<float, 16> pixelConstants{};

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
		Instance instance{};
		bool native = false;  // drew more than once: replayed as a normal pass
	};

	struct Batch
	{
		BatchKey key;
		RE::BSRenderPass* pass = nullptr;   // drawn through the engine to set up the batch's state
		std::vector<std::uint32_t> passes;  // indices into captured
		std::uint32_t firstInstance = 0;
	};

	// State of the tree pass currently running in capture mode
	struct Capture
	{
		bool active = false;       // from pass entry to pass exit
		bool geometrySet = false;  // the engine ran SetupGeometry for the pass
		bool drawn = false;        // the engine issued its draw, which was held back
		bool rejected = false;     // SetupGeometry found it is not a pass this feature can batch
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
	bool shaderUnavailable = false;
	std::uint32_t unavailableFlushes = 0;

	std::uint32_t cascadeDepth = 0;  // nested sun cascade RenderMap calls
	std::uint32_t scopeDepth = 0;    // nested accumulator, batch and persistent list renders inside a cascade
	DWORD renderThread = 0;

	Capture capture;
	Replay replay;
	std::vector<CapturedPass> captured;
	std::vector<Batch> batches;
	std::unordered_map<BatchKey, std::uint32_t, BatchKeyHash> batchIndex;
	std::vector<Instance> instanceData;

	// Scratch the engine writes the captured pass's per-geometry constants into, in place of the mapped buffers.
	// Constant tables hold 8-bit float offsets, so any write lands inside 1024 floats.
	alignas(16) std::array<float, 1024> vertexScratch{};
	alignas(16) std::array<float, 1024> pixelScratch{};

	std::unique_ptr<StructuredBuffer> instanceBuffer;
	std::uint32_t instanceCapacity = 0;
	std::unique_ptr<ConstantBuffer> batchCB;

	Stats frameStats;
	Stats lastStats;

	/** @brief True when tree passes of the current render scope should be captured. */
	[[nodiscard]] bool ShouldCapture() const;
	/** @brief True when the calling thread is inside a sun cascade render. */
	[[nodiscard]] bool InCascade() const;
	/**
	 * @brief Captures a_pass when it is a static, unskinned tree shape drawn with the Utility shader inside a render
	 * scope of a sun cascade, counting where every other cascade pass stopped. Returns true when it was captured.
	 */
	bool TryCapture(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags);

	void OnRenderMapEnter();
	void OnRenderMapExit();
	/** @brief Enters an accumulator, batch or persistent list render inside a cascade. */
	void OnScopeEnter();
	/** @brief Leaves one; the outermost exit draws everything captured inside it. */
	void OnScopeExit();

	/** @brief Runs one tree pass through the engine with its state commit and draw held back, and keeps what it set up. */
	void CapturePass(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags);
	/** @brief Utility SetupGeometry during a capture: sends the engine's per-geometry constants to scratch and reads them back. */
	void CaptureGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags);
	/** @brief DrawIndexed during a capture or a replay. Returns true when the call was handled here. */
	bool OnDrawIndexed(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation);

	/** @brief Draws everything captured in this batch render: instanced groups first, then the rest as normal passes. */
	void Flush();
	/** @brief Replays one captured pass through the engine as a normal draw. */
	void ReplayNative(const CapturedPass& a_pass);
	/** @brief Reads the group render state as it is now. */
	[[nodiscard]] static EntryState ReadEntryState();
	/** @brief Sets the group render state, marking what changed dirty for the next commit. */
	static void ApplyEntryState(const EntryState& a_state);
	/** @brief Grows the instance buffer to hold a_count instances. Returns false if it could not. */
	bool EnsureInstanceCapacity(std::uint32_t a_count);
};
