#include "ReverseZ.h"

#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <compare>
#include <cstring>
#include <map>
#include <shared_mutex>
#include <unordered_map>
#include <unordered_set>

#define I18N_KEY_PREFIX "feature.reverse_z."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ReverseZ::Settings,
	EnableReverseZ,
	NearPlane,
	ViewportBiasShift)

namespace
{
	constexpr RE::RENDER_TARGETS_DEPTHSTENCIL::RENDER_TARGET_DEPTHSTENCIL kReverseTargets[] = {
		RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN_COPY,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kDECAL_OCCLUSION,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY,
		RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_WATER_COPY,
	};

	std::shared_mutex g_viewMutex;
	std::unordered_map<ID3D11DepthStencilView*, bool> g_viewIsReverse;

	bool ProbeReverseView(ID3D11DepthStencilView* a_view)
	{
		winrt::com_ptr<ID3D11Resource> resource;
		a_view->GetResource(resource.put());
		if (!resource)
			return false;
		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), texture.put_void())))
			return false;
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		return desc.Format == DXGI_FORMAT_R32G8X24_TYPELESS;
	}

	template <class T>
	struct ReversedState
	{
		winrt::com_ptr<T> original;
		winrt::com_ptr<T> reversed;
	};

	std::mutex g_stateMutex;
	std::unordered_map<ID3D11DepthStencilState*, ReversedState<ID3D11DepthStencilState>> g_reversedStates;

	struct RasterStateKey
	{
		ID3D11RasterizerState* state;
		int depthBias;
		int slopeShift;

		auto operator<=>(const RasterStateKey&) const = default;
	};

	std::mutex g_rasterMutex;
	std::map<RasterStateKey, ReversedState<ID3D11RasterizerState>> g_reversedRasterStates;

	ID3D11DepthStencilState* g_requestedState = nullptr;
	ID3D11DepthStencilState* g_boundState = nullptr;
	UINT g_requestedStencilRef = 0;
	ID3D11RasterizerState* g_requestedRasterState = nullptr;
	ID3D11RasterizerState* g_boundRasterState = nullptr;
	int g_boundRasterBias = 0;
	bool g_reverseTargetBound = false;
	bool g_projectionReversed = false;

	D3D11_VIEWPORT g_requestedViewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	D3D11_VIEWPORT g_mappedViewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
	UINT g_requestedViewportCount = 0;
	float g_viewportBiasOffset = 0.0f;
	float g_viewportBaseMaxDepth = 1.0f;
	bool g_decalOffset = false;
	bool g_skinnedGeometry = false;

	/** Where the game's viewport depth offset is applied to the current draw. */
	enum class OffsetStage
	{
		kViewport,
		kRaster,
		kVertexShader,
	};
	OffsetStage g_offsetStage = OffsetStage::kViewport;

	constexpr float kMaxViewportBiasOffset = 1e-3f;
	constexpr float kWorldDepthRangeThreshold = 0.5f;
	constexpr float kRasterBiasUnitsPerDepth = 8388608.0f;
	constexpr uint32_t kFirstDecalBiasMode = 6;
	constexpr float kBlendedDecalOffset = 3e-5f;
	constexpr float kMaxDecalOffsetDistance = 2.0f;

	bool ShouldFlip()
	{
		return g_reverseTargetBound && g_projectionReversed;
	}

	/** Mirrors the techniques for which Utility.hlsl calls OffsetDecalDepth. */
	bool IsShadowMaskDescriptor(uint32_t a_descriptor)
	{
		using enum SIE::ShaderCache::UtilityShaderFlags;
		constexpr auto shadowMasks = static_cast<uint32_t>(RenderShadowmask) | static_cast<uint32_t>(RenderShadowmaskSpot) |
		                             static_cast<uint32_t>(RenderShadowmaskPb) | static_cast<uint32_t>(RenderShadowmaskDpb);
		return (a_descriptor & shadowMasks) != 0 && (a_descriptor & static_cast<uint32_t>(RenderDepth)) == 0;
	}

	D3D11_VIEWPORT CanonicalViewport(const D3D11_VIEWPORT& a_viewport)
	{
		D3D11_VIEWPORT canonical = a_viewport;
		if (a_viewport.MinDepth > 0.0f && a_viewport.MinDepth != a_viewport.MaxDepth) {
			canonical.MinDepth = 0.0f;
			canonical.MaxDepth = a_viewport.MaxDepth >= 1.0f ? 1.0f - a_viewport.MinDepth : a_viewport.MaxDepth;
		}
		return canonical;
	}

	bool SameViewport(const D3D11_VIEWPORT& a_left, const D3D11_VIEWPORT& a_right)
	{
		return a_left.TopLeftX == a_right.TopLeftX && a_left.TopLeftY == a_right.TopLeftY && a_left.Width == a_right.Width &&
		       a_left.Height == a_right.Height && a_left.MinDepth == a_right.MinDepth && a_left.MaxDepth == a_right.MaxDepth;
	}

	float GetViewportBiasOffset(const D3D11_VIEWPORT& a_viewport, float& a_baseMaxDepth)
	{
		a_baseMaxDepth = a_viewport.MaxDepth;

		auto* shadowState = globals::game::shadowState;
		if (!shadowState)
			return 0.0f;

		auto& runtimeData = shadowState->GetRuntimeData();
		if (runtimeData.rasterStateDepthBiasMode == 0 || a_viewport.MinDepth != 0.0f || a_viewport.MaxDepth != runtimeData.viewPort.maxDepth)
			return 0.0f;

		const float engineMaxDepth = runtimeData.cameraData.getEye().viewDepthRange.y;
		const float offset = engineMaxDepth - a_viewport.MaxDepth;
		if (!(offset > 0.0f && offset < kMaxViewportBiasOffset))
			return 0.0f;

		a_baseMaxDepth = engineMaxDepth;
		g_decalOffset = runtimeData.rasterStateDepthBiasMode >= kFirstDecalBiasMode;
		return offset;
	}

	D3D11_VIEWPORT MirrorViewportDepth(const D3D11_VIEWPORT& a_viewport, float a_baseMaxDepth)
	{
		D3D11_VIEWPORT mirrored = a_viewport;
		mirrored.MinDepth = 1.0f - a_baseMaxDepth;
		mirrored.MaxDepth = 1.0f - a_viewport.MinDepth;
		return mirrored;
	}

	D3D11_VIEWPORT MapViewport(UINT a_index, const D3D11_VIEWPORT& a_viewport)
	{
		if (!ShouldFlip())
			return a_viewport;
		if (a_index != 0 || g_viewportBiasOffset <= 0.0f)
			return MirrorViewportDepth(a_viewport, a_viewport.MaxDepth);
		if (g_offsetStage != OffsetStage::kViewport)
			return MirrorViewportDepth(a_viewport, g_viewportBaseMaxDepth);
		const float nearRatio = g_viewportBaseMaxDepth > kWorldDepthRangeThreshold ? globals::features::reverseZ.GetNearPlaneRatio() : 1.0f;
		return MirrorViewportDepth(a_viewport, a_viewport.MaxDepth + g_viewportBiasOffset * (1.0f - nearRatio));
	}

	int GetRasterBias()
	{
		if (!ShouldFlip() || g_offsetStage != OffsetStage::kRaster || g_viewportBiasOffset <= 0.0f)
			return 0;
		return std::max(1, static_cast<int>(std::lround(g_viewportBiasOffset * kRasterBiasUnitsPerDepth * globals::features::reverseZ.GetViewportBiasScale())));
	}

	DXGI_FORMAT ToFloatDepthFormat(DXGI_FORMAT a_format)
	{
		switch (a_format) {
		case DXGI_FORMAT_R24G8_TYPELESS:
			return DXGI_FORMAT_R32G8X24_TYPELESS;
		case DXGI_FORMAT_D24_UNORM_S8_UINT:
			return DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
		case DXGI_FORMAT_R24_UNORM_X8_TYPELESS:
			return DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		case DXGI_FORMAT_X24_TYPELESS_G8_UINT:
			return DXGI_FORMAT_X32_TYPELESS_G8X24_UINT;
		default:
			return a_format;
		}
	}

	D3D11_COMPARISON_FUNC FlipComparison(D3D11_COMPARISON_FUNC a_func)
	{
		switch (a_func) {
		case D3D11_COMPARISON_LESS:
			return D3D11_COMPARISON_GREATER;
		case D3D11_COMPARISON_LESS_EQUAL:
			return D3D11_COMPARISON_GREATER_EQUAL;
		case D3D11_COMPARISON_GREATER:
			return D3D11_COMPARISON_LESS;
		case D3D11_COMPARISON_GREATER_EQUAL:
			return D3D11_COMPARISON_LESS_EQUAL;
		default:
			return a_func;
		}
	}

	std::atomic<bool> g_reversalActive{ false };

	enum class ZAxis
	{
		kUnknown,
		kRow2,
		kCol2,
	};

	ZAxis DetectZAxis(const Matrix& a_proj)
	{
		if (std::abs(a_proj.m[3][3]) > 1e-4f)
			return ZAxis::kUnknown;
		const float colDeviation = std::abs(std::abs(a_proj.m[3][2]) - 1.0f);
		const float rowDeviation = std::abs(std::abs(a_proj.m[2][3]) - 1.0f);
		const bool col2 = colDeviation < 1e-3f;
		const bool row2 = rowDeviation < 1e-3f;
		if (row2 && (!col2 || rowDeviation <= colDeviation))
			return ZAxis::kRow2;
		if (col2)
			return ZAxis::kCol2;
		return ZAxis::kUnknown;
	}

	bool AlreadyReversed(const Matrix& a_proj, ZAxis a_axis)
	{
		const float perspective = a_axis == ZAxis::kCol2 ? a_proj.m[3][2] : a_proj.m[2][3];
		return a_proj.m[2][2] * perspective <= 0.0f;
	}

	void ReverseClipZ(Matrix& a_matrix, ZAxis a_axis)
	{
		if (a_axis == ZAxis::kCol2) {
			for (int col = 0; col < 4; ++col)
				a_matrix.m[2][col] = a_matrix.m[3][col] - a_matrix.m[2][col];
		} else {
			for (int row = 0; row < 4; ++row)
				a_matrix.m[row][2] = a_matrix.m[row][3] - a_matrix.m[row][2];
		}
	}

	void LogMatrix(const char* a_tag, const Matrix& a_proj, ZAxis a_axis)
	{
		logger::info("ReverseZ: {} z axis {}", a_tag,
			a_axis == ZAxis::kCol2 ? "m[2][*] (column-vector)" : a_axis == ZAxis::kRow2 ? "m[*][2] (row-vector)" :
																						  "UNKNOWN");
		for (int r = 0; r < 4; ++r)
			logger::info("ReverseZ: {} projMat[{}] = {:.6f} {:.6f} {:.6f} {:.6f}", a_tag, r,
				a_proj.m[r][0], a_proj.m[r][1], a_proj.m[r][2], a_proj.m[r][3]);
	}
}

