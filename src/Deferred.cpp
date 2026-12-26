#include "Deferred.h"
#include "Features/ViewAtmosphere.h"

#include <DDSTextureLoader.h>

#include "I18n/I18n.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "VanillaBinding.h"

#include "Features/CSEditor.h"
#include "Features/CapsuleShadows.h"
#include "Features/DynamicCubemaps.h"
#include "Features/Effects11.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/FurShells.h"
#include "Features/ExtendedMaterials.h"
#include "Features/IBL.h"
#include "Features/NeuralRendering.h"
#include "Features/PhysicalSky.h"
#include "Features/RadianceCascades.h"
#include "Features/RadianceReflections.h"
#include "Features/ReverseZ.h"
#include "Features/Skylighting.h"
#include "Features/SnowDeformation.h"
#include "Features/SubsurfaceScattering.h"
#include "Features/TerrainBlending.h"
#include "Features/Upscaling.h"
#include "Features/VolumetricLighting.h"

#include "Hooks.h"

namespace
{
	/** The sun's cascaded shadow map depth array, which the engine renders before any shadow mask pass. */
	ID3D11ShaderResourceView* GetSunCascadeDepth()
	{
		return REX::W32::AsReal(globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kSHADOWMAPS_ESRAM].depthSRV);
	}
}

struct DepthStates
{
	ID3D11DepthStencilState* a[6][40];
};

struct BlendStates
{
	ID3D11BlendState* a[7][2][13][2];

	static BlendStates* GetSingleton()
	{
		static auto blendStates = reinterpret_cast<BlendStates*>(REL::RelocationID(524749, 411364).address());
		return blendStates;
	}
};

void SetupRenderTarget(RE::RENDER_TARGET target, D3D11_TEXTURE2D_DESC texDesc, D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc, D3D11_RENDER_TARGET_VIEW_DESC rtvDesc, D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc, DXGI_FORMAT format, uint bindFlags, const char* name)
{
	auto renderer = globals::game::renderer;
	auto device = globals::d3d::device;

	texDesc.BindFlags = bindFlags;
	texDesc.Format = format;
	srvDesc.Format = format;
	rtvDesc.Format = format;
	uavDesc.Format = format;

	auto& data = renderer->GetRuntimeData().renderTargets[target];

	if (data.UAV) {
		data.UAV->Release();
		data.UAV = nullptr;
	}
	if (data.RTV) {
		data.RTV->Release();
		data.RTV = nullptr;
	}
	if (data.SRVCopy) {
		data.SRVCopy->Release();
		data.SRVCopy = nullptr;
	}
	if (data.SRV) {
		data.SRV->Release();
		data.SRV = nullptr;
	}
	if (data.textureCopy) {
		data.textureCopy->Release();
		data.textureCopy = nullptr;
	}
	if (data.texture) {
		data.texture->Release();
		data.texture = nullptr;
	}

	DX::ThrowIfFailed(device->CreateTexture2D(&texDesc, nullptr, REX::W32::AsReal(&data.texture)));

	if (texDesc.BindFlags & D3D11_BIND_SHADER_RESOURCE)
		DX::ThrowIfFailed(device->CreateShaderResourceView(REX::W32::AsReal(data.texture), &srvDesc, REX::W32::AsReal(&data.SRV)));

	if (texDesc.BindFlags & D3D11_BIND_RENDER_TARGET)
		DX::ThrowIfFailed(device->CreateRenderTargetView(REX::W32::AsReal(data.texture), &rtvDesc, REX::W32::AsReal(&data.RTV)));

	if (texDesc.BindFlags & D3D11_BIND_UNORDERED_ACCESS)
		DX::ThrowIfFailed(device->CreateUnorderedAccessView(REX::W32::AsReal(data.texture), &uavDesc, REX::W32::AsReal(&data.UAV)));

	Util::SetResourceName(REX::W32::AsReal(data.texture), "%s", name);
	Util::SetResourceName(REX::W32::AsReal(data.SRV), "%s SRV", name);
	Util::SetResourceName(REX::W32::AsReal(data.RTV), "%s RTV", name);
	Util::SetResourceName(REX::W32::AsReal(data.UAV), "%s UAV", name);
}

