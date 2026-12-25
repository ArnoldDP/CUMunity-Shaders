// Per-pixel DLSSNR.ControlMask, after theosw/theosrenderpipeline (TRP, GPL-3.0). The runtime multiplies
// the mask's RGB by the global intensity, local tone and local structure parameters, which the backend
// sets to one while the mask is bound, so the mask carries the absolute values.

#include "Common/NeuralRenderingCategories.hlsli"
#include "NeuralRendering/CategoryStrengths.hlsli"
#include "NeuralRendering/ColorTransfer.hlsli"
#include "NeuralRendering/TransferParams.hlsli"

Texture2D<float> MaterialCategories : register(t0);  // Masks2 snapshot at the guide resolution.
RWTexture2D<float4> ControlMask : register(u0);      // Model raster: intensity, local tone, local structure, one.

[numthreads(8, 8, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
	if (any(dispatchThreadID.xy >= WorkSize))
		return;
	float tone = ControlMaskParams.y;
	float structure = ControlMaskParams.z;
	if (all(GuideSize > 0) && all(ActiveSize > 0)) {
		// The model texel's unjittered scene position, as EncodeColorCS samples it, carried into the guide
		// raster the way NeuralGuidePosition carries a colour pixel.
		float2 colorPosition = (float2(dispatchThreadID.xy) + 0.5) * float2(ActiveSize) / float2(WorkSize) + JitterOffset;
		float2 guideCoord = colorPosition * float2(GuideSize) / float2(ActiveSize) + GuideJitterOffset - 0.5;

		// Tent-filter each tap's resolved value (material times object group), as the decode does.
		tone = 0.0;
		structure = 0.0;
		float totalTapWeight = 0.0;
		[unroll]
		for (uint tap = 0; tap < 9; ++tap) {
			NeuralCategoryCode code;
			float tapWeight = NeuralCategoryTap(MaterialCategories, guideCoord, GuideSize, tap, code);
			// Without the automatic skin mask, the Skin category carries Skin Structure Strength.
			bool skinStructure = code.material == NeuralRenderingCategories::Skin && ControlMaskParams.w >= 0.0;
			float baseStructure = skinStructure ? ControlMaskParams.w : ControlMaskParams.z;
			tone += tapWeight * clamp(ControlMaskParams.y * NeuralCategoryStrength(CategoryLocalTone, code), 0.0, 2.0);
			structure += tapWeight * clamp(baseStructure * NeuralCategoryStrength(CategoryLocalStructure, code), 0.0, 2.0);
			totalTapWeight += tapWeight;
		}
		tone /= max(totalTapWeight, 1e-5);
		structure /= max(totalTapWeight, 1e-5);
	}
	ControlMask[dispatchThreadID.xy] = float4(ControlMaskParams.x, tone, structure, 1.0);
}