std::pair<std::string, std::vector<std::string>> ReverseZ::GetFeatureSummary()
{
	return {
		T(TKEY("summary"),
			"Renders the scene with an inverted, floating-point depth buffer so that depth "
			"precision is spread evenly across the view distance instead of being concentrated "
			"near the camera. This removes most distant z-fighting on terrain, LOD and large "
			"meshes.\n\nThe main depth buffer is reallocated at a wider format, which costs "
			"additional video memory and depth bandwidth. Changing this setting requires a "
			"game restart."),
		{ T(TKEY("summary.1"), "Removes distant z-fighting and LOD flicker"),
			T(TKEY("summary.2"), "Uniform depth precision across the whole view distance"),
			T(TKEY("summary.3"), "Improves depth-based effects at long range"),
			T(TKEY("summary.4"), "Costs extra video memory and depth bandwidth") }
	};
}

void ReverseZ::LoadSettings(json& o_json)
{
	settings = o_json;
	settings.NearPlane = std::isfinite(settings.NearPlane) ? std::clamp(settings.NearPlane, 0.0f, 15.0f) : 0.0f;
	settings.ViewportBiasShift = std::clamp(settings.ViewportBiasShift, 0, 8);
}

namespace
{
	constexpr float kMinNearPlane = 2.0f;
}

float ReverseZ::GetViewportBiasScale() const
{
	return activeThisBoot && depthTargetsConverted ? std::ldexp(1.0f, -std::clamp(settings.ViewportBiasShift, 0, 8)) : 1.0f;
}

