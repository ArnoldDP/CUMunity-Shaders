#include "RadianceReflections.h"

#include "Deferred.h"
#include "Features/DynamicCubemaps.h"
#include "Features/RadianceCascades.h"
#include "Globals.h"
#include "Profiler.h"
#include "State.h"
#include "Utils/DebugSection.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	RadianceReflections::Settings,
	Enabled,
	MaxDistance,
	StepCount,
	Thickness,
	RoughnessCutoff,
	EdgeFade,
	Strength,
	Occlusion,
	Temporal,
	SpatialPasses,
	WorldProbes)

namespace
{
	/// Times one stage as its own row in the CS profiler (passes there do not nest).
	struct ProfilePass
	{
		explicit ProfilePass(std::string_view name) { globals::profiler->BeginPass(name); }
		~ProfilePass() { globals::profiler->EndPass(); }
		ProfilePass(const ProfilePass&) = delete;
		ProfilePass& operator=(const ProfilePass&) = delete;
	};
}

#define I18N_KEY_PREFIX "feature.radiance_reflections."

void RadianceReflections::RestoreDefaultSettings()
{
	settings = {};
}

void RadianceReflections::LoadSettings(json& o_json)
{
	settings = o_json;
	ValidateSettings();
}

void RadianceReflections::SaveSettings(json& o_json)
{
	o_json = settings;
}

void RadianceReflections::ValidateSettings()
{
	settings.MaxDistance = std::clamp(settings.MaxDistance, 50.0f, 10000.0f);
	settings.StepCount = std::clamp(settings.StepCount, 16, 128);
	settings.Thickness = std::clamp(settings.Thickness, 1.0f, 500.0f);
	settings.RoughnessCutoff = std::clamp(settings.RoughnessCutoff, 0.05f, 1.0f);
	settings.EdgeFade = std::clamp(settings.EdgeFade, 0.01f, 0.5f);
	settings.Strength = std::clamp(settings.Strength, 0.0f, 1.0f);
	settings.Occlusion = std::clamp(settings.Occlusion, 0.0f, 1.0f);
	settings.Temporal = std::clamp(settings.Temporal, 0.0f, 0.97f);
	settings.SpatialPasses = std::clamp(settings.SpatialPasses, 0, kMaxSpatialPasses);
}

void RadianceReflections::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enabled"), &settings.Enabled);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("enabled_tooltip"), "Experimental low-cost reflections."));
	if (settings.Enabled && !Reflects() && ShadersReady())
		ImGui::TextColored(ImGui::GetStyle().Colors[ImGuiCol_PlotHistogram], "%s", T(TKEY("needs_cubemaps"), "Not reflecting: needs Dynamic Cubemaps, whose reflections it refines."));

	ImGui::SliderFloat(T(TKEY("max_distance"), "Ray Length"), &settings.MaxDistance, 50.0f, 10000.0f, "%.0f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("max_distance_tooltip"), "Longest reflection ray, in game units. Longer reaches distant objects but spreads the samples thinner."));
	ImGui::SliderInt(T(TKEY("step_count"), "Steps"), &settings.StepCount, 16, 128);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("step_count_tooltip"), "Most depth steps per ray. The main cost control."));
	ImGui::SliderFloat(T(TKEY("thickness"), "Thickness"), &settings.Thickness, 1.0f, 500.0f, "%.0f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("thickness_tooltip"), "How deep surfaces on screen are assumed to be, in game units. Higher catches more hits but can reflect through thin objects."));
	ImGui::SliderFloat(T(TKEY("roughness_cutoff"), "Roughness Cutoff"), &settings.RoughnessCutoff, 0.05f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("roughness_cutoff_tooltip"), "Surfaces rougher than this keep cubemap reflections. Lower is cheaper."));
	ImGui::SliderFloat(T(TKEY("edge_fade"), "Edge Fade"), &settings.EdgeFade, 0.01f, 0.5f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("edge_fade_tooltip"), "How far from the screen borders reflections fade into the cubemap."));
	ImGui::SliderFloat(T(TKEY("strength"), "Strength"), &settings.Strength, 0.0f, 1.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("occlusion"), "Occlusion"), &settings.Occlusion, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("occlusion_tooltip"), "Darkens cubemap reflections where rays run into the back of an object, so they do not shine through walls or from under furniture."));
	ImGui::Checkbox(T(TKEY("world_probes"), "World Probes"), &settings.WorldProbes);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("world_probes_tooltip"), "Where rays find nothing, and on surfaces too rough to trace, reflect Radiance Cascades GI's world probes instead of the cubemap: local, lit by the GI and shadowed. Needs Radiance Cascades GI."));

	ImGui::SeparatorText(T(TKEY("denoiser"), "Denoiser"));
	ImGui::SliderFloat(T(TKEY("temporal"), "Temporal Smoothing"), &settings.Temporal, 0.0f, 0.97f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("temporal_tooltip"), "How many frames glossy reflections average over. Higher is smoother but trails more in motion; 0 turns it off."));
	ImGui::SliderInt(T(TKEY("spatial_passes"), "Spatial Passes"), &settings.SpatialPasses, 0, kMaxSpatialPasses);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("spatial_passes_tooltip"), "Edge-aware blur passes, each twice as wide as the last. Mirror-like surfaces stay sharp; rougher ones are smoothed more."));

	ValidateSettings();
}

