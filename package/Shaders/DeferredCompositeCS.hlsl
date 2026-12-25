
#include "Common/BRDF.hlsli"
#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/MotionBlur.hlsli"
#include "Common/Shading.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"

Texture2D<float3> SpecularTexture : register(t0);
Texture2D<unorm float3> AlbedoTexture : register(t1);
Texture2D<unorm float3> NormalRoughnessTexture : register(t2);
Texture2D<float3> MasksTexture : register(t3);
Texture2D<unorm float2> Masks2Texture : register(t14);  // x: 1 - vertex AO

RWTexture2D<float4> MainRW : register(u0);
RWTexture2D<float4> NormalTAAMaskSpecularMaskRW : register(u1);
RWTexture2D<float2> MotionVectorsRW : register(u2);

// 24/32-bit depth: TerrainBlending ON -> R32_FLOAT (no unorm),
// OFF -> R24_UNORM_X8_TYPELESS game depth (unorm).
#if defined(TERRAIN_BLENDING)
Texture2D<float> DepthTexture : register(t4);
#else
Texture2D<SCENE_DEPTH_FORMAT> DepthTexture : register(t4);
#endif

#if defined(DYNAMIC_CUBEMAPS) || defined(CAPSULE_SHADOWS)
SamplerState LinearSampler : register(s0);
#endif

#if defined(DYNAMIC_CUBEMAPS)
Texture2D<float3> ReflectanceTexture : register(t5);
TextureCube<float3> EnvTexture : register(t6);
TextureCube<float3> EnvReflectionsTexture : register(t7);
#endif

#if defined(CAPSULE_SHADOWS)
Texture2D<unorm float2> CapsuleOcclusionTexture : register(t16);

float2 UpsampleCapsuleOcclusion(uint2 pixel)
{
	uint2 size;
	CapsuleOcclusionTexture.GetDimensions(size.x, size.y);
	uint2 base = pixel >> 1;
	uint2 span = pixel & 1;
	float centerDepth = SharedData::GetScreenDepth(DepthTexture[pixel]);

	float2 occlusion = 0.0;
	float totalWeight = 0.0;
	[unroll] for (uint i = 0; i < 4; i++)
	{
		uint2 offset = uint2(i & 1, i >> 1);
		if (any(offset > span))
			continue;
		uint2 texel = min(base + offset, size - 1);
		float tapDepth = SharedData::GetScreenDepth(DepthTexture[texel * 2]);
		float difference = abs(tapDepth - centerDepth) / max(centerDepth * 0.02, 1.0);
		float weight = exp2(-difference * difference) + 1e-4;
		occlusion += CapsuleOcclusionTexture[texel] * weight;
		totalWeight += weight;
	}
	return occlusion / totalWeight;
}
#endif

#if defined(SKYLIGHTING)
#	define SKYLIGHTING_PROBE_REGISTER t8
#	define SKYLIGHTING_COVERAGE_REGISTER t18
#	define SKYLIGHTING_ZENITH_REGISTER t19
#	include "Skylighting/Skylighting.hlsli"
#endif

#if defined(DEBUG_VIEW)
cbuffer DeferredDebugCB : register(b13)
{
	uint DebugView;
	float3 DebugPad;
};
#endif

float GetSpecularOcclusionFromAmbientOcclusion(float NdotV, float ao, float roughness)
{
	return saturate(pow(abs(NdotV + ao), exp2(-16.0 * roughness - 1.0)) - 1.0 + ao);
}

// Raises or lowers the occlusion by how far the reflection leans toward the open side of the hemisphere; fades out as AO nears 1.
float GetSpecularOcclusionFromBentNormal(float3 N, float3 V, float3 R, float3 bentNormal, float ao, float roughness)
{
	const float occlusion = GetSpecularOcclusionFromAmbientOcclusion(saturate(dot(N, V)), ao, roughness);
	return saturate(occlusion + 2.0 * sqrt(saturate(1.0 - ao)) * dot(bentNormal - N, R));
}

#if defined(RADIANCE_REFLECTIONS)
// Radiance Reflections at full resolution: rgb traced specular radiance already weighted by its
// confidence (linear), w the weight left for the cubemap (lowered where rays hit the back of a
// surface). Bound only while it reflects; an unbound slot reports zero size.
Texture2D<float4> RrTexture : register(t27);

