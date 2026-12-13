#include "ArnoldEffect.h"

#include "Features/PostProcessing.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "Util.h"
#include "Utils/Game.h"

#include <chrono>

float ArnoldEffect::ToDValue::Resolve(float a_nightDay, float a_interior) const
{
	const float exterior = Night + (Day - Night) * a_nightDay;
	return exterior + (Interior - exterior) * a_interior;
}

bool ArnoldEffect::SliderToD(const char* a_label, ToDValue& a_value, float a_min, float a_max, const char* a_format)
{
	bool changed = false;
	ImGui::PushID(a_label);
	ImGui::TextUnformatted(a_label);
	ImGui::Indent();
	changed |= ImGui::SliderFloat("Day", &a_value.Day, a_min, a_max, a_format);
	changed |= ImGui::SliderFloat("Night", &a_value.Night, a_min, a_max, a_format);
	changed |= ImGui::SliderFloat("Interior", &a_value.Interior, a_min, a_max, a_format);
	ImGui::Unindent();
	ImGui::PopID();
	return changed;
}

void ArnoldEffect::GetEnvFactors(float& a_nightDay, float& a_interior)
{
	a_interior = Util::IsInterior() ? 1.f : 0.f;

	// ENB's ENightDayFactor: relative distance to [TIMEOFDAY] NightTime (1:00) vs DayTime (13:00).
	float hour = 12.f;
	if (auto* calendar = RE::Calendar::GetSingleton())
		hour = calendar->GetHour();
	constexpr float kDayTime = 13.f;
	constexpr float kNightTime = 1.f;
	auto wrap = [](float d) {
		d = std::abs(d);
		return d > 12.f ? 24.f - d : d;
	};
	const float toNight = wrap(hour - kNightTime);
	const float toDay = wrap(hour - kDayTime);
	a_nightDay = toNight + toDay > 0.f ? toNight / (toNight + toDay) : 0.5f;
}

ID3D11ShaderResourceView* ArnoldEffect::GetDepthSRV()
{
	auto renderer = globals::game::renderer;
	return renderer ? REX::W32::AsReal(renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN].depthSRV) : nullptr;
}

float2 ArnoldEffect::DynamicSize(const D3D11_TEXTURE2D_DESC& a_desc)
{
	return Util::ConvertToDynamic(float2{ (float)a_desc.Width, (float)a_desc.Height });
}

void ArnoldEffect::UpdateFrameCB(const D3D11_TEXTURE2D_DESC& a_colorDesc, ID3D11ShaderResourceView* a_depthSRV, const D3D11_TEXTURE2D_DESC* a_mainDesc)
{
	using clock = std::chrono::steady_clock;
	static const auto start = clock::now();
	static auto lastTick = clock::now();
	static uint32_t lastFrame = ~0u;
	const auto now = clock::now();
	if (globals::state->frameCount != lastFrame) {
		lastFrameTime = std::clamp(std::chrono::duration<float>(now - lastTick).count(), 1e-4f, 0.25f);
		lastTick = now;
		lastFrame = globals::state->frameCount;
	}
	const float seconds = std::chrono::duration<float>(now - start).count();

	const float2 view = DynamicSize(a_colorDesc);

	float2 depthExtent{ view.x, view.y };
	if (a_depthSRV) {
		winrt::com_ptr<ID3D11Resource> res;
		a_depthSRV->GetResource(res.put());
		winrt::com_ptr<ID3D11Texture2D> tex;
		D3D11_TEXTURE2D_DESC desc{};
		if (res && SUCCEEDED(res->QueryInterface(IID_PPV_ARGS(tex.put())))) {
			tex->GetDesc(&desc);
			float2 scale{ 1.f, 1.f };
			// Same rule CameraFX uses: a full-size depth buffer only has the dynamic
			// (or pre-upscale) region filled.
			if (desc.Width + 1 >= (a_mainDesc ? a_mainDesc->Width : a_colorDesc.Width)) {
				auto& upscaling = globals::features::upscaling;
				scale = upscaling.loaded ? upscaling.resolutionScale : Util::ConvertToDynamic(float2{ 1.f, 1.f }, true);
			}
			depthExtent = { desc.Width * scale.x, desc.Height * scale.y };
		}
	}

	float nightDay, interior;
	GetEnvFactors(nightDay, interior);

	ArnoldFrameCB data{
		.ViewSize = { view.x, view.y, 1.f / view.x, 1.f / view.y },
		.ColorScale = { view.x / (float)a_colorDesc.Width, view.y / (float)a_colorDesc.Height, 1.f / (float)a_colorDesc.Width, 1.f / (float)a_colorDesc.Height },
		.DepthParams = { depthExtent.x, depthExtent.y, globals::features::reverseZ.IsActive() ? 1.f : 0.f, a_depthSRV ? 1.f : 0.f },
		.Camera = Util::GetCameraData(),
		.Env = { nightDay, interior, seconds, lastFrameTime }
	};
	frameCB->Update(data);
}

