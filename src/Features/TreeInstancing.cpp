#include "TreeInstancing.h"

#include "ShaderCache.h"
#include "State.h"
#include "Util.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"

#include <RE/B/BSShaderProperty.h>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TreeInstancing::Settings,
	Enabled,
	MinInstances)

#define I18N_KEY_PREFIX "feature.tree_instancing."

namespace
{
	constexpr UINT kInstanceSlot = 95;  // Mirrors register(t95) in TreeInstancing.hlsli
	constexpr UINT kBatchSlot = 3;      // Mirrors register(b3) in TreeInstancing.hlsli

	// BSShadowLight::RenderMap flag for the volumetric lighting map, which this feature leaves alone
	constexpr std::uint32_t kVolumetricPass = 0x100;

	// Variable indices into a Utility vertex shader's constant table (ShaderCache GetVariableIndices)
	constexpr std::size_t kWorldIndex = 0;
	constexpr std::size_t kTreeParamsIndex = 6;

	// Flushes in a row that found an instanced shader missing while nothing was compiling
	constexpr std::uint32_t kUnavailableFlushLimit = 300;

	constexpr std::uint32_t kMinInstancesLimit = 64;

	using UtilityFlags = SIE::ShaderCache::UtilityShaderFlags;

	constexpr std::uint32_t Bit(UtilityFlags a_flag)
	{
		return static_cast<std::uint32_t>(a_flag);
	}

	constexpr std::uint32_t kShadowmapBits = Bit(UtilityFlags::RenderShadowmap) | Bit(UtilityFlags::RenderShadowmapClamped);

	// Bits that mean a pass draws something other than a plain tree into a shadow map. RenderShadowmapClamped shares
	// its bit with GrayscaleToAlpha and RenderShadowmapPb with AdditionalAlphaMask, so neither can be listed here.
	constexpr std::uint32_t kRejectedBits =
		Bit(UtilityFlags::Skinned) | Bit(UtilityFlags::TreeInstancing) | Bit(UtilityFlags::LodLandscape) |
		Bit(UtilityFlags::RenderNormal) | Bit(UtilityFlags::RenderNormalFalloff) | Bit(UtilityFlags::RenderNormalClamp) |
		Bit(UtilityFlags::RenderNormalClear) | Bit(UtilityFlags::RenderDepth) | Bit(UtilityFlags::RenderShadowmapPb) |
		Bit(UtilityFlags::DepthWriteDecals) | Bit(UtilityFlags::DebugShadowSplit) | Bit(UtilityFlags::DebugColor) |
		Bit(UtilityFlags::GrayscaleMask) | Bit(UtilityFlags::RenderShadowmask) | Bit(UtilityFlags::RenderShadowmaskSpot) |
		Bit(UtilityFlags::RenderShadowmaskPb) | Bit(UtilityFlags::RenderShadowmaskDpb) | Bit(UtilityFlags::RenderBaseTexture) |
		Bit(UtilityFlags::LodObject) | Bit(UtilityFlags::LocalMapFogOfWar) | Bit(UtilityFlags::OpaqueEffect) |
		Bit(UtilityFlags::TruePbr) | Bit(UtilityFlags::SoftBody);

	struct BatchConstants
	{
		std::uint32_t firstInstance = 0;
		std::uint32_t pad[3]{};
	};
	static_assert(sizeof(BatchConstants) == 16);

	bool IsSun(RE::BSShadowLight* a_light)
	{
		return a_light && *reinterpret_cast<std::uintptr_t*>(a_light) == RE::VTABLE_BSShadowDirectionalLight[0].address();
	}

	template <class T>
	void HashCombine(std::size_t& a_seed, const T& a_value)
	{
		a_seed ^= std::hash<T>{}(a_value) + 0x9e3779b97f4a7c15ull + (a_seed << 6) + (a_seed >> 2);
	}
}