void Deferred::SetupResources()
{
	auto renderer = globals::game::renderer;

	{
		auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];

		D3D11_TEXTURE2D_DESC texDesc{};
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc = {};
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc = {};
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc = {};

		REX::W32::AsReal(main.texture)->GetDesc(&texDesc);
		REX::W32::AsReal(main.SRV)->GetDesc(&srvDesc);
		REX::W32::AsReal(main.RTV)->GetDesc(&rtvDesc);
		REX::W32::AsReal(main.UAV)->GetDesc(&uavDesc);

		// Available targets:
		// MAIN ONLY ALPHA
		// WATER REFLECTIONS
		// BLURFULL_BUFFER
		// LENSFLAREVIS
		// SAO DOWNSCALED
		// SAO CAMERAZ+MIP_LEVEL_0_ESRAM
		// SAO_RAWAO_DOWNSCALED
		// SAO_RAWAO_PREVIOUS_DOWNSCALDE
		// SAO_TEMP_BLUR_DOWNSCALED
		// INDIRECT
		// INDIRECT_DOWNSCALED
		// RAWINDIRECT
		// RAWINDIRECT_DOWNSCALED
		// RAWINDIRECT_PREVIOUS
		// RAWINDIRECT_PREVIOUS_DOWNSCALED
		// RAWINDIRECT_SWAP
		// VOLUMETRIC_LIGHTING_HALF_RES
		// VOLUMETRIC_LIGHTING_BLUR_HALF_RES
		// VOLUMETRIC_LIGHTING_QUARTER_RES
		// VOLUMETRIC_LIGHTING_BLUR_QUARTER_RES
		// TEMPORAL_AA_WATER_1
		// TEMPORAL_AA_WATER_2

		// Albedo
		SetupRenderTarget(ALBEDO, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Albedo");
		// Specular
		SetupRenderTarget(SPECULAR, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Specular");
		// Reflectance
		SetupRenderTarget(REFLECTANCE, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Reflectance");
		// Normal + Roughness
		SetupRenderTarget(NORMALROUGHNESS, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R10G10B10A2_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::NormalRoughness");
		// Masks
		SetupRenderTarget(MASKS, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R11G11B10_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Masks");
		// Masks2 (vertexAO, 16-bit to allow blending)
		SetupRenderTarget(MASKS2, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16_UNORM, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Masks2");

		// TAA water history buffers need RGBA16: alpha stores premultiplied coverage for ISWaterBlend
		SetupRenderTarget(RE::RENDER_TARGETS::kWATER_1, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Water1");
		SetupRenderTarget(RE::RENDER_TARGETS::kWATER_2, texDesc, srvDesc, rtvDesc, uavDesc, DXGI_FORMAT_R16G16B16A16_FLOAT, D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, "Deferred::Water2");
	}

	{
		auto device = globals::d3d::device;

		D3D11_SAMPLER_DESC samplerDesc = {};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxAnisotropy = 1;
		samplerDesc.MinLOD = 0;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &linearSampler));
		Util::SetResourceName(linearSampler, "Deferred::LinearSampler");

		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_POINT;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, &pointSampler));
		Util::SetResourceName(pointSampler, "Deferred::PointSampler");
	}

	// Directional shadow structured buffer (t98): CPU-written each frame, read-only on GPU.
	// One element holds the sun cascade data uploaded from BSShadowDirectionalLight.
	{
		D3D11_BUFFER_DESC sbDesc{};
		sbDesc.Usage = D3D11_USAGE_DYNAMIC;
		sbDesc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		sbDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		sbDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		sbDesc.StructureByteStride = sizeof(DirectionalShadowLightData);
		sbDesc.ByteWidth = sizeof(DirectionalShadowLightData);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = 1;

		delete directionalShadowLights;
		directionalShadowLights = new Buffer(sbDesc, nullptr, "Deferred::DirectionalShadowLights");
		directionalShadowLights->CreateSRV(srvDesc);

		delete debugViewCB;
		debugViewCB = nullptr;
	}
}

void Deferred::ReflectionsPrepasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Reflections Prepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto state = globals::state;

	state->activeReflections = true;
	globals::features::viewAtmosphere.Unbind();
	state->UpdateSharedData(false, false);

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	Feature::ForEachLoadedFeature("ReflectionsPrepass", [](Feature* feature) { feature->ReflectionsPrepass(); }, true);
	globals::features::viewAtmosphere.RenderReflection();
}

void Deferred::EarlyPrepasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Early Prepass");

	sceneDepthFinal = false;

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	globals::state->UpdateSharedData(false, true);

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	// Shadow maps have just been rendered — upload BSShadowDirectionalLight data to t98.
	CopyShadowLightData();

	Feature::ForEachLoadedFeature("EarlyPrepass", [](Feature* feature) { feature->EarlyPrepass(); }, true);
}

void Deferred::PrepassPasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Prepass");

	auto shaderCache = globals::shaderCache;

	if (!shaderCache->IsEnabled())
		return;

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	globals::features::viewAtmosphere.Prepare();
	Feature::ForEachLoadedFeature("Prepass", [](Feature* feature) { feature->Prepass(); }, true);
	Feature::ForEachLoadedFeature("PostPrepass", [](Feature* feature) { feature->PostPrepass(); }, true);
	globals::features::viewAtmosphere.Render();
}

void Deferred::StartDeferred()
{
	sceneDepthFinal = false;
	if (!globals::state->inWorld)
		return;
	globals::state->UpdateSharedData(true, false);

	auto shadowState = globals::game::shadowState;
	auto& renderTargets = shadowState->GetRuntimeData().renderTargets;
	auto& setRenderTargetMode = shadowState->GetRuntimeData().setRenderTargetMode;
	auto& stateUpdateFlags = shadowState->GetRuntimeData().stateUpdateFlags;

	// Backup original render targets
	for (uint i = 0; i < 4; i++) {
		forwardRenderTargets[i] = renderTargets[i];
	}

	RE::RENDER_TARGET targets[8]{
		RE::RENDER_TARGET::kMAIN,
		RE::RENDER_TARGET::kMOTION_VECTOR,
		NORMALROUGHNESS,
		ALBEDO,
		SPECULAR,
		REFLECTANCE,
		MASKS,
		MASKS2
	};

	for (uint i = 2; i < 8; i++) {
		renderTargets[i] = targets[i];                                             // We must use unused targets to be indexable
		setRenderTargetMode[i] = RE::BSGraphics::SetRenderTargetMode::SRTM_CLEAR;  // Dirty from last frame, this calls ClearRenderTargetView once
	}

	stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	deferredPass = true;

	{
		auto context = globals::d3d::context;

		ID3D11Buffer* buffers[1] = { *globals::game::perFrame.get() };
		context->CSSetConstantBuffers(12, 1, buffers);
	}

	PrepassPasses();

	OverrideBlendStates();
}