void RadianceReflections::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	ImGui::Text(T(TKEY("output_size"), "Trace resolution: %u x %u"), outputSize[0], outputSize[1]);
	ImGui::Text("%s", ShadersReady() ? T(TKEY("shader_ok"), "Shaders: compiled") : T(TKEY("shader_missing"), "Shaders: failed to compile"));

	static float debugRescale = .3f;
	ImGui::SliderFloat(T(TKEY("view_resize"), "View Resize"), &debugRescale, 0.f, 1.f);
	BUFFER_VIEWER_NODE(texReflection, debugRescale)
	BUFFER_VIEWER_NODE(texHistory[current ^ 1], debugRescale)
	BUFFER_VIEWER_NODE(texPacked, debugRescale)
	BUFFER_VIEWER_NODE(texRadiance, debugRescale)
}

void RadianceReflections::SetupResources()
{
	ReleaseTextures();  // the render targets may have changed size
	auto device = globals::d3d::device;
	passCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<PassCB>(), "RadianceReflections::PassCB");

	D3D11_SAMPLER_DESC samplerDesc = {
		.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT,
		.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP,
		.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP,
		.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP,
		.MaxAnisotropy = 1,
		.MinLOD = 0,
		.MaxLOD = D3D11_FLOAT32_MAX
	};
	DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, pointSampler.put()));
	Util::SetResourceName(pointSampler.get(), "RadianceReflections::PointSampler");
	samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, linearSampler.put()));
	Util::SetResourceName(linearSampler.get(), "RadianceReflections::LinearSampler");
	// The world probe clipmap is toroidal.
	samplerDesc.AddressU = samplerDesc.AddressV = samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_WRAP;
	DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, wrapSampler.put()));
	Util::SetResourceName(wrapSampler.get(), "RadianceReflections::LinearWrapSampler");

	CompileShaders();
}

