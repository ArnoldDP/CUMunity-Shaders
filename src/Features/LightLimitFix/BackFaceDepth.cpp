#include "Features/LightLimitFix/BackFaceDepth.h"

#include "Features/LightLimitFix.h"
#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"

#include <unordered_map>

namespace BackFaceDepth
{
	namespace
	{
		winrt::com_ptr<ID3D11Texture2D> texture;
		winrt::com_ptr<ID3D11DepthStencilView> depthView;
		winrt::com_ptr<ID3D11ShaderResourceView> shaderView;
		std::unordered_map<ID3D11RasterizerState*, winrt::com_ptr<ID3D11RasterizerState>> flippedStates;
		winrt::com_ptr<ID3D11RasterizerState> flippedDefaultState;
		D3D11_TEXTURE2D_DESC failedDesc{};
		DXGI_FORMAT depthFormat = DXGI_FORMAT_UNKNOWN;
		bool recording = false;
		bool cleared = false;
		uint32_t drawCount = 0;
		uint32_t lastDrawCount = 0;
		uint32_t filledFrame = UINT32_MAX;
		uint32_t culledCount = 0;
		uint32_t lastCulledCount = 0;
		RE::NiPoint3 eyePosition;
		float cullDistance = 0.0f;
		const RE::NiBound* passBound = nullptr;
		bool passSkipped = false;

		struct LightSphere
		{
			RE::NiPoint3 center;
			float radius;
		};
		std::vector<LightSphere> lightSpheres;

		constexpr float CullMargin = 512.0f;
		constexpr float LightMargin = 128.0f;

		bool IsEnabled()
		{
			auto& llf = globals::features::lightLimitFix;
			return llf.loaded && llf.settings.EnableContactShadows && llf.settings.ContactShadowBackFaces && llf.AreContactShadowsCompiled();
		}

		bool IsCameraDepthTechnique(uint32_t a_technique)
		{
			using enum RE::BSUtilityShader::Flags;
			constexpr uint32_t rejected = static_cast<uint32_t>(LodLandscape) | static_cast<uint32_t>(RenderNormal) | static_cast<uint32_t>(RenderNormalFalloff) | static_cast<uint32_t>(RenderNormalClamp) | static_cast<uint32_t>(RenderNormalClear) | static_cast<uint32_t>(RenderShadowmap) | static_cast<uint32_t>(RenderShadowmapClamped) | static_cast<uint32_t>(RenderShadowmapPb) | static_cast<uint32_t>(DepthWriteDecals) | static_cast<uint32_t>(DebugShadowSplit) | static_cast<uint32_t>(DebugColor) | static_cast<uint32_t>(RenderShadowmask) | static_cast<uint32_t>(RenderShadowmaskSpot) | static_cast<uint32_t>(RenderShadowmaskPb) | static_cast<uint32_t>(RenderShadowmaskDpb) | static_cast<uint32_t>(RenderBaseTexture) | static_cast<uint32_t>(LodObject) | static_cast<uint32_t>(LocalMapFogOfWar);
			return (a_technique & static_cast<uint32_t>(RenderDepth)) != 0 && (a_technique & rejected) == 0;
		}

		bool IsMainDepthView(ID3D11DepthStencilView* a_view)
		{
			if (!a_view)
				return false;
			const auto& main = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
			for (auto* view : main.views) {
				if (REX::W32::AsReal(view) == a_view)
					return true;
			}
			return false;
		}

