#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/Random.hlsli"

#if defined(CSHADER)
SamplerState ShadowmapSampler : register(s0);
SamplerState ShadowmapVLSampler : register(s1);
SamplerState InverseRepartitionSampler : register(s2);
SamplerState NoiseSampler : register(s3);

Texture2DArray<float> ShadowmapTex : register(t0);
Texture2DArray<float> ShadowmapVLTex : register(t1);
Texture1D<float> InverseRepartitionTex : register(t2);
Texture3D<float> NoiseTex : register(t3);

RWTexture3D<float> DensityRW : register(u0);

#	define LinearSampler ShadowmapSampler

#	include "Common/Framebuffer.hlsli"
#	include "Common/SharedData.hlsli"

#	include "Common/InteriorVolumetricSlices.hlsli"
#	include "Common/ShadowSampling.hlsli"
#	include "Common/WindowShadow.hlsli"

#	if defined(PHYSICAL_SKY)
#		include "PhysicalSky/Common.hlsli"
#	endif

#	if defined(EXP_HEIGHT_FOG)
#		define SampColorSampler ShadowmapSampler
#		include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#	endif

cbuffer PerTechnique : register(b0)
{
	row_major float4x4 CameraViewProj : packoffset(c0);
	row_major float4x4 CameraViewProjInverse : packoffset(c4);
	float4x3 ShadowMapProj[3] : packoffset(c8);
	float3 EndSplitDistances : packoffset(c17.x);
	float ShadowMapCount : packoffset(c17.w);
	float EnableShadowCasting : packoffset(c18);
	float3 DirLightDirection : packoffset(c19);
	float3 TextureDimensions : packoffset(c20);
	float3 WindInput : packoffset(c21);
	float InverseDensityScale : packoffset(c21.w);
	float3 PosAdjust : packoffset(c22);
	float IterationIndex : packoffset(c22.w);
	float PhaseContribution : packoffset(c23.x);
	float PhaseScattering : packoffset(c23.y);
	float DensityContribution : packoffset(c23.z);
}

static const float InteriorReferenceStep = 24.0;
static const float InteriorWindowFade = 300.0;
static const float InteriorTapSpacing = 8.0;
static const uint InteriorMinTaps = 2;
static const uint InteriorMaxTaps = 12;
static const float InteriorFineTapSpacing = 1.0;
static const uint InteriorMaxFineTaps = 64;
static const uint InteriorVoteBlock = 8;
static const float InteriorFilterRadius = 1.0;
static const float InteriorShadowBias = 2.0;

groupshared uint InteriorShaftVotes;

float4 ReconstructPosition(float2 uv, float standardDepth)
{
	float4 positionCS = float4(2 * uv.x - 1, 1 - 2 * uv.y, FrameBuffer::ToNativeDepth(standardDepth), 1);
	float4 positionWS = mul(CameraViewProjInverse, positionCS);
	return positionWS * rcp(positionWS.w);
}

uint SelectCascade(float shadowMapDepth)
{
	return ShadowMapCount >= 3.0f && shadowMapDepth > EndSplitDistances.y ? 2 : shadowMapDepth > EndSplitDistances.x ? 1 :
	                                                                                                                   0;
}

// The cascade keeps only the first caster behind each pane, so air sunward of the pane would read as lit.
float4 PaneVisibility(uint cascadeIndex, float receiver, float depthScale, float2 uv)
{
	uint width, height;
	float4 entries;
	if (cascadeIndex == 0) {
		WindowShadow::NearEntry.GetDimensions(width, height);
		entries = WindowShadow::NearEntry.Gather(ShadowmapSampler, uv);
	} else if (cascadeIndex == 1) {
		WindowShadow::FarEntry.GetDimensions(width, height);
		entries = WindowShadow::FarEntry.Gather(ShadowmapSampler, uv);
	} else {
		WindowShadow::DistantEntry.GetDimensions(width, height);
		entries = WindowShadow::DistantEntry.Gather(ShadowmapSampler, uv);
	}
	if (width == 0)
		return 1;
	float4 coverage = float4((asuint(entries) >> 1u) & WindowShadow::CoverageLevels) / WindowShadow::CoverageLevels;
	float4 entryDepth = asfloat(asuint(entries) & WindowShadow::EntryDepthMask);
	float4 paneDepth = entryDepth >= 1.0 ? entryDepth - 1.0 : 1.0 - rcp(entryDepth);
	// Light thins out as it travels into the room, so a shaft fades with its distance from the window.
	float4 fade = exp(-max(receiver - paneDepth, 0.0) / (depthScale * InteriorWindowFade));
	return (WindowShadow::Encode(receiver, false) >= entryDepth) * coverage * fade;
}