void RadianceReflections::SetupTextures()
{
	if (texPacked)
		return;
	auto device = globals::d3d::device;

	D3D11_TEXTURE2D_DESC mainDesc{};
	REX::W32::AsReal(globals::game::renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture)->GetDesc(&mainDesc);
	outputSize[0] = std::max(1u, mainDesc.Width / 2);
	outputSize[1] = std::max(1u, mainDesc.Height / 2);

	auto makeTex = [&](uint w, uint h, DXGI_FORMAT fmt, uint mips, const char* name) {
		D3D11_TEXTURE2D_DESC desc = {
			.Width = w,
			.Height = h,
			.MipLevels = mips,
			.ArraySize = 1,
			.Format = fmt,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS,
		};
		auto tex = eastl::make_unique<Texture2D>(desc, name);
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = fmt,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MostDetailedMip = 0, .MipLevels = mips }
		};
		tex->CreateSRV(srvDesc);
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
			.Format = fmt,
			.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MipSlice = 0 }
		};
		tex->CreateUAV(uavDesc);
		return tex;
	};

	texDepth[0] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R32_FLOAT, 1, "RadianceReflections::DepthA");
	texDepth[1] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R32_FLOAT, 1, "RadianceReflections::DepthB");
	texHistory[0] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::HistoryA");
	texHistory[1] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::HistoryB");
	texStats[0] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::StatsA");
	texStats[1] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::StatsB");
	texNormalWS[0] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R8G8B8A8_SNORM, 1, "RadianceReflections::NormalWSA");
	texNormalWS[1] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R8G8B8A8_SNORM, 1, "RadianceReflections::NormalWSB");
	texRay = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R32G32B32A32_FLOAT, 1, "RadianceReflections::Ray");
	texRayInfo = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16_FLOAT, 1, "RadianceReflections::RayInfo");
	texFiltered[0] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::FilteredA");
	texFiltered[1] = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::FilteredB");
	texNormalRough = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::NormalRough");
	texReflection = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::Reflection");
	texPacked = makeTex(mainDesc.Width, mainDesc.Height, DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::Packed");
	texHitDist = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16_FLOAT, 1, "RadianceReflections::HitDist");
	texPrevScene = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::PrevScene");
	prevSceneValid = false;

	texRadiance = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R16G16B16A16_FLOAT, 1, "RadianceReflections::Radiance");

	texHiZ = makeTex(outputSize[0], outputSize[1], DXGI_FORMAT_R32_FLOAT, Util::MipChainLength(outputSize[0], outputSize[1], kHiZMips), "RadianceReflections::HiZ");
	for (uint mip = 0; mip < texHiZ->desc.MipLevels; ++mip) {
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {
			.Format = DXGI_FORMAT_R32_FLOAT,
			.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MipSlice = mip }
		};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {
			.Format = DXGI_FORMAT_R32_FLOAT,
			.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D,
			.Texture2D = { .MostDetailedMip = mip, .MipLevels = 1 }
		};
		uavHiZMips[mip] = nullptr;
		srvHiZMips[mip] = nullptr;
		DX::ThrowIfFailed(device->CreateUnorderedAccessView(texHiZ->resource.get(), &uavDesc, uavHiZMips[mip].put()));
		DX::ThrowIfFailed(device->CreateShaderResourceView(texHiZ->resource.get(), &srvDesc, srvHiZMips[mip].put()));
		const std::string viewName = std::format("RadianceReflections::HiZ mip{}", mip);
		Util::SetResourceName(uavHiZMips[mip].get(), (viewName + " UAV").c_str());
		Util::SetResourceName(srvHiZMips[mip].get(), (viewName + " SRV").c_str());
	}
	hasHistory = false;
}

void RadianceReflections::ReleaseTextures()
{
	if (!texPacked)
		return;
	for (auto* pair : { texDepth, texNormalWS, texHistory, texFiltered, texStats }) {
		pair[0] = nullptr;
		pair[1] = nullptr;
	}
	texNormalRough = nullptr;
	texRadiance = nullptr;
	texHiZ = nullptr;
	texRay = nullptr;
	texRayInfo = nullptr;
	texReflection = nullptr;
	texHitDist = nullptr;
	texPrevScene = nullptr;
	texPacked = nullptr;
	for (auto& view : uavHiZMips)
		view = nullptr;
	for (auto& view : srvHiZMips)
		view = nullptr;
	hasHistory = false;
	prevSceneValid = false;
	drawnThisFrame = false;
}

