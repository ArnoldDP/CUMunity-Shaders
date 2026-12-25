// Adapted from hakasapl/HorizonFix, SkirtDepth.cpp (GPL-3.0 with Modding Exception).
#include "Features/ExtendedHorizon.h"

#include "Features/ReverseZ.h"
#include "Globals.h"
#include "State.h"
#include "Utils/D3D.h"

namespace
{
	using Microsoft::WRL::ComPtr;

	// Match ExtendedHorizon::FoldedDepth in Common/ExtendedHorizon.hlsli. The narrowed viewport pulls
	// distant fragments forward by eight D24 steps. Cancel that and leave a small margin
	// behind coplanar water without changing the distance used for fog appreciably.
	constexpr int kDepthSteps = 8;
	constexpr float kBackdropDepth = 1.0f - kDepthSteps / 16777216.0f;
	RE::BSFixedString tileName;

	// VanillaBinding supplies FeatureData to PS and CS. The water VS also needs it to
	// choose between normal clipping and folding, even when this world has no skirt.
	ComPtr<ID3D11Buffer> savedFeatureBuffer;
	bool bufferBound = false;

	struct SetupTechnique
	{
		static bool thunk(RE::BSShader* shader, uint32_t technique)
		{
			const bool ok = func(shader, technique);
			if (ok && globals::state->customVertexShader && !bufferBound) {
				auto context = globals::d3d::context;
				context->VSGetConstantBuffers(6, 1, savedFeatureBuffer.GetAddressOf());
				auto* buffer = globals::state->featureDataCB->CB();
				context->VSSetConstantBuffers(6, 1, &buffer);
				bufferBound = true;
			}
			return ok;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct RestoreTechnique
	{
		static void thunk(RE::BSShader* shader, uint32_t technique)
		{
			if (std::exchange(bufferBound, false)) {
				globals::d3d::context->VSSetConstantBuffers(6, 1, savedFeatureBuffer.GetAddressOf());
				savedFeatureBuffer.Reset();
			}
			func(shader, technique);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// Reverse Z mirrors raster state and viewports as they are set, so work in the requested values.
	void GetRasterization(ComPtr<ID3D11RasterizerState>& state, D3D11_VIEWPORT* viewports, UINT& count)
	{
		ID3D11RasterizerState* requested = nullptr;
		if (globals::features::reverseZ.GetRequestedRasterization(requested, viewports, count)) {
			state = requested;
			return;
		}
		globals::d3d::context->RSGetState(state.ReleaseAndGetAddressOf());
		globals::d3d::context->RSGetViewports(&count, viewports);
	}

	ID3D11RasterizerState* GetSkirtState(ID3D11RasterizerState* source, bool reversed)
	{
		struct Entry
		{
			ComPtr<ID3D11RasterizerState> original;
			ComPtr<ID3D11RasterizerState> biased;
			bool reversed = false;
		};
		static std::array<Entry, 8> cache;
		static size_t next = 0;
		for (auto& entry : cache)
			if (entry.biased && entry.original.Get() == source && entry.reversed == reversed)
				return entry.biased.Get();

		CD3D11_RASTERIZER_DESC desc(D3D11_DEFAULT);
		if (source)
			source->GetDesc(&desc);
		desc.DepthClipEnable = FALSE;
		// Standard Z narrows MaxDepth by kDepthSteps (D24 fixed-point), so add kDepthSteps + 4 to push behind coplanar water.
		// Reversed Z (D32F) leaves MinDepth at 0 because Water.hlsl VS already folds beyond the far plane; request +4 so
		// ReverseZ's RSSetState hook mirrors it to -4 without the float-vs-linear viewport mismatch.
		desc.DepthBias = reversed ? 4 : kDepthSteps + 4;
		desc.DepthBiasClamp = 0.0f;
		desc.SlopeScaledDepthBias = 1.0f;
		ComPtr<ID3D11RasterizerState> state;
		if (FAILED(globals::d3d::device->CreateRasterizerState(&desc, state.GetAddressOf())))
			return nullptr;
		Util::SetResourceName(state.Get(), "ExtendedHorizon::SkirtDepth");
		auto& entry = cache[next++ % cache.size()];
		entry.original = source;
		entry.biased = std::move(state);
		entry.reversed = reversed;
		return entry.biased.Get();
	}

	// Water draws on the immediate context. Each geometry setup is paired with a restore.
	struct DepthState
	{
		ComPtr<ID3D11RasterizerState> saved;
		ID3D11RasterizerState* bound = nullptr;
		std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports{};
		UINT count = 0;
		D3D11_VIEWPORT adjusted{};
		bool viewportAdjusted = false;
	} depth;

	struct SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t flags)
		{
			func(shader, pass, flags);
			if (!pass || !pass->geometry || pass->geometry->name != tileName)
				return;

			const auto context = globals::d3d::context;
			ComPtr<ID3D11DepthStencilView> depthView;
			context->OMGetRenderTargets(0, nullptr, depthView.GetAddressOf());
			const bool reversed = globals::features::reverseZ.IsActive() && globals::features::reverseZ.IsReverseDepthView(depthView.Get());

			depth.count = static_cast<UINT>(depth.viewports.size());
			GetRasterization(depth.saved, depth.viewports.data(), depth.count);
			if (!reversed && !depth.count) {
				depth.saved.Reset();
				return;
			}
			depth.bound = GetSkirtState(depth.saved.Get(), reversed);
			if (!depth.bound) {
				depth.saved.Reset();
				return;
			}
			context->RSSetState(depth.bound);
			depth.viewportAdjusted = !reversed;
			if (depth.viewportAdjusted) {
				depth.adjusted = depth.viewports.front();
				depth.adjusted.MaxDepth = kBackdropDepth;
				context->RSSetViewports(1, &depth.adjusted);
			}
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct RestoreGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t flags)
		{
			if (depth.bound) {
				// Don't overwrite state rebound by another water hook during this draw.
				const auto context = globals::d3d::context;
				UINT count = 1;
				D3D11_VIEWPORT current{};
				ComPtr<ID3D11RasterizerState> state;
				GetRasterization(state, &current, count);
				if (depth.viewportAdjusted) {
					if (count == 1 && current == depth.adjusted)
						context->RSSetViewports(depth.count, depth.viewports.data());
					depth.viewportAdjusted = false;
				}
				if (state.Get() == depth.bound)
					context->RSSetState(depth.saved.Get());
				depth.saved.Reset();
				depth.bound = nullptr;
			}
			func(shader, pass, flags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
}

void ExtendedHorizon::PostPostLoad()
{
	tileName = kTileName;
	stl::write_vfunc<0x2, SetupTechnique>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x3, RestoreTechnique>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x6, SetupGeometry>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x7, RestoreGeometry>(RE::VTABLE_BSWaterShader[0]);
}
