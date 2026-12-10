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
	static const float kUnitsPerMetre = 70.0;  // Mirrors PhysicalWater::kUnitsPerMetre

	// Bound only around water draws, by the BSWaterShader technique hooks
	cbuffer PhysicalWaterCB : register(b7)
	{
		// x = 1 / tile size in game units, y = slope weight, z = exponent applied to the
		// water type's calmness, so calm water loses its long waves before its ripples,
		// w = significant wave height of the cascade's band of the spectrum, metres
		float4 CascadeScale[kCascades];
		float NormalStrength;
		float ReferenceAmplitude;  // vanilla noise amplitude of the open sea
		uint Active;               // 0 while the simulation is unavailable; water falls back to its vanilla noise normals
		float CrestScattering;     // strength of the sunlight scattered through thin wave crests
		float ShoreFoam;           // scale on the wave height that decides where waves break in shallow water
	};

	// xy = slope, z = mean squared slope (its mips give the slope variance), w = foam
	Texture2DArray<float4> Slope : register(t112);
	// xy = horizontal displacement, z = height, w = Jacobian of the horizontal displacement; metres
	Texture2DArray<float4> WaveDisplacement : register(t113);

	/** Simulated surface over the footprint of one pixel. */
	struct Surface
	{
		float2 slope;    // mean slope, metres per metre
		float variance;  // slope variance inside the footprint, summed over both axes
		float foam;      // fraction covered by foam
		float height;    // height of this point of the surface above the mean water level, metres
		float waveHeight;  // significant wave height of this water's waves, metres
		float ripple;      // height of the finest cascade in standard deviations: noise that moves with the water
	};

	/**
	 * Sum of the cascades at a point on the water.
	 *
	 * Each cascade is read at the mip its footprint selects. The mips average the slope and the
	 * squared slope, so their difference is the variance of the slopes the pixel covers. The cascades
	 * are independent, so their variances add, for the slopes as for the wave heights.
	 * @param positionWS Camera-relative world position, game units
	 * @param cameraPosition Absolute camera position, game units
	 * @param amplitude The water type's vanilla noise amplitude, which sets how rough it is relative to the sea
	 */
	Surface GetSurface(float3 positionWS, float3 cameraPosition, float amplitude, SamplerState samplerState, float mipBias)
	{
		const float2 position = positionWS.xy + cameraPosition.xy;
		const float calmness = saturate(amplitude / ReferenceAmplitude);
		Surface surface = (Surface)0;
		float waveVariance = 0.0;
		[unroll] for (uint cascade = 0; cascade < kCascades; cascade++)
		{
			const float4 scale = CascadeScale[cascade];
			const float presence = pow(calmness, scale.z);
			const float weight = scale.y * presence * NormalStrength;
			const float3 uv = float3(position * scale.x, cascade);
			const float4 texel = Slope.SampleBias(samplerState, uv, mipBias);
			const float height = WaveDisplacement.SampleBias(samplerState, uv, mipBias).z;
			surface.slope += texel.xy * weight;
			surface.variance += max(texel.z - dot(texel.xy, texel.xy), 0.0) * weight * weight;
			surface.foam += texel.w * presence;
			surface.height += height * presence;
			waveVariance += scale.w * scale.w * presence * presence;
			// Four standard deviations make up the significant wave height
			if (cascade == kCascades - 1 && scale.w > 0.0)
				surface.ripple = 4.0 * height / scale.w;
		}
		surface.foam = saturate(surface.foam);
		surface.waveHeight = sqrt(waveVariance);
		return surface;
	}
}

#endif  // PHYSICAL_WATER_HLSLI