void ArnoldEffect::EnsureTarget(std::unique_ptr<Texture2D>& a_tex, UINT a_width, UINT a_height, DXGI_FORMAT a_format, const char* a_name)
{
	a_width = std::max(a_width, 1u);
	a_height = std::max(a_height, 1u);
	if (a_tex && a_tex->desc.Width == a_width && a_tex->desc.Height == a_height && a_tex->desc.Format == a_format)
		return;

	D3D11_TEXTURE2D_DESC desc{
		.Width = a_width,
		.Height = a_height,
		.MipLevels = 1,
		.ArraySize = 1,
		.Format = a_format,
		.SampleDesc = { 1, 0 },
		.Usage = D3D11_USAGE_DEFAULT,
		.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET
	};
	a_tex = std::make_unique<Texture2D>(desc, a_name);
	a_tex->CreateSRV({ .Format = a_format, .ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D, .Texture2D = { .MostDetailedMip = 0, .MipLevels = 1 } });
	a_tex->CreateRTV({ .Format = a_format, .ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D, .Texture2D = { .MipSlice = 0 } });
}

void ArnoldEffect::SetupCommonResources()
{
	auto device = globals::d3d::device;
	frameCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ArnoldFrameCB>(), "ArnoldEffect::Frame");

	D3D11_SAMPLER_DESC desc{
		.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
		.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
		.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
		.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
		.MaxAnisotropy = 1,
		.MinLOD = 0,
		.MaxLOD = D3D11_FLOAT32_MAX
	};
	pointSampler = nullptr;
	DX::ThrowIfFailed(device->CreateSamplerState(&desc, pointSampler.put()));
	desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	linearSampler = nullptr;
	DX::ThrowIfFailed(device->CreateSamplerState(&desc, linearSampler.put()));
}

void ArnoldEffect::ReleaseShaders(std::initializer_list<winrt::com_ptr<ID3D11PixelShader>*> a_shaders)
{
	BumpShaderGeneration();
	std::lock_guard lock(shaderMutex);
	for (auto* shader : a_shaders)
		*shader = nullptr;
}

void ArnoldEffect::BindCommon(ID3D11Buffer* a_effectCB)
{
	auto context = globals::d3d::context;
	ID3D11Buffer* cbs[2] = { a_effectCB, frameCB->CB() };
	context->PSSetConstantBuffers(1, 2, cbs);
	ID3D11SamplerState* samplers[2] = { pointSampler.get(), linearSampler.get() };
	context->PSSetSamplers(0, 2, samplers);
}

void ArnoldEffect::UnbindCommon()
{
	auto context = globals::d3d::context;
	ID3D11ShaderResourceView* nullSRVs[8] = {};
	context->PSSetShaderResources(0, 8, nullSRVs);
	ID3D11Buffer* nullCBs[2] = {};
	context->PSSetConstantBuffers(1, 2, nullCBs);
	ID3D11SamplerState* nullSamplers[2] = {};
	context->PSSetSamplers(0, 2, nullSamplers);
}

void ArnoldEffect::FullscreenPass(PostProcessingRaster::RasterPass& a_pass, ID3D11PixelShader* a_ps, ID3D11RenderTargetView* a_rtv,
	float a_width, float a_height, std::initializer_list<ID3D11ShaderResourceView*> a_srvs)
{
	auto context = globals::d3d::context;
	// Unbind inputs first so a target never sits bound as both SRV and RTV.
	ID3D11ShaderResourceView* nullSRVs[8] = {};
	context->PSSetShaderResources(0, 8, nullSRVs);
	a_pass.SetTargets({ a_rtv }, a_width, a_height);

	std::array<ID3D11ShaderResourceView*, 8> srvs{};
	size_t i = 0;
	for (auto* srv : a_srvs) {
		if (i < srvs.size())
			srvs[i++] = srv;
	}
	context->PSSetShaderResources(0, (UINT)i, srvs.data());
	a_pass.SetShaders(owner->GetFullscreenVS(), a_ps);
	a_pass.Draw();
}
