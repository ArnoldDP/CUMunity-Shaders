// Physical Water surface lookups for the water pixel shader.
//
// The wave simulation produces one periodic tile per cascade (see Simulation.hlsli).
// Every water surface samples the same tiles at its world position, so the sea is
// continuous across meshes and cells. Slopes are in metres per metre, so they need
// no unit conversion when the tiles are scaled to game units.

#ifndef PHYSICAL_WATER_HLSLI
#define PHYSICAL_WATER_HLSLI

#include "Common/Random.hlsli"

namespace PhysicalWater
{
	static const uint kCascades = 3;
	static const float kUnitsPerMetre = 70.0;  // Mirrors PhysicalWater::kUnitsPerMetre
	static const float kFoamVariationPerTile = 0.6;  // noise lattice cells per cascade tile for the strength of its foam
	static const uint kFoamVariationSeed = 0x2C1B3C6Du;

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

	/** Uniform random values in [0, 1) for a lattice point, the same wherever and whenever it is asked for. */
	float3 LatticeRandom(int2 cell, uint seed)
	{
		return Random::pcg3d(uint3(asuint(cell), seed)) * (1.0 / 4294967296.0);
	}

	/** Smooth value noise over the unit lattice, in [0, 1] with a mean of 0.5. It never repeats. */
	float ValueNoise(float2 position, uint seed)
	{
		const float2 lattice = floor(position);
		const float2 f = position - lattice;
		const float2 w = f * f * (3.0 - 2.0 * f);
		const int2 cell = (int2)lattice;
		const float bottom = lerp(LatticeRandom(cell, seed).x, LatticeRandom(cell + int2(1, 0), seed).x, w.x);
		const float top = lerp(LatticeRandom(cell + int2(0, 1), seed).x, LatticeRandom(cell + int2(1, 1), seed).x, w.x);
		return lerp(bottom, top, w.y);
	}

	/**
	 * Strength of a cascade's foam at a point: between none and double, with a mean of one, varying over a couple of
	 * the cascade's tiles. A tile's foam repeats with the tile, so without it every tile would break in the same
	 * places.
	 */
	float FoamVariation(float2 tilePosition, uint cascade)
	{
		return 2.0 * smoothstep(0.15, 0.85, ValueNoise(tilePosition * kFoamVariationPerTile, kFoamVariationSeed + cascade));
	}

	/** Simulated surface over the footprint of one pixel. */
	struct Surface
	{
		float2 slope;    // mean slope, metres per metre
		float variance;  // slope variance inside the footprint, summed over both axes
		float foam;      // fraction covered by foam
		float height;    // height of this point of the surface above the mean water level, metres
		float waveHeight;  // significant wave height of this water's waves, metres
	};

	/**
	 * Sum of the cascades at a point on the water.
	 *
	 * Each cascade is read at the mip its footprint selects. The mips average the slope and the
	 * squared slope, so their difference is the variance of the slopes the pixel covers. The cascades
	 * are independent, so their variances add, for the slopes as for the wave heights. Each cascade's
	 * foam is weighted by FoamVariation, so the foam does not repeat with the tiles.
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
			surface.foam += texel.w * presence * FoamVariation(uv.xy, cascade);
			surface.height += height * presence;
			waveVariance += scale.w * scale.w * presence * presence;
		}
		surface.foam = saturate(surface.foam);
		surface.waveHeight = sqrt(waveVariance);
		return surface;
	}
}

#endif  // PHYSICAL_WATER_HLSLI