void RadianceReflections::ClearShaderCache()
{
	CompileShaders();
}

void RadianceReflections::CompileShaders()
{
	auto compile = [](const wchar_t* path, const std::vector<std::pair<const char*, const char*>>& defines = {}) {
		winrt::com_ptr<ID3D11ComputeShader> cs;
		if (auto raw = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(path, defines, "cs_5_0")))
			cs.attach(raw);
		return cs;
	};
	captureCS = compile(L"Data\\Shaders\\RadianceReflections\\CaptureCS.hlsl");
	prepCS = compile(L"Data\\Shaders\\RadianceReflections\\PrepCS.hlsl");
	traceCS = compile(L"Data\\Shaders\\RadianceReflections\\TraceCS.hlsl");
	resolveCS = compile(L"Data\\Shaders\\RadianceReflections\\ResolveCS.hlsl");
	hizCS = compile(L"Data\\Shaders\\RadianceReflections\\HiZCS.hlsl");
	temporalCS = compile(L"Data\\Shaders\\RadianceReflections\\TemporalCS.hlsl");
	spatialCS = compile(L"Data\\Shaders\\RadianceReflections\\SpatialCS.hlsl");
	packCS = compile(L"Data\\Shaders\\RadianceReflections\\PackCS.hlsl");
	if (!ShadersReady())
		logger::warn("[RadianceReflections] A shader failed to compile; the feature stays inactive.");
}

void RadianceReflections::BuildHiZMips()
{
	auto context = globals::d3d::context;
	context->CSSetShader(hizCS.get(), nullptr, 0);
	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	for (uint mip = 1; mip < texHiZ->desc.MipLevels; ++mip) {
		const uint w = std::max(1u, (uint)texHiZ->desc.Width >> mip);
		const uint h = std::max(1u, (uint)texHiZ->desc.Height >> mip);
		ID3D11ShaderResourceView* source = srvHiZMips[mip - 1].get();
		ID3D11UnorderedAccessView* output = uavHiZMips[mip].get();
		context->CSSetShaderResources(0, 1, &source);
		context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
		context->Dispatch((w + 7) / 8, (h + 7) / 8, 1);
		context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
		context->CSSetShaderResources(0, 1, &nullSRV);
	}
}

bool RadianceReflections::Reflects() const
{
	// The deferred composite applies the result only within its Dynamic Cubemaps block.
	return loaded && settings.Enabled && ShadersReady() && globals::features::dynamicCubemaps.loaded;
}

ID3D11ShaderResourceView* RadianceReflections::GetCompositeSRV() const
{
	return packedReady ? texPacked->srv.get() : nullptr;
}

