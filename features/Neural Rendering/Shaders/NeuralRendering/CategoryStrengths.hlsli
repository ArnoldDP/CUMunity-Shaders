#ifndef UPSCALING_NEURALRENDERING_CATEGORYSTRENGTHS
#define UPSCALING_NEURALRENDERING_CATEGORYSTRENGTHS

#include "Common/NeuralRenderingCategories.hlsli"

/** A pixel's material category and object group, as NeuralRenderingCategories::Pack stores them. */
struct NeuralCategoryCode
{
	uint material;
	uint group;
};

/** Unpack a Masks2 value; an invalid material reads as EverythingElse. */
NeuralCategoryCode NeuralUnpackCategoryCode(float packed)
{
	NeuralCategoryCode code;
	code.material = NeuralRenderingCategories::Unpack(packed);
	code.material = code.material < NeuralRenderingCategories::MaterialCount ? code.material : NeuralRenderingCategories::EverythingElse;
	code.group = NeuralRenderingCategories::UnpackGroup(packed);
	return code;
}

/**
 * One per-slot setting (a float4[3] array of TransferParams) for a pixel: its material's value times its
 * object group's.
 */
float NeuralCategoryStrength(float4 slots[3], NeuralCategoryCode code)
{
	uint groupSlot = NeuralRenderingCategories::GroupSlotBase + code.group;
	return slots[code.material >> 2][code.material & 3] * slots[groupSlot >> 2][groupSlot & 3];
}

/** One for a slot bitmask (such as HueGuardMask) set on the pixel's material or its object group. */
float NeuralCategoryFlag(uint mask, NeuralCategoryCode code)
{
	uint bits = (mask >> code.material) | (mask >> (NeuralRenderingCategories::GroupSlotBase + code.group));
	return float(bits & 1u);
}

/**
 * Tap @p tap (0..8) of the 3x3 tent footprint around a fractional guide position (texel centres at
 * integers). Category IDs are never interpolated: callers blend each tap's resolved settings by the
 * returned weight, which softens category boundaries against guide jitter.
 */
float NeuralCategoryTap(Texture2D<float> categories, float2 guideCoord, uint2 guideSize, uint tap, out NeuralCategoryCode code)
{
	int2 guideCenter = (int2)round(guideCoord);
	int2 offset = int2(int(tap % 3u) - 1, int(tap / 3u) - 1);
	int2 tapTexel = clamp(guideCenter + offset, int2(0, 0), int2(guideSize) - 1);
	float2 tapOffset = guideCoord - float2(tapTexel);
	code = NeuralUnpackCategoryCode(categories.Load(int3(tapTexel, 0)));
	return max(0.0, 1.5 - abs(tapOffset.x)) * max(0.0, 1.5 - abs(tapOffset.y));
}

#endif