void Deferred::DeferredPasses()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "Deferred");

	auto renderer = globals::game::renderer;
	auto context = globals::d3d::context;

	{
		ID3D11Buffer* buffers[1] = { *globals::game::perFrame };
		context->CSSetConstantBuffers(12, 1, buffers);
	}

	auto specular = renderer->GetRuntimeData().renderTargets[SPECULAR];
	auto albedo = renderer->GetRuntimeData().renderTargets[ALBEDO];
	auto normalRoughness = renderer->GetRuntimeData().renderTargets[NORMALROUGHNESS];
	auto masks = renderer->GetRuntimeData().renderTargets[MASKS];
	auto masks2 = renderer->GetRuntimeData().renderTargets[MASKS2];

	auto main = renderer->GetRuntimeData().renderTargets[forwardRenderTargets[0]];
	auto normals = renderer->GetRuntimeData().renderTargets[forwardRenderTargets[2]];
	auto depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	// Publish the finished opaque depth before any post-geometry pass reads it. The z-prepass
	// depth omits alpha-tested geometry (rocks, cliffs, road edges), so GI, SSS and the
	// composite would otherwise see the background where those objects stand. Water also
	// samples this copy for edge fade and refraction.
	auto finalDepthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];
	context->CopyResource(REX::W32::AsReal(finalDepthCopy.texture), REX::W32::AsReal(depth.texture));
	sceneDepthFinal = true;

	// The pages the terrain shaders sample next frame: nothing is bound as a depth target here.
	if (globals::features::extendedMaterials.loaded)
		globals::features::extendedMaterials.terrainVT.DispatchFeedback(REX::W32::AsReal(finalDepthCopy.depthSRV));
	auto reflectance = renderer->GetRuntimeData().renderTargets[REFLECTANCE];

	auto motionVectors = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];

	bool interior = Util::IsInterior();

	auto& skylighting = globals::features::skylighting;

	// Radiance Cascades GI: its light and AO are applied in the deferred composite (t15).
	auto& radianceCascades = globals::features::radianceCascades;
	if (radianceCascades.loaded) {
		radianceCascades.RefreshE11Overlay();
		radianceCascades.Draw();
	}

	auto& radianceReflections = globals::features::radianceReflections;
	if (radianceReflections.loaded)
		radianceReflections.Draw();

	auto dispatchCount = Util::GetScreenDispatchCount(true);

	auto& sss = globals::features::subsurfaceScattering;
	if (sss.loaded)
		sss.DrawSSS();

	auto& dynamicCubemaps = globals::features::dynamicCubemaps;
	if (dynamicCubemaps.loaded)
		dynamicCubemaps.UpdateCubemap();

	auto& ibl = globals::features::ibl;

	auto& capsuleShadows = globals::features::capsuleShadows;
	if (capsuleShadows.loaded)
		capsuleShadows.Draw();

	// Matches SKYLIGHTING_COVERAGE_REGISTER in DeferredCompositeCS.hlsl; t17 is SharedData::DepthTexture
	constexpr UINT SKYLIGHTING_COVERAGE_SLOT = 18;
	auto& physSky = globals::features::physicalSky;
	constexpr UINT PHYSICAL_SKY_SLOT = 20;
	// Matches RrTexture in DeferredCompositeCS.hlsl.
	constexpr UINT RADIANCE_REFLECTIONS_SLOT = 27;

	// Deferred Composite
	{
		TracyD3D11Zone(globals::state->tracyCtx, "Deferred Composite");

		const bool skylightingReady = skylighting.loaded && skylighting.texProbeArray;
		ID3D11ShaderResourceView* skylightingProbes = skylightingReady ? skylighting.texProbeArray->srv.get() : nullptr;
		ID3D11ShaderResourceView* srvs[17]{
			REX::W32::AsReal(specular.SRV),                                                       // t0  SpecularTexture
			REX::W32::AsReal(albedo.SRV),                                                         // t1  AlbedoTexture
			REX::W32::AsReal(normalRoughness.SRV),                                                // t2  NormalRoughnessTexture
			REX::W32::AsReal(masks.SRV),                                                          // t3  MasksTexture
			Util::GetCurrentSceneDepthSRV(false),                                                 // t4  DepthTexture (24/32-bit; HLSL type baked at compile via TERRAIN_BLENDING)
			dynamicCubemaps.loaded ? REX::W32::AsReal(reflectance.SRV) : nullptr,                 // t5  ReflectanceTexture
			dynamicCubemaps.loaded ? dynamicCubemaps.envTexture->srv.get() : nullptr,             // t6  EnvTexture
			dynamicCubemaps.loaded ? dynamicCubemaps.envReflectionsTexture->srv.get() : nullptr,  // t7  EnvReflectionsTexture
			dynamicCubemaps.loaded ? skylightingProbes : nullptr,                                 // t8  SkylightingProbeArray
			radianceCascades.loaded ? radianceCascades.GetCompositeAmbientSRV() : nullptr,        // t9  RcAmbientTexture (Radiance Cascades GI)
			radianceCascades.loaded ? radianceCascades.GetCompositeBentNormalSRV() : nullptr,     // t10 RcBentNormalTexture (Radiance Cascades GI)
			ibl.loaded ? ibl.envIBLTexture->srv.get() : nullptr,                                  // t11 EnvIBLTexture
			ibl.loaded ? ibl.skyIBLTexture->srv.get() : nullptr,                                  // t12 SkyIBLTexture
			nullptr,                                                                              // t13
			REX::W32::AsReal(masks2.SRV),                                                         // t14 Masks2Texture (vertexAO)
			radianceCascades.loaded ? radianceCascades.GetCompositeSRV() : nullptr,               // t15 RcTexture (Radiance Cascades GI)
			capsuleShadows.loaded ? capsuleShadows.GetOcclusionSRV() : nullptr,                   // t16 CapsuleOcclusionTexture
		};
		ID3D11ShaderResourceView* skylightingCoverageSrvs[2]{
			skylightingReady ? skylighting.texProbeCoverage->srv.get() : nullptr,    // t18 SkylightingProbeCoverage
			skylightingReady ? skylighting.texZenithOcclusion->srv.get() : nullptr,  // t19 SkylightingZenithDepth
		};

		if (dynamicCubemaps.loaded || capsuleShadows.loaded)
			context->CSSetSamplers(0, 1, &linearSampler);

		context->CSSetShaderResources(0, ARRAYSIZE(srvs), srvs);
		context->CSSetShaderResources(SKYLIGHTING_COVERAGE_SLOT, ARRAYSIZE(skylightingCoverageSrvs), skylightingCoverageSrvs);
		ID3D11ShaderResourceView* physSkySrvs[5]{
			physSky.loaded ? physSky.texApLut->srv.get() : nullptr,
			physSky.loaded ? physSky.texApShadow->srv.get() : nullptr,
			physSky.loaded && physSky.texVolTr ? physSky.texVolTr->srv.get() : nullptr,
			physSky.loaded && physSky.texVolLum ? physSky.texVolLum->srv.get() : nullptr,
			physSky.loaded && physSky.texShadowVolume ? physSky.texShadowVolume->srv.get() : nullptr,
		};
		context->CSSetShaderResources(PHYSICAL_SKY_SLOT, ARRAYSIZE(physSkySrvs), physSkySrvs);
		ID3D11ShaderResourceView* rrSrv = radianceReflections.loaded ? radianceReflections.GetCompositeSRV() : nullptr;
		context->CSSetShaderResources(RADIANCE_REFLECTIONS_SLOT, 1, &rrSrv);
		if (physSky.loaded) {
			ID3D11SamplerState* skySampler = physSky.sampSv.get();
			context->CSSetSamplers(1, 1, &skySampler);
		}
		globals::features::viewAtmosphere.Bind(true);

		ID3D11UnorderedAccessView* uavs[3]{ REX::W32::AsReal(main.UAV), REX::W32::AsReal(normals.UAV), REX::W32::AsReal(motionVectors.UAV) };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

		if (debugView != DebugView::Off) {
			if (!debugViewCB) {
				debugViewCB = new ConstantBuffer(ConstantBufferDesc<DebugViewCB>(), "Deferred::DebugViewCB");
			}
			DebugViewCB cb{};
			cb.mode = static_cast<uint>(debugView);
			debugViewCB->Update(cb);

			ID3D11Buffer* debugBuf = debugViewCB->CB();
			context->CSSetConstantBuffers(13, 1, &debugBuf);
		}

		auto shader = interior ? GetComputeMainCompositeInterior() : GetComputeMainComposite();
		context->CSSetShader(shader, nullptr, 0);

		{
			TracyD3D11Zone(globals::state->tracyCtx, "Deferred Composite - Dispatch");
			globals::profiler->BeginPass("DeferredComposite");
			context->Dispatch(dispatchCount.x, dispatchCount.y, 1);
			globals::profiler->EndPass();
		}
	}

	// Clear
	{
		ID3D11ShaderResourceView* views[17]{};
		context->CSSetShaderResources(0, ARRAYSIZE(views), views);
		context->CSSetShaderResources(SKYLIGHTING_COVERAGE_SLOT, 2, views);
		context->CSSetShaderResources(PHYSICAL_SKY_SLOT, 5, views);
		context->CSSetShaderResources(RADIANCE_REFLECTIONS_SLOT, 1, views);

		ID3D11UnorderedAccessView* uavs[3]{ nullptr, nullptr, nullptr };
		context->CSSetUnorderedAccessViews(0, ARRAYSIZE(uavs), uavs, nullptr);

		ID3D11Buffer* buffers[1] = { nullptr };
		context->CSSetConstantBuffers(12, 1, buffers);

		if (debugViewCB) {
			ID3D11Buffer* nullDebugBuf = nullptr;
			context->CSSetConstantBuffers(13, 1, &nullDebugBuf);
		}
		ID3D11SamplerState* samplers[2]{ nullptr, nullptr };
		context->CSSetSamplers(0, ARRAYSIZE(samplers), samplers);

		context->CSSetShader(nullptr, nullptr, 0);
	}

	// Keep the finished image for next frame's reflections.
	radianceReflections.CaptureScene(radianceReflections.loaded ? REX::W32::AsReal(main.SRV) : nullptr);

	if (dynamicCubemaps.loaded)
		dynamicCubemaps.PostDeferred();

	if (globals::features::effects11.loaded) {
		globals::features::effects11.DrawVolumetricRays();
		globals::features::effects11.DrawSunRays();
	}

	if (globals::features::volumetricLighting.loaded)
		globals::features::volumetricLighting.DrawSunRays();
}

