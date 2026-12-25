#ifndef NEURAL_TEMPORAL_REPROJECTION
#define NEURAL_TEMPORAL_REPROJECTION

/** Reject mismatched surfaces even when foreground and background have the same luminance. */
float NeuralTemporalSurfaceWeight(float currentDepth, uint currentCategory, float4 previousGuide)
{
	if (!all(isfinite(previousGuide)) || !isfinite(currentDepth) || currentCategory != (uint)previousGuide.w)
		return 0.0;
#ifdef REVERSE_Z
	float currentDistance = currentDepth;
	float previousDistance = previousGuide.z;
#else
	float currentDistance = 1.0 - currentDepth;
	float previousDistance = 1.0 - previousGuide.z;
#endif
	// Distance from the far plane is approximately reciprocal view depth. A relative
	// comparison tolerates small camera translations but rejects foreground/background swaps.
	float relativeDifference = abs(currentDistance - previousDistance) / max(max(currentDistance, previousDistance), 1e-6);
	return 1.0 - smoothstep(0.05, 0.15, relativeDifference);
}

/** Model and motion UVs are unjittered; stored guides retain their raster jitter. */
bool NeuralPreviousGuideTexel(float2 previousUV, uint2 guideSize, float2 previousJitter, out int2 texel)
{
	float2 position = previousUV * float2(guideSize) + previousJitter;
	texel = (int2)floor(position);
	return all(isfinite(previousUV)) && all(previousUV >= 0.0) && all(previousUV < 1.0) &&
	       all(position >= 0.0) && all(position < float2(guideSize));
}

/** The previous-frame position that stands for a pixel's surface, and how far to trust it. */
struct NeuralTemporalMatch
{
	float2 uv;     ///< Unjittered previous-frame UV to read the stale answer from.
	float weight;  ///< 0..1 confidence that uv shows the same surface as the current pixel.
};

/**
 * Find the previous-frame surface behind a reprojected position. The footprint-weighted test and the ring
 * fallback follow the Reproject pass in theosw/theosrenderpipeline (TRP, GPL-3.0). The weight blends the surface test over
 * the four guide texels the stale answer's bilinear footprint covers, so a pixel on a silhouette keeps a
 * partial edit instead of switching on one nearest texel. When that footprint mostly shows another surface
 * (a revealed background, a thin object that moved), the best same-surface guide texel within three texels
 * is used instead of dropping the edit.
 */
NeuralTemporalMatch NeuralMatchPreviousSurface(float2 previousUV, float currentDepth, uint currentCategory,
	Texture2D<float4> previousGuides, uint2 guideSize, float2 previousJitter)
{
	NeuralTemporalMatch match;
	match.uv = previousUV;
	match.weight = 0.0;

	float2 position = previousUV * float2(guideSize) + previousJitter;
	float2 corner = position - 0.5;
	int2 base = (int2)floor(corner);
	float2 fraction = corner - float2(base);
	float matched = 0.0;
	float covered = 0.0;
	[unroll]
	for (int y = 0; y < 2; ++y) {
		[unroll]
		for (int x = 0; x < 2; ++x) {
			int2 tap = base + int2(x, y);
			float tapWeight = (x ? fraction.x : 1.0 - fraction.x) * (y ? fraction.y : 1.0 - fraction.y);
			if (tapWeight <= 0.0 || any(tap < 0) || any(tap >= int2(guideSize)))
				continue;
			matched += tapWeight * NeuralTemporalSurfaceWeight(currentDepth, currentCategory, previousGuides.Load(int3(tap, 0)));
			covered += tapWeight;
		}
	}
	match.weight = covered > 0.0 ? matched / covered : 0.0;
	if (match.weight >= 0.5)
		return match;

	static const int2 kRing[8] = { int2(-1, -1), int2(0, -1), int2(1, -1), int2(-1, 0), int2(1, 0), int2(-1, 1), int2(0, 1), int2(1, 1) };
	int2 center = (int2)floor(position);
	float best = 0.5;
	[loop]
	for (int ring = 1; ring <= 3 && best <= 0.5; ++ring) {
		[unroll]
		for (int i = 0; i < 8; ++i) {
			int2 tap = center + kRing[i] * ring;
			if (any(tap < 0) || any(tap >= int2(guideSize)))
				continue;
			float candidate = NeuralTemporalSurfaceWeight(currentDepth, currentCategory, previousGuides.Load(int3(tap, 0)));
			if (candidate > best) {
				best = candidate;
				match.uv = (float2(tap) + 0.5 - previousJitter) / float2(guideSize);
				match.weight = candidate;
			}
		}
	}
	return match;
}

#endif