bool RrActive()
{
	uint w, h;
	RrTexture.GetDimensions(w, h);
	return w > 0;
}
#endif

bool IsSkinMask(float2 mask)
{
	return mask.x > 0.0 && mask.y < 1.5;
}

#if defined(RADIANCE_CASCADES)
// Radiance Cascades GI at full resolution: rgb irradiance / pi (linear), AO in w. Bound only while
// it lights the scene; an unbound slot reports zero size, which turns the whole path off.
Texture2D<float4> RcTexture : register(t15);

bool RcActive()
{
	uint w, h;
	RcTexture.GetDimensions(w, h);
	return w > 0;
}

// Visibility of the game's ambient traced by Radiance Cascades; bound only while it stands in for the AO there.
Texture2D<unorm float3> RcAmbientTexture : register(t9);

bool RcAmbientActive()
{
	uint w, h;
	RcAmbientTexture.GetDimensions(w, h);
	return w > 0;
}

// Traced AO with its world-space bent normal in zw; bound only while bent normals occlude the reflections.
Texture2D<float4> RcBentNormalTexture : register(t10);

bool RcBentNormalActive()
{
	uint w, h;
	RcBentNormalTexture.GetDimensions(w, h);
	return w > 0;
}

float4 SampleRcSkin(uint2 pixCoord, out float3 ambient)
{
	const int2 maxCoord = int2(SharedData::BufferDim.xy) - 1;
	const float centerDepth = SharedData::GetScreenDepth(DepthTexture[pixCoord]);
	float4 sum = 0.0;
	ambient = 0.0;
	float totalWeight = 0.0;
	[unroll] for (int y = -3; y <= 3; y += 3)
	{
		[unroll] for (int x = -3; x <= 3; x += 3)
		{
			const int2 tap = clamp(int2(pixCoord) + int2(x, y), 0, maxCoord);
			const float difference = abs(SharedData::GetScreenDepth(DepthTexture[tap]) - centerDepth) / max(centerDepth * 0.01, 1.0);
			const float weight = exp2(-difference * difference) * (IsSkinMask(MasksTexture[tap].xy) ? 1.0 : 0.05);
			sum += RcTexture[tap] * weight;
			ambient += RcAmbientTexture[tap] * weight;
			totalWeight += weight;
		}
	}
	ambient /= max(totalWeight, EPSILON_DIVISION);
	return sum / max(totalWeight, EPSILON_DIVISION);
}
#endif

#if defined(IBL)
#	if !defined(DYNAMIC_CUBEMAPS)
#		undef IBL
#	else
#		define IBL_DEFERRED
#		include "IBL/IBL.hlsli"
#	endif
#endif

#if defined(PHYSICAL_SKY)
#	define PS_DEFERRED_RSRCS
#	define PS_DEFERRED_SAMPLERS
#	include "PhysicalSky/Common.hlsli"
// Texture3D<float4> TexApLut : register(t15);
// SamplerState SampSv : register(s2);
#endif