void Deferred::EndDeferred()
{
	if (!deferredPass)
		return;

	auto shadowState = globals::game::shadowState;
	auto& renderTargets = shadowState->GetRuntimeData().renderTargets;
	auto& stateUpdateFlags = shadowState->GetRuntimeData().stateUpdateFlags;

	// Do not render to our targets past this point
	for (uint i = 0; i < 4; i++) {
		renderTargets[i] = forwardRenderTargets[i];
	}

	for (uint i = 4; i < 8; i++) {
		renderTargets[i] = RE::RENDER_TARGET::kNONE;
	}

	auto context = globals::d3d::context;
	context->OMSetRenderTargets(0, nullptr, nullptr);  // Unbind all bound render targets

	DeferredPasses();  // Perform deferred passes and composite forward buffers

	// The composite has consumed the decal-blended AO; restore Masks2 for forward lighting categories.
	if (globals::features::neuralRendering.loaded)
		globals::features::neuralRendering.RestoreCategories();

	stateUpdateFlags.set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);  // Run OMSetRenderTargets again

	deferredPass = false;

	ResetBlendStates();
}

void Deferred::OverrideBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	static std::once_flag setup;
	std::call_once(setup, [&]() {
		auto device = globals::d3d::device;

		for (int a = 0; a < 7; a++) {
			for (int b = 0; b < 2; b++) {
				for (int c = 0; c < 13; c++) {
					for (int d = 0; d < 2; d++) {
						forwardBlendStates[a][b][c][d] = blendStates->a[a][b][c][d];

						if (auto blendState = forwardBlendStates[a][b][c][d]) {
							D3D11_BLEND_DESC blendDesc;
							forwardBlendStates[a][b][c][d]->GetDesc(&blendDesc);

							blendDesc.IndependentBlendEnable = true;

							// Default to original blending method
							for (int i = 1; i < 8; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = blendDesc.RenderTarget[0].SrcBlend;
								blendDesc.RenderTarget[i].DestBlend = blendDesc.RenderTarget[0].DestBlend;
								blendDesc.RenderTarget[i].BlendOp = blendDesc.RenderTarget[0].BlendOp;
								blendDesc.RenderTarget[i].SrcBlendAlpha = blendDesc.RenderTarget[0].SrcBlendAlpha;
								blendDesc.RenderTarget[i].DestBlendAlpha = blendDesc.RenderTarget[0].DestBlendAlpha;
								blendDesc.RenderTarget[i].BlendOpAlpha = blendDesc.RenderTarget[0].BlendOpAlpha;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = blendDesc.RenderTarget[0].RenderTargetWriteMask;
							}

							// Normals and motion vectors must use alpha blending
							for (int i = 1; i < 3; i++) {
								blendDesc.RenderTarget[i].BlendEnable = blendDesc.RenderTarget[0].BlendEnable;
								blendDesc.RenderTarget[i].SrcBlend = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOp = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
								blendDesc.RenderTarget[i].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
								blendDesc.RenderTarget[i].BlendOpAlpha = D3D11_BLEND_OP_ADD;
								blendDesc.RenderTarget[i].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
							}

							DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, &deferredBlendStates[a][b][c][d]));
						} else {
							deferredBlendStates[a][b][c][d] = nullptr;
						}
					}
				}
			}
		}
	});

	// Set modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = deferredBlendStates[a][b][c][d];
				}
			}
		}
	}

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