struct TreeInstancing::Hooks
{
	struct BSShadowLight_RenderMap
	{
		static void thunk(RE::BSShadowLight* a_light, void* a_descriptor, std::uint32_t* a_count, std::uint32_t a_flags)
		{
			auto& feature = globals::features::treeInstancing;
			const bool sun = IsSun(a_light) && !(a_flags & kVolumetricPass);
			if (sun) {
				feature.OnRenderMapEnter();
			}
			func(a_light, a_descriptor, a_count, a_flags);
			if (sun) {
				feature.OnRenderMapExit();
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// The three routines that draw a cascade's passes. Any of them may be the outermost one, so each is a capture
	// scope, and everything captured is drawn when the outermost returns, still inside the cascade's RenderMap.
	struct BSShaderAccumulator_RenderBatches
	{
		static void thunk(void* a_accumulator, std::uint32_t a_firstPass, std::uint32_t a_lastPass, std::uint32_t a_renderFlags, int a_groupIndex)
		{
			auto& feature = globals::features::treeInstancing;
			if (!feature.InCascade()) {
				return func(a_accumulator, a_firstPass, a_lastPass, a_renderFlags, a_groupIndex);
			}
			++feature.frameStats.accumulatorScopes;
			feature.OnScopeEnter();
			func(a_accumulator, a_firstPass, a_lastPass, a_renderFlags, a_groupIndex);
			feature.OnScopeExit();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSBatchRenderer_RenderBatches
	{
		static bool thunk(void* a_renderer, std::uint32_t* a_currentPass, std::uint32_t* a_bucketIndex, void* a_passIndexList, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (!feature.InCascade()) {
				return func(a_renderer, a_currentPass, a_bucketIndex, a_passIndexList, a_renderFlags);
			}
			++feature.frameStats.batchScopes;
			feature.OnScopeEnter();
			const bool result = func(a_renderer, a_currentPass, a_bucketIndex, a_passIndexList, a_renderFlags);
			feature.OnScopeExit();
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShaderAccumulator_RenderPersistentPassList
	{
		static void thunk(void* a_passList, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (!feature.InCascade()) {
				return func(a_passList, a_renderFlags);
			}
			++feature.frameStats.persistentScopes;
			feature.OnScopeEnter();
			func(a_passList, a_renderFlags);
			feature.OnScopeExit();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSBatchRenderer_RenderPassImmediately
	{
		static void thunk(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.cascadeDepth && !feature.capture.active && !feature.replay.batch && feature.InCascade() &&
				feature.TryCapture(a_pass, a_technique, a_alphaTest, a_renderFlags)) {
				return;
			}
			func(a_pass, a_technique, a_alphaTest, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSUtilityShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.capture.active && !feature.capture.geometrySet && a_pass == feature.capture.pending.pass) {
				feature.CaptureGeometry(a_shader, a_pass, a_renderFlags);
				return;
			}
			func(a_shader, a_pass, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_DrawIndexed
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
		{
			auto& feature = globals::features::treeInstancing;
			if ((feature.capture.active || feature.replay.batch) && feature.OnDrawIndexed(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation)) {
				return;
			}
			func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
};

std::size_t TreeInstancing::BatchKeyHash::operator()(const BatchKey& a_key) const noexcept
{
	std::size_t seed = 0;
	HashCombine(seed, a_key.triShape);
	HashCombine(seed, a_key.material);
	HashCombine(seed, a_key.vertexShader);
	HashCombine(seed, a_key.technique);
	HashCombine(seed, a_key.startIndex);
	HashCombine(seed, a_key.indexCount);
	HashCombine(seed, a_key.cullMode);
	HashCombine(seed, a_key.alphaTestRef);
	return seed;
}

bool TreeInstancing::ShouldCapture() const
{
	return settings.Enabled && loaded && hooksInstalled && !shaderUnavailable && globals::shaderCache->IsEnabled() &&
	       globals::game::tes && !globals::game::tes->interiorCell;
}

bool TreeInstancing::InCascade() const
{
	return cascadeDepth > 0 && GetCurrentThreadId() == renderThread;
}

bool TreeInstancing::TryCapture(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
{
	using Flag = RE::BSShaderProperty::EShaderPropertyFlag;

	++frameStats.cascadePasses;
	if (!scopeDepth) {
		return false;
	}
	++frameStats.scopedPasses;
	if (!ShouldCapture() || !a_pass || !a_pass->shader || !a_pass->shaderProperty || !a_pass->geometry) {
		return false;
	}
	if (a_pass->shader->shaderType.get() != RE::BSShader::Type::Utility) {
		return false;
	}
	++frameStats.utilityPasses;
	if (a_pass->shaderProperty->flags.none(Flag::kTreeAnim)) {
		return false;
	}
	++frameStats.treeFlagPasses;

	auto* geometry = a_pass->geometry;
	const auto& data = geometry->GetGeometryRuntimeData();
	if (a_pass->shaderProperty->flags.any(Flag::kSkinned) || data.skinInstance) {
		++frameStats.skinnedPasses;
		return false;
	}
	// Trees are tri shapes, most with mesh LOD levels; both draw with one DrawIndexed of their index buffer
	const auto type = geometry->GetType();
	if ((type != RE::BSGeometry::Type::kTriShape && type != RE::BSGeometry::Type::kMeshLODTriShape) || !data.rendererData) {
		++frameStats.otherGeometryPasses;
		frameStats.otherGeometryType = static_cast<std::uint32_t>(type.underlying());
		return false;
	}

	CapturePass(a_pass, a_technique, a_alphaTest, a_renderFlags);
	return true;
}

void TreeInstancing::OnRenderMapEnter()
{
	if (cascadeDepth++ == 0) {
		renderThread = GetCurrentThreadId();
		++frameStats.cascades;
	}
}

void TreeInstancing::OnRenderMapExit()
{
	if (cascadeDepth > 0) {
		--cascadeDepth;
	}
}

void TreeInstancing::OnScopeEnter()
{
	++scopeDepth;
}

void TreeInstancing::OnScopeExit()
{
	if (scopeDepth > 0 && --scopeDepth == 0) {
		Flush();
	}
}

void TreeInstancing::CapturePass(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
{
	capture = {};
	capture.active = true;
	auto& pending = capture.pending;
	pending.pass = a_pass;
	pending.key.shader = a_pass->shader;
	pending.key.technique = a_technique;
	pending.key.alphaTest = a_alphaTest;
	pending.key.renderFlags = a_renderFlags;
	pending.key.entry = ReadEntryState();
	pending.key.material = a_pass->shaderProperty->material;
	pending.key.triShape = a_pass->geometry->GetGeometryRuntimeData().rendererData;

	Hooks::BSBatchRenderer_RenderPassImmediately::func(a_pass, a_technique, a_alphaTest, a_renderFlags);

	const Capture result = capture;
	capture.active = false;

	if (result.rejected) {
		++frameStats.rejectedPasses;
		return;  // it drew in place as a normal pass
	}
	++frameStats.treePasses;
	if (!result.geometrySet || !result.drawn) {
		// An inner hook dropped the pass before it drew, as it would have without this feature
		++frameStats.droppedPasses;
		return;
	}
	captured.push_back(result.pending);
}

void TreeInstancing::CaptureGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
{
	auto* state = globals::state;
	// CS binds its own vertex shader to the device and usually leaves the engine's current shader in place, so the
	// engine keeps writing constants through that shader's groups and table while CS's shader reads them. The two
	// differ except for permutations only CS has. Either way CS's shader is what draws, and it is what the
	// instanced variant replaces.
	auto* vertexShader = *globals::game::currentVertexShader;
	auto* boundVertexShader = state->customVertexShader;
	auto* pixelShader = *globals::game::currentPixelShader;
	const auto descriptor = state->modifiedVertexDescriptor;

	bool batchable = true;
	if (!vertexShader || !boundVertexShader) {
		++frameStats.rejectedNoCustomShader;
		batchable = false;
	} else if (!(descriptor & Bit(UtilityFlags::TreeAnim))) {
		++frameStats.rejectedNoTreeAnim;
		batchable = false;
	} else if (!(descriptor & kShadowmapBits)) {
		++frameStats.rejectedNoShadowmap;
		batchable = false;
	} else if (descriptor & kRejectedBits) {
		++frameStats.rejectedFlags;
		batchable = false;
	}
	if (!batchable) {
		frameStats.rejectedDescriptor = descriptor;
		// Not a pass the instanced shader covers: let it commit and draw in place
		capture.rejected = true;
		capture.active = false;
		Hooks::BSUtilityShader_SetupGeometry::func(a_shader, a_pass, a_renderFlags);
		return;
	}

	// The engine writes per-geometry constants through the current shaders' group pointers. With no buffer at a level
	// it writes to the group's data pointer and binds nothing, the convention ShaderCache::CreateVertexShader uses for
	// unused levels, so pointing both groups at scratch keeps the values for this pass and leaves the GPU buffers alone.
	auto& vertexGroup = vertexShader->constantBuffers[static_cast<std::size_t>(RE::BSGraphics::ConstantGroupLevel::PerGeometry)];
	const auto savedVertexGroup = vertexGroup;
	vertexGroup.buffer = nullptr;
	vertexGroup.data = vertexScratch.data();
	std::fill(vertexScratch.begin(), vertexScratch.begin() + 64, 0.0f);

	RE::BSGraphics::ConstantGroup savedPixelGroup{};
	if (pixelShader) {
		auto& pixelGroup = pixelShader->constantBuffers[static_cast<std::size_t>(RE::BSGraphics::ConstantGroupLevel::PerGeometry)];
		savedPixelGroup = pixelGroup;
		pixelGroup.buffer = nullptr;
		pixelGroup.data = pixelScratch.data();
		std::fill(pixelScratch.begin(), pixelScratch.begin() + 64, 0.0f);
	}

	Hooks::BSUtilityShader_SetupGeometry::func(a_shader, a_pass, a_renderFlags);

	vertexGroup = savedVertexGroup;
	if (pixelShader) {
		pixelShader->constantBuffers[static_cast<std::size_t>(RE::BSGraphics::ConstantGroupLevel::PerGeometry)] = savedPixelGroup;
		std::copy_n(pixelScratch.begin(), capture.pending.key.pixelConstants.size(), capture.pending.key.pixelConstants.begin());
	}

	auto& instance = capture.pending.instance;
	std::memcpy(instance.World, vertexScratch.data() + vertexShader->constantTable[kWorldIndex], sizeof(instance.World));
	std::memcpy(instance.TreeParams, vertexScratch.data() + vertexShader->constantTable[kTreeParamsIndex], sizeof(instance.TreeParams));

	capture.pending.key.vertexDescriptor = descriptor;
	capture.pending.key.boundVertexShader = boundVertexShader;
	capture.geometrySet = true;
}

bool TreeInstancing::OnDrawIndexed(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
{
	if (a_context != globals::d3d::context) {
		return false;
	}

	if (capture.active) {
		if (!capture.geometrySet) {
			return false;  // not the pass's own draw
		}
		if (capture.drawn) {
			// A second draw for one pass: keep holding it back and replay the whole pass as a normal draw
			capture.pending.native = true;
			return true;
		}
		const auto& runtime = globals::game::shadowState->GetRuntimeData();
		auto& key = capture.pending.key;
		key.indexCount = a_indexCount;
		key.startIndex = a_startIndexLocation;
		key.baseVertex = a_baseVertexLocation;
		key.alphaTestEnabled = runtime.alphaTestEnabled;
		key.alphaTestRef = runtime.alphaTestRef;
		key.cullMode = runtime.rasterStateCullMode;
		key.depthBiasMode = runtime.rasterStateDepthBiasMode;
		key.depthMode = static_cast<std::uint32_t>(runtime.depthStencilDepthMode);
		key.stencilMode = runtime.depthStencilStencilMode;
		key.topology = static_cast<std::uint32_t>(runtime.topology);
		key.vertexShader = runtime.currentVertexShader;
		key.pixelShader = runtime.currentPixelShader;
		key.vertexDesc = runtime.vertexDesc;
		key.baseTexture = runtime.PSTexture[0];
		key.baseAddressMode = runtime.PSTextureAddressMode[0].underlying();
		key.baseFilterMode = runtime.PSTextureFilterMode[0].underlying();
		capture.drawn = true;
		return true;
	}

	if (!replay.batch || replay.drawn || replay.drawnNative) {
		return false;
	}
	const auto& key = replay.batch->key;
	winrt::com_ptr<ID3D11VertexShader> bound;
	a_context->VSGetShader(bound.put(), nullptr, nullptr);
	if (a_indexCount != key.indexCount || a_startIndexLocation != key.startIndex || a_baseVertexLocation != key.baseVertex ||
		!key.boundVertexShader || bound.get() != reinterpret_cast<ID3D11VertexShader*>(key.boundVertexShader->shader)) {
		// The pass is not set up as it was captured: draw it as it is and replay the rest of the batch the same way
		replay.drawnNative = true;
		return false;
	}

	batchCB->Update(BatchConstants{ replay.batch->firstInstance });
	a_context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(replay.vertexShader->shader), nullptr, 0);
	a_context->DrawIndexedInstanced(a_indexCount, static_cast<UINT>(replay.batch->passes.size()), a_startIndexLocation, a_baseVertexLocation, 0);
	a_context->VSSetShader(bound.get(), nullptr, 0);
	replay.drawn = true;
	return true;
}

TreeInstancing::EntryState TreeInstancing::ReadEntryState()
{
	const auto& runtime = globals::game::shadowState->GetRuntimeData();
	EntryState state;
	state.alphaTestEnabled = runtime.alphaTestEnabled;
	state.cullMode = runtime.rasterStateCullMode;
	state.fillMode = runtime.rasterStateFillMode;
	state.depthBiasMode = runtime.rasterStateDepthBiasMode;
	state.depthMode = static_cast<std::uint32_t>(runtime.depthStencilDepthMode);
	state.stencilMode = runtime.depthStencilStencilMode;
	state.stencilRef = runtime.stencilRef;
	state.alphaBlendMode = runtime.alphaBlendMode;
	state.alphaToCoverage = runtime.alphaBlendAlphaToCoverage;
	state.alphaBlendWriteMode = runtime.alphaBlendWriteMode;
	return state;
}

void TreeInstancing::ApplyEntryState(const EntryState& a_state)
{
	using enum RE::BSGraphics::ShaderFlags;
	auto& runtime = globals::game::shadowState->GetRuntimeData();
	auto* flags = globals::game::stateUpdateFlags;
	if (runtime.alphaTestEnabled != a_state.alphaTestEnabled) {
		runtime.alphaTestEnabled = a_state.alphaTestEnabled;
		flags->set(DIRTY_ALPHA_TEST_REF, DIRTY_ALPHA_ENABLE_TEST);
	}
	if (runtime.rasterStateCullMode != a_state.cullMode || runtime.rasterStateFillMode != a_state.fillMode) {
		runtime.rasterStateCullMode = a_state.cullMode;
		runtime.rasterStateFillMode = a_state.fillMode;
		flags->set(DIRTY_RASTER_CULL_MODE);
	}
	if (runtime.rasterStateDepthBiasMode != a_state.depthBiasMode) {
		runtime.rasterStateDepthBiasMode = a_state.depthBiasMode;
		flags->set(DIRTY_RASTER_DEPTH_BIAS);
	}
	if (static_cast<std::uint32_t>(runtime.depthStencilDepthMode) != a_state.depthMode) {
		runtime.depthStencilDepthMode = static_cast<RE::BSGraphics::DepthStencilDepthMode>(a_state.depthMode);
		flags->set(DIRTY_DEPTH_MODE);
	}
	if (runtime.depthStencilStencilMode != a_state.stencilMode || runtime.stencilRef != a_state.stencilRef) {
		runtime.depthStencilStencilMode = a_state.stencilMode;
		runtime.stencilRef = a_state.stencilRef;
		flags->set(DIRTY_DEPTH_STENCILREF_MODE);
	}
	if (runtime.alphaBlendMode != a_state.alphaBlendMode || runtime.alphaBlendAlphaToCoverage != a_state.alphaToCoverage ||
		runtime.alphaBlendWriteMode != a_state.alphaBlendWriteMode) {
		runtime.alphaBlendMode = a_state.alphaBlendMode;
		runtime.alphaBlendAlphaToCoverage = a_state.alphaToCoverage;
		runtime.alphaBlendWriteMode = a_state.alphaBlendWriteMode;
		flags->set(DIRTY_ALPHA_BLEND);
	}
}

void TreeInstancing::ReplayNative(const CapturedPass& a_pass)
{
	ApplyEntryState(a_pass.key.entry);
	Hooks::BSBatchRenderer_RenderPassImmediately::func(a_pass.pass, a_pass.key.technique, a_pass.key.alphaTest, a_pass.key.renderFlags);
	++frameStats.nativePasses;
}

bool TreeInstancing::EnsureInstanceCapacity(std::uint32_t a_count)
{
	if (instanceBuffer && a_count <= instanceCapacity) {
		return true;
	}
	std::uint32_t capacity = std::max(instanceCapacity, 1024u);
	while (capacity < a_count) {
		capacity *= 2;
	}
	try {
		auto buffer = std::make_unique<StructuredBuffer>(StructuredBufferDesc<Instance>(capacity), capacity, "TreeInstancing::Instances");
		buffer->CreateSRV();
		instanceBuffer = std::move(buffer);
		instanceCapacity = capacity;
		return true;
	} catch (const std::exception& e) {
		logger::warn("[Tree Instancing] Could not create an instance buffer for {} trees: {}", capacity, e.what());
		return false;
	}
}

void TreeInstancing::Flush()
{
	if (captured.empty()) {
		return;
	}
	++frameStats.flushes;

	const auto clearCaptured = [this]() {
		captured.clear();
		batches.clear();
		batchIndex.clear();
		instanceData.clear();
	};

	// Group the passes. A pass that drew more than once replays as it was.
	std::vector<std::uint32_t> natives;
	for (std::uint32_t i = 0; i < captured.size(); ++i) {
		const auto& pass = captured[i];
		if (pass.native) {
			natives.push_back(i);
			continue;
		}
		auto [it, inserted] = batchIndex.try_emplace(pass.key, static_cast<std::uint32_t>(batches.size()));
		if (inserted) {
			batches.push_back({ pass.key, pass.pass, {}, 0 });
		}
		batches[it->second].passes.push_back(i);
	}

	// Pick the groups big enough to instance and whose instanced shader is ready
	auto* shaderCache = globals::shaderCache;
	const auto minInstances = std::clamp(settings.MinInstances, 2u, kMinInstancesLimit);
	std::vector<std::pair<const Batch*, RE::BSGraphics::VertexShader*>> instanced;
	bool missingShader = false;
	std::uint32_t total = 0;
	for (auto& batch : batches) {
		if (batch.passes.size() < minInstances) {
			for (auto i : batch.passes) {
				natives.push_back(i);
			}
			continue;
		}
		auto* vertexShader = shaderCache->GetVertexShader(*batch.key.shader, batch.key.vertexDescriptor | Bit(UtilityFlags::TreeInstancing));
		if (!vertexShader || !vertexShader->shader) {
			missingShader = true;
			++frameStats.shaderFallbacks;
			for (auto i : batch.passes) {
				natives.push_back(i);
			}
			continue;
		}
		batch.firstInstance = total;
		total += static_cast<std::uint32_t>(batch.passes.size());
		instanced.emplace_back(&batch, vertexShader);
	}

	// A shader that stays missing while nothing compiles failed: stop capturing rather than pay for it every frame
	if (missingShader && instanced.empty() && !shaderCache->IsCompiling()) {
		if (++unavailableFlushes >= kUnavailableFlushLimit && !shaderUnavailable) {
			shaderUnavailable = true;
			logger::warn("[Tree Instancing] The instanced tree shadow shader is unavailable, trees draw as normal passes");
		}
	} else if (!instanced.empty()) {
		unavailableFlushes = 0;
	}

	if (!instanced.empty() && !EnsureInstanceCapacity(total)) {
		for (const auto& [batch, vertexShader] : instanced) {
			for (auto i : batch->passes) {
				natives.push_back(i);
			}
		}
		instanced.clear();
	}

	const auto savedState = ReadEntryState();

	if (!instanced.empty()) {
		instanceData.resize(total);
		for (const auto& [batch, vertexShader] : instanced) {
			auto* out = instanceData.data() + batch->firstInstance;
			for (auto i : batch->passes) {
				*out++ = captured[i].instance;
			}
		}
		instanceBuffer->UpdatePartial(instanceData.data(), instanceData.size() * sizeof(Instance));
		frameStats.peakInstances = std::max(frameStats.peakInstances, total);

		auto* context = globals::d3d::context;
		winrt::com_ptr<ID3D11ShaderResourceView> savedSRV;
		winrt::com_ptr<ID3D11Buffer> savedCB;
		context->VSGetShaderResources(kInstanceSlot, 1, savedSRV.put());
		context->VSGetConstantBuffers(kBatchSlot, 1, savedCB.put());

		auto* srv = instanceBuffer->SRV();
		auto* cb = batchCB->CB();
		context->VSSetShaderResources(kInstanceSlot, 1, &srv);
		context->VSSetConstantBuffers(kBatchSlot, 1, &cb);

		for (const auto& [batch, vertexShader] : instanced) {
			ApplyEntryState(batch->key.entry);
			replay = { batch, vertexShader, false, false };
			Hooks::BSBatchRenderer_RenderPassImmediately::func(batch->pass, batch->key.technique, batch->key.alphaTest, batch->key.renderFlags);
			const Replay result = replay;
			replay = {};

			if (result.drawn) {
				++frameStats.batches;
				frameStats.instances += static_cast<std::uint32_t>(batch->passes.size());
				continue;
			}
			// The representative pass drew as a normal pass, or not at all: draw the others the same way
			for (auto i : batch->passes) {
				if (result.drawnNative && captured[i].pass == batch->pass) {
					++frameStats.nativePasses;
					continue;
				}
				ReplayNative(captured[i]);
			}
		}

		auto* restoredSRV = savedSRV.get();
		auto* restoredCB = savedCB.get();
		context->VSSetShaderResources(kInstanceSlot, 1, &restoredSRV);
		context->VSSetConstantBuffers(kBatchSlot, 1, &restoredCB);
	}

	for (auto i : natives) {
		ReplayNative(captured[i]);
	}

	ApplyEntryState(savedState);
	clearCaptured();
}

void TreeInstancing::SetupResources()
{
	static bool drawHookInstalled = false;

	try {
		batchCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<BatchConstants>(), "TreeInstancing::Batch");
	} catch (const std::exception& e) {
		logger::warn("[Tree Instancing] Could not create the batch constant buffer: {}", e.what());
		hooksInstalled = false;
		return;
	}

	if (!drawHookInstalled && globals::d3d::context && hooksInstalled) {
		drawHookInstalled = true;
		stl::detour_vfunc<12, Hooks::ID3D11DeviceContext_DrawIndexed>(globals::d3d::context);
		logger::info("[Tree Instancing] Installed draw hook");
	}
	if (!drawHookInstalled) {
		hooksInstalled = false;
	}
}

void TreeInstancing::Reset()
{
	lastStats = frameStats;
	frameStats = {};
	// A cascade that never returned (a load screen mid-frame) must not leave capture on
	cascadeDepth = 0;
	scopeDepth = 0;
	capture = {};
	replay = {};
	captured.clear();
	batches.clear();
	batchIndex.clear();
}

void TreeInstancing::ClearShaderCache()
{
	shaderUnavailable = false;
	unavailableFlushes = 0;
}

void TreeInstancing::PostPostLoad()
{
	if (REL::Module::IsVR()) {
		logger::info("[Tree Instancing] Not supported on Skyrim VR");
		return;
	}

	stl::detour_thunk<Hooks::BSShadowLight_RenderMap>(REL::RelocationID(100820, 107604));
	stl::detour_thunk<Hooks::BSShaderAccumulator_RenderBatches>(REL::RelocationID(99963, 106609));
	stl::detour_thunk<Hooks::BSBatchRenderer_RenderBatches>(REL::RelocationID(100852, 107642));
	stl::detour_thunk<Hooks::BSShaderAccumulator_RenderPersistentPassList>(REL::RelocationID(100840, 107630));
	stl::detour_thunk<Hooks::BSBatchRenderer_RenderPassImmediately>(REL::RelocationID(100854, 107644));
	if (!Hooks::BSShadowLight_RenderMap::func.address() || !Hooks::BSShaderAccumulator_RenderBatches::func.address() ||
		!Hooks::BSBatchRenderer_RenderBatches::func.address() || !Hooks::BSShaderAccumulator_RenderPersistentPassList::func.address() ||
		!Hooks::BSBatchRenderer_RenderPassImmediately::func.address()) {
		logger::warn("[Tree Instancing] A render hook failed, trees draw as the game does");
		return;
	}
	stl::write_vfunc<0x6, Hooks::BSUtilityShader_SetupGeometry>(RE::VTABLE_BSUtilityShader[0]);
	hooksInstalled = true;
	logger::info("[Tree Instancing] Installed render hooks");
}

void TreeInstancing::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enable"), &settings.Enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enabled_tooltip"), "Draws trees that share a mesh into the sun shadow cascades with one instanced draw.\nShadows should look the same with it on or off."));
	}

	int minInstances = static_cast<int>(settings.MinInstances);
	if (ImGui::SliderInt(T(TKEY("min_instances"), "Minimum Trees per Draw"), &minInstances, 2, static_cast<int>(kMinInstancesLimit))) {
		settings.MinInstances = static_cast<std::uint32_t>(minInstances);
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("min_instances_tooltip"), "Groups with fewer trees than this draw one tree at a time, as the game does."));
	}

	if (!hooksInstalled) {
		ImGui::TextWrapped("%s", T(TKEY("unavailable"), "Unavailable: its render hooks could not be installed. Trees draw as the game does."));
	} else if (shaderUnavailable) {
		ImGui::TextWrapped("%s", T(TKEY("shader_unavailable"), "The instanced shader is unavailable. Trees draw as the game does."));
	}
}

void TreeInstancing::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section) {
		return;
	}

	const auto& s = lastStats;
	ImGui::SeparatorText(T(TKEY("last_frame"), "Last Frame"));
	ImGui::Text(T(TKEY("tree_passes"), "Tree passes captured: %u"), s.treePasses);
	ImGui::Text(T(TKEY("batches"), "Instanced draws: %u"), s.batches);
	ImGui::Text(T(TKEY("instances"), "Trees drawn instanced: %u"), s.instances);
	ImGui::Text(T(TKEY("draws_saved"), "Draws saved: %u"), s.instances > s.batches ? s.instances - s.batches : 0u);
	ImGui::Text(T(TKEY("native_passes"), "Trees drawn one at a time: %u"), s.nativePasses);
	ImGui::Text(T(TKEY("dropped_passes"), "Passes another feature skipped: %u"), s.droppedPasses);
	ImGui::Text(T(TKEY("shader_fallbacks"), "Groups waiting for their shader: %u"), s.shaderFallbacks);
	ImGui::Text(T(TKEY("flushes"), "Batch renders with trees: %u"), s.flushes);
	ImGui::Text(T(TKEY("peak_instances"), "Most trees in one upload: %u"), s.peakInstances);
	if (s.batches > 0) {
		ImGui::Text(T(TKEY("average_batch"), "Average trees per instanced draw: %.1f"), static_cast<float>(s.instances) / static_cast<float>(s.batches));
	}

	ImGui::SeparatorText(T(TKEY("pipeline"), "Sun Cascade Passes"));
	ImGui::Text(T(TKEY("cascades"), "Cascade renders: %u"), s.cascades);
	ImGui::Text(T(TKEY("scopes"), "Accumulator / batch / persistent renders: %u / %u / %u"), s.accumulatorScopes, s.batchScopes, s.persistentScopes);
	ImGui::Text(T(TKEY("cascade_passes"), "Passes: %u"), s.cascadePasses);
	ImGui::Text(T(TKEY("scoped_passes"), "Inside a render scope: %u"), s.scopedPasses);
	ImGui::Text(T(TKEY("utility_passes"), "Utility shader: %u"), s.utilityPasses);
	ImGui::Text(T(TKEY("tree_flag_passes"), "Tree shader property: %u"), s.treeFlagPasses);
	ImGui::Text(T(TKEY("skinned_passes"), "Skinned, left alone: %u"), s.skinnedPasses);
	ImGui::Text(T(TKEY("other_geometry_passes"), "Other geometry, left alone: %u (last type %u)"), s.otherGeometryPasses, s.otherGeometryType);
	ImGui::Text(T(TKEY("rejected_passes"), "Shader setup not covered: %u (last descriptor %08X)"), s.rejectedPasses, s.rejectedDescriptor);
	ImGui::Text(T(TKEY("rejected_reasons"), "Not CS shader / no tree anim / no shadow map / other flags: %u / %u / %u / %u"),
		s.rejectedNoCustomShader, s.rejectedNoTreeAnim, s.rejectedNoShadowmap, s.rejectedFlags);
}

void TreeInstancing::LoadSettings(json& o_json)
{
	settings = o_json;
	settings.MinInstances = std::clamp(settings.MinInstances, 2u, kMinInstancesLimit);
}

void TreeInstancing::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TreeInstancing::RestoreDefaultSettings()
{
	settings = {};
}

#undef I18N_KEY_PREFIX
