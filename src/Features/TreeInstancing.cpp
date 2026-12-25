#include "TreeInstancing.h"

#include "Features/LightLimitFix.h"
#include "ShaderCache.h"
#include "State.h"
#include "Util.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"

#include <RE/B/BSShaderProperty.h>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TreeInstancing::Settings,
	Enabled,
	MinInstances,
	Shadows,
	LightShadows,
	DepthPrepass,
	MainPass,
	StaticObjects)

#define I18N_KEY_PREFIX "feature.tree_instancing."

namespace
{
	constexpr UINT kInstanceSlot = 95;  // Mirrors register(t95) in TreeInstancing.hlsli
	constexpr UINT kBatchSlot = 3;      // Mirrors register(b3) in TreeInstancing.hlsli

	// Rows per tree in the instance buffer. Mirrors LoadUtility and LoadLighting in TreeInstancing.hlsli.
	constexpr std::uint32_t kUtilityRows = 5;
	constexpr std::uint32_t kLightingRows = 11;

	// BSShadowLight::RenderMap flag for the volumetric lighting map, which this feature leaves alone
	constexpr std::uint32_t kVolumetricPass = 0x100;

	// Variable indices into a vertex shader's constant table (ShaderCache GetVariableIndices)
	constexpr std::size_t kUtilityWorldIndex = 0;
	constexpr std::size_t kUtilityTreeParamsIndex = 6;
	constexpr std::size_t kLightingWorldIndex = 0;
	constexpr std::size_t kLightingPreviousWorldIndex = 1;
	constexpr std::size_t kLightingTreeParamsIndex = 4;
	constexpr std::size_t kLightingWindTimersIndex = 5;
	constexpr std::size_t kLightingTextureProjIndex = 6;

	// The Utility per-geometry pixel constants a shadow or depth pass writes all sit in its first 16 registers
	constexpr std::size_t kUtilityPixelFloats = 64;

	// Flushes in a row that found an instanced shader missing while nothing was compiling
	constexpr std::uint32_t kUnavailableFlushLimit = 300;

	constexpr std::uint32_t kMinInstancesLimit = 64;

	// How many frames a static mesh stays captured after it last repeated inside one render scope. Hi-Z's staggered
	// sun cascades redraw the mid and far cascades every other frame, so this must cover a skipped frame.
	constexpr std::uint32_t kRepeatMemoryFrames = 4;
	constexpr std::uint32_t kRepeatPruneInterval = 64;

	// Static objects whose shadow and depth passes this feature leaves alone: terrain and distant LOD are one mesh
	// per cell, and decals, faces, hair and refraction carry per-object state the batch key does not cover
	constexpr auto kStaticExcludedFlags = std::array{
		RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape,
		RE::BSShaderProperty::EShaderPropertyFlag::kLODLandscape,
		RE::BSShaderProperty::EShaderPropertyFlag::kLODObjects,
		RE::BSShaderProperty::EShaderPropertyFlag::kHDLODObjects,
		RE::BSShaderProperty::EShaderPropertyFlag::kCloudLOD,
		RE::BSShaderProperty::EShaderPropertyFlag::kDecal,
		RE::BSShaderProperty::EShaderPropertyFlag::kDynamicDecal,
		RE::BSShaderProperty::EShaderPropertyFlag::kFace,
		RE::BSShaderProperty::EShaderPropertyFlag::kFaceGenRGBTint,
		RE::BSShaderProperty::EShaderPropertyFlag::kEyeReflect,
		RE::BSShaderProperty::EShaderPropertyFlag::kHairTint,
		RE::BSShaderProperty::EShaderPropertyFlag::kRefraction,
		RE::BSShaderProperty::EShaderPropertyFlag::kTempRefraction,
	};

	bool HasStaticExcludedFlag(const RE::BSShaderProperty* a_property)
	{
		for (const auto flag : kStaticExcludedFlags) {
			if (a_property->flags.any(flag)) {
				return true;
			}
		}
		return false;
	}

	// A mesh and material pair, which is what most often decides whether two passes can batch
	std::uint64_t MeshKey(const void* a_mesh, const void* a_material)
	{
		return (reinterpret_cast<std::uintptr_t>(a_mesh) * 0x9e3779b97f4a7c15ull) ^ reinterpret_cast<std::uintptr_t>(a_material);
	}

	using UtilityFlags = SIE::ShaderCache::UtilityShaderFlags;
	using LightingFlags = SIE::ShaderCache::LightingShaderFlags;

	template <class E>
	constexpr std::uint32_t Bit(E a_flag)
	{
		return static_cast<std::uint32_t>(a_flag);
	}

	constexpr std::uint32_t kShadowmapBits = Bit(UtilityFlags::RenderShadowmap) | Bit(UtilityFlags::RenderShadowmapClamped);

	// Bits that mean a Utility pass draws something other than a plain tree or static mesh into a shadow map or the
	// depth prepass.
	// RenderShadowmapClamped shares its bit with GrayscaleToAlpha and RenderShadowmapPb with AdditionalAlphaMask, so
	// neither is listed here. RenderDepth and the shadow map bits are required or rejected per view: with
	// RenderShadowmap, bit 16 is the omni light paraboloid, which reads only World per object, as the plain shadow
	// map does. Its hemisphere and radius are per technique.
	constexpr std::uint32_t kUtilityRejectedBits =
		Bit(UtilityFlags::Skinned) | Bit(UtilityFlags::TreeInstancing) | Bit(UtilityFlags::LodLandscape) |
		Bit(UtilityFlags::RenderNormal) | Bit(UtilityFlags::RenderNormalFalloff) | Bit(UtilityFlags::RenderNormalClamp) |
		Bit(UtilityFlags::RenderNormalClear) | Bit(UtilityFlags::DepthWriteDecals) | Bit(UtilityFlags::DebugShadowSplit) | Bit(UtilityFlags::DebugColor) |
		Bit(UtilityFlags::GrayscaleMask) | Bit(UtilityFlags::RenderShadowmask) | Bit(UtilityFlags::RenderShadowmaskSpot) |
		Bit(UtilityFlags::RenderShadowmaskPb) | Bit(UtilityFlags::RenderShadowmaskDpb) | Bit(UtilityFlags::RenderBaseTexture) |
		Bit(UtilityFlags::LodObject) | Bit(UtilityFlags::LocalMapFogOfWar) | Bit(UtilityFlags::OpaqueEffect) |
		Bit(UtilityFlags::TruePbr) | Bit(UtilityFlags::SoftBody);