void Deferred::ResetBlendStates()
{
	auto blendStates = BlendStates::GetSingleton();

	// Restore modified blend states
	for (int a = 0; a < 7; a++) {
		for (int b = 0; b < 2; b++) {
			for (int c = 0; c < 13; c++) {
				for (int d = 0; d < 2; d++) {
					blendStates->a[a][b][c][d] = forwardBlendStates[a][b][c][d];
				}
			}
		}
	}

	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_ALPHA_BLEND);
}

template <typename T>
void Deferred::SetShadowCascadeParameters(T& lightData, DirectionalShadowLightData& dd, const RE::BSShadowDirectionalLight& sun)
{
	const auto count = std::min(lightData.shadowmapDescriptors.size(), static_cast<uint32_t>(std::size(dd.ShadowProj)));
	for (uint32_t i = 0; i < count; i++) {
		auto proj = DirectX::XMLoadFloat4x4(reinterpret_cast<const DirectX::XMFLOAT4X4*>(&lightData.shadowmapDescriptors[i].lightTransform));
		DirectX::XMStoreFloat4x4(&dd.ShadowProj[i], proj);

		DirectX::XMMATRIX invProj = DirectX::XMMatrixInverse(nullptr, proj);
		DirectX::XMStoreFloat4x4(&dd.InvShadowProj[i], invProj);
	}

	constexpr auto distant = static_cast<uint32_t>(std::extent_v<decltype(dd.ShadowProj)>);
	if (sun.shadowMapCount > distant && lightData.shadowmapDescriptors.size() > distant) {
		dd.DistantEndSplit = sun.GetShadowDirectionalLightRuntimeData().endSplitDistances[distant];
		dd.DistantShadowProj = *reinterpret_cast<const DirectX::XMFLOAT4X4*>(&lightData.shadowmapDescriptors[distant].lightTransform);
	}
}