[numthreads(8, 8, 1)] void main(uint3 dispatchID : SV_DispatchThreadID) {
	// Early exit if dispatch thread is outside screen bounds
	if (any(dispatchID.xy >= uint2(SharedData::BufferDim.xy)))
		return;

	float2 uv = float2(dispatchID.xy + 0.5) * SharedData::BufferDim.zw;
#if defined(CAPSULE_SHADOWS)
	float2 capsuleVisibility = 1.0 - UpsampleCapsuleOcclusion(dispatchID.xy);
#endif
	uv *= FrameBuffer::DynamicResolutionParams2.xy;  // adjust for dynamic res

	float3 normalGlossiness = NormalRoughnessTexture[dispatchID.xy];
	float3 normalVS = GBuffer::DecodeNormal(normalGlossiness.xy);

	float3 diffuseColor = PreExposure::Decode(MainRW[dispatchID.xy].xyz);
	float3 specularColor = PreExposure::Decode(SpecularTexture[dispatchID.xy]);
#if defined(CAPSULE_SHADOWS)
	specularColor *= capsuleVisibility.y;
#endif
	float3 albedo = AlbedoTexture[dispatchID.xy];
	// Masks2.x is 1 - vertex AO, or on SSS skin 1 - the skin AO Lighting kept out of the albedo (FaceGen has no vertex AO).
	const bool subsurfaceSkin = IsSkinMask(MasksTexture[dispatchID.xy].xy);
	const float masks2AO = 1.0 - Masks2Texture[dispatchID.xy].x;
	if (subsurfaceSkin)
		albedo *= masks2AO;

#if defined(DEBUG_VIEW)
	float3 inputDiffuseColor = diffuseColor;
#endif

	float depth = DepthTexture[dispatchID.xy];
	float4 positionWS = float4(2 * float2(uv.x, -uv.y + 1) - 1, depth, 1);
	positionWS = mul(FrameBuffer::CameraViewProjInverse, positionWS);
	positionWS.xyz = positionWS.xyz / positionWS.w;

#ifdef REVERSE_Z
	if (depth == 0.0)
#else
	if (depth == 1.0)
#endif
		MotionVectorsRW[dispatchID.xy] = MotionBlur::GetSSMotionVector(positionWS, positionWS);  // Apply sky motion vectors

	float glossiness = normalGlossiness.z;

#if defined(DEBUG_VIEW)
	float3 debugV = -normalize(positionWS.xyz);
	float3 debugCubemapIrradiance = 0;
#endif

	float3 linDiffuseColor = ColorManagement::SceneToLinear(diffuseColor);
	float3 normalWS = normalize(mul(FrameBuffer::CameraViewInverse, float4(normalVS, 0)).xyz);

#if defined(DYNAMIC_CUBEMAPS)
	float3 reflectance = ReflectanceTexture[dispatchID.xy];
	const bool hasReflectance = any(reflectance > 0.0);
	bool needsCubemapSpecular = hasReflectance;
#endif

	const bool notSky = abs(depth - FrameBuffer::FarPlaneDepth()) > 1e-6;
	// Eyes (mask profile 4) take the game's ambient and reflections, as in Lighting.hlsl.
	const bool eyePixel = MasksTexture[dispatchID.xy].y > 3.5;
#if defined(IBL)
	const bool iblLit = SharedData::iblSettings.EnableIBL && !eyePixel;
#endif
#if defined(RADIANCE_CASCADES)
	const bool rcActive = notSky && RcActive();
#endif

#if defined(SKYLIGHTING)
	float3 positionMS = positionWS.xyz;
	bool needsSkylighting = false;
#	if defined(DYNAMIC_CUBEMAPS)
	needsSkylighting = needsCubemapSpecular;
#	endif
	sh2 skylightingSH = 0;
	// Normal-biased, like forward Lighting.hlsl: a reflection-vector bias slides along grazing surfaces and shows the probe grid.
	[branch] if (needsSkylighting)
		skylightingSH = Skylighting::Sample(positionMS, normalWS);
#endif

	float ao = 1.0;

#if defined(RADIANCE_CASCADES)
	float4 rc = float4(0.0, 0.0, 0.0, 1.0);
	if (rcActive) {
		float3 tracedAmbient = RcAmbientTexture[dispatchID.xy];
		[branch] if (IsSkinMask(MasksTexture[dispatchID.xy].xy))
			rc = SampleRcSkin(dispatchID.xy, tracedAmbient);
		else
			rc = RcTexture[dispatchID.xy];
		float3 linAlbedo = ColorManagement::SceneToLinear(albedo / Color::PBRLightingScale);
		float vertexAO = subsurfaceSkin ? 1.0 : masks2AO;
		ao = saturate(rc.a / max(vertexAO, EPSILON_DIVISION));
#	if defined(CAPSULE_SHADOWS)
		ao *= capsuleVisibility.x;
#	endif
		float3 multiBounceAo = MultiBounceAO(linAlbedo, ao);
		// Replace Ambient: the cascades supply the bounced light themselves, so the ambient gets the plain
		// traced visibility and only the kept share of the game's term.
		const bool replaceAmbient = SharedData::radianceCascadesSettings.ReplaceAmbient != 0;
		float3 ambientVisibility = replaceAmbient ? ao : multiBounceAo;
		[branch] if (RcAmbientActive())
		{
			float tracedLuminance = max(Color::RGBToLuminance(tracedAmbient), EPSILON_DIVISION);
			float tracedVisibility = saturate(tracedLuminance / max(vertexAO, EPSILON_DIVISION));
#	if defined(CAPSULE_SHADOWS)
			tracedVisibility *= capsuleVisibility.x;
#	endif
			ambientVisibility = min(1.0, (replaceAmbient ? tracedVisibility : MultiBounceAO(linAlbedo, tracedVisibility)) * (tracedAmbient / tracedLuminance));
		}
		if (replaceAmbient)
			ambientVisibility *= SharedData::radianceCascadesSettings.AmbientKept;

		// The ambient's share of the diffuse target is its luminance (Masks.z) over the target's, split off with the target's own colour so no chroma is left behind as direct light.
		const float diffuseLuma = Color::RGBToYCoCg(diffuseColor).x;
		const float ambientShare = diffuseLuma > 0.0 ? saturate(MasksTexture[dispatchID.xy].z / diffuseLuma) : 0.0;
		float3 directionalAmbientColor = diffuseColor * ambientShare;
		diffuseColor -= directionalAmbientColor;
#	if defined(CAPSULE_SHADOWS)
		diffuseColor = ColorManagement::SceneColor::ScaleByLinear(diffuseColor, capsuleVisibility.y);
#	endif

		directionalAmbientColor = ColorManagement::SceneColor::ScaleByLinear(directionalAmbientColor, ambientVisibility);
		diffuseColor += directionalAmbientColor;
		linDiffuseColor = ColorManagement::SceneToLinear(diffuseColor);
	}
#	if defined(CAPSULE_SHADOWS)
	else
		linDiffuseColor *= capsuleVisibility.x * capsuleVisibility.y;
#	endif
#elif defined(CAPSULE_SHADOWS)
	linDiffuseColor *= capsuleVisibility.x * capsuleVisibility.y;
#endif

#if defined(RADIANCE_CASCADES)
	// Radiance Cascades' indirect light, after the AO above: its trace already accounts for occlusion.
	if (rcActive)
		linDiffuseColor += rc.rgb * ColorManagement::SceneToLinear(albedo / Color::PBRLightingScale);
#endif

	float3 color = linDiffuseColor + specularColor;

#if defined(DEBUG_VIEW)
	float3 debugDiffuseLighting = linDiffuseColor / max(ColorManagement::SceneToLinear(albedo / Color::PBRLightingScale), 0.02);
#endif

#if defined(DYNAMIC_CUBEMAPS)

	if (hasReflectance) {
		float3 V = -normalize(positionWS.xyz);
		float3 R = reflect(-V, normalWS);

		float roughness = 1.0 - glossiness;
		float level = roughness * 8.0;

		float3 finalIrradiance = 0;
		[branch] if (needsCubemapSpecular)
		{
			sh2 specularLobe = SphericalHarmonics::FauxSpecularLobe(normalWS, V, roughness);
			float directionalAmbientColorSpecular = Color::RGBToLuminance(Color::Ambient(max(0, SharedData::GetAmbient(R)))) * Color::ReflectionNormalisationScale;

#	if defined(SKYLIGHTING)
			sh2 skylightingSpecularSH = Skylighting::SampleSpecular(skylightingSH, positionMS);
			float skylightingFadeOut = Skylighting::GetHorizontalFadeOutFactor(positionMS);
			float skylightingSpecular = Skylighting::EvaluateSpecular(skylightingSpecularSH, specularLobe, skylightingFadeOut);
			float skylightingVisibility = Skylighting::EvaluateVisibility(skylightingSpecularSH, skylightingFadeOut);
#	endif

#	if defined(IBL)
			if (iblLit) {
				float3 envSample = EnvTexture.SampleLevel(LinearSampler, R, level);
				float3 fullSample = EnvReflectionsTexture.SampleLevel(LinearSampler, R, level);
				float3 envSpecular, skySpecular;

				if (SharedData::iblSettings.DALCMode >= 2) {
					float envLum = Color::RGBToLuminance(EnvTexture.SampleLevel(LinearSampler, R, 15));
					float3 envRadiance = (envSample / max(envLum, 0.001)) * directionalAmbientColorSpecular;
					if (SharedData::InInterior)
						envRadiance = max(envRadiance, envSample);
					envSpecular = ColorManagement::SceneToLinear(envRadiance) * SharedData::iblSettings.DALCAmount;
					skySpecular = ColorManagement::SceneToLinear(max(0, fullSample - envSample)) * SharedData::iblSettings.SkySpecularIBLScale;
				} else {
					float3 ratio = ImageBasedLighting::GetCachedIBLRatio();
					envSpecular = ColorManagement::SceneToLinear(envSample * ratio) * SharedData::iblSettings.EnvIBLScale;
					skySpecular = ColorManagement::SceneToLinear(max(0, fullSample - envSample)) * SharedData::iblSettings.SkySpecularIBLScale;
				}
#		if defined(SKYLIGHTING)
				envSpecular *= (SharedData::iblSettings.DALCMode == 3) ? skylightingVisibility : 1.0;
				skySpecular *= skylightingSpecular;
#		elif defined(INTERIOR)
				skySpecular = 0;
#		endif
				if (SharedData::InInterior) {
					skySpecular = 0;
				}

				float3 reflectionsSpecular = ColorManagement::SceneToLinear(fullSample) * SharedData::iblSettings.SkySpecularIBLScale;
#		if defined(SKYLIGHTING)
				reflectionsSpecular *= skylightingSpecular;
#		endif
				finalIrradiance = ImageBasedLighting::ApplyAmbientReflectionFallback(envSpecular, skySpecular, reflectionsSpecular, positionWS.xyz);
			} else
#	endif
			{
#	if defined(INTERIOR)
				float3 envSample = EnvTexture.SampleLevel(LinearSampler, R, level);
				float specularIrradianceLuminance = Color::RGBToLuminance(EnvTexture.SampleLevel(LinearSampler, R, 15));
				float3 specularIrradiance = (envSample / max(specularIrradianceLuminance, 0.001)) * directionalAmbientColorSpecular;
				if (!eyePixel)
					specularIrradiance = max(specularIrradiance, envSample);
				finalIrradiance = ColorManagement::SceneToLinear(specularIrradiance);
#	elif defined(SKYLIGHTING)
				float3 specularIrradianceReflections = 0.0;
				if (skylightingSpecular > 0.0) {
					specularIrradianceReflections = EnvReflectionsTexture.SampleLevel(LinearSampler, R, level);
					float lum = Color::RGBToLuminance(EnvReflectionsTexture.SampleLevel(LinearSampler, R, 15));
					specularIrradianceReflections = (specularIrradianceReflections / max(lum, 0.001)) * directionalAmbientColorSpecular;
					specularIrradianceReflections = ColorManagement::SceneToLinear(specularIrradianceReflections);
				}
				float3 specularIrradiance = 0.0;
				if (skylightingSpecular < 1.0) {
					specularIrradiance = EnvTexture.SampleLevel(LinearSampler, R, level);
					float lum = Color::RGBToLuminance(EnvTexture.SampleLevel(LinearSampler, R, 15));
					float dalcScaled = ColorManagement::SceneColor::ScaleByLinear(directionalAmbientColorSpecular, skylightingSpecular);
					specularIrradiance = (specularIrradiance / max(lum, 0.001)) * dalcScaled;
					specularIrradiance = ColorManagement::SceneToLinear(specularIrradiance);
				}
				finalIrradiance = lerp(specularIrradiance, specularIrradianceReflections, skylightingSpecular);
#	else
				float3 envSample = EnvReflectionsTexture.SampleLevel(LinearSampler, R, level);
				float specularIrradianceLuminance = Color::RGBToLuminance(EnvReflectionsTexture.SampleLevel(LinearSampler, R, 15));
				float3 specularIrradiance = (envSample / max(specularIrradianceLuminance, 0.001)) * directionalAmbientColorSpecular;
				if (SharedData::InInterior && !eyePixel)
					specularIrradiance = max(specularIrradiance, envSample);
				finalIrradiance = ColorManagement::SceneToLinear(specularIrradiance);
#	endif
			}

#	if defined(DEBUG_VIEW)
			debugCubemapIrradiance = finalIrradiance;
#	endif
		}

#	if defined(RADIANCE_CASCADES)
		if (rcActive) {
			float specularOcclusion;
			[branch] if (RcBentNormalActive())
				specularOcclusion = GetSpecularOcclusionFromBentNormal(normalWS, V, R, GBuffer::DecodeNormal(RcBentNormalTexture[dispatchID.xy].zw), ao, roughness);
			else
				specularOcclusion = GetSpecularOcclusionFromAmbientOcclusion(saturate(dot(normalWS, V)), ao, roughness);
			finalIrradiance *= specularOcclusion;
		}
#		if defined(CAPSULE_SHADOWS)
		else
			finalIrradiance *= capsuleVisibility.x;
#		endif
#		if defined(INTERIOR)
		// Metals have no diffuse albedo, so indoors the gathered light reaches them through their
		// reflectance, in place of the same share of the ambient.
		finalIrradiance = max(finalIrradiance, finalIrradiance * SharedData::radianceCascadesSettings.AmbientKept + rc.rgb);
#		endif
#	elif defined(CAPSULE_SHADOWS)
		finalIrradiance *= capsuleVisibility.x;
#	endif

#	if defined(RADIANCE_REFLECTIONS)
		// Traced and probe light carry their own visibility; only the cubemap share takes the occlusion above.
		if (RrActive()) {
			const float4 rr = RrTexture[dispatchID.xy];
			finalIrradiance = finalIrradiance * rr.a + rr.rgb;
		}
#	endif

		color += reflectance * finalIrradiance;
	}

#endif

	color = ColorManagement::LinearToScene(color);

#if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled && FrameBuffer::ToStandardDepth(depth) < 1 - 1e-6) {
		color.xyz = PhysSky::CompositeAerialPerspective(color.xyz, normalize(positionWS.xyz), dispatchID.xy, length(positionWS.xyz), PhysSky::SampSv);
	}
