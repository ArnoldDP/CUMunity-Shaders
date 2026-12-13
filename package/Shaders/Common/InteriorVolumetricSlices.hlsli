#ifndef __INTERIOR_VOLUMETRIC_SLICES_HLSLI__
#define __INTERIOR_VOLUMETRIC_SLICES_HLSLI__

// Interior depth slices of the volumetric lighting volume: the engine's table leaves the first ~200 units to two near-plane slices.
namespace InteriorVolumetricSlices
{
	static const float NearDepth = 16.0;
	static const float FarDepth = 8192.0;

	float EdgeDepth(float edge, float sliceCount)
	{
		return NearDepth * pow(FarDepth / NearDepth, saturate(edge / sliceCount));
	}

	// Slice k holds the light up to edge k + 1; a full slice short skips the cell straddling the surface, which also holds light behind it. Mirrors EdgeDepth.
	float Coordinate(float viewDepth, float sliceCount)
	{
		float edge = sliceCount * log(max(viewDepth, NearDepth) / NearDepth) / log(FarDepth / NearDepth);
		return clamp(edge - 1.5, 0.5, sliceCount - 0.5) / sliceCount;
	}
}
#endif