void Deferred::CopyShadowLightData()
{
	ZoneScoped;
	TracyD3D11Zone(globals::state->tracyCtx, "CopyShadowLightData");
	directionalShadowDataFrame = UINT32_MAX;

	auto* shadowSceneNode = globals::game::smState->shadowSceneNode[0];
	if (!shadowSceneNode)
		return;

	auto* sunShadowLight = shadowSceneNode->GetRuntimeData().sunShadowDirLight;
	if (!sunShadowLight)
		return;

	DirectionalShadowLightData dd{};
	auto context = globals::d3d::context;

	auto& dirData = sunShadowLight->GetShadowDirectionalLightRuntimeData();
	dd.EndSplitDistances = { dirData.endSplitDistances[0], dirData.endSplitDistances[1] };
	dd.StartSplitDistances = { dirData.startSplitDistances[0], dirData.startSplitDistances[1] };

	SetShadowCascadeParameters(sunShadowLight->GetRuntimeData(), dd, *sunShadowLight);

	D3D11_MAPPED_SUBRESOURCE mapped{};
	DX::ThrowIfFailed(context->Map(directionalShadowLights->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
	memcpy(mapped.pData, &dd, sizeof(DirectionalShadowLightData));
	context->Unmap(directionalShadowLights->resource.get(), 0);
	directionalShadowDataFrame = globals::state->frameCount;

	ID3D11ShaderResourceView* srv = directionalShadowLights->srv.get();
	context->PSSetShaderResources(98, 1, &srv);
}

void Deferred::CaptureDirectionalShadowMap()
{
	directionalShadowMap = nullptr;
	directionalShadowMapFrame = UINT32_MAX;
	if (!globals::state->HasDirectionalShadows())
		return;

	winrt::com_ptr<ID3D11ShaderResourceView> shadowMap;
	globals::d3d::context->PSGetShaderResources(4, 1, shadowMap.put());
	if (!shadowMap)
		return;

	D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
	shadowMap->GetDesc(&desc);
	if (desc.ViewDimension != D3D11_SRV_DIMENSION_TEXTURE2DARRAY || desc.Texture2DArray.ArraySize < 2)
		return;

	directionalShadowMap = std::move(shadowMap);
	directionalShadowMapFrame = globals::state->frameCount;
}

ID3D11ShaderResourceView* Deferred::GetDirectionalShadowMap() const
{
	const auto frame = globals::state->frameCount;
	if (directionalShadowDataFrame != frame || !globals::state->HasDirectionalShadows())
		return nullptr;
	if (directionalShadowMapFrame == frame)
		return directionalShadowMap.get();
	// Sunlit interiors can render cascades without drawing the vanilla shadow mask.
	return Util::IsInterior() ? GetSunCascadeDepth() : nullptr;
}

void Deferred::ClearShaderCache()
{
	if (mainCompositeCS) {
		mainCompositeCS->Release();
		mainCompositeCS = nullptr;
	}
	if (mainCompositeInteriorCS) {
		mainCompositeInteriorCS->Release();
		mainCompositeInteriorCS = nullptr;
	}
}

void Deferred::DrawSettings()
{
	const char* items[] = {
		T("menu.advanced.deferred_debug_view.off", "Off"),
		T("menu.advanced.deferred_debug_view.albedo", "Albedo"),
		T("menu.advanced.deferred_debug_view.reflectance", "Reflectance"),
		T("menu.advanced.deferred_debug_view.normal", "Normal"),
		T("menu.advanced.deferred_debug_view.roughness", "Roughness"),
		T("menu.advanced.deferred_debug_view.mask", "Mask"),
		T("menu.advanced.deferred_debug_view.diffuse", "Diffuse"),
		T("menu.advanced.deferred_debug_view.specular", "Specular"),
		T("menu.advanced.deferred_debug_view.indirect_light", "Indirect Light"),
		T("menu.advanced.deferred_debug_view.reflections", "Reflections"),
		T("menu.advanced.deferred_debug_view.dynamic_cubemaps", "Dynamic Cubemaps"),
		T("menu.advanced.deferred_debug_view.diffuse_lighting", "Diffuse Lighting"),
		T("menu.advanced.deferred_debug_view.ambient_occlusion", "Ambient Occlusion")
	};

	int current = static_cast<int>(debugView);
	if (ImGui::Combo(T("menu.advanced.deferred_debug_view", "Deferred Debug View"), &current, items, IM_ARRAYSIZE(items))) {
		DebugView next = static_cast<DebugView>(current);
		bool wasOff = debugView == DebugView::Off;
		bool nowOff = next == DebugView::Off;
		debugView = next;
		if (wasOff != nowOff)
			ClearShaderCache();
	}
}

void Deferred::Hooks::PostWater_SetCamera::thunk(void* graphicsState, RE::NiCamera* camera, uint32_t flags)
{
	func(graphicsState, camera, flags);
	globals::features::viewAtmosphere.CompositeAfterWater();
}

void Deferred::Hooks::InstallPostWaterHook()
{
	const auto address = REL::RelocationID(99939, 106584).address();
	DWORD64 imageBase = 0;
	const auto* entry = RtlLookupFunctionEntry(address, &imageBase, nullptr);
	if (!entry) {
		logger::error("Deferred post-water function bounds were not found; retaining existing composition.");
		return;
	}
	constexpr std::array<uint8_t, 19> pattern = { 0x48, 0x8B, 0x53, 0x10, 0x48, 0x8D, 0x0D, 0, 0, 0, 0, 0x44, 0x8B, 0xC7, 0xE8, 0, 0, 0, 0 };
	std::uintptr_t callSite = 0;
	for (auto p = address; p + pattern.size() <= imageBase + entry->EndAddress; ++p) {
		const auto* bytes = reinterpret_cast<const uint8_t*>(p);
		bool match = true;
		for (size_t i = 0; i < pattern.size(); ++i)
			if ((i < 7 || (i >= 11 && i < 15)) && bytes[i] != pattern[i])
				match = false;
		if (!match)
			continue;
		if (callSite) {
			logger::error("Deferred post-water boundary is ambiguous; retaining existing composition.");
			return;
		}
		callSite = p + 14;
	}
	if (!callSite) {
		logger::error("Deferred post-water boundary was not found; retaining existing composition.");
		return;
	}
	const auto cameraTarget = callSite + 5 + *reinterpret_cast<const int32_t*>(callSite + 1);
	if (cameraTarget != REL::RelocationID(75694, 77503).address()) {
		logger::error("Deferred post-water camera call was modified; retaining existing composition.");
		return;
	}
	if (SKSE::GetTrampoline().free_size() < 42) {
		logger::error("Deferred post-water hook skipped: SKSE trampoline is full; retaining existing composition.");
		return;
	}
	stl::write_thunk_call<PostWater_SetCamera>(callSite);
	globals::deferred->postWaterHookInstalled = true;
}

ID3D11ComputeShader* Deferred::GetComputeMainComposite()
{
	if (!mainCompositeCS) {
		logger::debug("Compiling DeferredCompositeCS");

		std::vector<std::pair<const char*, const char*>> defines;

		if (debugView != DebugView::Off)
			defines.push_back({ "DEBUG_VIEW", nullptr });

		if (globals::features::dynamicCubemaps.loaded)
			defines.push_back({ "DYNAMIC_CUBEMAPS", nullptr });

		if (globals::features::skylighting.loaded)
			defines.push_back({ "SKYLIGHTING", nullptr });

		if (globals::features::radianceCascades.loaded)
			defines.push_back({ "RADIANCE_CASCADES", nullptr });

		if (globals::features::radianceReflections.loaded)
			defines.push_back({ "RADIANCE_REFLECTIONS", nullptr });

		if (globals::features::capsuleShadows.loaded)
			defines.push_back({ "CAPSULE_SHADOWS", nullptr });

		if (globals::features::ibl.loaded)
			defines.push_back({ "IBL", nullptr });

		if (globals::features::physicalSky.loaded)
			defines.push_back({ "PHYSICAL_SKY", nullptr });

		// TERRAIN_BLENDING flips DepthTexture's HLSL type from `Texture2D<unorm float>`
		// (R24_UNORM_X8_TYPELESS game depth) to `Texture2D<float>` (R32_FLOAT blendedDepth).
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ "TERRAIN_BLENDING", nullptr });

		mainCompositeCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\DeferredCompositeCS.hlsl", defines, "cs_5_0"));
	}
	return mainCompositeCS;
}

