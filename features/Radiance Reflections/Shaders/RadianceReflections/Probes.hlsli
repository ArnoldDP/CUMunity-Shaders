// Radiance Cascades' world probes read along a reflection direction. They stand in for the cubemap
// where the screen ray has nothing to show (a miss, an off-screen or untrusted hit, or a surface too
// rough to trace): unlike the cubemap they are local, lit by the GI and occluded, so a covered
// walkway does not reflect open sky. Each probe is an ambient cube, already a wide lobe, which suits
// the rough and missed directions it serves.
//
// The probes are Radiance Cascades' far layer, its outdoor radiance cache on Skylighting's grid. It
// covers every direction when it carries the sky (FarSky > 0); otherwise, and indoors, where it does
// not run, the cubemap keeps the fallback.
// Mirrors FarLightMS in RadianceCascades/FarLayer.hlsli and the constants it uses.

#ifndef RR_PROBES_HLSLI
#define RR_PROBES_HLSLI

#include "Common/ColorManagement.hlsli"
#include "RadianceReflections/Common.hlsli"

Texture3D<float3> FarRadiance : register(t4);  // six ambient-cube faces stacked along z
Texture2D<float4> RcLight : register(t5);      // RC's full-res composite: rgb irradiance / pi (linear), a AO
Texture2D<float4> RcCascade1 : register(t7);   // RC's merged cascade 1 (RadianceCascades::ProbeSources::cascade1)
Texture2D<float> RcCascade1Share : register(t8);
SamplerState samplerLinearWrap : register(s2);

static const uint kProbeFar = 2;
static const uint kProbeRcLight = 4;
static const uint kProbeRcCascade = 8;

static const float3 kSkyVolumeSize = 10000.0 * float3(1, 1, 0.5);  // Mirrors Skylighting::ARRAY_SIZE.
static const float kFarFadeMargin = 0.05;                          // Mirrors Skylighting::FADE_MARGIN.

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
		const uint3 skyDims = uint3(256, 256, 128);  // Mirrors Skylighting::ARRAY_DIM; far cells sit on world-aligned boundaries, see RadianceCascades FarPhase.
		const float3 at = uvw + (float3)(SharedData::skylightingSettings.ArrayOrigin.xyz & (skyDims / FarDims - 1)) / (float3)skyDims;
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

// World-probe light reflected along view-space direction R at view-space position P with normal N:
// rgb radiance premultiplied by a, the share of the direction the probes cover. The rest is left
// to the cubemap.
float4 ProbeReflection(float3 P, float3 N, float3 R)
{
	float4 L = 0;
	[branch] if (ProbeFlags & kProbeFar)
	{
		const float3 positionWS = FrameBuffer::ViewToWorld(P);
		const float3 nWS = normalize(FrameBuffer::ViewToWorld(N, false));
		const float3 dWS = normalize(FrameBuffer::ViewToWorld(R, false));
		L = float4(FarProbeLight(positionWS, nWS, dWS), 1);
	}
	return L;
}

// Rough reflection from Radiance Cascades' resolved GI at work uv: rgb the bounced light (irradiance
// over pi is the radiance of a uniform hemisphere, which is what a lobe this wide sees), a the weight
// left for the cubemap, whole because the composite applies RC's specular occlusion to the cubemap.
// Unlike the far layer it covers the screen indoors and out, at the GI's own resolution.
float4 RcRoughReflection(float2 uv)
{
	const float4 rc = RcLight.SampleLevel(samplerLinearClamp, uv * FullUVScale, 0);
	return float4(max(rc.rgb, 0), 1);
}

#endif