float InteriorSunVisibility(float3 positionWS, float2 texelOffset)
{
	float4 positionCS = mul(CameraViewProj, float4(positionWS, 1));
	float shadowMapDepth = FrameBuffer::ToStandardDepth(positionCS.z * rcp(positionCS.w));
	if (EndSplitDistances.z < shadowMapDepth)
		return 0;

	uint cascadeIndex = SelectCascade(shadowMapDepth);
	float4x3 lightProjectionMatrix = ShadowMapProj[cascadeIndex];
	float3 positionLS = mul(transpose(lightProjectionMatrix), float4(positionWS, 1)).xyz;
	float depthScale = length(float3(lightProjectionMatrix[0].z, lightProjectionMatrix[1].z, lightProjectionMatrix[2].z));
	// The engine's 0.01 depth threshold is about 30 units here, enough to carry a shaft through a floor.
	float receiver = positionLS.z - InteriorShadowBias * depthScale;

	// Window entries are sized to their cascade, so one bilinear footprint filters both.
	float3 dimensions;
	ShadowmapTex.GetDimensions(dimensions.x, dimensions.y, dimensions.z);
	float2 texel = positionLS.xy * dimensions.xy + texelOffset - 0.5;
	float2 weight = frac(texel);
	float2 uv = (floor(texel) + 1.0) / dimensions.xy;

	float4 lit = ShadowmapTex.Gather(ShadowmapSampler, float3(uv, cascadeIndex)) >= receiver;
	[branch] if (any(lit))
	{
		if (EnableShadowCasting < 0.5)
			lit *= ShadowmapVLTex.SampleLevel(ShadowmapVLSampler, float3(positionLS.xy, cascadeIndex), 0) >= receiver;
		lit *= PaneVisibility(cascadeIndex, positionLS.z, depthScale, uv);
	}
	return lerp(lerp(lit.w, lit.z, weight.x), lerp(lit.x, lit.y, weight.x), weight.y);
}

float InteriorSunFraction(float3 ray, float nearDepth, float farDepth, uint tapCount, float3 seed)
{
	float lit = 0;
	[loop] for (uint i = 0; i < tapCount; ++i)
	{
		float viewDepth = lerp(nearDepth, farDepth, (i + seed.z) / tapCount);
		lit += InteriorSunVisibility(ray * viewDepth, (2 * Random::R2Sequence(i, seed.xy) - 1) * InteriorFilterRadius);
	}
	return lit / tapCount;
}