ID3D11ComputeShader* Deferred::GetComputeMainCompositeInterior()
{
	if (!mainCompositeInteriorCS) {
		logger::debug("Compiling DeferredCompositeCS INTERIOR");

		std::vector<std::pair<const char*, const char*>> defines;
		defines.push_back({ "INTERIOR", nullptr });

		if (debugView != DebugView::Off)
			defines.push_back({ "DEBUG_VIEW", nullptr });

		if (globals::features::dynamicCubemaps.loaded)
			defines.push_back({ "DYNAMIC_CUBEMAPS", nullptr });

		if (globals::features::radianceCascades.loaded)
			defines.push_back({ "RADIANCE_CASCADES", nullptr });

		if (globals::features::radianceReflections.loaded)
			defines.push_back({ "RADIANCE_REFLECTIONS", nullptr });

		if (globals::features::capsuleShadows.loaded)
			defines.push_back({ "CAPSULE_SHADOWS", nullptr });

		if (globals::features::ibl.loaded)
			defines.push_back({ "IBL", nullptr });

		// TERRAIN_BLENDING flips DepthTexture's HLSL type from `Texture2D<unorm float>`
		// (R24_UNORM_X8_TYPELESS game depth) to `Texture2D<float>` (R32_FLOAT blendedDepth).
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ "TERRAIN_BLENDING", nullptr });

		mainCompositeInteriorCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\DeferredCompositeCS.hlsl", defines, "cs_5_0"));
	}
	return mainCompositeInteriorCS;
}

void Deferred::Hooks::Main_RenderShadowMaps::thunk()
{
	globals::state->DispatchSceneTransitions();
	if (globals::features::snowDeformation.loaded)
		globals::features::snowDeformation.UpdateFieldOnce();
	// Pair setup and cleanup even if the toggle changes during rendering.
	const bool enabled = globals::shaderCache->IsEnabled();
	if (enabled)
		Feature::ForEachLoadedFeature("PreShadowMaps", [](Feature* feature) { feature->PreShadowMaps(); }, true, &Feature::WantsPreShadowMapsHook);
	func();
	if (enabled)
		Feature::ForEachLoadedFeature("PostShadowMaps", [](Feature* feature) { feature->PostShadowMaps(); }, true, &Feature::WantsPostShadowMapsHook);
	globals::deferred->EarlyPrepasses();
};

