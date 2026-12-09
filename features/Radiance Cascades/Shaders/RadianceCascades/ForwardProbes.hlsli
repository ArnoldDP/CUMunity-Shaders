// Radiance Cascades' interior probes for forward passes, which the deferred composite never reaches.
// The textures sit in pixel-shader slots t104-t111, bound only around the draws that read them (see
// WaterCustomization's water shader hooks); SharedData::radianceCascadesSettings.ProbeFlags says
// whether they are bound this frame.
//
// Mirrors InteriorRadiance in RadianceCascades/CascadeCS.hlsl, the probe info packing in
// RadianceCascades/Interior.hlsli and FarProbeLight in RadianceReflections/Probes.hlsli; keep them in step.
// The probe loops are [loop], not [unroll]: water has many permutations and unrolling the eight
// corners twice made them slow to compile.

#ifndef RC_FORWARD_PROBES_HLSLI
#define RC_FORWARD_PROBES_HLSLI

#include "Common/FrameBuffer.hlsli"
#include "Common/SharedData.hlsli"

namespace ForwardProbes
{
	Texture3D<float3> InteriorPX : register(t104);
	Texture3D<float3> InteriorNX : register(t105);
	Texture3D<float3> InteriorPY : register(t106);
	Texture3D<float3> InteriorNY : register(t107);
	Texture3D<float3> InteriorPZ : register(t108);
	Texture3D<float3> InteriorNZ : register(t109);
	Texture3D<uint4> InteriorInfo : register(t110);  // xyz: reaches +X -X, +Y -Y, +Z -Z as halves; w: validity and relocation
	Texture3D<float3> FarRadiance : register(t111);  // outdoor far layer: six ambient-cube faces stacked along z

	static const uint kForwardProbeInterior = 1;  // Mirrors RadianceCascades::kForwardProbeInterior.
	static const uint kForwardProbeFar = 2;       // Mirrors RadianceCascades::kForwardProbeFar.

	static const uint kProbeDim = 32;                                  // Mirrors kProbeDim in RadianceCascades/Interior.hlsli.
	static const float kProbeSpacing = 64.0;                           // Mirrors kProbeSpacing there.
	static const float kOffsetScale = 127.0 / (0.5 * kProbeSpacing);  // Mirrors kOffsetScale there.
	static const float kHiddenProbeWeight = 0.05;                      // Mirrors CascadeCS.hlsl.
	static const float3 kSkyVolumeSize = 10000.0 * float3(1, 1, 0.5);  // Mirrors Skylighting::ARRAY_SIZE.
	static const float kFarFadeMargin = 0.05;                          // Mirrors Skylighting::FADE_MARGIN.
	static const uint3 kSkyDims = uint3(256, 256, 128);                // Mirrors Skylighting::ARRAY_DIM.

	/// Whether the interior probes are bound this frame (RC runs them indoors).
	bool InteriorAvailable()
	{
		return (SharedData::radianceCascadesSettings.ProbeFlags & kForwardProbeInterior) != 0;
	}

	/// Whether the outdoor far layer is bound this frame.
	bool FarAvailable()
	{
		return (SharedData::radianceCascadesSettings.ProbeFlags & kForwardProbeFar) != 0;
	}

	// Mirrors UnpackProbeState in RadianceCascades/Interior.hlsli.
	void Unpack(uint packed, out float valid, out float3 relocation)
	{
		valid = (packed & 0xFFu) / 255.0;
		relocation = (float3)((int3)(packed.xxx << uint3(16, 8, 0)) >> 24) / kOffsetScale;
	}

	// Mirrors InteriorClipmapFade in RadianceCascades/Interior.hlsli.
	float Fade(float3 positionWS)
	{
		const float3 d = abs(positionWS);
		const float halfSpan = kProbeSpacing * kProbeDim * 0.5;
		return saturate((halfSpan - 2.0 * kProbeSpacing - max(d.x, max(d.y, d.z))) / (2.0 * kProbeSpacing));
	}

	float3 Face(int3 t, float3 dWS)
	{
		const float3 w = dWS * dWS;
		const int4 at = int4(t, 0);
		float3 L = w.x * (dWS.x >= 0 ? InteriorPX.Load(at) : InteriorNX.Load(at));
		L += w.y * (dWS.y >= 0 ? InteriorPY.Load(at) : InteriorNY.Load(at));
		L += w.z * (dWS.z >= 0 ? InteriorPZ.Load(at) : InteriorNZ.Load(at));
		return L;
	}

	// One of the eight probes round a lookup point. The weight mirrors InteriorRadiance: trilinear, less
	// for probes behind the surface's plane, and mostly dropped when the point lies outside the probe's
	// reach box (a wall stands between them).
	struct Corner
	{
		int3 t;
		float3 probeAbs;
		float valid;
		float3 reachPos;
		float3 reachNeg;
		float weight;
	};

