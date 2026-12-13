// Ray reuse (Stachowiak 2015): neighbour rays weighted by this pixel's lobe over their pdf; rgb premultiplied, a = cubemap weight.

#include "Common/Color.hlsli"
#include "Common/PreExposure.hlsli"
#include "Common/Random.hlsli"
#include "RadianceReflections/Common.hlsli"
#include "RadianceReflections/Probes.hlsli"

Texture2D<float> Depth : register(t0);
Texture2D<float4> NormalRough : register(t1);
Texture2D<float4> Radiance : register(t2);
Texture2D<float4> Ray : register(t3);
Texture2D<float2> RayInfo : register(t13);

RWTexture2D<float4> OutReflection : register(u0);
RWTexture2D<float> OutHitDist : register(u1);

static const uint kReuseTaps = 8;
static const float kMaxReuseRadius = 3.0;  // work pixels at the roughness cutoff
static const float kMaxExposedLuminance = 16.0;

// Point radiance at the hit: a screen-space cone blur pulls in bright neighbours at the hit's depth that the lobe never sees.
float3 HitRadiance(float2 hitUV)
{
	const float3 radiance = Radiance.SampleLevel(samplerLinearClamp, WorkToTexUV(hitUV), 0).rgb;
	const float maxLuminance = kMaxExposedLuminance * PreExposure::InverseScale;
	const float luminance = Color::RGBToLuminance(radiance);
	return luminance > maxLuminance ? radiance * (maxLuminance / luminance) : radiance;
}

static const uint kCascade1Spacing = 4;                // Mirrors RadianceCascades kProbeSpacing0 << 1.
static const float kSliceMeanCosine = 0.65625;         // Mirrors kMeanCosine in RadianceCascades/CascadeCS.hlsl.
static const float kMaxLobeSharpness = 32.0;

// Mirrors SliceTangent in RadianceCascades/CascadeCS.hlsl.
float3 SliceTangent(float3 P, float3 N, float3 rayStep)
{
	const float3 tangent = P * dot(N, rayStep) - rayStep * dot(N, P);
	return tangent * ((dot(tangent, rayStep) < 0 ? -1.0 : 1.0) * rsqrt(max(dot(tangent, tangent), 1e-20)));
}