float ReverseZ::GetNearPlaneRatio() const
{
	if (!nearPlaneOverridden || !nearPlaneSetting || engineNearPlane <= 0.0f)
		return 1.0f;
	return std::clamp(nearPlaneSetting->GetFloat() / engineNearPlane, 0.0f, 1.0f);
}

void ReverseZ::ApplyNearPlane(const RE::NiCamera* a_camera)
{
	if (!activeThisBoot || !depthTargetsConverted || !a_camera || a_camera != RE::Main::WorldRootCamera())
		return;
	auto* camera = RE::Main::WorldRootCamera();
	auto* sceneGraph = RE::Main::WorldRootNode();
	if (!nearPlaneSetting) {
		auto* collection = globals::game::iniSettingCollection;
		nearPlaneSetting = collection ? collection->GetSetting("fNearDistance:Display") : nullptr;
	}
	if (!camera || !sceneGraph || !nearPlaneSetting)
		return;

	auto& cameraData = camera->GetRuntimeData2();
	const bool engineCustomNear = sceneGraph->GetRuntimeData().useCustomNear;
	if (settings.NearPlane > 0.0f) {
		if (!nearPlaneOverridden) {
			engineNearPlane = nearPlaneSetting->GetFloat();
			nearPlaneOverridden = true;
		}
		const float nearPlane = std::max(settings.NearPlane, std::max(cameraData.minNearPlaneDist, kMinNearPlane));
		if (cameraData.viewFrustum.fFar > 0.0f && cameraData.viewFrustum.fFar / nearPlane > cameraData.maxFarNearRatio)
			cameraData.maxFarNearRatio = cameraData.viewFrustum.fFar / nearPlane;
		nearPlaneSetting->data.f = nearPlane;
		if (!engineCustomNear && cameraData.viewFrustum.fNear != nearPlane)
			cameraData.viewFrustum.fNear = nearPlane;

		static float loggedNearPlane = 0.0f;
		static uint32_t mismatchFrames = 0;
		static bool mismatchLogged = false;
		if (loggedNearPlane != nearPlane) {
			loggedNearPlane = nearPlane;
			mismatchFrames = 0;
			logger::info("ReverseZ: near plane override {:.2f} (engine default {:.2f})", nearPlane, engineNearPlane);
		}
		const float* constantNear = globals::game::cameraNear;
		if (!engineCustomNear && constantNear && std::abs(*constantNear - nearPlane) > 0.01f) {
			if (++mismatchFrames > 120 && !mismatchLogged) {
				mismatchLogged = true;
				logger::warn("ReverseZ: CameraData near {:.2f} does not follow the near plane override {:.2f}; depth linearisation will be off", *constantNear, nearPlane);
			}
		} else {
			mismatchFrames = 0;
		}
	} else if (nearPlaneOverridden) {
		nearPlaneOverridden = false;
		nearPlaneSetting->data.f = engineNearPlane;
		if (!engineCustomNear && engineNearPlane > 0.0f)
			cameraData.viewFrustum.fNear = engineNearPlane;
	}
}

void ReverseZ::SaveSettings(json& o_json)
{
	o_json = settings;
}

void ReverseZ::RestoreDefaultSettings()
{
	settings = {};
}

std::span<const Util::Settings::RestartFieldInfo> ReverseZ::GetRestartRequiredFields() const
{
	static constexpr Util::Settings::RestartFieldInfo fields[] = {
		{ "EnableReverseZ", "Reverse Z-Buffer", offsetof(Settings, EnableReverseZ), sizeof(bool) },
	};
	return fields;
}

void ReverseZ::LatchBootState()
{
	if (bootLatched)
		return;
	bootLatched = true;
	activeThisBoot = loaded && settings.EnableReverseZ && !REL::Module::IsVR();
	logger::info("ReverseZ: {}", activeThisBoot ? "enabled" : "disabled");
}

bool ReverseZ::HasShaderDefine(RE::BSShader::Type)
{
	LatchBootState();
	return activeThisBoot;
}

void ReverseZ::DataLoaded()
{
	LatchBootState();
}