		ID3D11RasterizerState* GetBackFaceState(ID3D11RasterizerState* a_state)
		{
			if (!a_state) {
				if (!flippedDefaultState) {
					D3D11_RASTERIZER_DESC desc{};
					desc.FillMode = D3D11_FILL_SOLID;
					desc.CullMode = D3D11_CULL_FRONT;
					desc.DepthClipEnable = TRUE;
					if (SUCCEEDED(globals::d3d::device->CreateRasterizerState(&desc, flippedDefaultState.put())))
						Util::SetResourceName(flippedDefaultState.get(), "LLF::BackFaceDepth Rasterizer");
				}
				return flippedDefaultState.get();
			}

			if (auto it = flippedStates.find(a_state); it != flippedStates.end())
				return it->second ? it->second.get() : a_state;

			D3D11_RASTERIZER_DESC desc{};
			a_state->GetDesc(&desc);
			winrt::com_ptr<ID3D11RasterizerState> flipped;
			if (desc.CullMode != D3D11_CULL_NONE) {
				desc.CullMode = desc.CullMode == D3D11_CULL_BACK ? D3D11_CULL_FRONT : D3D11_CULL_BACK;
				if (SUCCEEDED(globals::d3d::device->CreateRasterizerState(&desc, flipped.put())))
					Util::SetResourceName(flipped.get(), "LLF::BackFaceDepth Rasterizer");
				else
					return nullptr;
			}
			auto* result = flipped ? flipped.get() : a_state;
			flippedStates.emplace(a_state, std::move(flipped));
			return result;
		}

		bool GetViewFormats(DXGI_FORMAT a_format, DXGI_FORMAT& a_depthFormat, DXGI_FORMAT& a_shaderFormat)
		{
			switch (a_format) {
			case DXGI_FORMAT_R24G8_TYPELESS:
			case DXGI_FORMAT_D24_UNORM_S8_UINT:
				a_depthFormat = DXGI_FORMAT_D24_UNORM_S8_UINT;
				a_shaderFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
				return true;
			case DXGI_FORMAT_R32G8X24_TYPELESS:
			case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
				a_depthFormat = DXGI_FORMAT_D32_FLOAT_S8X24_UINT;
				a_shaderFormat = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
				return true;
			case DXGI_FORMAT_R32_TYPELESS:
			case DXGI_FORMAT_D32_FLOAT:
				a_depthFormat = DXGI_FORMAT_D32_FLOAT;
				a_shaderFormat = DXGI_FORMAT_R32_FLOAT;
				return true;
			case DXGI_FORMAT_R16_TYPELESS:
			case DXGI_FORMAT_D16_UNORM:
				a_depthFormat = DXGI_FORMAT_D16_UNORM;
				a_shaderFormat = DXGI_FORMAT_R16_UNORM;
				return true;
			default:
				return false;
			}
		}

		DXGI_FORMAT GetTypelessFormat(DXGI_FORMAT a_depthFormat)
		{
			switch (a_depthFormat) {
			case DXGI_FORMAT_D24_UNORM_S8_UINT:
				return DXGI_FORMAT_R24G8_TYPELESS;
			case DXGI_FORMAT_D32_FLOAT_S8X24_UINT:
				return DXGI_FORMAT_R32G8X24_TYPELESS;
			case DXGI_FORMAT_D32_FLOAT:
				return DXGI_FORMAT_R32_TYPELESS;
			default:
				return DXGI_FORMAT_R16_TYPELESS;
			}
		}