float3 RcCascadeGain(uint2 pixel, float3 P, float3 N, float3 R, float lambda, float viewZ, float3 rcIrradiance)
{
	const float sliceSine = sqrt(1.0 - kSliceMeanCosine * kSliceMeanCosine);
	float lobeDot[16];
	float hi = -2.0;
	float lo = 2.0;
	[unroll] for (uint j = 0; j < 16; ++j)
	{
		const float a = (j + 0.5) / 16.0 * Math::TAU;
		const float3 rayStep = float3(NDCToViewMul * float2(cos(a), sin(a)) * RcpWorkSize, 0);
		lobeDot[j] = dot(kSliceMeanCosine * N + sliceSine * SliceTangent(P, N, rayStep), R);
		hi = max(hi, lobeDot[j]);
		lo = min(lo, lobeDot[j]);
	}
	if (lambda * (hi - lo) < 0.05)
		return 1.0;

	float lobeSum = 0;
	[unroll] for (uint i = 0; i < 16; ++i)
	{
		lobeDot[i] = exp(lambda * (lobeDot[i] - hi));
		lobeSum += lobeDot[i];
	}

	const float2 grid = (pixel + 0.5) / kCascade1Spacing - 0.5;
	const int2 base = (int2)floor(grid);
	const float2 f = grid - base;
	const int2 probes = (int2)((WorkSize + kCascade1Spacing - 1) / kCascade1Spacing);
	float3 lobe = 0;
	float3 plain = 0;
	float lobeShare = 0;
	float plainShare = 0;
	float probeSum = 0;
	[unroll] for (uint k = 0; k < 4; ++k)
	{
		const int2 p = clamp(base + int2(k & 1, k >> 1), 0, probes - 1);
		float w = ((k & 1) ? f.x : 1 - f.x) * ((k >> 1) ? f.y : 1 - f.y);
		const uint2 probePixel = (uint2)clamp((p + 0.5) * kCascade1Spacing, 0.5, (float2)WorkSize - 0.5);
		const float probeZ = Depth[probePixel];
		const float3 probeN = NormalRough[probePixel].xyz;
		const float3 probeP = UVToViewPosition((probePixel + 0.5) * RcpWorkSize, probeZ);
		const float facing = saturate(dot(probeN, N));
		w *= exp(-abs(dot(probeP - P, N)) / max(viewZ * 0.05, 1.0)) * (facing * facing + 0.02);
		[branch] if (w > 1e-4)
		{
			[unroll] for (uint d = 0; d < 16; ++d)
			{
				const uint2 local = uint2((d & 1) | ((d >> 1) & 2), ((d >> 1) & 1) | ((d >> 2) & 2));
				const int3 texel = int3(p * 4 + local, 0);
				const float3 L = max(RcCascade1.Load(texel).rgb, 0);
				const float share = saturate(RcCascade1Share.Load(texel));
				lobe += (w * lobeDot[d]) * L;
				plain += w * L;
				lobeShare += (w * lobeDot[d]) * share;
				plainShare += w * share;
			}
			probeSum += w;
		}
	}
	if (probeSum <= 1e-4)
		return 1.0;
	lobe /= probeSum * lobeSum;
	plain /= probeSum * 16.0;
	lobeShare /= probeSum * lobeSum;
	plainShare /= probeSum * 16.0;
	static const float kShareFloor = 0.05;
	const float3 offscreen = max(rcIrradiance / (2.0 * RcStrength) - plain, 0) / (plainShare + kShareFloor);
	lobe += (lobeShare + kShareFloor) * offscreen;
	plain += (plainShare + kShareFloor) * offscreen;
	const float epsilon = 0.05 * dot(plain, float3(0.2126, 0.7152, 0.0722)) + 1e-4;
	return clamp((lobe + epsilon) / (plain + epsilon), 0.0, 4.0);
}

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
	if (any(dtid.xy >= WorkSize))
		return;

	const float2 uv = (dtid.xy + 0.5) * RcpWorkSize;
	const float viewZ = Depth[dtid.xy];
	const float4 nr = NormalRough[dtid.xy];
	const float roughness = nr.w;

	if (roughness >= kSkipRoughness || viewZ >= SharedData::GetScreenDepth(FrameBuffer::FarPlaneDepth()) * 0.999) {
		OutReflection[dtid.xy] = float4(0, 0, 0, 1);
		OutHitDist[dtid.xy] = 0;
		return;
	}

	const float3 P = UVToViewPosition(uv, viewZ);
	const float3 N = nr.xyz;
	const float3 V = -normalize(P);
	const float NdotV = max(dot(N, V), 1e-4);
	const float alpha = roughness * roughness;
	const float alpha2 = alpha * alpha;
	const float3 R = reflect(-V, N);
	const float3 probeDir = normalize(lerp(N, R, (1 - alpha) * (sqrt(1 - alpha) + alpha)));

	// Surfaces too rough to trace take the world probes, or RC's resolved GI, and the cubemap what they leave.
	if (roughness >= RoughnessCutoff) {
		const float4 probe = ProbeReflection(P, N, probeDir, false);
		float4 result = float4(probe.rgb, 1 - probe.a);
		const float rcShare = saturate((roughness - RoughnessCutoff) * 4.0);
		[branch] if ((ProbeFlags & kProbeRcLight) && rcShare > 0)
		{
			float4 rc = RcRoughReflection(uv);
			[branch] if (ProbeFlags & kProbeRcCascade)
				rc.rgb *= RcCascadeGain(dtid.xy, P, N, probeDir, min(0.5 / max(alpha2 * NdotV, 1e-4), kMaxLobeSharpness), viewZ, rc.rgb);
			result = lerp(result, rc, rcShare);
		}
		OutReflection[dtid.xy] = float4(result.rgb * Strength, result.a);
		OutHitDist[dtid.xy] = 0;
		return;
	}

	const bool mirror = roughness < kMirrorRoughness;
	const float radius = lerp(1.0, kMaxReuseRadius, saturate((roughness - kMirrorRoughness) / max(RoughnessCutoff - kMirrorRoughness, 1e-3)));
	const uint3 h = Random::pcg3d(uint3(dtid.xy, 0x2468ace0u));
	const float angle = 2.0 * Math::PI * ((h.x >> 16) / 65536.0 + 0.25 * (FrameIndex & 3));
	const float2x2 rotation = float2x2(cos(angle), -sin(angle), sin(angle), cos(angle));
	const float planeTolerance = max(viewZ * 0.02, 1.0);

	float3 radianceSum = 0;
	float fallbackSum = 0;
	float weightSum = 0;
	float hitDistSum = 0;
	float hitWeightSum = 0;
	const uint taps = mirror ? 1 : kReuseTaps + 1;
	[loop] for (uint k = 0; k < taps; ++k)
	{
		int2 q = (int2)dtid.xy;
		float geometry = 1.0;
		[branch] if (k > 0)
		{
			const float r = sqrt((k - 0.5) / kReuseTaps) * radius;
			const float phi = k * 2.39996323;
			const int2 offset = (int2)round(mul(rotation, float2(cos(phi), sin(phi)) * r));
			if (all(offset == 0))
				continue;
			q = clamp(q + offset, 0, (int2)WorkSize - 1);
			const float4 qnr = NormalRough[q];
			const float3 Pq = UVToViewPosition((q + 0.5) * RcpWorkSize, Depth[q]);
			const float facing = saturate(dot(qnr.xyz, N));
			geometry = exp(-abs(dot(Pq - P, N)) / planeTolerance) * facing * facing;
		}

		const float4 ray = Ray[q];
		[branch] if (ray.w <= 0 || geometry < 1e-3) continue;
		const float2 info = RayInfo[q];
		const bool hit = info.x > 0;
		const float3 toHit = ray.xyz - P;
		const float3 L = hit ? normalize(toHit) : ray.xyz;
		const float NdotL = dot(N, L);
		if (NdotL <= 0)
			continue;
		const float NdotH = saturate(dot(N, normalize(V + L)));

		float w = geometry;
		if (!mirror)
			w *= SpecularLobe(alpha2, NdotV, NdotL, NdotH) / max(ray.w, 1e-4);

		[branch] if (hit)
		{
			const float distance = length(toHit);
			radianceSum += w * info.x * HitRadiance(ViewPositionToUV(ray.xyz));
			hitDistSum += w * info.x * distance;
			hitWeightSum += w * info.x;
		}
		fallbackSum += w * (1 - info.x) * info.y;
		weightSum += w;
	}

	float3 traced = 0;
	float share = 1;
	if (weightSum > 1e-6) {
		traced = radianceSum / weightSum;
		share = fallbackSum / weightSum;
	}
	float4 probe = 0;
	[branch] if (share > 1e-3)
		probe = ProbeReflection(P, N, probeDir, true);
	OutReflection[dtid.xy] = float4((traced + probe.rgb * share) * Strength, share * (1 - probe.a));
	OutHitDist[dtid.xy] = hitWeightSum > 1e-6 ? hitDistSum / hitWeightSum : 0;
}