#endif

#if defined(DEBUG)

	if (uv.x < 0.5 && uv.y < 0.5) {
		color = color;
	} else if (uv.x < 0.5) {
		color = albedo;
	} else if (uv.y < 0.5) {
		color = normalVS;
	} else {
		color = glossiness;
	}

#endif

#if defined(DEBUG_VIEW)

	if (DebugView != 0) {
		float roughness = 1.0 - glossiness;

		if (DebugView == 1) {
			color = albedo;
		} else if (DebugView == 2) {
#	if defined(DYNAMIC_CUBEMAPS)
			color = ReflectanceTexture[dispatchID.xy];
#	else
			color = 0;
#	endif
		} else if (DebugView == 3) {
			color = normalVS;
		} else if (DebugView == 4) {
			color = roughness;
		} else if (DebugView == 5) {
			color = MasksTexture[dispatchID.xy];
		} else if (DebugView == 6) {
			color = inputDiffuseColor;
		} else if (DebugView == 7) {
			color = ColorManagement::LinearToScene(max(specularColor, 0));
		} else if (DebugView == 8) {
#	if defined(RADIANCE_CASCADES)
			color = rcActive ? ColorManagement::LinearToScene(max(RcTexture[dispatchID.xy].rgb, 0)) : 0;
#	else
			color = 0;
#	endif
		} else if (DebugView == 9) {
#	if defined(RADIANCE_REFLECTIONS)
			color = RrActive() ? ColorManagement::LinearToScene(max(RrTexture[dispatchID.xy].rgb, 0)) : 0;
#	else
			color = 0;
#	endif
		} else if (DebugView == 10) {
#	if defined(DYNAMIC_CUBEMAPS)
			color = ColorManagement::LinearToScene(max(debugCubemapIrradiance, 0));
#	else
			color = 0;
#	endif
		} else if (DebugView == 11) {
			color = ColorManagement::LinearToScene(max(debugDiffuseLighting, 0));
		} else if (DebugView == 12) {
			color = ao;
		}
	}

#endif

	MainRW[dispatchID.xy] = float4(PreExposure::Encode(color), 1.0);
	NormalTAAMaskSpecularMaskRW[dispatchID.xy] = float4(GBuffer::EncodeNormalVanilla(normalVS), 0.0, 0.0);
}