	// Bits that mean a Lighting vertex shader is not the plain tree shader the instanced variant stands in for.
	// WorldMap shares its bit with SoftBody.
	constexpr std::uint32_t kLightingRejectedBits =
		Bit(LightingFlags::Skinned) | Bit(LightingFlags::FurShells) | Bit(LightingFlags::FurShellsDepth) |
		Bit(LightingFlags::Reflections) | Bit(LightingFlags::WorldMap) | Bit(LightingFlags::TreeInstancing);

	struct BatchConstants
	{
		std::uint32_t firstRow = 0;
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

	// 64-bit hash of a run of constants, eight bytes at a time
	std::uint64_t HashBytes(const void* a_data, std::size_t a_bytes)
	{
		std::uint64_t hash = 0xcbf29ce484222325ull ^ a_bytes;
		const auto* bytes = static_cast<const std::uint8_t*>(a_data);
		std::size_t i = 0;
		for (; i + sizeof(std::uint64_t) <= a_bytes; i += sizeof(std::uint64_t)) {
			std::uint64_t word;
			std::memcpy(&word, bytes + i, sizeof(word));
			hash = (hash ^ word) * 0x100000001b3ull;
			hash ^= hash >> 29;
		}
		for (; i < a_bytes; ++i) {
			hash = (hash ^ bytes[i]) * 0x100000001b3ull;
		}
		return hash;
	}

	std::uint32_t BufferFloats(ID3D11Resource* a_buffer, std::size_t a_limit)
	{
		D3D11_BUFFER_DESC desc{};
		static_cast<ID3D11Buffer*>(a_buffer)->GetDesc(&desc);
		return static_cast<std::uint32_t>(std::min<std::size_t>(desc.ByteWidth / sizeof(float), a_limit));
	}