[numthreads(32, 32, 1)] void main(uint3 dispatchID : SV_DispatchThreadID, uint3 groupThreadID : SV_GroupThreadID) {
	const float3 StepCoefficients[] = {
		{ 0, 0, 0 },
		{ 0, 0, 0.001 },
		{ 0, 0.001, 0 },
		{ 0, 0.001, 0.001 },
		{ 0.001, 0, 0 },
		{ 0.001, 0, 0.001 },
		{ 0.001, 0.001, 0 },
		{ 0.001, 0.001, 0.001 }
	};

	float3 normalizedCoordinates = float3(dispatchID.xy + 0.5, dispatchID.z - 1.0) * rcp(TextureDimensions.xyz);
	float3 depthUv = normalizedCoordinates + StepCoefficients[IterationIndex];

	float4 positionWS;
	float shadowContribution;
	[branch] if (SharedData::InInterior)
	{
		// Each cell integrates the sun along its own stretch of the view ray, so its weight is the lit length.
		float3 ray = normalize(ReconstructPosition(depthUv.xy, 0.5).xyz);
		ray *= rcp(dot(ray, normalize(ReconstructPosition(0.5, 0.5).xyz)));
		float nearDepth = InteriorVolumetricSlices::EdgeDepth(dispatchID.z, TextureDimensions.z);
		float farDepth = InteriorVolumetricSlices::EdgeDepth(dispatchID.z + 1.0, TextureDimensions.z);
		float span = (farDepth - nearDepth) * length(ray);
		// The jitter steps through a fixed cycle so the temporal blend converges on the cell's mean.
		float3 seed = frac(Random::pcg3d(dispatchID.xyz) * rcp(4294967296.0) + uint(IterationIndex) * float3(0.625, 0.875, 0.375));
		if (all(groupThreadID.xy == 0))
			InteriorShaftVotes = 0;
		GroupMemoryBarrierWithGroupSync();

		float lit = InteriorSunFraction(ray, nearDepth, farDepth, clamp(uint(ceil(span / InteriorTapSpacing)), InteriorMinTaps, InteriorMaxTaps), seed);
		uint2 block = groupThreadID.xy / InteriorVoteBlock;
		uint vote = 1u << (block.y * (32 / InteriorVoteBlock) + block.x);
		if (lit > 0)
			InterlockedOr(InteriorShaftVotes, vote);
		GroupMemoryBarrierWithGroupSync();

		// Sparse taps can step over a window's lattice, so a block of cells shares one vote on taking the dense taps.
		[branch] if (InteriorShaftVotes & vote)
			lit = InteriorSunFraction(ray, nearDepth, farDepth, clamp(uint(ceil(span / InteriorFineTapSpacing)), InteriorMinTaps, InteriorMaxFineTaps), seed);
		shadowContribution = lit * span / InteriorReferenceStep;
		positionWS = float4(ray * (0.5 * (nearDepth + farDepth)), 1);
	}
	else
	{
		positionWS = ReconstructPosition(depthUv.xy, InverseRepartitionTex.SampleLevel(InverseRepartitionSampler, depthUv.z, 0));
		float4 positionCSShifted = mul(CameraViewProj, positionWS);
		float shadowMapDepth = FrameBuffer::ToStandardDepth(positionCSShifted.z * rcp(positionCSShifted.w));

		bool noShadow = true;
		if (EndSplitDistances.z >= shadowMapDepth) {
			uint cascadeIndex = SelectCascade(shadowMapDepth);
			float shadowMapThreshold = cascadeIndex == 0 ? 0.01f : 0.0f;
			float3 positionLS = mul(transpose(ShadowMapProj[cascadeIndex]), float4(positionWS.xyz, 1)).xyz;
			noShadow = ShadowmapTex.SampleLevel(ShadowmapSampler, float3(positionLS.xy, cascadeIndex), 0) >= positionLS.z - shadowMapThreshold;
			if (EnableShadowCasting < 0.5)
				noShadow = noShadow && ShadowmapVLTex.SampleLevel(ShadowmapVLSampler, float3(positionLS.xy, cascadeIndex), 0) >= positionLS.z - shadowMapThreshold;
		}
		shadowContribution = noShadow;
	}

	float3 noiseUv = 0.0125 * (InverseDensityScale * (positionWS.xyz + WindInput));
	float noise = NoiseTex.SampleLevel(NoiseSampler, noiseUv, 0);
	float densityFactor = noise * (1 - 0.75 * smoothstep(0, 1, saturate(2 * positionWS.z / 300)));
	float densityContribution = lerp(1, densityFactor, DensityContribution);

	float3 viewDirection = normalize(positionWS.xyz);

	float LdotN = dot(-viewDirection, DirLightDirection);
	float phaseFactor = (1 - PhaseScattering * PhaseScattering) * rcp(4 * Math::PI * (1 - LdotN * PhaseScattering));
	float phaseContribution = lerp(1, phaseFactor, PhaseContribution);

	float lightAlignment = saturate(dot(viewDirection, SharedData::DirLightDirection.xyz));
	float godRayLobe = pow(lightAlignment, SharedData::volumetricLightingSettings.GodRayExponent);
	float godRayContribution = 1 + SharedData::volumetricLightingSettings.GodRayGain * godRayLobe;

#	if defined(TERRAIN_SHADOWS) || defined(CLOUD_SHADOWS)
	shadowContribution *= sqrt(ShadowSampling::GetWorldShadow(positionWS.xyz, PosAdjust));
#	endif

#	if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled)
		shadowContribution *= ExponentialHeightFog::GetSunlightFogAttenuation(positionWS.xyz, PosAdjust);
#	endif

#	if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled)
		shadowContribution *= PhysSky::GetDirlightTransmittance(positionWS.xyz + PosAdjust, ShadowmapSampler, true).x;
#	endif

	float vl = shadowContribution * densityContribution * phaseContribution * godRayContribution;

	DensityRW[dispatchID.xyz] = vl;
}
#endif
