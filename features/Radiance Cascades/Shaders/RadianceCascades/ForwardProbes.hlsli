// Radiance Cascades' outdoor far layer for forward passes, which the deferred composite never reaches.
// The texture sits in pixel-shader slot t104, bound only around the draws that read it (see
// WaterCustomization's water shader hooks); SharedData::radianceCascadesSettings.ProbeFlags says
// whether it is bound this frame.
//
// Mirrors FarProbeLight in RadianceReflections/Probes.hlsli and FarLightMS in
// RadianceCascades/FarLayer.hlsli; keep them in step.

#ifndef RC_FORWARD_PROBES_HLSLI
#define RC_FORWARD_PROBES_HLSLI

#include "Common/SharedData.hlsli"

namespace ForwardProbes
{
	Texture3D<float3> FarRadiance : register(t104);  // outdoor far layer: six ambient-cube faces stacked along z

	static const uint kForwardProbeFar = 1;  // Mirrors RadianceCascades::kForwardProbeFar.

	static const float3 kSkyVolumeSize = 10000.0 * float3(1, 1, 0.5);  // Mirrors Skylighting::ARRAY_SIZE.
	static const float kFarFadeMargin = 0.05;                          // Mirrors Skylighting::FADE_MARGIN.
	static const uint3 kSkyDims = uint3(256, 256, 128);                // Mirrors Skylighting::ARRAY_DIM.

	/// Whether the outdoor far layer is bound this frame.
	bool FarAvailable()
	{
		return (SharedData::radianceCascadesSettings.ProbeFlags & kForwardProbeFar) != 0;
	}

	float3 FarFace(float3 uvw, uint face, SamplerState linearSampler)
	{
		const uint3 dims = SharedData::radianceCascadesSettings.FarDims;
		const float z = clamp(uvw.z * dims.z, 0.5, dims.z - 0.5) + face * dims.z;
		return FarRadiance.SampleLevel(linearSampler, float3(uvw.xy, z / (6.0 * dims.z)), 0);
	}

	/// Far-layer light arriving along dWS at surfaceWS (camera-relative): rgb linear, a the share the
	/// volume covers. The far layer holds bounce light plus FarSky of the sky; the caller adds the rest
	/// of the sky. Mirrors FarProbeLight in RadianceReflections/Probes.hlsli, without its sky term.
	float4 FarLight(float3 surfaceWS, float3 nWS, float3 dWS, SamplerState linearSampler)
	{
		const uint3 dims = SharedData::radianceCascadesSettings.FarDims;
		const float3 cell = kSkyVolumeSize / dims;
		const float3 uvw = (surfaceWS + nWS * cell * 0.5 - SharedData::skylightingSettings.PosOffset.xyz) / kSkyVolumeSize + 0.5;
		const float3 edge = min(uvw, 1 - uvw);
		const float fade = saturate(min(edge.x, min(edge.y, edge.z)) / kFarFadeMargin);
		if (fade <= 0)
			return 0;
		// Far cells sit on world-aligned boundaries; see RadianceCascades' FarPhase.
		const float3 at = uvw + (float3)(SharedData::skylightingSettings.ArrayOrigin.xyz & (kSkyDims / dims - 1)) / (float3)kSkyDims;
		const float3 w = dWS * dWS;
		const float3 vertical = FarFace(at, dWS.z >= 0 ? 4 : 5, linearSampler);
		const float3 sideX = FarFace(at, dWS.x >= 0 ? 0 : 1, linearSampler);
		const float3 sideY = FarFace(at, dWS.y >= 0 ? 2 : 3, linearSampler);
		const float aboveHorizon = saturate(dWS.z * 4.0);
		float3 L = w.x * lerp(sideX, min(sideX, vertical), aboveHorizon);
		L += w.y * lerp(sideY, min(sideY, vertical), aboveHorizon);
		L += w.z * vertical;
		return float4(L * fade, fade);
	}
}

#endif