void ReverseZ::SetupDepthTargets()
{
	LatchBootState();
	if (!activeThisBoot)
		return;

	auto* renderer = globals::game::renderer;
	auto* device = globals::d3d::device;
	if (!renderer || !device)
		return;

	{
		std::unique_lock lock(g_viewMutex);
		g_viewIsReverse.clear();
	}

	convertedTargetMask = 0;
	size_t converted = 0;
	for (auto target : kReverseTargets) {
		if (target != RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN && !IsConvertedDepthTarget(static_cast<uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN)))
			break;
		auto& data = renderer->GetDepthStencilData().depthStencils[target];
		if (!data.texture) {
			logger::debug("ReverseZ: depth target {} is not allocated on this runtime", static_cast<int>(target));
			continue;
		}

		D3D11_TEXTURE2D_DESC texDesc{};
		REX::W32::AsReal(data.texture)->GetDesc(&texDesc);
		if (texDesc.Format != DXGI_FORMAT_R24G8_TYPELESS) {
			logger::warn("ReverseZ: depth target {} has format {}, not converting", static_cast<int>(target), static_cast<int>(texDesc.Format));
			continue;
		}

		texDesc.Format = ToFloatDepthFormat(texDesc.Format);

		winrt::com_ptr<ID3D11Texture2D> newTexture;
		if (FAILED(device->CreateTexture2D(&texDesc, nullptr, newTexture.put()))) {
			logger::error("ReverseZ: failed to allocate floating-point depth for target {}", static_cast<int>(target));
			continue;
		}
		Util::SetResourceName(newTexture.get(), "ReverseZ::Depth%d", static_cast<int>(target));

		bool viewsOk = true;
		std::vector<winrt::com_ptr<ID3D11DepthStencilView>> newViews(8);
		std::vector<winrt::com_ptr<ID3D11DepthStencilView>> newReadOnlyViews(8);
		winrt::com_ptr<ID3D11ShaderResourceView> newDepthSRV;
		winrt::com_ptr<ID3D11ShaderResourceView> newStencilSRV;

		for (size_t i = 0; i < 8 && viewsOk; ++i) {
			if (!data.views[i])
				continue;
			D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
			REX::W32::AsReal(data.views[i])->GetDesc(&desc);
			desc.Format = ToFloatDepthFormat(desc.Format);
			viewsOk = SUCCEEDED(device->CreateDepthStencilView(newTexture.get(), &desc, newViews[i].put()));
		}
		for (size_t i = 0; i < 8 && viewsOk; ++i) {
			if (!data.readOnlyViews[i])
				continue;
			D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
			REX::W32::AsReal(data.readOnlyViews[i])->GetDesc(&desc);
			desc.Format = ToFloatDepthFormat(desc.Format);
			viewsOk = SUCCEEDED(device->CreateDepthStencilView(newTexture.get(), &desc, newReadOnlyViews[i].put()));
		}
		if (viewsOk && data.depthSRV) {
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			REX::W32::AsReal(data.depthSRV)->GetDesc(&desc);
			desc.Format = ToFloatDepthFormat(desc.Format);
			viewsOk = SUCCEEDED(device->CreateShaderResourceView(newTexture.get(), &desc, newDepthSRV.put()));
		}
		if (viewsOk && data.stencilSRV) {
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			REX::W32::AsReal(data.stencilSRV)->GetDesc(&desc);
			desc.Format = ToFloatDepthFormat(desc.Format);
			viewsOk = SUCCEEDED(device->CreateShaderResourceView(newTexture.get(), &desc, newStencilSRV.put()));
		}

		if (!viewsOk) {
			logger::error("ReverseZ: failed to rebuild views for depth target {}; leaving it unconverted", static_cast<int>(target));
			continue;
		}

		for (size_t i = 0; i < 8; ++i) {
			if (data.views[i]) {
				data.views[i]->Release();
				data.views[i] = REX::W32::AsW32(newViews[i].detach());
				Util::SetResourceName(REX::W32::AsReal(data.views[i]), "ReverseZ::Depth%d DSV%zu", static_cast<int>(target), i);
			}
			if (data.readOnlyViews[i]) {
				data.readOnlyViews[i]->Release();
				data.readOnlyViews[i] = REX::W32::AsW32(newReadOnlyViews[i].detach());
				Util::SetResourceName(REX::W32::AsReal(data.readOnlyViews[i]), "ReverseZ::Depth%d RODSV%zu", static_cast<int>(target), i);
			}
		}
		if (data.depthSRV) {
			data.depthSRV->Release();
			data.depthSRV = REX::W32::AsW32(newDepthSRV.detach());
			Util::SetResourceName(REX::W32::AsReal(data.depthSRV), "ReverseZ::Depth%d SRV", static_cast<int>(target));
		}
		if (data.stencilSRV) {
			data.stencilSRV->Release();
			data.stencilSRV = REX::W32::AsW32(newStencilSRV.detach());
			Util::SetResourceName(REX::W32::AsReal(data.stencilSRV), "ReverseZ::Depth%d StencilSRV", static_cast<int>(target));
		}
		data.texture->Release();
		data.texture = REX::W32::AsW32(newTexture.detach());

		convertedTargetMask |= 1u << static_cast<uint32_t>(target);
		++converted;
	}

	depthTargetsConverted = converted > 0;
	if (!depthTargetsConverted) {
		conversionFailed = true;
		activeThisBoot = false;
		logger::error("ReverseZ: the main depth buffer could not be converted, falling back to the game's standard depth");
		return;
	}
	logger::info("ReverseZ: converted {} depth targets to D32_FLOAT_S8X24_UINT", converted);
	InstallRuntimeHooks();
}

bool ReverseZ::IsReverseDepthView(ID3D11DepthStencilView* a_view) const
{
	if (!a_view || !g_reversalActive.load(std::memory_order_relaxed))
		return false;
	{
		std::shared_lock lock(g_viewMutex);
		if (auto it = g_viewIsReverse.find(a_view); it != g_viewIsReverse.end())
			return it->second;
	}
	const bool reverse = ProbeReverseView(a_view);
	std::unique_lock lock(g_viewMutex);
	g_viewIsReverse.insert_or_assign(a_view, reverse);
	return reverse;
}

bool ReverseZ::GetRequestedRasterization(ID3D11RasterizerState*& a_state, D3D11_VIEWPORT* a_viewports, UINT& a_count) const
{
	if (!runtimeHooksInstalled || g_requestedViewportCount == 0)
		return false;
	a_state = g_requestedRasterState;
	a_count = std::min(a_count, g_requestedViewportCount);
	std::memcpy(a_viewports, g_requestedViewports, sizeof(D3D11_VIEWPORT) * a_count);
	return true;
}

ID3D11DepthStencilView* ReverseZ::ResolveCubemapFaceDepthView(ID3D11RenderTargetView* a_renderTarget, ID3D11DepthStencilView* a_depthView) const
{
	if (!a_renderTarget || !a_depthView || !IsReverseDepthView(a_depthView))
		return a_depthView;
	auto* renderer = globals::game::renderer;
	if (!renderer)
		return a_depthView;
	const auto& cubemap = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	for (auto* faceView : cubemap.cubeSideRTV) {
		if (REX::W32::AsReal(faceView) == a_renderTarget) {
			auto* cubemapDepth = REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kCUBEMAP_REFLECTIONS].views[0]);
			return cubemapDepth ? cubemapDepth : a_depthView;
		}
	}
	return a_depthView;
}

ID3D11RasterizerState* ReverseZ::GetReversedRasterizerState(ID3D11RasterizerState* a_state, int a_depthBias)
{
	if (!a_state)
		return nullptr;

	const RasterStateKey key{ a_state, a_depthBias, a_depthBias != 0 ? std::clamp(settings.ViewportBiasShift, 0, 8) : 0 };

	std::scoped_lock lock(g_rasterMutex);
	if (auto it = g_reversedRasterStates.find(key); it != g_reversedRasterStates.end())
		return it->second.reversed ? it->second.reversed.get() : a_state;

	auto& entry = g_reversedRasterStates[key];
	entry.original.copy_from(a_state);

	D3D11_RASTERIZER_DESC desc{};
	a_state->GetDesc(&desc);
	if (a_depthBias == 0 && desc.DepthBias == 0 && desc.SlopeScaledDepthBias == 0.0f && desc.DepthBiasClamp == 0.0f)
		return a_state;
	desc.DepthBias = a_depthBias - desc.DepthBias;
	desc.SlopeScaledDepthBias = -std::ldexp(desc.SlopeScaledDepthBias, -key.slopeShift);
	desc.DepthBiasClamp = -desc.DepthBiasClamp;

	if (FAILED(globals::d3d::device->CreateRasterizerState(&desc, entry.reversed.put()))) {
		entry.reversed = nullptr;
		return a_state;
	}
	Util::SetResourceName(entry.reversed.get(), "ReverseZ::RasterizerState");
	return entry.reversed.get();
}

