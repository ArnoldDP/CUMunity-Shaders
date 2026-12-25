// Reduce 4x4 blocks to farthest depth (0 near, 1 far; the opposite under REVERSE_Z).
#ifdef REVERSE_Z
Texture2D<float> SrcDepth : register(t0);
Texture2D<float> TerrainDepth : register(t1);
#	define NEAREST_DEPTH max
#	define FARTHEST_DEPTH min
static const float NearDepth = 1.0;
static const float FarDepth = 0.0;
#else
Texture2D<unorm float> SrcDepth : register(t0);
Texture2D<unorm float> TerrainDepth : register(t1);
#	define NEAREST_DEPTH min
#	define FARTHEST_DEPTH max
static const float NearDepth = 0.0;
static const float FarDepth = 1.0;
#endif
SamplerState PointClampSampler : register(s0);

RWTexture2D<float> HiZ : register(u0);

// Must match HiZPyramid::kDownsampleFactor.
#define HIZ_DOWNSAMPLE_FACTOR 4

cbuffer HiZParams : register(b0)
{
	uint2 SrcSize;
	uint2 DstSize;
	float2 InvTexSize;
	uint UseTerrainDepth;
	uint _pad;
};

float4 GatherMinDepth(float2 uv)
{
	float4 depth = SrcDepth.GatherRed(PointClampSampler, uv);
	[branch] if (UseTerrainDepth)
		depth = NEAREST_DEPTH(depth, TerrainDepth.GatherRed(PointClampSampler, uv));

	return depth;
}

float LoadMinDepth(int2 pixel)
{
	float depth = SrcDepth.Load(int3(pixel, 0));
	[branch] if (UseTerrainDepth)
		depth = NEAREST_DEPTH(depth, TerrainDepth.Load(int3(pixel, 0)));

	return depth;
}

[numthreads(8, 8, 1)] void main(uint3 tid : SV_DispatchThreadID) {
	if (any(tid.xy >= DstSize))
		return;

	const int2 sourceOrigin = int2(tid.xy) * HIZ_DOWNSAMPLE_FACTOR;
	float maxDepth = NearDepth;

	[branch] if (all(sourceOrigin + (HIZ_DOWNSAMPLE_FACTOR - 1) < int2(SrcSize)))
	{
		const float2 base = float2(sourceOrigin);
		const float4 q00 = GatherMinDepth((base + float2(1.0, 1.0)) * InvTexSize);
		const float4 q20 = GatherMinDepth((base + float2(3.0, 1.0)) * InvTexSize);
		const float4 q02 = GatherMinDepth((base + float2(1.0, 3.0)) * InvTexSize);
		const float4 q22 = GatherMinDepth((base + float2(3.0, 3.0)) * InvTexSize);

		const float4 q = FARTHEST_DEPTH(FARTHEST_DEPTH(q00, q20), FARTHEST_DEPTH(q02, q22));
		maxDepth = FARTHEST_DEPTH(FARTHEST_DEPTH(q.x, q.y), FARTHEST_DEPTH(q.z, q.w));
	}
	else
	{
		// Far-depth padding keeps partial tiles from occluding visible geometry.
		[unroll] for (int y = 0; y < HIZ_DOWNSAMPLE_FACTOR; ++y)
		{
			[unroll] for (int x = 0; x < HIZ_DOWNSAMPLE_FACTOR; ++x)
			{
				const int2 sourcePixel = sourceOrigin + int2(x, y);
				maxDepth = FARTHEST_DEPTH(maxDepth, all(sourcePixel < int2(SrcSize)) ? LoadMinDepth(sourcePixel) : FarDepth);
			}
		}
	}

	HiZ[tid.xy] = maxDepth;
}