		bool EnsureResources()
		{
			const auto& main = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
			auto* mainTexture = REX::W32::AsReal(main.texture);
			if (!mainTexture)
				return false;

			D3D11_TEXTURE2D_DESC mainDesc{};
			mainTexture->GetDesc(&mainDesc);
			const auto matches = [&](const D3D11_TEXTURE2D_DESC& a_desc) {
				return a_desc.Width == mainDesc.Width && a_desc.Height == mainDesc.Height && a_desc.Format == mainDesc.Format;
			};

			if (texture) {
				D3D11_TEXTURE2D_DESC current{};
				texture->GetDesc(&current);
				if (current.Width == mainDesc.Width && current.Height == mainDesc.Height && current.Format == GetTypelessFormat(depthFormat))
					return true;
			}

			Release();
			if (matches(failedDesc) || mainDesc.SampleDesc.Count != 1)
				return false;

			DXGI_FORMAT shaderFormat = DXGI_FORMAT_UNKNOWN;
			if (!GetViewFormats(mainDesc.Format, depthFormat, shaderFormat)) {
				failedDesc = mainDesc;
				logger::warn("[LLF] Back-face depth: unsupported main depth format {}, contact shadows use the Thickness setting", static_cast<int>(mainDesc.Format));
				return false;
			}

			D3D11_TEXTURE2D_DESC desc{};
			desc.Width = mainDesc.Width;
			desc.Height = mainDesc.Height;
			desc.MipLevels = 1;
			desc.ArraySize = 1;
			desc.Format = GetTypelessFormat(depthFormat);
			desc.SampleDesc.Count = 1;
			desc.Usage = D3D11_USAGE_DEFAULT;
			desc.BindFlags = D3D11_BIND_DEPTH_STENCIL | D3D11_BIND_SHADER_RESOURCE;

			D3D11_DEPTH_STENCIL_VIEW_DESC dsvDesc{};
			dsvDesc.Format = depthFormat;
			dsvDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;

			D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
			srvDesc.Format = shaderFormat;
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D.MipLevels = 1;

			auto* device = globals::d3d::device;
			HRESULT hr = device->CreateTexture2D(&desc, nullptr, texture.put());
			const char* step = "texture";
			if (SUCCEEDED(hr)) {
				hr = device->CreateDepthStencilView(texture.get(), &dsvDesc, depthView.put());
				step = "depth view";
			}
			if (SUCCEEDED(hr)) {
				hr = device->CreateShaderResourceView(texture.get(), &srvDesc, shaderView.put());
				step = "shader view";
			}
			if (FAILED(hr)) {
				Release();
				failedDesc = mainDesc;
				logger::warn("[LLF] Back-face depth: creating the {} failed (0x{:08X}) for {}x{} format {}, contact shadows use the Thickness setting",
					step, static_cast<uint32_t>(hr), mainDesc.Width, mainDesc.Height, static_cast<int>(mainDesc.Format));
				return false;
			}
			Util::SetResourceName(texture.get(), "LLF::BackFaceDepth");
			Util::SetResourceName(depthView.get(), "LLF::BackFaceDepth DSV");
			Util::SetResourceName(shaderView.get(), "LLF::BackFaceDepth SRV");
			logger::info("[LLF] Back-face depth: {}x{} format {}", desc.Width, desc.Height, static_cast<int>(desc.Format));
			return true;
		}

		bool Begin()
		{
			auto* context = globals::d3d::context;
			ID3D11ShaderResourceView* nullView = nullptr;
			context->PSSetShaderResources(PixelSlot, 1, &nullView);
			cleared = false;
			lastDrawCount = std::exchange(drawCount, 0u);
			lastCulledCount = std::exchange(culledCount, 0u);
			passBound = nullptr;
			passSkipped = false;
			eyePosition = Util::GetEyePosition();
			cullDistance = globals::features::lightLimitFix.settings.ContactShadowMaxDistance + CullMargin;
			return IsEnabled() && !lightSpheres.empty() && globals::shaderCache->IsEnabled() && EnsureResources();
		}

		bool TouchesLight(const RE::NiBound& a_bound)
		{
			for (const auto& light : lightSpheres) {
				const float reach = light.radius + a_bound.radius + LightMargin;
				if (a_bound.center.GetSquaredDistance(light.center) <= reach * reach)
					return true;
			}
			return false;
		}

		void TrackPass(RE::BSRenderPass* a_pass)
		{
			passBound = nullptr;
			passSkipped = false;
			if (!a_pass)
				return;
			if (a_pass->shaderProperty && a_pass->shaderProperty->flags.all(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape)) {
				passSkipped = true;
				return;
			}
			if (a_pass->geometry)
				passBound = &a_pass->geometry->worldBound;
		}