ID3D11DepthStencilState* ReverseZ::GetReversedState(ID3D11DepthStencilState* a_state)
{
	if (!a_state)
		return nullptr;

	std::scoped_lock lock(g_stateMutex);
	if (auto it = g_reversedStates.find(a_state); it != g_reversedStates.end())
		return it->second.reversed ? it->second.reversed.get() : a_state;

	auto& entry = g_reversedStates[a_state];
	entry.original.copy_from(a_state);

	D3D11_DEPTH_STENCIL_DESC desc{};
	a_state->GetDesc(&desc);
	desc.DepthFunc = FlipComparison(desc.DepthFunc);

	if (FAILED(globals::d3d::device->CreateDepthStencilState(&desc, entry.reversed.put()))) {
		entry.reversed = nullptr;
		return a_state;
	}
	Util::SetResourceName(entry.reversed.get(), "ReverseZ::DepthStencilState");
	return entry.reversed.get();
}

void ReverseZ::ApplyReverseProjection(void* a_cameraStateEntry, const RE::NiCamera* a_camera)
{
	if (!activeThisBoot || !a_cameraStateEntry || !a_camera || !IsConvertedDepthTarget(static_cast<uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN)))
		return;

	constexpr std::ptrdiff_t kViewDataOffset = 0x10;
	auto& viewData = *reinterpret_cast<RE::BSGraphics::ViewData*>(static_cast<std::byte*>(a_cameraStateEntry) + kViewDataOffset);

	const auto axis = DetectZAxis(viewData.projMat);
	const bool cameraMatched = a_camera == RE::Main::WorldRootCamera();

	if (!cameraMatched || axis == ZAxis::kUnknown || AlreadyReversed(viewData.projMat, axis))
		return;

	const bool first = !g_reversalActive.exchange(true);
	if (first) {
		LogMatrix("before", viewData.projMat, axis);
		if (axis == ZAxis::kRow2) {
			const float m22 = viewData.projMat.m[2][2];
			const float m32 = viewData.projMat.m[3][2];
			const auto cam = Util::GetCameraData();
			logger::info("ReverseZ: matrix near/far = {:.3f}/{:.3f}, CameraData near/far = {:.3f}/{:.3f}",
				-m32 / m22, -m32 / (m22 - 1.0f), cam.y, cam.x);
		}
	}

	ReverseClipZ(viewData.projMat, axis);
	ReverseClipZ(viewData.projMatrixUnjittered, axis);
	ReverseClipZ(viewData.viewProjMat, axis);
	ReverseClipZ(viewData.viewProjMatrixUnjittered, axis);

	if (first)
		LogMatrix("after", viewData.projMat, axis);
}

bool ReverseZ::IsConvertedDepthTarget(uint32_t a_target) const
{
	return a_target < 32 && ((convertedTargetMask >> a_target) & 1u) != 0;
}

bool ReverseZ::ExpectPublishedReversal(const RE::NiCamera* a_camera, bool a_renderingCubemap) const
{
	if (!activeThisBoot || !a_camera || !g_reversalActive.load(std::memory_order_relaxed))
		return false;
	if (a_camera == RE::Main::WorldRootCamera())
		return IsConvertedDepthTarget(static_cast<uint32_t>(RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN));
	if (a_renderingCubemap)
		return false;
	auto* shadowState = globals::game::shadowState;
	if (!shadowState || !IsConvertedDepthTarget(shadowState->GetRuntimeData().depthStencil))
		return false;
	return !a_camera->GetRuntimeData2().viewFrustum.bOrtho;
}

void ReverseZ::ClearSkyDepthBias()
{
	if (!g_projectionReversed)
		return;
	auto& runtimeData = globals::game::shadowState->GetRuntimeData();
	if (runtimeData.rasterStateDepthBiasMode == 0)
		return;
	runtimeData.rasterStateDepthBiasMode = 0;
	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RASTER_DEPTH_BIAS);
}

void ReverseZ::ReversePublishedProjection()
{
	if (!activeThisBoot || !g_reversalActive.load(std::memory_order_relaxed))
		return;

	auto* shadowState = globals::game::shadowState;
	if (!shadowState)
		return;

	auto& runtimeData = shadowState->GetRuntimeData();
	if (!IsConvertedDepthTarget(runtimeData.depthStencil))
		return;

	auto& viewData = *reinterpret_cast<RE::BSGraphics::ViewData*>(&runtimeData.cameraData);
	const auto axis = DetectZAxis(viewData.projMat);
	if (axis == ZAxis::kUnknown || AlreadyReversed(viewData.projMat, axis))
		return;

	static bool logged = false;
	if (!logged) {
		logged = true;
		logger::info("ReverseZ: reversing a non-world camera published for depth target {}", runtimeData.depthStencil);
		LogMatrix("published before", viewData.projMat, axis);
	}

	ReverseClipZ(viewData.projMat, axis);
	ReverseClipZ(viewData.projMatrixUnjittered, axis);
	ReverseClipZ(viewData.viewProjMat, axis);
	ReverseClipZ(viewData.viewProjMatrixUnjittered, axis);
}

namespace
{
	void ReverseUploadedProjection(Matrix& a_matrix)
	{
		for (int col = 0; col < 4; ++col)
			a_matrix.m[2][col] = a_matrix.m[3][col] - a_matrix.m[2][col];
	}

	void ReverseUploadedInverse(Matrix& a_matrix)
	{
		for (int row = 0; row < 4; ++row) {
			const float z = a_matrix.m[row][2];
			a_matrix.m[row][2] = -z;
			a_matrix.m[row][3] += z;
		}
	}
}

bool ReverseZ::IsReversedUploadedProjection(const Matrix& a_projection)
{
	const bool perspective = std::abs(a_projection.m[3][3]) < 1e-4f && std::abs(std::abs(a_projection.m[3][2]) - 1.0f) < 1e-3f;
	return perspective && a_projection.m[2][2] * a_projection.m[3][2] < 0.0f;
}

void ReverseZ::FlipUploadedProjection(Matrix& a_matrix)
{
	ReverseUploadedProjection(a_matrix);
}

