// Landscape layer-blend shaping shared by loaded terrain and the LOD land bake; needs Common/Random.hlsli and opens no namespace.

#ifndef EXTENDED_MATERIALS_TERRAIN_BLEND_HLSLI
#define EXTENDED_MATERIALS_TERRAIN_BLEND_HLSLI

// Layers a land quad draws: the engine's six, then the two LandscapeSeamsFix borrows from its neighbours.
#define EM_TERRAIN_LAYERS 8

// Height-sharpened weight of a layer: pow(w * (1 + HEIGHT_POWER)^(HEIGHT_MULT * h), 1 + HEIGHT_POWER), renormalized.
#define HEIGHT_POWER 2
#define HEIGHT_MULT 8

// Height of a layer without a height map, as the LOD palette stores it (C++: kNeutralHeight).
#define EM_TERRAIN_NEUTRAL_HEIGHT (128.0 / 255.0)

// Scales each layer's vertex weight by world-space noise (up to 4x either way, renormalized), so height-sharpened
// borders wander organically instead of tracing the linearly interpolated vertex grid in 128-unit stair steps.
// ids: LandscapeSeamsFix::LayerId, two layers a component, so the noise matches across quad borders.
void BreakUpTerrainWeights(float2 world, uint4 ids, inout float4 w1, inout float4 w2)
{
	float4 breakup[2];
	[unroll] for (uint n = 0; n < EM_TERRAIN_LAYERS; n++)
	{
		const uint id = ids[n >> 1] >> ((n & 1) * 16);
		const float2 p = world * (1.0 / 96.0) + float2(id & 0xFF, (id >> 8) & 0xFF) * 17.31;
		breakup[n >> 2][n & 3] = exp2(4.0 * (Random::ValueNoise2D(p) * 0.67 + Random::ValueNoise2D(p * 3.7) * 0.33 - 0.5));
	}
	w1 *= breakup[0];
	w2 *= breakup[1];
	const float total = dot(w1, 1.0) + dot(w2, 1.0);
	if (total > 0.0) {
		w1 /= total;
		w2 /= total;
	}
}

/// The weights (sum 1) a page's height blend sharpens: broken up, smoothstepped and renormalized.
void ShapeTerrainWeights(float2 world, uint4 ids, inout float4 w1, inout float4 w2)
{
	BreakUpTerrainWeights(world, ids, w1, w2);
	w1 = smoothstep(0, 1, w1);
	w2 = smoothstep(0, 1, w2);
	const float total = dot(w1, 1.0) + dot(w2, 1.0);
	if (total > 0.0) {
		w1 /= total;
		w2 /= total;
	}
}

/// Sharpens layer weights (sum 1) by height and returns the blended height, as ProcessTerrainHeightWeights does at full blend.
float SharpenTerrainLayers(float heights[EM_TERRAIN_LAYERS], inout float4 w1, inout float4 w2)
{
	static const float Power = 1 + HEIGHT_POWER;
	const float c = HEIGHT_MULT * log2(Power);

	float logWeights[EM_TERRAIN_LAYERS];
	float hMin = heights[0];
	float hMax = heights[0];
	float peak = -1e30;
	[unroll] for (uint i = 0; i < EM_TERRAIN_LAYERS; i++)
	{
		logWeights[i] = max(log2(max(i < 4 ? w1[i & 3] : w2[i & 3], 0.0)), -64.0);
		hMin = min(hMin, heights[i]);
		hMax = max(hMax, heights[i]);
		peak = max(peak, logWeights[i] + c * heights[i]);
	}

	float sum = 0.0;
	float norm = 0.0;
	float4 sharpened[2];
	[unroll] for (uint j = 0; j < EM_TERRAIN_LAYERS; j++)
	{
		const float logit = logWeights[j] + c * heights[j];
		sum += exp2(Power * (logit - peak));
		norm += exp2(Power * logWeights[j]);
		sharpened[j >> 2][j & 3] = min(100, exp2(Power * logit));
	}
	// Equal heights keep the weights: pow() on vertex weights alone hardens triangle borders.
	[flatten] if (hMax - hMin > 1e-3)
	{
		const float total = max(dot(sharpened[0], 1.0) + dot(sharpened[1], 1.0), 1e-6);
		w1 = sharpened[0] / total;
		w2 = sharpened[1] / total;
	}
	return (peak + (log2(sum) - log2(max(norm, 1e-30))) / Power) / c;
}

#endif