		bool IsCulled()
		{
			if (passSkipped)
				return true;
			if (!passBound || !(passBound->radius > 0.0f))
				return false;
			return passBound->center.GetDistance(eyePosition) - passBound->radius > cullDistance || !TouchesLight(*passBound);
		}

		void DrawBackFaces(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation, void (*a_draw)(ID3D11DeviceContext*, UINT, UINT, INT))
		{
			auto* state = globals::state;
			if (!state->currentShader || state->currentShader->shaderType.get() != RE::BSShader::Type::Utility || !IsCameraDepthTechnique(state->modifiedVertexDescriptor))
				return;
			if (IsCulled()) {
				culledCount++;
				return;
			}

			winrt::com_ptr<ID3D11RasterizerState> rasterizer;
			a_context->RSGetState(rasterizer.put());
			auto* backFaceState = GetBackFaceState(rasterizer.get());
			if (!backFaceState)
				return;

			ID3D11RenderTargetView* targets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
			ID3D11DepthStencilView* depth = nullptr;
			a_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, &depth);

			if (IsMainDepthView(depth)) {
				if (!cleared) {
					a_context->ClearDepthStencilView(depthView.get(), D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL, 1.0f, 0);
					cleared = true;
					filledFrame = globals::state->frameCount;
				}
				a_context->OMSetRenderTargets(0, nullptr, depthView.get());
				if (backFaceState != rasterizer.get())
					a_context->RSSetState(backFaceState);
				a_draw(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
				drawCount++;
				if (backFaceState != rasterizer.get())
					a_context->RSSetState(rasterizer.get());
				a_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, targets, depth);
			}

			for (auto* target : targets) {
				if (target)
					target->Release();
			}
			if (depth)
				depth->Release();
		}
	}

	struct Hooks
	{
		struct Main_RenderDepth
		{
			static void thunk(bool a1, bool a2)
			{
				recording = Begin();
				func(a1, a2);
				recording = false;
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSUtilityShader_SetupGeometry
		{
			static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags)
			{
				func(a_shader, a_pass, a_renderFlags);
				if (recording)
					TrackPass(a_pass);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct ID3D11DeviceContext_DrawIndexed
		{
			static void thunk(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
			{
				func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
				if (recording && a_context == globals::d3d::context)
					DrawBackFaces(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation, Draw);
			}
			static void Draw(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
			{
				func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
			}
			static inline REL::Relocation<decltype(thunk)> func;
		};
	};

	void Install()
	{
		static bool installed = false;
		if (installed || !globals::d3d::context)
			return;
		installed = true;
		stl::detour_thunk<Hooks::Main_RenderDepth>(REL::RelocationID(100421, 107139));
		stl::write_vfunc<0x6, Hooks::BSUtilityShader_SetupGeometry>(RE::VTABLE_BSUtilityShader[0]);
		stl::detour_vfunc<12, Hooks::ID3D11DeviceContext_DrawIndexed>(globals::d3d::context);
		logger::info("[LLF] Installed back-face depth hooks");
	}

	bool IsAvailable()
	{
		return shaderView && filledFrame == globals::state->frameCount && IsEnabled();
	}

	uint32_t GetLastDrawCount()
	{
		return lastDrawCount;
	}

	uint32_t GetLastCulledCount()
	{
		return lastCulledCount;
	}

	void ClearLights()
	{
		lightSpheres.clear();
	}

	void AddLight(const RE::NiPoint3& a_center, float a_radius)
	{
		lightSpheres.push_back({ a_center, a_radius });
	}

	void Bind(ID3D11DeviceContext* a_context)
	{
		ID3D11ShaderResourceView* view = IsAvailable() ? shaderView.get() : nullptr;
		a_context->PSSetShaderResources(PixelSlot, 1, &view);
	}

	void Release()
	{
		shaderView = nullptr;
		depthView = nullptr;
		texture = nullptr;
	}
}