void ReverseZ::FlipUploadedInverse(Matrix& a_matrix)
{
	ReverseUploadedInverse(a_matrix);
}

bool ReverseZ::FixupMappedFrameBuffer(globals::FrameBuffer& a_frameBuffer)
{
	if (!activeThisBoot || !g_reversalActive.load(std::memory_order_relaxed) || !g_projectionReversed)
		return false;

	const auto& proj = a_frameBuffer.CameraProj;
	const bool perspective = std::abs(proj.m[3][3]) < 1e-4f && std::abs(std::abs(proj.m[3][2]) - 1.0f) < 1e-3f;
	if (!perspective || proj.m[2][2] * proj.m[3][2] < 0.0f)
		return false;

	static bool logged = false;
	if (!logged) {
		logged = true;
		logger::info("ReverseZ: reversing an uploaded standard projection (near {:.3f}) for a reversed pass", -proj.m[2][3] / proj.m[2][2]);
	}

	ReverseUploadedProjection(a_frameBuffer.CameraProj);
	ReverseUploadedProjection(a_frameBuffer.CameraViewProj);
	ReverseUploadedProjection(a_frameBuffer.CameraViewProjUnjittered);
	ReverseUploadedProjection(a_frameBuffer.CameraProjUnjittered);
	ReverseUploadedInverse(a_frameBuffer.CameraProjUnjitteredInverse);
	ReverseUploadedInverse(a_frameBuffer.CameraViewProjInverse);
	ReverseUploadedInverse(a_frameBuffer.CameraProjInverse);
	return true;
}

void ReverseZ::TracePublishedCamera(const RE::NiCamera* a_camera)
{
	static std::unordered_set<uint64_t> seen;
	constexpr size_t kMaxTraced = 64;
	if (!activeThisBoot || seen.size() >= kMaxTraced)
		return;

	auto* shadowState = globals::game::shadowState;
	if (!shadowState)
		return;

	auto& runtimeData = shadowState->GetRuntimeData();
	const auto& viewData = *reinterpret_cast<const RE::BSGraphics::ViewData*>(&runtimeData.cameraData);
	const auto axis = DetectZAxis(viewData.projMat);
	const char* convention = axis == ZAxis::kUnknown ? "orthographic" : AlreadyReversed(viewData.projMat, axis) ? "reversed" :
	                                                                                                              "standard";

	const uint64_t key = reinterpret_cast<uint64_t>(a_camera) ^ (static_cast<uint64_t>(runtimeData.depthStencil & 0xFF) << 56) ^ (static_cast<uint64_t>(axis) << 48);
	if (!seen.insert(key).second)
		return;

	logger::info("ReverseZ: camera {}{} publishes {} projection with depth target {}{}",
		static_cast<const void*>(a_camera),
		a_camera == RE::Main::WorldRootCamera() ? " (world root)" : "",
		convention,
		static_cast<int32_t>(runtimeData.depthStencil),
		IsConvertedDepthTarget(runtimeData.depthStencil) ? " (float)" : "");
}

namespace
{
	struct BSGraphics_State_BuildCameraStateData
	{
		static void thunk(RE::BSGraphics::State* a_state, void* a_entry, RE::NiCamera* a_camera, char a_jitter)
		{
			func(a_state, a_entry, a_camera, a_jitter);
			globals::features::reverseZ.ApplyReverseProjection(a_entry, a_camera);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_OMSetDepthStencilState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11DepthStencilState* pDepthStencilState, UINT StencilRef)
		{
			if (This == globals::d3d::context) {
				g_requestedState = pDepthStencilState;
				g_requestedStencilRef = StencilRef;
				g_boundState = ShouldFlip() ? globals::features::reverseZ.GetReversedState(pDepthStencilState) : pDepthStencilState;
				func(This, g_boundState, StencilRef);
				return;
			}
			func(This, pDepthStencilState, StencilRef);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void BindRasterState(ID3D11DeviceContext* This);

	struct ID3D11DeviceContext_RSSetState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11RasterizerState* pRasterizerState)
		{
			if (This == globals::d3d::context) {
				g_requestedRasterState = pRasterizerState;
				BindRasterState(This);
				return;
			}
			func(This, pRasterizerState);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void BindRasterState(ID3D11DeviceContext* This)
	{
		g_boundRasterBias = GetRasterBias();
		g_boundRasterState = ShouldFlip() ? globals::features::reverseZ.GetReversedRasterizerState(g_requestedRasterState, g_boundRasterBias) : g_requestedRasterState;
		ID3D11DeviceContext_RSSetState::func(This, g_boundRasterState);
	}

