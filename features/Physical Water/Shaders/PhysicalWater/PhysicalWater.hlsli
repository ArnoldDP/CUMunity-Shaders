// Physical Water surface lookups for the water pixel shader.
//
// The wave simulation produces one periodic tile per cascade (see Simulation.hlsli).
// Every water surface samples the same tiles at its world position, so the sea is
// continuous across meshes and cells. Slopes are in metres per metre, so they need
// no unit conversion when the tiles are scaled to game units.

#ifndef PHYSICAL_WATER_HLSLI
#define PHYSICAL_WATER_HLSLI

namespace PhysicalWater
{
	static const uint kCascades = 3;

	// Bound only around water draws, by the BSWaterShader technique hooks
	cbuffer PhysicalWaterCB : register(b7)
	{
		// x = 1 / tile size in game units, y = slope weight, z = exponent applied to the
		// water type's calmness, so calm water loses its long waves before its ripples
		float4 CascadeScale[kCascades];
		float NormalStrength;
		float ReferenceAmplitude;  // vanilla noise amplitude of the open sea
		uint Active;               // 0 while the simulation is unavailable; water falls back to its vanilla noise normals
		float CrestScattering;     // strength of the sunlight scattered through thin wave crests
	};

	// xy = slope, z = mean squared slope (its mips give the slope variance), w = foam
	Texture2DArray<float4> Slope : register(t112);

	/** Simulated surface over the footprint of one pixel. */
	struct Surface
	{
		float2 slope;    // mean slope, metres per metre
		float variance;  // slope variance inside the footprint, summed over both axes
		float foam;      // fraction covered by foam
	};

	/**
	 * Sum of the cascades at a point on the water.
	 *
	 * Each cascade is read at the mip its footprint selects. The mips average the slope and the
	 * squared slope, so their difference is the variance of the slopes the pixel covers. The cascades
	 * are independent, so their variances add.
	 * @param positionWS Camera-relative world position, game units
	 * @param cameraPosition Absolute camera position, game units
	 * @param amplitude The water type's vanilla noise amplitude, which sets how rough it is relative to the sea
	 */
	Surface GetSurface(float3 positionWS, float3 cameraPosition, float amplitude, SamplerState samplerState, float mipBias)
	{
		const float2 position = positionWS.xy + cameraPosition.xy;
		const float calmness = saturate(amplitude / ReferenceAmplitude);
		Surface surface = (Surface)0;
		[unroll] for (uint cascade = 0; cascade < kCascades; cascade++)
		{
			const float presence = pow(calmness, CascadeScale[cascade].z);
			const float weight = CascadeScale[cascade].y * presence * NormalStrength;
			const float4 texel = Slope.SampleBias(samplerState, float3(position * CascadeScale[cascade].x, cascade), mipBias);
			surface.slope += texel.xy * weight;
			surface.variance += max(texel.z - dot(texel.xy, texel.xy), 0.0) * weight * weight;
			surface.foam += texel.w * presence;
		}
		surface.foam = saturate(surface.foam);
		return surface;
	}
}

#endif  // PHYSICAL_WATER_HLSLI
