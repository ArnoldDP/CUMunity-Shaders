#define CORTAO_HLSL 1
#define CORTAO_LARGE_FILTER 1
#define CORTAO_FILTER_SYMMETRY 1
#define CORTAO_FILTER_BENT_NORMAL 1

#pragma warning(disable : 3078)
#include "RadianceCascades/CORTAO/CORTAOFilterPass.hlsli"
#pragma warning(default : 3078)

cbuffer AOPerPass : register(b1)
{
	float4 _otherPasses[7];
	CORTAOFilterPassParameters Params;
};

Texture2D<uint> Packed : register(t0);
Texture2D<unorm float4> BentNormalOcclusion : register(t1);

RWTexture2D<unorm float4> OutBentNormalOcclusion : register(u0);

int2 GatherBase(float2 texCoords, int2 offset)
{
	return (int2)(texCoords * cortao_getResolution(Params.packedResolution) + 0.5) - 1 + offset;
}

uint LoadPacked(int2 texel)
{
	return all((uint2)texel < cortao_getResolution(Params.packedResolution)) ? Packed[texel] : 0u;
}

uint4 cortao_gatherPackedData(float2 texCoords, int2 offset)
{
	const int2 base = GatherBase(texCoords, offset);
	return uint4(LoadPacked(base + int2(0, 1)), LoadPacked(base + int2(1, 1)), LoadPacked(base + int2(1, 0)), LoadPacked(base));
}

float4x4 cortao_gatherSSAO(float2 texCoords, int2 offset)
{
	const int2 base = GatherBase(texCoords, offset);
	return float4x4(BentNormalOcclusion[base + int2(0, 1)], BentNormalOcclusion[base + int2(1, 1)], BentNormalOcclusion[base + int2(1, 0)], BentNormalOcclusion[base]);
}

void cortao_writeFilterOutput(int2 pixelCoords, float4 ssao)
{
	OutBentNormalOcclusion[pixelCoords] = ssao;
}

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID) {
	cortao_filterPass(dtid.xy, Params);
}
