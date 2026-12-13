// Upsamples the half-resolution reflection to full resolution for the deferred composite
// (RrTexture there): rgb premultiplied traced radiance, a cubemap weight (see TraceCS).
//
// A 3x3 neighbourhood of work pixels is filtered with weights from distance, the full-resolution
// pixel's distance from each work pixel's plane, and the similarity of their normals to its own.
// The filter's width follows the surface's roughness relative to the cutoff and how far the
// reflection travelled (ContactSpread): mirrors and contact points stay sharp.

#include "Common/GBuffer.hlsli"
#include "RadianceReflections/Common.hlsli"

Texture2D<float> FullDepth : register(t0);
Texture2D<float> Depth : register(t1);
Texture2D<float4> Reflection : register(t2);
Texture2D<float4> NormalRough : register(t3);
Texture2D<float> HitDist : register(t4);
Texture2D<float4> FullNormalRoughness : register(t5);

RWTexture2D<float4> OutPacked : register(u0);

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
	// The full-resolution dynamic region; WorkSize * 2 falls a pixel short when it is odd.
	uint2 packedSize;
	OutPacked.GetDimensions(packedSize.x, packedSize.y);
	const uint2 fullSize = min((uint2)round(FullUVScale * (float2)packedSize), packedSize);
	if (any(dtid.xy >= fullSize))
		return;

	const float2 fullUV = (dtid.xy + 0.5) / (float2)fullSize;
	const float viewZ = SharedData::GetScreenDepth(FullDepth.SampleLevel(samplerPointClamp, fullUV * FullUVScale, 0));

	const float2 grid = fullUV * (float2)WorkSize - 0.5;
	const int2 centre = (int2)round(grid);
	const float4 centreNR = NormalRough[clamp(centre, 0, (int2)WorkSize - 1)];

	// Filter radius in work pixels: ~0.6 for mirrors (just the upsample), up to ~1.6 near the cutoff.
	const int2 centreClamped = clamp(centre, 0, (int2)WorkSize - 1);
	const float spread = ContactSpread(HitDist[centreClamped], centreNR.w, viewZ);
	const float sigma = 0.6 + saturate(centreNR.w / max(RoughnessCutoff, 1e-3)) * lerp(0.25, 1.0, spread);
	const float rcpTwoSigma2 = 0.5 / (sigma * sigma);
	const float3 P = UVToViewPosition(fullUV, viewZ);
	const float3 N = normalize(GBuffer::DecodeNormal(FullNormalRoughness[dtid.xy].xy));
	const float planeScale = 1.0 / max(viewZ * 0.02, 1.0);

	float4 acc = 0;
	float wsum = 0;
	[unroll] for (int y = -1; y <= 1; ++y)
		[unroll] for (int x = -1; x <= 1; ++x)
	{
		const int2 p = clamp(centre + int2(x, y), 0, (int2)WorkSize - 1);
		const float2 d = (float2)p - grid;
		float w = exp(-dot(d, d) * rcpTwoSigma2);
		const float4 pnr = NormalRough[p];
		w *= exp(-abs(dot(UVToViewPosition((p + 0.5) * RcpWorkSize, Depth[p]) - P, pnr.xyz)) * planeScale);
		const float nd = saturate(dot(pnr.xyz, N));
		w *= nd * nd * nd * nd * (pnr.w >= kSkipRoughness ? 0.0 : 1.0);
		w += 1e-5;
		acc += w * Reflection[p];
		wsum += w;
	}
	acc /= wsum;

	OutPacked[dtid.xy] = float4(max(acc.rgb, 0), saturate(acc.a));
}
