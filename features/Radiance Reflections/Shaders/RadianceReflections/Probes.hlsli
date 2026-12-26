// Radiance Cascades' light in place of the cubemap, where a ray found nothing and on surfaces too rough to trace.

#ifndef RR_PROBES_HLSLI
#define RR_PROBES_HLSLI

#include "Common/ColorManagement.hlsli"
#include "RadianceReflections/Common.hlsli"

Texture3D<float3> FarRadiance : register(t5);       // exterior far layer, six ambient-cube faces stacked along z
Texture2D<float4> RcLight : register(t6);           // full-resolution GI: rgb irradiance / pi (linear), a AO
Texture2D<float4> RcCascade1 : register(t7);        // Mirrors RadianceCascades::ProbeSources::cascade1.
Texture2D<float4> RcCascade1Open : register(t8);    // w: share that nothing on screen hides, xyz: w times its mean view direction
Texture2D<float4> RcCascade1Moment : register(t9);  // xyz: the view directions its light arrives from, summed by luminance

static const uint kProbeFar = 1;
static const uint kProbeRcLight = 2;
static const uint kProbeRcCascade = 4;

static const float3 kSkyVolumeSize = 10000.0 * float3(1, 1, 0.5);  // Mirrors Skylighting::ARRAY_SIZE.
static const uint3 kSkyDims = uint3(256, 256, 128);                // Mirrors Skylighting::ARRAY_DIM.
static const float kFarFadeMargin = 0.05;                          // Mirrors Skylighting::FADE_MARGIN.

// Mirrors SampleFarFace in RadianceCascades/FarLayer.hlsli.
float3 SampleFarFace(float3 uvw, uint face)
{
	const float z = clamp(uvw.z * FarDims.z, 0.5, FarDims.z - 0.5) + face * FarDims.z;
	return FarRadiance.SampleLevel(samplerLinearClamp, float3(uvw.xy, z / (6.0 * FarDims.z)), 0);
}

// Far-layer radiance along dWS, sky included past the volume's edge.
float3 FarProbeLight(float3 positionWS, float3 nWS, float3 dWS)
{
	const float3 cell = kSkyVolumeSize / FarDims;
	const float3 uvw = (positionWS + nWS * cell * 0.5 - SharedData::skylightingSettings.PosOffset.xyz) / kSkyVolumeSize + 0.5;
	const float3 edge = min(uvw, 1 - uvw);
	const float fade = saturate(min(edge.x, min(edge.y, edge.z)) / kFarFadeMargin);
	float3 L = 0;
	[branch] if (fade > 0)
	{
		const float3 w = dWS * dWS;
		const float3 at = uvw + (float3)(SharedData::skylightingSettings.ArrayOrigin.xyz & (kSkyDims / FarDims - 1)) / (float3)kSkyDims;  // Mirrors FarPhase in RadianceCascades/Common.hlsli.
		const float3 vertical = SampleFarFace(at, dWS.z >= 0 ? 4 : 5);
		const float3 sideX = SampleFarFace(at, dWS.x >= 0 ? 0 : 1);
		const float3 sideY = SampleFarFace(at, dWS.y >= 0 ? 2 : 3);
		const float aboveHorizon = saturate(dWS.z * 4.0);
		L = w.x * lerp(sideX, min(sideX, vertical), aboveHorizon);
		L += w.y * lerp(sideY, min(sideY, vertical), aboveHorizon);
		L += w.z * vertical;
		L *= fade;
	}
	if (fade < 1)
		L += (1 - fade) * FarSky * ColorManagement::SceneToLinear(Color::Ambient(max(0, SharedData::GetAmbient(dWS))));
	return L;
}

// Far-layer light along view-space direction R at view-space position P with normal N; a is 0 where the cubemap has to serve.
float4 ProbeReflection(float3 P, float3 N, float3 R)
{
	float4 L = 0;
	[branch] if (ProbeFlags & kProbeFar)
		L = float4(FarProbeLight(FrameBuffer::ViewToWorld(P), normalize(FrameBuffer::ViewToWorld(N, false)), normalize(FrameBuffer::ViewToWorld(R, false))), 1);
	return L;
}

#endif
