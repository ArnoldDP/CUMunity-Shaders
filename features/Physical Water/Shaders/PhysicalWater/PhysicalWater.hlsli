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
	static const float kFlowCycle = 2.0;      // flow clock units a river's waves drift before they start over
	static const float kRapidsSpeed = 210.0;  // current, game units per flow clock unit, at which the finest waves are twice as steep

	// Bound only around water draws, by the BSWaterShader technique hooks
	cbuffer PhysicalWaterCB : register(b7)
	{
		// x = 1 / tile size in game units, y = significant wave height of the cascade's band
		// of the simulated sea's spectrum, metres; zw unused
		float4 CascadeScale[kCascades];
		float NormalStrength;
		uint Active;            // 0 while the simulation is unavailable; water falls back to its vanilla noise normals
		float CrestScattering;  // strength of the sunlight scattered through thin wave crests
		float ShoreFoam;        // scale on the wave height that decides where waves break in shallow water
	};

	// The current water draw's water body, from its water type's preset (PhysicalWater::SetDrawWaterBody)
	cbuffer PhysicalWaterBodyCB : register(b8)
	{
		// Optics, linear sRGB. rgb = radiance leaving deep water per unit radiance of a white Lambertian surface under
		// the same light, before the surface's transmission out; w = 1 when the draw has a preset, 0 to keep the water
		// type's colours
		float4 OpticsDeepAlbedo;
		float4 OpticsBeam;     // rgb = beam attenuation c = a + b, 1/m: the view through the water
		float4 OpticsDiffuse;  // rgb = diffuse attenuation K_d, 1/m: daylight with depth
		// The body's share of each cascade's waves (xyz), relative to the simulated sea's: a smaller body's shorter
		// fetch leaves it less of the long waves and somewhat more of the shortest
		float4 WaveSlope;   // on the slopes
		float4 WaveHeight;  // on the displacement, height and foam; at most 1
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
	 * foam is weighted by FoamVariation, so the foam does not repeat with the tiles. Each cascade is
	 * weighted by the draw's water body's share of it (WaveSlope, WaveHeight).
	 * @param position Absolute world position, game units
	 * @param fineSlopeGain Scale on the finest cascade's slopes
	 */
	Surface SampleSurface(float2 position, SamplerState samplerState, float mipBias, float fineSlopeGain)
	{
		Surface surface = (Surface)0;
		float waveVariance = 0.0;
		[unroll] for (uint cascade = 0; cascade < kCascades; cascade++)
		{
			const float4 scale = CascadeScale[cascade];
			const float slopeWeight = WaveSlope[cascade] * NormalStrength * (cascade + 1 == kCascades ? fineSlopeGain : 1.0);
			const float heightWeight = WaveHeight[cascade];
			const float3 uv = float3(position * scale.x, cascade);
			const float4 texel = Slope.SampleBias(samplerState, uv, mipBias);
			const float height = WaveDisplacement.SampleBias(samplerState, uv, mipBias).z;
			surface.slope += texel.xy * slopeWeight;
			surface.variance += max(texel.z - dot(texel.xy, texel.xy), 0.0) * slopeWeight * slopeWeight;
			surface.foam += texel.w * heightWeight * FoamVariation(uv.xy, cascade);
			surface.height += height * heightWeight;
			waveVariance += scale.y * scale.y * heightWeight * heightWeight;
		}
		surface.waveHeight = sqrt(waveVariance);
		return surface;
	}

	/**
	 * The simulated surface at a point on the water, carried along by the current where the water flows.
	 *
	 * Flowing water takes two copies of the waves, each drifting with the current for kFlowCycle and then
	 * starting over, half a cycle apart; each copy is weighted out as it starts over (Vlachos, "Water Flow in
	 * Portal 2", SIGGRAPH 2010). The two copies are uncorrelated, so the blend is rescaled to keep the waves'
	 * variance and does not flatten between them. Faster currents roughen the finest waves, as turbulence does.
	 * @param positionWS Camera-relative world position, game units
	 * @param cameraPosition Absolute camera position, game units
	 * @param flowVelocity The current, game units per unit of flowClock; zero on still water
	 * @param flowClock The water's flow clock, which its flowmap speeds are given against
	 */
	Surface GetSurface(float3 positionWS, float3 cameraPosition, float2 flowVelocity, float flowClock, SamplerState samplerState, float mipBias)
	{
		const float2 position = positionWS.xy + cameraPosition.xy;
		Surface surface;
		[branch] if (all(flowVelocity == 0.0))
		{
			surface = SampleSurface(position, samplerState, mipBias, 1.0);
		}
		else
		{
			const float phaseA = frac(flowClock / kFlowCycle);
			const float phaseB = frac(phaseA + 0.5);
			const float weightA = 1.0 - abs(2.0 * phaseA - 1.0);
			const float weightB = 1.0 - weightA;
			const float gain = 1.0 + saturate(length(flowVelocity) / kRapidsSpeed);
			const Surface copyA = SampleSurface(position - flowVelocity * ((phaseA - 0.5) * kFlowCycle), samplerState, mipBias, gain);
			const Surface copyB = SampleSurface(position - flowVelocity * ((phaseB - 0.5) * kFlowCycle), samplerState, mipBias, gain);
			const float rescale = rsqrt(weightA * weightA + weightB * weightB);
			surface.slope = (copyA.slope * weightA + copyB.slope * weightB) * rescale;
			surface.variance = (copyA.variance * weightA * weightA + copyB.variance * weightB * weightB) * rescale * rescale;
			surface.foam = copyA.foam * weightA + copyB.foam * weightB;
			surface.height = (copyA.height * weightA + copyB.height * weightB) * rescale;
			surface.waveHeight = copyA.waveHeight;
		}
		surface.foam = saturate(surface.foam);
		return surface;
	}
}

#endif  // PHYSICAL_WATER_HLSLI