	void CopyConstant(float* a_out, const std::array<float, 1024>& a_scratch, std::uint8_t a_offset, std::size_t a_floats)
	{
		std::memcpy(a_out, a_scratch.data() + a_offset, a_floats * sizeof(float));
	}
}

struct TreeInstancing::Hooks
{
	struct BSShadowLight_RenderMap
	{
		static void thunk(RE::BSShadowLight* a_light, void* a_descriptor, std::uint32_t* a_count, std::uint32_t a_flags)
		{
			auto& feature = globals::features::treeInstancing;
			const bool sun = IsSun(a_light);
			std::uint32_t* depth = (a_flags & kVolumetricPass) ? nullptr : sun ? &feature.cascadeDepth :
			                                                                     &feature.lightShadowDepth;
			if (depth) {
				feature.OnViewEnter(sun ? View::Shadow : View::LightShadow, *depth);
			}
			func(a_light, a_descriptor, a_count, a_flags);
			if (depth) {
				feature.OnViewExit(*depth);
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Main_RenderDepth
	{
		static void thunk(bool a1, bool a2)
		{
			auto& feature = globals::features::treeInstancing;
			feature.OnViewEnter(View::Depth, feature.depthPassDepth);
			func(a1, a2);
			feature.OnViewExit(feature.depthPassDepth);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Main_RenderWorld
	{
		static void thunk(bool a1)
		{
			auto& feature = globals::features::treeInstancing;
			feature.OnViewEnter(View::World, feature.worldDepth);
			func(a1);
			feature.OnViewExit(feature.worldDepth);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// The three routines that draw a view's passes. Any of them may be the outermost one, so each is a capture
	// scope, and everything captured is drawn when the outermost returns, still inside the view's render.
	struct BSShaderAccumulator_RenderBatches
	{
		static void thunk(void* a_accumulator, std::uint32_t a_firstPass, std::uint32_t a_lastPass, std::uint32_t a_renderFlags, int a_groupIndex)
		{
			auto& feature = globals::features::treeInstancing;
			const auto view = feature.CurrentView();
			if (!view) {
				return func(a_accumulator, a_firstPass, a_lastPass, a_renderFlags, a_groupIndex);
			}
			feature.OnScopeEnter(*view, false);
			func(a_accumulator, a_firstPass, a_lastPass, a_renderFlags, a_groupIndex);
			feature.OnScopeExit(false);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSBatchRenderer_RenderBatches
	{
		static bool thunk(void* a_renderer, std::uint32_t* a_currentPass, std::uint32_t* a_bucketIndex, void* a_passIndexList, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			const auto view = feature.CurrentView();
			if (!view) {
				return func(a_renderer, a_currentPass, a_bucketIndex, a_passIndexList, a_renderFlags);
			}
			feature.OnScopeEnter(*view, false);
			const bool result = func(a_renderer, a_currentPass, a_bucketIndex, a_passIndexList, a_renderFlags);
			feature.OnScopeExit(false);
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShaderAccumulator_RenderPersistentPassList
	{
		static void thunk(void* a_passList, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			const auto view = feature.CurrentView();
			if (!view) {
				return func(a_passList, a_renderFlags);
			}
			feature.OnScopeEnter(*view, true);
			func(a_passList, a_renderFlags);
			feature.OnScopeExit(true);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSBatchRenderer_RenderPassImmediately
	{
		static void thunk(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.InAnyView() && !feature.capture.active && !feature.replay.batch) {
				if (const auto view = feature.CurrentView(); view && feature.TryCapture(*view, a_pass, a_technique, a_alphaTest, a_renderFlags)) {
					return;
				}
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
			if (feature.capture.active && !feature.capture.geometrySet && a_pass == feature.capture.pending.pass &&
				KindOf(feature.capture.pending.key.view) == Kind::Utility) {
				feature.CaptureUtilityGeometry(a_shader, a_pass, a_renderFlags);
				return;
			}
			func(a_shader, a_pass, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSLightingShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.capture.active && !feature.capture.geometrySet && a_pass == feature.capture.pending.pass &&
				KindOf(feature.capture.pending.key.view) == Kind::Lighting) {
				feature.CaptureLightingGeometry(a_shader, a_pass, a_renderFlags);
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

	struct ID3D11DeviceContext_Map
	{
		static HRESULT thunk(ID3D11DeviceContext* a_context, ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, UINT a_flags, D3D11_MAPPED_SUBRESOURCE* a_mapped)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.capture.intercepting && feature.OnMap(a_resource, a_mapped)) {
				return S_OK;
			}
			return func(a_context, a_resource, a_subresource, a_type, a_flags, a_mapped);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_Unmap
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Resource* a_resource, UINT a_subresource)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.capture.intercepting && feature.OnUnmap(a_resource)) {
				return;
			}
			func(a_context, a_resource, a_subresource);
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
	HashCombine(seed, a_key.pixelConstants);
	return seed;
}

bool TreeInstancing::ShouldCapture(View a_view) const
{
	bool viewEnabled = settings.MainPass;
	switch (a_view) {
	case View::Shadow:
		viewEnabled = settings.Shadows;
		break;
	case View::LightShadow:
		viewEnabled = settings.LightShadows;
		break;
	case View::Depth:
		viewEnabled = settings.DepthPrepass;
		break;
	default:
		break;
	}
	// Interior Sun swaps the pixel shader per draw while it draws the interior sun's cascades, and leaves local light
	// shadow maps alone. Interiors batch only in those.
	const bool interior = globals::game::tes && globals::game::tes->interiorCell;
	return settings.Enabled && viewEnabled && loaded && hooksInstalled && !shaderUnavailable[static_cast<std::size_t>(KindOf(a_view))] &&
	       globals::shaderCache->IsEnabled() && globals::game::tes && (!interior || a_view == View::LightShadow);
}

std::optional<TreeInstancing::View> TreeInstancing::CurrentView() const
{
	if (!InAnyView() || GetCurrentThreadId() != renderThread) {
		return std::nullopt;
	}
	if (cascadeDepth) {
		return View::Shadow;
	}
	if (lightShadowDepth) {
		return View::LightShadow;
	}
	if (depthPassDepth) {
		return View::Depth;
	}
	// The deferred world pass: Deferred marks the world render it wraps
	if (globals::state->inWorld) {
		return View::World;
	}
	return std::nullopt;
}

bool TreeInstancing::TryCapture(View a_view, RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
{
	using Flag = RE::BSShaderProperty::EShaderPropertyFlag;

	auto& stats = StatsOf(a_view);
	++stats.passes;
	if (!scopeDepth || scopeView != a_view) {
		return false;
	}
	++stats.scopedPasses;
	if (!ShouldCapture(a_view) || !a_pass || !a_pass->shader || !a_pass->shaderProperty || !a_pass->geometry) {
		return false;
	}
	const auto shaderType = KindOf(a_view) == Kind::Lighting ? RE::BSShader::Type::Lighting : RE::BSShader::Type::Utility;
	if (a_pass->shader->shaderType.get() != shaderType) {
		return false;
	}
	++stats.shaderPasses;
	auto* property = a_pass->shaderProperty;
	const bool tree = property->flags.any(Flag::kTreeAnim);
	if (tree) {
		++stats.treeFlagPasses;
	} else {
		// Static objects batch only in the Utility views, where their vertex shader reads nothing but World
		if (KindOf(a_view) != Kind::Utility || !settings.StaticObjects || HasStaticExcludedFlag(property)) {
			return false;
		}
		++stats.staticPasses;
	}

	auto* geometry = a_pass->geometry;
	const auto& data = geometry->GetGeometryRuntimeData();
	if (property->flags.any(Flag::kSkinned) || data.skinInstance) {
		++stats.skinnedPasses;
		return false;
	}
	// Tri shapes, most trees with mesh LOD levels; both draw with one DrawIndexed of their index buffer
	const auto type = geometry->GetType();
	if ((type != RE::BSGeometry::Type::kTriShape && type != RE::BSGeometry::Type::kMeshLODTriShape) || !data.rendererData) {
		++stats.otherGeometryPasses;
		frameStats.otherGeometryType = static_cast<std::uint32_t>(type.underlying());
		return false;
	}
	// Persistent pass lists hold the alpha-blended groups, drawn back to front. Shadow maps have none worth keeping
	// in order; the depth prepass and the deferred pass leave them alone.
	if (persistentDepth && !IsShadowView(a_view)) {
		++stats.blendedPasses;
		return false;
	}
	// Trees nearly always repeat. Many static meshes draw once, and a captured pass that ends up alone runs the
	// engine's setup twice for nothing, so a static mesh is captured only while it keeps repeating.
	if (!tree) {
		const auto key = MeshKey(data.rendererData, property->material);
		++scopeMeshCounts[key];
		const auto repeated = repeatedMeshes.find(key);
		if (repeated == repeatedMeshes.end() || frameIndex - repeated->second > kRepeatMemoryFrames) {
			++stats.staticUnrepeated;
			return false;
		}
	}

	CapturePass(a_view, a_pass, a_technique, a_alphaTest, a_renderFlags);
	return true;
}

void TreeInstancing::OnViewEnter(View a_view, std::uint32_t& a_depth)
{
	if (a_depth++ == 0) {
		renderThread = GetCurrentThreadId();
		++StatsOf(a_view).renders;
	}
}

void TreeInstancing::OnViewExit(std::uint32_t& a_depth)
{
	if (a_depth > 0) {
		--a_depth;
	}
}

void TreeInstancing::OnScopeEnter(View a_view, bool a_persistent)
{
	++StatsOf(a_view).scopes;
	// Persistent pass lists hold alpha-blended groups, which must draw over the opaque passes already captured
	if (a_persistent && !IsShadowView(a_view) && scopeDepth > 0 && !captured.empty()) {
		Flush();
	}
	if (scopeDepth++ == 0) {
		scopeView = a_view;
	}
	if (a_persistent) {
		++persistentDepth;
	}
}

void TreeInstancing::OnScopeExit(bool a_persistent)
{
	if (a_persistent && persistentDepth > 0) {
		--persistentDepth;
	}
	if (scopeDepth > 0 && --scopeDepth == 0) {
		RecordRepeatedMeshes();
		Flush();
	}
}

void TreeInstancing::RecordRepeatedMeshes()
{
	const auto minInstances = std::clamp(settings.MinInstances, 2u, kMinInstancesLimit);
	for (const auto& [key, count] : scopeMeshCounts) {
		if (count >= minInstances) {
			repeatedMeshes[key] = frameIndex;
		}
	}
	scopeMeshCounts.clear();
}

void TreeInstancing::CapturePass(View a_view, RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
{
	capture = {};
	capture.active = true;
	auto& pending = capture.pending;
	pending.pass = a_pass;
	pending.key.view = a_view;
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
	capture.intercepting = false;

	auto& stats = StatsOf(a_view);
	if (result.rejected) {
		++stats.rejectedPasses;
		return;  // it drew in place as a normal pass
	}
	++stats.treePasses;
	if (!result.geometrySet || !result.drawn) {
		// An inner hook dropped the pass before it drew, as it would have without this feature
		++stats.droppedPasses;
		return;
	}
	captured.push_back(result.pending);
}

void TreeInstancing::RejectCapture()
{
	// Not a pass the instanced shader covers: let it set up, commit and draw in place
	capture.rejected = true;
	capture.active = false;
}

void TreeInstancing::CaptureUtilityGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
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

	const auto view = capture.pending.key.view;
	auto& stats = StatsOf(view);
	const std::uint32_t required = view == View::Depth ? Bit(UtilityFlags::RenderDepth) : Bit(UtilityFlags::RenderShadowmap);
	std::uint32_t excluded = kUtilityRejectedBits;
	if (view == View::Depth) {
		excluded |= kShadowmapBits | Bit(UtilityFlags::AdditionalAlphaMask);
	} else {
		excluded |= Bit(UtilityFlags::RenderDepth);
		if (view != View::LightShadow) {
			excluded |= Bit(UtilityFlags::RenderShadowmapPb);
		}
	}

	bool batchable = true;
	if (!vertexShader || !boundVertexShader) {
		++stats.rejectedNoCustomShader;
		batchable = false;
	} else if (!(descriptor & required) || (descriptor & excluded)) {
		++stats.rejectedDescriptor;
		stats.lastRejectedDescriptor = descriptor;
		batchable = false;
	}
	if (!batchable) {
		RejectCapture();
		Hooks::BSUtilityShader_SetupGeometry::func(a_shader, a_pass, a_renderFlags);
		return;
	}

	// The engine writes per-geometry constants through the current shaders' group pointers. With no buffer at a level
	// it writes to the group's data pointer and binds nothing, the convention ShaderCache::CreateVertexShader uses for
	// unused levels, so pointing both groups at scratch keeps the values for this pass and leaves the GPU buffers alone.
	constexpr auto perGeometry = static_cast<std::size_t>(RE::BSGraphics::ConstantGroupLevel::PerGeometry);
	auto& vertexGroup = vertexShader->constantBuffers[perGeometry];
	const auto savedVertexGroup = vertexGroup;
	vertexGroup.buffer = nullptr;
	vertexGroup.data = vertexScratch.data();
	std::fill_n(vertexScratch.begin(), 64, 0.0f);

	RE::BSGraphics::ConstantGroup savedPixelGroup{};
	if (pixelShader) {
		auto& pixelGroup = pixelShader->constantBuffers[perGeometry];
		savedPixelGroup = pixelGroup;
		pixelGroup.buffer = nullptr;
		pixelGroup.data = pixelScratch.data();
		std::fill_n(pixelScratch.begin(), kUtilityPixelFloats, 0.0f);
	}

	Hooks::BSUtilityShader_SetupGeometry::func(a_shader, a_pass, a_renderFlags);

	auto& pending = capture.pending;
	vertexGroup = savedVertexGroup;
	if (pixelShader) {
		pixelShader->constantBuffers[perGeometry] = savedPixelGroup;
		pending.key.pixelConstants = HashBytes(pixelScratch.data(), kUtilityPixelFloats * sizeof(float));
	}

	// Rows: World (4), TreeParams (1)
	CopyConstant(pending.rows[0].data(), vertexScratch, vertexShader->constantTable[kUtilityWorldIndex], 16);
	CopyConstant(pending.rows[4].data(), vertexScratch, vertexShader->constantTable[kUtilityTreeParamsIndex], 4);

	pending.key.vertexDescriptor = descriptor;
	pending.key.pixelDescriptor = state->modifiedPixelDescriptor;
	pending.key.boundVertexShader = boundVertexShader;
	capture.geometrySet = true;
}

void TreeInstancing::CaptureLightingGeometry(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
{
	auto* state = globals::state;
	// As for Utility: the engine writes through its current shaders, CS's vertex shader is what draws
	auto* vertexShader = *globals::game::currentVertexShader;
	auto* boundVertexShader = state->customVertexShader;
	auto* pixelShader = *globals::game::currentPixelShader;
	const auto vertexDescriptor = state->modifiedVertexDescriptor;
	const auto pixelDescriptor = state->modifiedPixelDescriptor;

	constexpr auto perGeometry = static_cast<std::size_t>(RE::BSGraphics::ConstantGroupLevel::PerGeometry);
	auto* vertexBuffer = vertexShader ? reinterpret_cast<ID3D11Resource*>(vertexShader->constantBuffers[perGeometry].buffer) : nullptr;
	auto* pixelBuffer = pixelShader ? reinterpret_cast<ID3D11Resource*>(pixelShader->constantBuffers[perGeometry].buffer) : nullptr;

	auto& stats = StatsOf(View::World);
	constexpr auto reflections = static_cast<std::uint32_t>(State::ExtraShaderDescriptors::IsReflections);
	bool batchable = false;
	if (!vertexShader || !boundVertexShader) {
		++stats.rejectedNoCustomShader;
	} else if (!(pixelDescriptor & Bit(LightingFlags::Deferred)) || (pixelDescriptor & Bit(LightingFlags::Reflections)) ||
			   (state->permutationData.ExtraShaderDescriptor & reflections)) {
		++stats.rejectedForward;
	} else if (SIE::ShaderCache::GetLightingTechnique(vertexDescriptor) != SIE::ShaderCache::LightingShaderTechniques::TreeAnim ||
			   (vertexDescriptor & kLightingRejectedBits) || !vertexBuffer || !pixelBuffer) {
		++stats.rejectedDescriptor;
		stats.lastRejectedDescriptor = vertexDescriptor;
	} else {
		batchable = true;
	}
	if (!batchable) {
		RejectCapture();
		Hooks::BSLightingShader_SetupGeometry::func(a_shader, a_pass, a_renderFlags);
		return;
	}

	// The engine and the features inside its setup (Linear Lighting among them) write the per-geometry constants into
	// the mapped buffers, so while it runs those two buffers map to scratch and their unmaps are skipped: the values
	// are kept for this pass and the GPU buffers are left alone.
	capture.vertexBuffer = vertexBuffer;
	capture.pixelBuffer = pixelBuffer;
	capture.vertexFloats = BufferFloats(vertexBuffer, vertexScratch.size());
	capture.pixelFloats = BufferFloats(pixelBuffer, pixelScratch.size());
	std::fill_n(vertexScratch.begin(), capture.vertexFloats, 0.0f);
	std::fill_n(pixelScratch.begin(), capture.pixelFloats, 0.0f);
	capture.vertexMapped = false;
	capture.pixelMapped = false;
	capture.intercepting = true;

	Hooks::BSLightingShader_SetupGeometry::func(a_shader, a_pass, a_renderFlags);

	capture.intercepting = false;

	auto& pending = capture.pending;
	if (capture.vertexMapped) {
		// Rows: World (3), PreviousWorld (3), TreeParams (1), WindTimers (1), TextureProj (3)
		const auto& table = vertexShader->constantTable;
		CopyConstant(pending.rows[0].data(), vertexScratch, table[kLightingWorldIndex], 12);
		CopyConstant(pending.rows[3].data(), vertexScratch, table[kLightingPreviousWorldIndex], 12);
		CopyConstant(pending.rows[6].data(), vertexScratch, table[kLightingTreeParamsIndex], 4);
		CopyConstant(pending.rows[7].data(), vertexScratch, table[kLightingWindTimersIndex], 2);
		CopyConstant(pending.rows[8].data(), vertexScratch, table[kLightingTextureProjIndex], 12);
	} else {
		// The per-tree constants were not written where this feature looks: draw the pass as the game does
		pending.native = true;
	}
	pending.key.pixelConstants = capture.pixelMapped ? HashBytes(pixelScratch.data(), capture.pixelFloats * sizeof(float)) : 0;
	pending.key.vertexDescriptor = vertexDescriptor;
	pending.key.pixelDescriptor = pixelDescriptor;
	pending.key.boundVertexShader = boundVertexShader;
	capture.geometrySet = true;
}

bool TreeInstancing::OnMap(ID3D11Resource* a_resource, D3D11_MAPPED_SUBRESOURCE* a_mapped)
{
	if (!a_resource || !a_mapped) {
		return false;
	}
	if (a_resource == capture.vertexBuffer) {
		a_mapped->pData = vertexScratch.data();
		a_mapped->RowPitch = a_mapped->DepthPitch = capture.vertexFloats * sizeof(float);
		capture.vertexMapped = true;
		return true;
	}
	if (a_resource == capture.pixelBuffer) {
		a_mapped->pData = pixelScratch.data();
		a_mapped->RowPitch = a_mapped->DepthPitch = capture.pixelFloats * sizeof(float);
		capture.pixelMapped = true;
		return true;
	}
	return false;
}

bool TreeInstancing::OnUnmap(ID3D11Resource* a_resource) const
{
	return a_resource && ((a_resource == capture.vertexBuffer && capture.vertexMapped) || (a_resource == capture.pixelBuffer && capture.pixelMapped));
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
		auto& pending = capture.pending;
		if (capture.drawn) {
			// A second draw for one pass: keep holding it back and replay the whole pass as a normal draw
			pending.native = true;
			return true;
		}
		const auto& runtime = globals::game::shadowState->GetRuntimeData();
		auto& key = pending.key;
		key.indexCount = a_indexCount;
		key.startIndex = a_startIndexLocation;
		key.baseVertex = a_baseVertexLocation;
		key.alphaTestEnabled = runtime.alphaTestEnabled;
		key.alphaTestRef = runtime.alphaTestRef;
		key.cullMode = runtime.rasterStateCullMode;
		key.depthBiasMode = runtime.rasterStateDepthBiasMode;
		key.depthMode = static_cast<std::uint32_t>(runtime.depthStencilDepthMode);
		key.stencilMode = runtime.depthStencilStencilMode;
		key.stencilRef = runtime.stencilRef;
		key.alphaBlendMode = runtime.alphaBlendMode;
		key.topology = static_cast<std::uint32_t>(runtime.topology);
		key.vertexShader = runtime.currentVertexShader;
		key.pixelShader = runtime.currentPixelShader;
		key.vertexDesc = runtime.vertexDesc;
		for (std::size_t i = 0; i < kKeyedTextures; ++i) {
			key.textures[i] = runtime.PSTexture[i];
			key.samplerModes[i] = (runtime.PSTextureAddressMode[i].underlying() << 8) | runtime.PSTextureFilterMode[i].underlying();
		}
		key.permutation = globals::state->permutationData;
		winrt::com_ptr<ID3D11PixelShader> boundPixelShader;
		a_context->PSGetShader(boundPixelShader.put(), nullptr, nullptr);
		key.boundPixelShader = boundPixelShader.get();

		if (KindOf(key.view) == Kind::Lighting) {
			if (auto& lightLimitFix = globals::features::lightLimitFix; lightLimitFix.loaded) {
				const auto& strict = lightLimitFix.strictLightDataTemp;
				key.strictLights = strict.NumStrictLights;
				key.roomIndex = strict.RoomIndex;
				key.shadowBitMask = strict.ShadowBitMask;
				key.firstPerson = strict.FirstPerson;
				// Strict lights are a per-pass light list: such a pass draws as it is
				if (strict.NumStrictLights) {
					pending.native = true;
				}
			}
		}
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

	// The rows and the batch constants are bound for this draw alone. Tree Wind binds its wind buffer at VS b3 for
	// every Lighting and Utility draw and skips the call while its last binding stands, so the slots get back
	// exactly what they held.
	winrt::com_ptr<ID3D11ShaderResourceView> savedSRV;
	winrt::com_ptr<ID3D11Buffer> savedCB;
	a_context->VSGetShaderResources(kInstanceSlot, 1, savedSRV.put());
	a_context->VSGetConstantBuffers(kBatchSlot, 1, savedCB.put());
	batchCB->Update(BatchConstants{ replay.batch->firstRow });
	auto* srv = instanceBuffer->SRV();
	auto* cb = batchCB->CB();
	a_context->VSSetShaderResources(kInstanceSlot, 1, &srv);
	a_context->VSSetConstantBuffers(kBatchSlot, 1, &cb);
	a_context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(replay.vertexShader->shader), nullptr, 0);
	a_context->DrawIndexedInstanced(a_indexCount, static_cast<UINT>(replay.batch->passes.size()), a_startIndexLocation, a_baseVertexLocation, 0);
	a_context->VSSetShader(bound.get(), nullptr, 0);
	auto* restoredSRV = savedSRV.get();
	auto* restoredCB = savedCB.get();
	a_context->VSSetShaderResources(kInstanceSlot, 1, &restoredSRV);
	a_context->VSSetConstantBuffers(kBatchSlot, 1, &restoredCB);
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

void TreeInstancing::DrawPass(RE::BSRenderPass* a_pass, const BatchKey& a_key)
{
	// Terrain Blending sets this around the original draw only.
	constexpr auto noBlend = static_cast<uint32_t>(State::ExtraFeatureDescriptors::TerrainNoBlend);
	auto& descriptor = globals::state->permutationData.ExtraFeatureDescriptor;
	descriptor |= a_key.permutation.ExtraFeatureDescriptor & noBlend;
	Hooks::BSBatchRenderer_RenderPassImmediately::func(a_pass, a_key.technique, a_key.alphaTest, a_key.renderFlags);
	descriptor &= ~noBlend;
}

void TreeInstancing::ReplayNative(const CapturedPass& a_pass)
{
	ApplyEntryState(a_pass.key.entry);
	DrawPass(a_pass.pass, a_pass.key);
	++StatsOf(a_pass.key.view).nativePasses;
}

bool TreeInstancing::EnsureInstanceCapacity(std::uint32_t a_rows)
{
	if (instanceBuffer && a_rows <= instanceCapacity) {
		return true;
	}
	std::uint32_t capacity = std::max(instanceCapacity, 8192u);
	while (capacity < a_rows) {
		capacity *= 2;
	}
	try {
		auto buffer = std::make_unique<StructuredBuffer>(StructuredBufferDesc<Row>(capacity), capacity, "TreeInstancing::Instances");
		buffer->CreateSRV();
		instanceBuffer = std::move(buffer);
		instanceCapacity = capacity;
		return true;
	} catch (const std::exception& e) {
		logger::warn("[Tree Instancing] Could not create an instance buffer of {} rows: {}", capacity, e.what());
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

	// Group the passes. A pass marked native replays as it was.
	std::vector<std::uint32_t> natives;
	for (std::uint32_t i = 0; i < captured.size(); ++i) {
		const auto& pass = captured[i];
		if (pass.native) {
			natives.push_back(i);
			continue;
		}
		auto [it, inserted] = batchIndex.try_emplace(pass.key, static_cast<std::uint32_t>(batches.size()));
		if (inserted) {
			batches.push_back({ pass.key, pass.pass, {}, 0, 0 });
		}
		batches[it->second].passes.push_back(i);
	}

	// Pick the groups big enough to instance and whose instanced shader is ready
	auto* shaderCache = globals::shaderCache;
	const auto minInstances = std::clamp(settings.MinInstances, 2u, kMinInstancesLimit);
	std::vector<std::pair<const Batch*, RE::BSGraphics::VertexShader*>> instanced;
	std::array<bool, kKindCount> missingShader{};
	std::array<bool, kKindCount> shaderReady{};
	std::uint32_t totalRows = 0;
	std::uint32_t totalTrees = 0;
	for (auto& batch : batches) {
		if (batch.passes.size() < minInstances) {
			for (auto i : batch.passes) {
				natives.push_back(i);
			}
			continue;
		}
		const auto kind = KindOf(batch.key.view);
		const auto kindIndex = static_cast<std::size_t>(kind);
		const auto variantBit = kind == Kind::Lighting ? Bit(LightingFlags::TreeInstancing) : Bit(UtilityFlags::TreeInstancing);
		auto* vertexShader = shaderCache->GetVertexShader(*batch.key.shader, batch.key.vertexDescriptor | variantBit);
		if (!vertexShader || !vertexShader->shader) {
			missingShader[kindIndex] = true;
			++StatsOf(batch.key.view).shaderFallbacks;
			for (auto i : batch.passes) {
				natives.push_back(i);
			}
			continue;
		}
		shaderReady[kindIndex] = true;
		batch.rowsPerTree = kind == Kind::Lighting ? kLightingRows : kUtilityRows;
		batch.firstRow = totalRows;
		totalRows += static_cast<std::uint32_t>(batch.passes.size()) * batch.rowsPerTree;
		totalTrees += static_cast<std::uint32_t>(batch.passes.size());
		instanced.emplace_back(&batch, vertexShader);
	}

	// A shader that stays missing while nothing compiles failed: stop capturing for it rather than pay every frame
	for (std::size_t kind = 0; kind < kKindCount; ++kind) {
		if (missingShader[kind] && !shaderReady[kind] && !shaderCache->IsCompiling()) {
			if (++unavailableFlushes[kind] >= kUnavailableFlushLimit && !shaderUnavailable[kind]) {
				shaderUnavailable[kind] = true;
				logger::warn("[Tree Instancing] The instanced {} shader is unavailable, those passes draw as the game draws them",
					kind == static_cast<std::size_t>(Kind::Lighting) ? "Lighting" : "Utility");
			}
		} else if (shaderReady[kind]) {
			unavailableFlushes[kind] = 0;
		}
	}

	if (!instanced.empty() && !EnsureInstanceCapacity(totalRows)) {
		for (const auto& [batch, vertexShader] : instanced) {
			for (auto i : batch->passes) {
				natives.push_back(i);
			}
		}
		instanced.clear();
	}

	const auto savedState = ReadEntryState();

	if (!instanced.empty()) {
		instanceData.resize(totalRows);
		for (const auto& [batch, vertexShader] : instanced) {
			auto* out = instanceData.data() + batch->firstRow;
			for (auto i : batch->passes) {
				std::copy_n(captured[i].rows.begin(), batch->rowsPerTree, out);
				out += batch->rowsPerTree;
			}
		}
		instanceBuffer->UpdatePartial(instanceData.data(), instanceData.size() * sizeof(Row));
		frameStats.peakInstances = std::max(frameStats.peakInstances, totalTrees);

		for (const auto& [batch, vertexShader] : instanced) {
			ApplyEntryState(batch->key.entry);
			replay = { batch, vertexShader, false, false };
			DrawPass(batch->pass, batch->key);
			const Replay result = replay;
			replay = {};

			auto& stats = StatsOf(batch->key.view);
			if (result.drawn) {
				++stats.batches;
				stats.instances += static_cast<std::uint32_t>(batch->passes.size());
				continue;
			}
			// The representative pass drew as a normal pass, or not at all: draw the others the same way
			for (auto i : batch->passes) {
				if (result.drawnNative && captured[i].pass == batch->pass) {
					++stats.nativePasses;
					continue;
				}
				ReplayNative(captured[i]);
			}
		}
	}

	for (auto i : natives) {
		ReplayNative(captured[i]);
	}

	ApplyEntryState(savedState);
	clearCaptured();
}

void TreeInstancing::SetupResources()
{
	static bool contextHooksInstalled = false;

	try {
		batchCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<BatchConstants>(), "TreeInstancing::Batch");
	} catch (const std::exception& e) {
		logger::warn("[Tree Instancing] Could not create the batch constant buffer: {}", e.what());
		hooksInstalled = false;
		return;
	}

	if (!contextHooksInstalled && globals::d3d::context && hooksInstalled) {
		contextHooksInstalled = true;
		stl::detour_vfunc<12, Hooks::ID3D11DeviceContext_DrawIndexed>(globals::d3d::context);
		stl::detour_vfunc<14, Hooks::ID3D11DeviceContext_Map>(globals::d3d::context);
		stl::detour_vfunc<15, Hooks::ID3D11DeviceContext_Unmap>(globals::d3d::context);
		logger::info("[Tree Instancing] Installed draw and map hooks");
	}
	if (!contextHooksInstalled) {
		hooksInstalled = false;
	}
}

void TreeInstancing::Reset()
{
	lastStats = frameStats;
	frameStats = {};
	// A render that never returned (a load screen mid-frame) must not leave capture on
	cascadeDepth = 0;
	lightShadowDepth = 0;
	depthPassDepth = 0;
	worldDepth = 0;
	scopeDepth = 0;
	persistentDepth = 0;
	capture = {};
	replay = {};
	captured.clear();
	batches.clear();
	batchIndex.clear();
	scopeMeshCounts.clear();
	if (++frameIndex % kRepeatPruneInterval == 0) {
		std::erase_if(repeatedMeshes, [this](const auto& a_entry) { return frameIndex - a_entry.second > kRepeatMemoryFrames; });
	}
}

void TreeInstancing::ClearShaderCache()
{
	shaderUnavailable = {};
	unavailableFlushes = {};
}

void TreeInstancing::PostPostLoad()
{
	if (REL::Module::IsVR()) {
		logger::info("[Tree Instancing] Not supported on Skyrim VR");
		return;
	}

	stl::detour_thunk<Hooks::BSShadowLight_RenderMap>(REL::RelocationID(100820, 107604));
	stl::detour_thunk<Hooks::Main_RenderDepth>(REL::RelocationID(100421, 107139));
	stl::detour_thunk<Hooks::Main_RenderWorld>(REL::RelocationID(100424, 107142));
	stl::detour_thunk<Hooks::BSShaderAccumulator_RenderBatches>(REL::RelocationID(99963, 106609));
	stl::detour_thunk<Hooks::BSBatchRenderer_RenderBatches>(REL::RelocationID(100852, 107642));
	stl::detour_thunk<Hooks::BSShaderAccumulator_RenderPersistentPassList>(REL::RelocationID(100840, 107630));
	stl::detour_thunk<Hooks::BSBatchRenderer_RenderPassImmediately>(REL::RelocationID(100854, 107644));
	if (!Hooks::BSShadowLight_RenderMap::func.address() || !Hooks::Main_RenderDepth::func.address() || !Hooks::Main_RenderWorld::func.address() ||
		!Hooks::BSShaderAccumulator_RenderBatches::func.address() || !Hooks::BSBatchRenderer_RenderBatches::func.address() ||
		!Hooks::BSShaderAccumulator_RenderPersistentPassList::func.address() || !Hooks::BSBatchRenderer_RenderPassImmediately::func.address()) {
		logger::warn("[Tree Instancing] A render hook failed, trees draw as the game does");
		return;
	}
	stl::write_vfunc<0x6, Hooks::BSUtilityShader_SetupGeometry>(RE::VTABLE_BSUtilityShader[0]);
	stl::write_vfunc<0x6, Hooks::BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
	hooksInstalled = true;
	logger::info("[Tree Instancing] Installed render hooks");
}

void TreeInstancing::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enable"), &settings.Enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enabled_tooltip"), "Draws trees, and static objects in the shadow maps and depth prepass, that share a mesh with one instanced draw.\nEverything should look the same with it on or off."));
	}

	{
		Util::DisableGuard disabled(!settings.Enabled);
		ImGui::Checkbox(T(TKEY("shadows"), "Sun Shadows"), &settings.Shadows);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("shadows_tooltip"), "Batches in the sun shadow cascades."));
		}
		ImGui::Checkbox(T(TKEY("light_shadows"), "Light Shadows"), &settings.LightShadows);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("light_shadows_tooltip"), "Batches in the shadow maps of shadow-casting torches, fires and spotlights, indoors and out."));
		}
		ImGui::Checkbox(T(TKEY("depth_prepass"), "Depth Prepass"), &settings.DepthPrepass);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("depth_prepass_tooltip"), "Batches in the main depth prepass."));
		}
		ImGui::Checkbox(T(TKEY("main_pass"), "Main Pass"), &settings.MainPass);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("main_pass_tooltip"), "Batches trees in the main deferred pass, with their lighting, wind and motion vectors."));
		}
		ImGui::Checkbox(T(TKEY("static_objects"), "Static Objects"), &settings.StaticObjects);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("static_objects_tooltip"), "Also batches static objects that share a mesh, such as walls, rocks and clutter, in the shadow maps and the depth prepass.\nA mesh is batched only while it keeps repeating; terrain, distant LOD, decals and faces are left alone."));
		}

		int minInstances = static_cast<int>(settings.MinInstances);
		if (ImGui::SliderInt(T(TKEY("min_instances"), "Minimum Trees per Draw"), &minInstances, 2, static_cast<int>(kMinInstancesLimit))) {
			settings.MinInstances = static_cast<std::uint32_t>(minInstances);
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("min_instances_tooltip"), "Groups with fewer passes than this draw one at a time, as the game does."));
		}
	}

	if (!hooksInstalled) {
		ImGui::TextWrapped("%s", T(TKEY("unavailable"), "Unavailable: its render hooks could not be installed. Trees draw as the game does."));
	} else if (shaderUnavailable[static_cast<std::size_t>(Kind::Utility)] || shaderUnavailable[static_cast<std::size_t>(Kind::Lighting)]) {
		ImGui::TextWrapped("%s", T(TKEY("shader_unavailable"), "An instanced shader is unavailable. Trees it would draw are drawn as the game does."));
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
	if (ImGui::BeginTable("##TreeInstancingViews", 1 + static_cast<int>(kViewCount), ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
		ImGui::TableSetupColumn(T(TKEY("column_count"), "Count"));
		ImGui::TableSetupColumn(T(TKEY("column_shadows"), "Shadows"));
		ImGui::TableSetupColumn(T(TKEY("column_light_shadows"), "Lights"));
		ImGui::TableSetupColumn(T(TKEY("column_depth"), "Depth"));
		ImGui::TableSetupColumn(T(TKEY("column_main"), "Main"));
		ImGui::TableHeadersRow();

		const auto row = [&s](const char* a_label, auto&& a_value) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(a_label);
			for (std::size_t view = 0; view < kViewCount; ++view) {
				ImGui::TableSetColumnIndex(static_cast<int>(view) + 1);
				ImGui::Text("%u", static_cast<unsigned>(a_value(s.views[view])));  // i18n-ignore: a number
			}
		};
		row(T(TKEY("renders"), "Renders"), [](const ViewStats& v) { return v.renders; });
		row(T(TKEY("scopes"), "Render scopes"), [](const ViewStats& v) { return v.scopes; });
		row(T(TKEY("passes"), "Passes"), [](const ViewStats& v) { return v.passes; });
		row(T(TKEY("scoped_passes"), "In a render scope"), [](const ViewStats& v) { return v.scopedPasses; });
		row(T(TKEY("shader_passes"), "Drawn with the view's shader"), [](const ViewStats& v) { return v.shaderPasses; });
		row(T(TKEY("tree_flag_passes"), "With a tree shader property"), [](const ViewStats& v) { return v.treeFlagPasses; });
		row(T(TKEY("static_passes"), "Static objects"), [](const ViewStats& v) { return v.staticPasses; });
		row(T(TKEY("static_unrepeated"), "  mesh not repeating, left alone"), [](const ViewStats& v) { return v.staticUnrepeated; });
		row(T(TKEY("skinned_passes"), "Skinned, left alone"), [](const ViewStats& v) { return v.skinnedPasses; });
		row(T(TKEY("other_geometry_passes"), "Other geometry, left alone"), [](const ViewStats& v) { return v.otherGeometryPasses; });
		row(T(TKEY("blended_passes"), "Alpha blended, left alone"), [](const ViewStats& v) { return v.blendedPasses; });
		row(T(TKEY("rejected_passes"), "Shader setup not covered"), [](const ViewStats& v) { return v.rejectedPasses; });
		row(T(TKEY("rejected_no_shader"), "  no CS shader"), [](const ViewStats& v) { return v.rejectedNoCustomShader; });
		row(T(TKEY("rejected_forward"), "  drawn forward"), [](const ViewStats& v) { return v.rejectedForward; });
		row(T(TKEY("rejected_descriptor"), "  other shader variant"), [](const ViewStats& v) { return v.rejectedDescriptor; });
		row(T(TKEY("tree_passes"), "Passes captured"), [](const ViewStats& v) { return v.treePasses; });
		row(T(TKEY("batches"), "Instanced draws"), [](const ViewStats& v) { return v.batches; });
		row(T(TKEY("instances"), "Passes drawn instanced"), [](const ViewStats& v) { return v.instances; });
		row(T(TKEY("draws_saved"), "Draws saved"), [](const ViewStats& v) { return v.instances > v.batches ? v.instances - v.batches : 0u; });
		row(T(TKEY("native_passes"), "Captured passes drawn one at a time"), [](const ViewStats& v) { return v.nativePasses; });
		row(T(TKEY("dropped_passes"), "Skipped by another feature"), [](const ViewStats& v) { return v.droppedPasses; });
		row(T(TKEY("shader_fallbacks"), "Groups waiting for their shader"), [](const ViewStats& v) { return v.shaderFallbacks; });
		ImGui::EndTable();
	}

	ImGui::Text(T(TKEY("last_descriptors"), "Last uncovered variant: %08X / %08X / %08X"),
		s.views[0].lastRejectedDescriptor, s.views[1].lastRejectedDescriptor, s.views[2].lastRejectedDescriptor);
	ImGui::Text(T(TKEY("other_geometry_type"), "Last other geometry type: %u"), s.otherGeometryType);
	ImGui::Text(T(TKEY("flushes"), "Render scopes with captured passes: %u"), s.flushes);
	ImGui::Text(T(TKEY("peak_instances"), "Most trees in one upload: %u"), s.peakInstances);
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
