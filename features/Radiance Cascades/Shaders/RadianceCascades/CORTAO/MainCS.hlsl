#include "Common/GBuffer.hlsli"
#include "Common/SharedData.hlsli"

#define BLUE_NOISE_REGISTER t3
#include "Common/BlueNoise/BlueNoise.hlsli"

#define CORTAO_HLSL 1
#define CORTAO_PERSPECTIVE_PROJECTION 1
#define CORTAO_RAY_COUNT 16
#define CORTAO_OCCLUDER_LOOKUP_TABLE 1
#define CORTAO_CUSTOM_NOISE 1
#ifndef CORTAO_SAMPLE_COUNT
#	define CORTAO_SAMPLE_COUNT 12
#endif

#include "RadianceCascades/CORTAO/CORTAOMainPass.hlsli"

cbuffer AOPerPass : register(b1)
{
	uint4 PrepassParams;
	uint MipCount;
	uint3 _pad;
	CORTAOMainPassParameters Params;
};

Texture2D<uint> Packed : register(t0);
Texture2D<float4> SrcNormalRoughness : register(t1);
Texture3D<unorm float> OccluderLUT : register(t2);

RWTexture2D<unorm float4> OutBentNormalOcclusion : register(u0);

SamplerState samplerPointClamp : register(s0);

float3 cortao_loadNormal(int2 pixelCoords)
{
	const float3 normal = normalize(GBuffer::DecodeNormal(SrcNormalRoughness[pixelCoords].xy));
	return float3(normal.xy, -normal.z);
}

uint cortao_samplePackedData(float2 texCoords, float mipmap)
{
	const uint mip = (uint)clamp(mipmap + 0.5, 0.0, MipCount - 1.0);
	const uint2 size = max(cortao_getResolution(Params.packedResolution) >> mip, 1u);
	const int2 texel = (int2)floor(texCoords * size);
	return all((uint2)texel < size) ? Packed.Load(int3(texel, mip)) : 0u;
}

uint cortao_sampleOccluderLookupTable(float3 texCoords)
{
	return (uint)(OccluderLUT.SampleLevel(samplerPointClamp, texCoords, 0) * 65535.0 + 0.5);
}

float4 cortao_loadNoise(uint2 pixelCoords)
{
	float4 noise;
	[unroll] for (uint i = 0; i < 4; ++i)
		noise[i] = BlueNoise::Sample(pixelCoords, SharedData::FrameCountAlwaysActive, i);
	return noise;
}

void cortao_writeResult(int2 pixelCoords, float occlusion, float3 bentNormal, float3x3 tangentSpaceTransform, uint rayBits)
{
	const float3 direction = occlusion > 0.0 ? bentNormal : tangentSpaceTransform[2];
	OutBentNormalOcclusion[pixelCoords] = float4(direction * 0.5 + 0.5, occlusion);
}

uint2 Deinterleave(uint index)
{
	uint2 p = uint2(index, index) >> uint2(0, 1);
	p &= 0x5555u;
	p = (p ^ (p >> 1u)) & 0x3333u;
	p = (p ^ (p >> 2u)) & 0x0f0fu;
	p = (p ^ (p >> 4u)) & 0x00ffu;
	return p;
}

[numthreads(16, 16, 1)] void main(uint3 gid : SV_GroupID, uint groupIndex : SV_GroupIndex) {
	cortao_mainPass(gid.xy * 16 + Deinterleave(groupIndex), Params);
}
