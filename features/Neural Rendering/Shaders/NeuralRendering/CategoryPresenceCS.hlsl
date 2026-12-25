// Which category codes cover the frame: one bit per (material, object group) pair, at bit
// material | group << GroupShift, OR-ed into Presence[0]. NeuralRendering reads it back a few frames
// later and stands the model down while no visible pixel would take its edit.

#include "Common/NeuralRenderingCategories.hlsli"
#include "NeuralRendering/CategoryStrengths.hlsli"

cbuffer PresenceParams : register(b0)
{
	uint2 Extent;  // Active region of MaterialCategories; texels outside it are padding.
	uint2 PresencePad;
};

Texture2D<float> MaterialCategories : register(t0);  // Masks2 snapshot at the guide resolution.
RWStructuredBuffer<uint> Presence : register(u0);    // Cleared to zero before the dispatch.

// Each thread covers a kTexelsPerThread square, so a group covers 64x64 texels and issues one global atomic.
static const uint kTexelsPerThread = 4;
groupshared uint groupCodes;

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID, uint groupIndex : SV_GroupIndex)
{
	if (groupIndex == 0)
		groupCodes = 0;
	GroupMemoryBarrierWithGroupSync();

	uint codes = 0;
	uint2 origin = dispatchThreadID.xy * kTexelsPerThread;
	[unroll]
	for (uint y = 0; y < kTexelsPerThread; ++y) {
		[unroll]
		for (uint x = 0; x < kTexelsPerThread; ++x) {
			uint2 texel = origin + uint2(x, y);
			if (all(texel < Extent)) {
				NeuralCategoryCode code = NeuralUnpackCategoryCode(MaterialCategories.Load(int3(texel, 0)));
				codes |= 1u << (code.material | (code.group << NeuralRenderingCategories::GroupShift));
			}
		}
	}
	if (codes != 0)
		InterlockedOr(groupCodes, codes);
	GroupMemoryBarrierWithGroupSync();

	if (groupIndex == 0 && groupCodes != 0)
		InterlockedOr(Presence[0], groupCodes);
}