	struct ID3D11DeviceContext_RSSetViewports
	{
		static void thunk(ID3D11DeviceContext* This, UINT NumViewports, const D3D11_VIEWPORT* pViewports)
		{
			if (This != globals::d3d::context || !pViewports || NumViewports == 0 || NumViewports > D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE) {
				func(This, NumViewports, pViewports);
				return;
			}
			D3D11_VIEWPORT requested[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
			D3D11_VIEWPORT mapped[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE];
			for (UINT i = 0; i < NumViewports; ++i)
				requested[i] = CanonicalViewport(pViewports[i]);
			g_viewportBiasOffset = GetViewportBiasOffset(requested[0], g_viewportBaseMaxDepth);
			for (UINT i = 0; i < NumViewports; ++i)
				mapped[i] = MapViewport(i, requested[i]);
			std::memcpy(g_requestedViewports, requested, sizeof(D3D11_VIEWPORT) * NumViewports);
			std::memcpy(g_mappedViewports, mapped, sizeof(D3D11_VIEWPORT) * NumViewports);
			g_requestedViewportCount = NumViewports;
			func(This, NumViewports, mapped);
			if (g_requestedRasterState && GetRasterBias() != g_boundRasterBias)
				BindRasterState(This);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	void ReapplyMappedStates(ID3D11DeviceContext* This)
	{
		const bool flip = ShouldFlip();
		if (g_requestedState) {
			g_boundState = flip ? globals::features::reverseZ.GetReversedState(g_requestedState) : g_requestedState;
			ID3D11DeviceContext_OMSetDepthStencilState::func(This, g_boundState, g_requestedStencilRef);
		}
		if (g_requestedRasterState)
			BindRasterState(This);
		if (g_requestedViewportCount > 0) {
			for (UINT i = 0; i < g_requestedViewportCount; ++i)
				g_mappedViewports[i] = MapViewport(i, g_requestedViewports[i]);
			ID3D11DeviceContext_RSSetViewports::func(This, g_requestedViewportCount, g_mappedViewports);
		}
	}

	void UpdateBoundDepthTarget(ID3D11DeviceContext* This, ID3D11DepthStencilView* pDepthStencilView)
	{
		if (This != globals::d3d::context)
			return;
		const bool reverseBound = globals::features::reverseZ.IsReverseDepthView(pDepthStencilView);
		if (reverseBound == g_reverseTargetBound)
			return;
		g_reverseTargetBound = reverseBound;
		ReapplyMappedStates(This);
	}

	bool PublishedProjectionIsReversed()
	{
		auto* shadowState = globals::game::shadowState;
		if (!shadowState)
			return false;
		const auto& proj = shadowState->GetRuntimeData().cameraData.getEye().projMat;
		const auto axis = DetectZAxis(proj);
		return axis != ZAxis::kUnknown && AlreadyReversed(proj, axis);
	}

	void SetProjectionReversed(bool a_reversed)
	{
		if (a_reversed == g_projectionReversed)
			return;
		g_projectionReversed = a_reversed;
		if (auto* context = globals::d3d::context)
			ReapplyMappedStates(context);
	}

	struct BSGraphics_State_SetCameraData
	{
		static void thunk(RE::BSGraphics::State* a_state, const RE::NiCamera* a_camera, std::uint32_t a_flags)
		{
			const bool renderingCubemap = globals::state && (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections)) != 0;
			if (!renderingCubemap)
				globals::features::reverseZ.ApplyNearPlane(a_camera);
			SetProjectionReversed(globals::features::reverseZ.ExpectPublishedReversal(a_camera, renderingCubemap));
			func(a_state, a_camera, a_flags);
			if (!renderingCubemap)
				globals::features::reverseZ.ReversePublishedProjection();
			globals::features::reverseZ.TracePublishedCamera(a_camera);
			SetProjectionReversed(g_reversalActive.load(std::memory_order_relaxed) && PublishedProjectionIsReversed());
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_ClearDepthStencilView
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11DepthStencilView* pDepthStencilView, UINT ClearFlags, FLOAT Depth, UINT8 Stencil)
		{
			if (This == globals::d3d::context && g_projectionReversed && globals::features::reverseZ.IsReverseDepthView(pDepthStencilView))
				Depth = 1.0f - Depth;
			func(This, pDepthStencilView, ClearFlags, Depth, Stencil);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	ID3D11RenderTargetView* g_lastClearedCubeFace = nullptr;

	ID3D11DepthStencilView* ResolveFaceDepth(ID3D11DeviceContext* This, ID3D11RenderTargetView* a_renderTarget, ID3D11DepthStencilView* a_depthView)
	{
		auto* resolved = globals::features::reverseZ.ResolveCubemapFaceDepthView(a_renderTarget, a_depthView);
		if (resolved == a_depthView) {
			if (a_renderTarget)
				g_lastClearedCubeFace = nullptr;
			return a_depthView;
		}
		if (a_renderTarget != g_lastClearedCubeFace) {
			g_lastClearedCubeFace = a_renderTarget;
			ID3D11DeviceContext_ClearDepthStencilView::func(This, resolved, D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
		}
		return resolved;
	}

	struct ID3D11DeviceContext_OMSetRenderTargets
	{
		static void thunk(ID3D11DeviceContext* This, UINT NumViews, ID3D11RenderTargetView* const* ppRenderTargetViews, ID3D11DepthStencilView* pDepthStencilView)
		{
			if (This == globals::d3d::context && NumViews > 0 && ppRenderTargetViews)
				pDepthStencilView = ResolveFaceDepth(This, ppRenderTargetViews[0], pDepthStencilView);
			func(This, NumViews, ppRenderTargetViews, pDepthStencilView);
			UpdateBoundDepthTarget(This, pDepthStencilView);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews
	{
		static void thunk(ID3D11DeviceContext* This, UINT NumRTVs, ID3D11RenderTargetView* const* ppRenderTargetViews, ID3D11DepthStencilView* pDepthStencilView, UINT UAVStartSlot, UINT NumUAVs, ID3D11UnorderedAccessView* const* ppUnorderedAccessViews, const UINT* pUAVInitialCounts)
		{
			if (This == globals::d3d::context && NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL && NumRTVs > 0 && ppRenderTargetViews)
				pDepthStencilView = ResolveFaceDepth(This, ppRenderTargetViews[0], pDepthStencilView);
			func(This, NumRTVs, ppRenderTargetViews, pDepthStencilView, UAVStartSlot, NumUAVs, ppUnorderedAccessViews, pUAVInitialCounts);
			if (NumRTVs != D3D11_KEEP_RENDER_TARGETS_AND_DEPTH_STENCIL)
				UpdateBoundDepthTarget(This, pDepthStencilView);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_OMGetDepthStencilState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11DepthStencilState** ppDepthStencilState, UINT* pStencilRef)
		{
			func(This, ppDepthStencilState, pStencilRef);
			if (This != globals::d3d::context || !ppDepthStencilState || !*ppDepthStencilState)
				return;
			if (*ppDepthStencilState != g_boundState || !g_requestedState || g_requestedState == g_boundState)
				return;
			g_requestedState->AddRef();
			(*ppDepthStencilState)->Release();
			*ppDepthStencilState = g_requestedState;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_RSGetState
	{
		static void thunk(ID3D11DeviceContext* This, ID3D11RasterizerState** ppRasterizerState)
		{
			func(This, ppRasterizerState);
			if (This != globals::d3d::context || !ppRasterizerState || !*ppRasterizerState)
				return;
			if (*ppRasterizerState != g_boundRasterState || !g_requestedRasterState || g_requestedRasterState == g_boundRasterState)
				return;
			g_requestedRasterState->AddRef();
			(*ppRasterizerState)->Release();
			*ppRasterizerState = g_requestedRasterState;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_RSGetViewports
	{
		static void thunk(ID3D11DeviceContext* This, UINT* pNumViewports, D3D11_VIEWPORT* pViewports)
		{
			func(This, pNumViewports, pViewports);
			if (This != globals::d3d::context || !pNumViewports || !pViewports)
				return;
			const UINT count = std::min<UINT>(*pNumViewports, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE);
			for (UINT i = 0; i < count; ++i)
				pViewports[i] = i < g_requestedViewportCount && SameViewport(pViewports[i], g_mappedViewports[i]) ? g_requestedViewports[i] : CanonicalViewport(pViewports[i]);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

}

void ReverseZ::SetSkinnedGeometry(bool a_skinned)
{
	g_skinnedGeometry = a_skinned;
}

void ReverseZ::UpdateDecalOffset()
{
	auto* state = globals::state;
	auto& permutation = state->permutationData;
	permutation.DecalDepthOffset = 0.0f;
	permutation.DecalDepthLimit = 0.0f;
	if (g_viewportBiasOffset <= 0.0f || !ShouldFlip())
		return;

	auto stage = g_skinnedGeometry ? OffsetStage::kRaster : OffsetStage::kViewport;
	if (!g_skinnedGeometry && g_decalOffset && g_viewportBaseMaxDepth > kWorldDepthRangeThreshold && state->currentShader && state->customVertexShader) {
		const auto type = state->currentShader->shaderType.get();
		if (type == RE::BSShader::Type::Lighting || (type == RE::BSShader::Type::Utility && IsShadowMaskDescriptor(state->modifiedVertexDescriptor)))
			stage = OffsetStage::kVertexShader;
	}

	auto* context = globals::d3d::context;
	if (stage != g_offsetStage) {
		g_offsetStage = stage;
		g_mappedViewports[0] = MapViewport(0, g_requestedViewports[0]);
		ID3D11DeviceContext_RSSetViewports::func(context, g_requestedViewportCount, g_mappedViewports);
		if (g_requestedRasterState && GetRasterBias() != g_boundRasterBias)
			BindRasterState(context);
	}
	if (stage != OffsetStage::kVertexShader)
		return;

	permutation.DecalDepthOffset = g_viewportBiasOffset * GetNearPlaneRatio();
	permutation.DecalDepthLimit = kMaxDecalOffsetDistance * *globals::game::cameraNear * g_viewportBiasOffset / kBlendedDecalOffset;
	auto* permutationBuffer = state->permutationCB->CB();
	context->VSSetConstantBuffers(4, 1, &permutationBuffer);
}

void ReverseZ::InstallRuntimeHooks()
{
	if (runtimeHooksInstalled || !activeThisBoot)
		return;
	auto* context = globals::d3d::context;
	if (!context)
		return;
	runtimeHooksInstalled = true;

	stl::detour_vfunc<33, ID3D11DeviceContext_OMSetRenderTargets>(context);
	stl::detour_vfunc<34, ID3D11DeviceContext_OMSetRenderTargetsAndUnorderedAccessViews>(context);
	stl::detour_vfunc<36, ID3D11DeviceContext_OMSetDepthStencilState>(context);
	stl::detour_vfunc<43, ID3D11DeviceContext_RSSetState>(context);
	stl::detour_vfunc<44, ID3D11DeviceContext_RSSetViewports>(context);
	stl::detour_vfunc<53, ID3D11DeviceContext_ClearDepthStencilView>(context);
	stl::detour_vfunc<92, ID3D11DeviceContext_OMGetDepthStencilState>(context);
	stl::detour_vfunc<94, ID3D11DeviceContext_RSGetState>(context);
	stl::detour_vfunc<95, ID3D11DeviceContext_RSGetViewports>(context);

	logger::info("ReverseZ: installed depth-state, depth-clear and state read-back hooks");
}

void ReverseZ::PostPostLoad()
{
	LatchBootState();
	if (!activeThisBoot)
		return;
	stl::detour_thunk<BSGraphics_State_BuildCameraStateData>(REL::RelocationID(75711, 77520));
	stl::detour_thunk<BSGraphics_State_SetCameraData>(REL::RelocationID(75694, 77503));
	logger::info("ReverseZ: installed camera state build and publish hooks");
}

void ReverseZ::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enable Reverse Z-Buffer"), &settings.EnableReverseZ);
	Util::HelpMarker(T(TKEY("enabled_tooltip"),
		"Inverts the depth range so precision is spread evenly over the view distance.\n"
		"Requires a game restart."));

	if (!conversionFailed && settings.EnableReverseZ != activeThisBoot)
		ImGui::TextColored(ImVec4(1.0f, 0.7f, 0.2f, 1.0f), "%s", T(TKEY("restart_required"), "Restart the game to apply."));

	if (conversionFailed)
		ImGui::TextColored(ImVec4(1.0f, 0.4f, 0.4f, 1.0f), "%s", T(TKEY("status_failed"), "The depth buffer could not be reallocated; see the log."));

	{
		Util::DisableGuard disable(!activeThisBoot);

		if (ImGui::SliderFloat(T(TKEY("near_plane"), "Near Plane Override"), &settings.NearPlane, 0.0f, 15.0f, settings.NearPlane > 0.0f ? "%.1f" : T(TKEY("near_plane_off"), "Game default"), ImGuiSliderFlags_AlwaysClamp) && settings.NearPlane > 0.0f && settings.NearPlane < kMinNearPlane)
			settings.NearPlane = kMinNearPlane;
		Util::HelpMarker(T(TKEY("near_plane_tooltip"),
			"Distance of the camera near plane in game units. The game default is 15.\n"
			"A floating-point reverse depth buffer keeps full precision at any distance, so the near plane "
			"can be moved closer to reduce the camera and first-person arms clipping through nearby geometry.\n"
			"0 keeps the game's value, the minimum is 2. Applied to the world camera only."));

		ImGui::SliderInt(T(TKEY("viewport_bias_shift"), "Depth Bias Reduction"), &settings.ViewportBiasShift, 0, 8, "%d", ImGuiSliderFlags_AlwaysClamp);
		Util::HelpMarker(T(TKEY("viewport_bias_shift_tooltip"),
			"Halves the depth offset of body overlays and other decals on skinned meshes this many times.\n"
			"That offset already grows with distance instead of distance squared, so overlays stay behind "
			"clothing at range. Raise this only if they still show through.\n"
			"Step back one if overlays start to flicker. 0 keeps the full offset.\n"
			"Decals on static meshes such as moss, hay and dirt keep the game's own offset up close. Far away it stops "
			"growing at 2 units, so they no longer show through objects in front of them."));
	}
}

#undef I18N_KEY_PREFIX
