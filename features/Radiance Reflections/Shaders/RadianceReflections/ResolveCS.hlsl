// Ray reuse (Stachowiak 2015): neighbour rays weighted by this pixel's lobe over their pdf; rgb premultiplied, a = cubemap weight.

#include "Common/Color.hlsli"
#include "Common/PreExposure.hlsli"
#include "Common/Random.hlsli"
#include "RadianceCascades/Slice.hlsli"
#include "RadianceReflections/Common.hlsli"
#include "RadianceReflections/Probes.hlsli"

Texture2D<float> Depth : register(t0);
Texture2D<float4> NormalRough : register(t1);
Texture2D<float4> Radiance : register(t2);
Texture2D<float4> Ray : register(t3);
Texture2D<float2> RayInfo : register(t4);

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

static const uint kCascade1Spacing = 4;      // Mirrors RadianceCascades::kProbeSpacing0 << 1.
static const uint kQuarterSlices = 2;        // slices per filtered fetch, which averages a quarter of the screen directions
static const float kQuarterSharpness = 3.5;  // widens the lobe by the spread of a fetch's directions, fitted against ray tracing
static const float kOpenFloor = 0.05;        // keeps the off-screen radiance finite where the screen hides nearly everything

float LobeWeight(float3 direction, float3 R, float lambda)
{
	return exp(lambda * (dot(direction, R) * rsqrt(max(dot(direction, direction), 1e-20)) - 1.0));
}

// How much more light a lobe round R sees than the whole hemisphere, by the directions of cascade 1.
float3 RcCascadeGain(uint2 pixel, float3 P, float3 N, float3 R, float sharpness, float viewZ, float3 rcIrradiance)
{
	const float lambda = sharpness * kQuarterSharpness / (sharpness + kQuarterSharpness);
	float4 quarterArea = 0;
	float lobeArea = 0;
	[unroll] for (uint j = 0; j < 4 * kQuarterSlices; ++j)
	{
		float2 dir;
		sincos((j + 0.5) / (4 * kQuarterSlices) * Math::TAU, dir.y, dir.x);
		const Slice slice = MakeSlice(P, N, float3(NDCToViewMul * dir * RcpWorkSize, 0));
		const float area = SliceArea(slice);
		quarterArea[j / kQuarterSlices] += area;
		lobeArea += area * LobeWeight(SliceToView(slice, SliceMean(slice)), R, lambda);
	}

	uint2 cascadeSize;
	RcCascade1.GetDimensions(cascadeSize.x, cascadeSize.y);
	const float2 rcpCascadeSize = 1.0 / cascadeSize;
	const float2 grid = (pixel + 0.5) / kCascade1Spacing - 0.5;
	const int2 base = (int2)floor(grid);
	const float2 f = grid - base;
	const int2 probes = (int2)((WorkSize + kCascade1Spacing - 1) / kCascade1Spacing);
	float4 seen = 0;   // rgb light on screen, a open share, as the lobe sees them
	float4 plain = 0;  // and as the hemisphere does
	float probeSum = 0;
	[unroll] for (uint k = 0; k < 4; ++k)
	{
		const int2 p = clamp(base + int2(k & 1, k >> 1), 0, probes - 1);
		float w = ((k & 1) ? f.x : 1 - f.x) * ((k >> 1) ? f.y : 1 - f.y);
		const uint2 probePixel = (uint2)clamp((p + 0.5) * kCascade1Spacing, 0.5, (float2)WorkSize - 0.5);
		const float3 probeP = UVToViewPosition((probePixel + 0.5) * RcpWorkSize, Depth[probePixel]);
		const float facing = saturate(dot(NormalRough[probePixel].xyz, N));
		w *= exp(-abs(dot(probeP - P, N)) / max(viewZ * 0.05, 1.0)) * (facing * facing + 0.02);
		[branch] if (w > 1e-4)
		{
			[unroll] for (uint q = 0; q < 4; ++q)
			{
				const float2 uv = (p * 4 + 2 * int2(q & 1, q >> 1) + 1) * rcpCascadeSize;
				const float3 light = RcCascade1.SampleLevel(samplerLinearClamp, uv, 0).rgb;
				const float4 open = RcCascade1Open.SampleLevel(samplerLinearClamp, uv, 0);
				const float3 from = RcCascade1Moment.SampleLevel(samplerLinearClamp, uv, 0).xyz;
				const float4 value = (w * quarterArea[q]) * max(float4(light, open.w), 0);
				seen += value * float4(LobeWeight(from, R, lambda).xxx, LobeWeight(open.xyz, R, lambda));
				plain += value;
			}
			probeSum += w;
		}
	}
	if (probeSum <= 1e-4)
		return 1.0;
	seen /= probeSum * lobeArea;
	plain /= probeSum * dot(quarterArea, 1.0);
	const float3 offscreen = max(rcIrradiance / RcStrength - plain.rgb, 0) / (plain.a + kOpenFloor);
	seen.rgb += (seen.a + kOpenFloor) * offscreen;
	plain.rgb += (plain.a + kOpenFloor) * offscreen;
	const float epsilon = 0.05 * Color::RGBToLuminance(plain.rgb) + 1e-4;
	return clamp((seen.rgb + epsilon) / (plain.rgb + epsilon), 0.0, 4.0);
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
		const float4 probe = ProbeReflection(P, N, probeDir);
		float4 result = float4(probe.rgb, 1 - probe.a);
		const float rcShare = saturate((roughness - RoughnessCutoff) * 4.0);
		[branch] if ((ProbeFlags & kProbeRcLight) && rcShare > 0)
		{
			// the cubemap keeps its full weight, as the composite occludes it with the same GI
			float3 rc = max(RcLight.SampleLevel(samplerLinearClamp, uv * FullUVScale, 0).rgb, 0);
			[branch] if (ProbeFlags & kProbeRcCascade)
				rc *= RcCascadeGain(dtid.xy, P, N, probeDir, 0.5 / max(alpha2 * NdotV, 1e-4), viewZ, rc);
			result = lerp(result, float4(rc, 1), rcShare);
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
		probe = ProbeReflection(P, N, probeDir);
	OutReflection[dtid.xy] = float4((traced + probe.rgb * share) * Strength, share * (1 - probe.a));
	OutHitDist[dtid.xy] = hitWeightSum > 1e-6 ? hitDistSum / hitWeightSum : 0;
}