void Deferred::Hooks::Main_RenderWorld::thunk(bool a1)
{
	auto* const state = globals::state;
	state->DispatchSceneTransitions();
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	state->inWorld = true;
	state->worldRenderedThisFrame = true;
	func(a1);

	state->inWorld = false;
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
};

void Deferred::Hooks::Main_RenderWorld_Start::thunk(RE::BSBatchRenderer* This, uint32_t StartRange, uint32_t EndRanges, uint32_t RenderFlags, int GeometryGroup)
{
	if (globals::shaderCache->IsEnabled() && globals::state->inWorld) {
		// Here is where the first opaque objects start rendering
		globals::deferred->StartDeferred();
	}

	func(This, StartRange, EndRanges, RenderFlags, GeometryGroup);  // RenderBatches
};

void Deferred::Hooks::Main_RenderWorld_BlendedDecals::thunk(RE::BSShaderAccumulator* This, uint32_t RenderFlags)
{
	auto deferred = globals::deferred;

	if (globals::shaderCache->IsEnabled() && globals::state->inWorld) {
		auto& terrainBlending = globals::features::terrainBlending;
		// Defer terrain rendering until after everything else
		if ((terrainBlending.loaded && terrainBlending.settings.Enabled) || terrainBlending.useTerrainVT) {
			terrainBlending.RenderTerrainBlendingPasses();
		}

		// Snapshot Masks2 categories before the blended decals alpha-blend into them.
		auto& neuralRendering = globals::features::neuralRendering;
		if (neuralRendering.loaded)
			neuralRendering.CaptureCategories();
	}

	auto& furShells = globals::features::furShells;
	if (furShells.loaded)
		furShells.RenderDeferredShells();

	// Deferred blended decals

	func(This, RenderFlags);

	if (globals::state->inWorld) {
		globals::game::worldFrameBufferCached = globals::game::frameBufferCached;
		globals::game::worldFrameBufferFrame = globals::state->frameCount;
	}

	deferred->EndDeferred();

	// Copy depth from before water, unless DeferredPasses already did
	if (!deferred->sceneDepthFinal) {
		auto renderer = globals::game::renderer;
		auto context = globals::d3d::context;

		auto depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		auto depthCopy = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kPOST_ZPREPASS_COPY];

		context->CopyResource(REX::W32::AsReal(depthCopy.texture), REX::W32::AsReal(depth.texture));
	}

	// After this point, water starts rendering
};

void Deferred::RenderReflectionFaces(RE::NiAVObject* a_camera, int a_faces, bool a_silhouette, bool a_clearScenes, bool a_arg4)
{
	auto state = globals::state;
	globals::deferred->ReflectionsPrepasses();
	state->permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
	Hooks::BSCubeMapCamera_RenderCubemap::func(a_camera, a_faces, a_silhouette, a_clearScenes, a_arg4);
	globals::features::viewAtmosphere.Unbind();
	state->permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections);
}

void Deferred::Hooks::BSCubeMapCamera_RenderCubemap::thunk(RE::NiAVObject* camera, int a2, bool a3, bool a4, bool a5)
{
	auto state = globals::state;

	static constexpr int faceOrder[6] = { 0, 1, 4, 2, 3, 5 };
	static int pendingFaces = 0;
	static uint32_t batchIndex = 0;
	static uint32_t nextFace = 0;

	const auto render = [&](int a_faces, bool a_last) { RenderReflectionFaces(camera, a_faces, a3, a_last, a5); };

	const uint32_t index = batchIndex;
	batchIndex = a4 ? 0 : index + 1;

	if (state->throttleWaterCubemap && index == 0 && !a4) {
		pendingFaces = a2;
		return;
	}

	if (const int heldFaces = std::exchange(pendingFaces, 0)) {
		if (index == 1 && a4) {
			a2 = 1 << faceOrder[nextFace];
			nextFace = (nextFace + 1) % 6;
		} else {
			render(heldFaces, false);
		}
	}

	render(a2, a4);
}

void Deferred::Hooks::Main_RenderFirstPersonView::thunk(bool a1, bool a2)
{
	auto* const state = globals::state;
	auto& permutationData = state->permutationData;
	permutationData.ExtraShaderDescriptor |= static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
	// The pass rebases posAdjust near the origin, so shaders cannot find the ground under the view model.
	permutationData.ExtraFeatureDescriptor |= static_cast<uint32_t>(State::ExtraFeatureDescriptors::TerrainNoBlend);
	state->SetFirstPersonView(true);
	func(a1, a2);
	state->SetFirstPersonView(false);
	permutationData.ExtraFeatureDescriptor &= ~static_cast<uint32_t>(State::ExtraFeatureDescriptors::TerrainNoBlend);
	permutationData.ExtraShaderDescriptor &= ~static_cast<uint32_t>(State::ExtraShaderDescriptors::InWorld);
}

void Deferred::Hooks::Renderer_ResetState::thunk(void* This)
{
	func(This);
	VanillaBinding::BindSharedConstantBuffers();
}