void RadianceReflections::Draw()
{
	packedReady = false;
	if (!Reflects() || globals::state->isMapMenuOpen) {
		hasHistory = false;
		if (!Reflects())
			ReleaseTextures();
		return;
	}
	SetupTextures();
	if (globals::state->ShouldResetHistory()) {
		hasHistory = false;
		prevSceneValid = false;
	}

	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections");

	auto context = globals::d3d::context;
	auto rts = globals::game::renderer->GetRuntimeData().renderTargets;

	// Dynamic resolution: the engine draws into the top-left of its targets.
	const float2 fullSize{ (float)globals::game::graphicsState->screenWidth, (float)globals::game::graphicsState->screenHeight };
	const float2 fullDyn = Util::ConvertToDynamic(fullSize, true);
	const float2 halfDyn = Util::ConvertToDynamic(float2{ (float)outputSize[0], (float)outputSize[1] }, true);
	const uint workW = std::max(1u, (uint)halfDyn.x);
	const uint workH = std::max(1u, (uint)halfDyn.y);

	const auto& projMat = globals::game::frameBufferCached.GetCameraProj();

	PassCB cb{};
	cb.NDCToViewMul[0] = 2.0f / projMat(0, 0);
	cb.NDCToViewMul[1] = -2.0f / projMat(1, 1);
	cb.NDCToViewAdd[0] = -1.0f / projMat(0, 0);
	cb.NDCToViewAdd[1] = 1.0f / projMat(1, 1);
	cb.WorkSize[0] = workW;
	cb.WorkSize[1] = workH;
	cb.RcpWorkSize[0] = 1.0f / workW;
	cb.RcpWorkSize[1] = 1.0f / workH;
	cb.FullUVScale[0] = fullDyn.x / fullSize.x;
	cb.FullUVScale[1] = fullDyn.y / fullSize.y;
	cb.RcpTextureSize[0] = 1.0f / outputSize[0];
	cb.RcpTextureSize[1] = 1.0f / outputSize[1];
	cb.MaxDistance = settings.MaxDistance;
	cb.StepCount = (uint)settings.StepCount;
	cb.Thickness = settings.Thickness;
	cb.RoughnessCutoff = settings.RoughnessCutoff;
	cb.EdgeFade = settings.EdgeFade;
	cb.Strength = settings.Strength;
	cb.OcclusionStrength = settings.Occlusion;
	cb.PrevSceneValid = prevSceneValid ? 1u : 0u;
	captureSize[0] = workW;
	captureSize[1] = workH;
	cb.HistoryWeight = hasHistory ? settings.Temporal : 0.0f;
	cb.FrameIndex = globals::state->frameCount;
	cb.SpatialStep = 1;
	// Radiance Cascades draws before this, so its probe sources are this frame's.
	const auto& rc = globals::features::radianceCascades;
	const RadianceCascades::ProbeSources noProbes{};
	const auto& probes = settings.WorldProbes && rc.loaded ? rc.GetProbeSources() : noProbes;
	// RC's resolved GI lights rough surfaces: stable, because RC's screen cascades and temporal resolve
	// carry it, where the world probes alone drift as their surface cache ages out of view.
	ID3D11ShaderResourceView* rcLight = settings.WorldProbes && rc.loaded ? rc.GetCompositeSRV() : nullptr;
	ID3D11ShaderResourceView* rcCascade = rcLight && rc.settings.Strength > 0.0f ? probes.cascade1 : nullptr;
	cb.RcStrength = rc.settings.Strength;
	cb.ProbeFlags = (probes.farLayer && probes.farSky > 0.0f ? 2u : 0u) | (rcLight ? 4u : 0u) | (rcCascade ? 8u : 0u);
	std::copy(std::begin(probes.farDims), std::end(probes.farDims), cb.FarDims);
	cb.FarSky = probes.farSky;
	passCB->Update(&cb, sizeof(cb));

	auto* depth = texDepth[current].get();
	auto* prevDepth = texDepth[current ^ 1].get();
	auto* normalWS = texNormalWS[current].get();
	auto* prevNormalWS = texNormalWS[current ^ 1].get();

	ID3D11Buffer* cbs[] = { passCB->CB() };
	ID3D11SamplerState* samplers[] = { pointSampler.get(), linearSampler.get(), wrapSampler.get() };
	ID3D11Buffer* sharedBuffers[] = { globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	context->CSSetConstantBuffers(1, 1, cbs);
	context->CSSetConstantBuffers(5, 2, sharedBuffers);
	context->CSSetSamplers(0, 3, samplers);

	ID3D11ShaderResourceView* nullSRVs[16] = {};
	ID3D11UnorderedAccessView* nullUAVs[5] = {};
	auto unbind = [&]() {
		context->CSSetShaderResources(0, 16, nullSRVs);
		context->CSSetUnorderedAccessViews(0, 5, nullUAVs, nullptr);
	};

	// Prep: half-resolution depth, normal, roughness and radiance, then the depth-pyramid mips.
	{
		TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Prep");
		ProfilePass profilePass("RadianceReflections::Prep");
		ID3D11ShaderResourceView* srvs[] = {
			Util::GetCurrentSceneDepthSRV(),
			REX::W32::AsReal(rts[NORMALROUGHNESS].SRV),
			REX::W32::AsReal(rts[globals::deferred->forwardRenderTargets[0]].SRV),
			texPrevScene->srv.get(),
			REX::W32::AsReal(rts[RE::RENDER_TARGETS::kMOTION_VECTOR].SRV),
			prevDepth->srv.get(),
			prevNormalWS->srv.get(),
			REX::W32::AsReal(rts[REFLECTANCE].SRV),
		};
		ID3D11UnorderedAccessView* uavs[] = { depth->uav.get(), texNormalRough->uav.get(), texRadiance->uav.get(), uavHiZMips[0].get(), normalWS->uav.get() };
		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
		// Under dynamic resolution only the top-left WorkSize region is written; clear the rest so
		// stale depth never reaches the HiZ mips.
		if (workW < outputSize[0] || workH < outputSize[1]) {
			const float farDepth[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
			context->ClearUnorderedAccessViewFloat(uavHiZMips[0].get(), farDepth);
		}
		context->CSSetShader(prepCS.get(), nullptr, 0);
		context->Dispatch((workW + 7) / 8, (workH + 7) / 8, 1);
		unbind();
		BuildHiZMips();
	}

	// Trace one lobe-sampled ray per work pixel.
	{
		TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Trace");
		ProfilePass profilePass("RadianceReflections::Trace");
		ID3D11ShaderResourceView* srvs[] = { depth->srv.get(), texNormalRough->srv.get(), texHiZ->srv.get() };
		ID3D11UnorderedAccessView* uavs[] = { texRay->uav.get(), texRayInfo->uav.get() };
		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
		context->CSSetShader(traceCS.get(), nullptr, 0);
		context->Dispatch((workW + 7) / 8, (workH + 7) / 8, 1);
		unbind();
	}

	// Resolve: reuse neighbouring rays under each pixel's own lobe, then the world probes for what no ray covered.
	{
		TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Resolve");
		ProfilePass profilePass("RadianceReflections::Resolve");
		ID3D11ShaderResourceView* srvs[] = {
			depth->srv.get(), texNormalRough->srv.get(), texRadiance->srv.get(), texRay->srv.get(),
			probes.farLayer, rcLight, texRayInfo->srv.get(), rcCascade, rcCascade ? probes.cascade1Share : nullptr
		};
		ID3D11UnorderedAccessView* uavs[] = { texReflection->uav.get(), texHitDist->uav.get() };
		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
		context->CSSetShader(resolveCS.get(), nullptr, 0);
		context->Dispatch((workW + 7) / 8, (workH + 7) / 8, 1);
		unbind();
	}

	// Denoise: temporal accumulation, then edge-aware a-trous passes with doubling steps.
	Texture2D* result = texReflection.get();
	auto* stats = texStats[current].get();
	if (settings.Temporal > 0.0f) {
		TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Temporal");
		ProfilePass profilePass("RadianceReflections::Temporal");
		auto* history = texHistory[current].get();
		ID3D11ShaderResourceView* srvs[] = {
			texReflection->srv.get(), texHistory[current ^ 1]->srv.get(), REX::W32::AsReal(rts[RE::RENDER_TARGETS::kMOTION_VECTOR].SRV), depth->srv.get(), prevDepth->srv.get(),
			texHitDist->srv.get(), texNormalRough->srv.get(), texStats[current ^ 1]->srv.get(), normalWS->srv.get(), prevNormalWS->srv.get()
		};
		ID3D11UnorderedAccessView* uavs[] = { history->uav.get(), stats->uav.get() };
		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
		context->CSSetShader(temporalCS.get(), nullptr, 0);
		context->Dispatch((workW + 7) / 8, (workH + 7) / 8, 1);
		unbind();
		result = history;
		hasHistory = true;
	} else {
		const float zero[4] = {};
		context->ClearUnorderedAccessViewFloat(stats->uav.get(), zero);
		hasHistory = false;
	}

	if (settings.SpatialPasses > 0) {
		TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Spatial");
		ProfilePass profilePass("RadianceReflections::Spatial");
		context->CSSetShader(spatialCS.get(), nullptr, 0);
		for (int pass = 0; pass < settings.SpatialPasses; ++pass) {
			cb.SpatialStep = 1u << pass;
			passCB->Update(&cb, sizeof(cb));
			auto* target = texFiltered[pass & 1].get();
			ID3D11ShaderResourceView* srvs[] = { result->srv.get(), depth->srv.get(), texNormalRough->srv.get(), texHitDist->srv.get(), stats->srv.get() };
			ID3D11UnorderedAccessView* uavs[] = { target->uav.get() };
			context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
			context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);
			context->Dispatch((workW + 7) / 8, (workH + 7) / 8, 1);
			unbind();
			result = target;
		}
	}

	// Upsample to full resolution for the deferred composite.
	{
		TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Pack");
		ProfilePass profilePass("RadianceReflections::Pack");
		ID3D11ShaderResourceView* srvs[] = { Util::GetCurrentSceneDepthSRV(), depth->srv.get(), result->srv.get(), texNormalRough->srv.get(), texHitDist->srv.get(),
			REX::W32::AsReal(rts[NORMALROUGHNESS].SRV) };
		ID3D11UnorderedAccessView* uavs[] = { texPacked->uav.get() };
		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
		context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		context->CSSetShader(packCS.get(), nullptr, 0);
		context->Dispatch(((uint)std::ceil(fullDyn.x) + 7) / 8, ((uint)std::ceil(fullDyn.y) + 7) / 8, 1);
		unbind();
		packedReady = true;
	}

	current ^= 1;
	drawnThisFrame = true;

	ID3D11Buffer* nullCB[] = { nullptr };
	ID3D11SamplerState* nullSamplers[3] = {};
	context->CSSetConstantBuffers(1, 1, nullCB);
	context->CSSetSamplers(0, 3, nullSamplers);
	context->CSSetShader(nullptr, nullptr, 0);
}

void RadianceReflections::CaptureScene(ID3D11ShaderResourceView* composited)
{
	// Only a frame that was traced has this frame's constants in passCB and a matching depth.
	const bool capture = drawnThisFrame && captureCS && composited && texPrevScene && Reflects();
	drawnThisFrame = false;
	if (!capture) {
		prevSceneValid = false;
		return;
	}
	TracyD3D11Zone(globals::state->tracyCtx, "RadianceReflections - Capture");
	ProfilePass profilePass("RadianceReflections::Capture");
	auto context = globals::d3d::context;
	ID3D11Buffer* cbs[] = { passCB->CB() };
	ID3D11Buffer* sharedBuffers[] = { globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	ID3D11SamplerState* samplers[] = { pointSampler.get(), linearSampler.get() };
	ID3D11UnorderedAccessView* uav = texPrevScene->uav.get();
	context->CSSetConstantBuffers(1, 1, cbs);
	context->CSSetConstantBuffers(5, 2, sharedBuffers);
	context->CSSetSamplers(0, 2, samplers);
	context->CSSetShaderResources(0, 1, &composited);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetShader(captureCS.get(), nullptr, 0);
	context->Dispatch((captureSize[0] + 7) / 8, (captureSize[1] + 7) / 8, 1);

	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	ID3D11Buffer* nullCB = nullptr;
	ID3D11SamplerState* nullSamplers[2] = {};
	context->CSSetShaderResources(0, 1, &nullSRV);
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	context->CSSetConstantBuffers(1, 1, &nullCB);
	context->CSSetSamplers(0, 2, nullSamplers);
	context->CSSetShader(nullptr, nullptr, 0);
	prevSceneValid = true;
}

#undef I18N_KEY_PREFIX