	Corner LoadCorner(int3 base, uint corner, float3 f, float3 offsetAbs, float3 surfaceAbs, float3 nWS)
	{
		Corner c;
		const int3 o = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
		const int3 wi = base + o;
		c.t = wi & (int)(kProbeDim - 1);
		const uint4 info = InteriorInfo.Load(int4(c.t, 0));
		float3 relocation;
		Unpack(info.w, c.valid, relocation);
		c.probeAbs = (wi + 0.5) * kProbeSpacing + relocation;
		c.reachPos = f16tof32(info.xyz & 0xFFFF);
		c.reachNeg = f16tof32(info.xyz >> 16);
		const float3 tri = lerp(1.0 - f, f, (float3)o);
		const float side = saturate(dot(c.probeAbs - surfaceAbs, nWS) / (0.5 * kProbeSpacing) + 0.5);
		const float3 v = offsetAbs - c.probeAbs;
		const float3 reach = v >= 0 ? c.reachPos : c.reachNeg;
		const float3 inside = saturate(1.0 - (abs(v) - reach) / (0.5 * kProbeSpacing));
		const float visible = max(inside.x * inside.y * inside.z, kHiddenProbeWeight);
		c.weight = tri.x * tri.y * tri.z * side * side * visible * visible;
		return c;
	}

	/// Interior probe radiance arriving along dWS (rgb, linear) and the share it covers (a, the clipmap
	/// fade), read half a probe spacing in front of surfaceWS (camera-relative) so walls do not pull in
	/// probes from their far side.
	float4 Light(float3 surfaceWS, float3 nWS, float3 dWS)
	{
		const float3 offsetWS = surfaceWS + nWS * kProbeSpacing * 0.5;
		const float fade = Fade(offsetWS);
		if (fade <= 0)
			return 0;
		const float3 surfaceAbs = surfaceWS + FrameBuffer::CameraPosAdjust.xyz;
		const float3 offsetAbs = offsetWS + FrameBuffer::CameraPosAdjust.xyz;
		const float3 grid = offsetAbs / kProbeSpacing - 0.5;
		const int3 base = (int3)floor(grid);
		const float3 f = grid - base;
		float3 sum = 0;
		float validSum = 0;
		float weightSum = 0;
		[loop] for (uint corner = 0; corner < 8; ++corner)
		{
			const Corner c = LoadCorner(base, corner, f, offsetAbs, surfaceAbs, nWS);
			sum += c.weight * Face(c.t, dWS);
			validSum += c.weight * c.valid;
			weightSum += c.weight;
		}
		const float norm = weightSum > 1e-6 ? 1.0 / max(validSum, 0.125 * weightSum) : 0.0;
		return float4(sum * norm * SharedData::radianceCascadesSettings.InteriorStrength * fade, fade);
	}

	/// How far along dWS from surfaceWS the space stays open, up to maxDist, from the eight probes' reach
	/// boxes blended by their lookup weights; stops half a spacing short of the wall. Reading the probes
	/// there instead of at the surface gives the lookup parallax, and the blend keeps the distance
	/// continuous as the surface or camera moves. Mirrors ProbeOpenDistance in RadianceReflections/Probes.hlsli.
	float OpenDistance(float3 surfaceWS, float3 nWS, float3 dWS, float maxDist)
	{
		const float3 offsetWS = surfaceWS + nWS * kProbeSpacing * 0.5;
		if (Fade(offsetWS) <= 0)
			return 0;
		const float3 surfaceAbs = surfaceWS + FrameBuffer::CameraPosAdjust.xyz;
		const float3 offsetAbs = offsetWS + FrameBuffer::CameraPosAdjust.xyz;
		const float3 grid = offsetAbs / kProbeSpacing - 0.5;
		const int3 base = (int3)floor(grid);
		const float3 f = grid - base;
		const float3 rcpD = 1.0 / (abs(dWS) + 1e-6);
		float distSum = 0;
		float weightSum = 0;
		[loop] for (uint corner = 0; corner < 8; ++corner)
		{
			const Corner c = LoadCorner(base, corner, f, offsetAbs, surfaceAbs, nWS);
			const float3 toFace = (dWS >= 0 ? c.probeAbs + c.reachPos - offsetAbs : offsetAbs - (c.probeAbs - c.reachNeg)) * rcpD;
			const float w = c.weight * c.valid;
			distSum += w * max(min(toFace.x, min(toFace.y, toFace.z)), 0);
			weightSum += w;
		}
		const float open = weightSum > 1e-6 ? distSum / weightSum - 0.5 * kProbeSpacing : 0;
		return clamp(open, 0, maxDist);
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
