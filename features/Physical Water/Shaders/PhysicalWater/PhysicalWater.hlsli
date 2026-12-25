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
	static const float kUnitsPerMetre = 70.0;        // Mirrors PhysicalWater::kUnitsPerMetre
	static const float kFoamVariationPerTile = 0.6;  // noise lattice cells per cascade tile for the strength of its foam
	static const uint kFoamVariationSeed = 0x2C1B3C6Du;
	static const float kMinVariedFoam = 1.0 / 1024.0;  // foam, as a share of the water, too thin for its variation to show
	static const float kFlowCycle = 2.0;               // seconds a river's waves drift before they start over
	static const float kRapidsSpeed = 210.0;           // current, game units per second, at which the finest waves are twice as steep
	// How far, game units, the two drifting copies of the waves must lie apart before they are unrelated: well past
	// the shortest waves, which carry most of the slope. Closer copies are the same waves and are not rescaled.
	static const float kFlowDecorrelation = 10.0;
	static const float kStillSpeed = 0.01;             // current, game units per second, below which water is still
	static const float kShallowLevelTolerance = 0.25;  // metres a water draw may lie from the flow simulation's water level and still show it
	static const float kTextureSize = 256.0;           // texels on a side of a cascade's tile; mirrors PhysicalWater::kSize
	// LightFlags, mirroring PhysicalWater::LightFlags
	static const uint kLightCaustics = 1u;  // sunlight focused onto the bed by the waves
	static const uint kLightShafts = 2u;    // shadows falling through the water along the view
	// ReflectionView, mirroring PhysicalWater::ReflectionView: where the water's reflections come from, for debugging
	static const uint kReflectionViewNormal = 0u;
	static const uint kReflectionViewGameCube = 1u;             // the cubemap in CubeMapTex alone: the mirror, or the game's
	static const uint kReflectionViewGameCubeUnderScreen = 2u;  // that cubemap, with screen-space and traced reflections over it
	// Near a face's edge a sample's filtering and blurrier mips reach into the neighbouring face, which the mirror must
	// hold too: within this ratio of the major axis, a minor axis's face counts as read
	static const float kMirrorEdge = 0.85;
	// What a wave's reflection meets lies this far away, game units, for where it reads the planar mirror
	static const float kMirrorParallax = 2048.0;
	// The planar mirror fades to the cubemaps over this much of clip space at its edges
	static const float kMirrorEdgeFade = 0.1;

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
		// The flow simulation around the camera (ShallowWater.hlsli): xy = its window's south-west corner, game units;
		// z = 1 / the window's size; w = 1 while it runs
		float4 ShallowWindow;
		float FlowClock;         // seconds; the clock every river's waves drift with
		float ShallowLevelBase;  // metres; the simulation's water levels are relative to it
		float RiverSpeed;        // game units per second of a river at full flow strength
		uint LightFlags;         // kLightCaustics | kLightShafts: how the sunlight inside the water is drawn
		// The shore waves' field around the camera (ShoreWaves.hlsli): xy = its window's south-west corner, world texels;
		// z = the period its travel times are measured with, seconds; w = 1 while it runs
		float4 ShoreWindow;
		uint ReflectionView;  // kReflectionView*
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
		float4 WaveSlope;   // on the slopes; w = slope variance of the body's ripples finer than the finest cascade
		float4 WaveHeight;  // on the displacement, height and foam; at most 1
		// rgb = the user's tint, linear sRGB, on the water type's colours; a preset's optics carry it already
		float4 WaterTint;
		// The body's waves coming ashore (ShoreWaves::Body): x = waves that have come ashore, looping; y = seconds between
		// them; z = the body's significant wave height, metres
		float4 Shore;
		// The water's mirror (WaterMirror), bound while this draw lies on its plane: the planar view in ReflectionTex, or a
		// cube in CubeMapTex in place of the game's reflection cubemap. x = 1 when bound; y = the cube's faces holding the
		// current view, a bit mask in D3D face order (+X, -X, +Y, -Y, +Z, -Z); z = mips to add to a 256-texel cubemap's
		// for the same blur; w = 1 when planar
		float4 Mirror;
		float4 MirrorOrigin;                // xyz = the draw's camera origin less the planar view's, game units; w = share of the target's rows the view filled
		row_major float4x4 MirrorViewProj;  // the planar view's view-projection, from its camera origin
	};

	/** True when the draw reads the water's mirror. */
	bool MirrorBound()
	{
		return Mirror.x > 0.5;
	}

	/** True when the mirror is the planar view in ReflectionTex; CubeMapTex then holds the game's reflection cubemap. */
	bool MirrorPlanar()
	{
		return Mirror.w > 0.5;
	}

	/**
	 * Where the planar mirror holds the reflection R of view ray V from the water at P, camera-relative, and how much of it.
	 * The mirrored camera sees P along the flat water's reflection of V, R0, so flat water reads it at P. A wave's R
	 * leaves that ray by R - R0, which for what lies kMirrorParallax away moves the point read by as much times that.
	 * @return 1 inside the mirror's view, fading to 0 at its edges and beyond
	 */
	float MirrorPlanarUv(float3 P, float3 V, float3 R, out float2 uv)
	{
		const float3 R0 = float3(V.xy, abs(V.z));
		const float4 clip = mul(MirrorViewProj, float4(P + MirrorOrigin.xyz + (R - R0) * kMirrorParallax, 1.0));
		// A point behind the mirrored camera is put off its view
		const float2 ndc = clip.w > 1e-3 ? clip.xy / clip.w : 2.0;
		// The view fills the target's top rows
		uv = (float2(0.5, -0.5) * ndc + 0.5) * float2(1.0, MirrorOrigin.w);
		const float2 edge = saturate((1.0 - abs(ndc)) / kMirrorEdgeFade);
		return edge.x * edge.y;
	}

	/** True when the mirror holds every face a sample along R reads. */
	bool MirrorHolds(float3 R)
	{
		const float3 a = abs(R);
		const float major = max(a.x, max(a.y, a.z));
		const bool3 read = a >= major * kMirrorEdge;
		uint needed = 0u;
		needed |= read.x ? (R.x >= 0.0 ? 1u : 2u) : 0u;
		needed |= read.y ? (R.y >= 0.0 ? 4u : 8u) : 0u;
		needed |= read.z ? (R.z >= 0.0 ? 16u : 32u) : 0u;
		return (needed & ~uint(Mirror.y)) == 0u;
	}

	/** The mirror's mip for a 256-texel cubemap's lod: its full resolution for a mirror-smooth surface, the same blur
	 * for a rough one. */
	float MirrorLod(float cubemapLod)
	{
		return cubemapLod + Mirror.z * saturate(cubemapLod);
	}

	// xy = slope, z = mean squared slope (its mips give the slope variance), w = foam
	Texture2DArray<float4> Slope : register(t112);
	// xy = horizontal displacement, z = height, w = Jacobian of the horizontal displacement; metres
	Texture2DArray<float4> WaveDisplacement : register(t113);
	// The flow simulation: xy = current, m/s; zw = slope of the water's rise above its level
	Texture2D<float4> ShallowSurface : register(t117);
	// The flow simulation: x = whitewater, y = its weight on the surface, z = its water level less ShallowLevelBase, metres
	Texture2D<float4> ShallowCover : register(t118);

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
		float2 slope;      // mean slope, metres per metre
		float variance;    // slope variance inside the footprint, summed over both axes
		float ripples;     // slope variance of the wind's ripples finer than the finest cascade, summed over both axes
		float foam;        // fraction covered by foam
		float height;      // height of this point of the surface above the mean water level, metres
		float waveHeight;  // significant wave height of this water's waves, metres
	};

	/**
	 * Sum of the cascades at a point on the water.
	 *
	 * Each cascade is read at the mip its footprint selects. The mips average the slope and the
	 * squared slope, so their difference is the variance of the slopes the pixel covers. The cascades
	 * are independent, so their variances add, for the slopes as for the wave heights. Each cascade's
	 * foam is weighted by FoamVariation, so the foam does not repeat with the tiles. Each cascade is
	 * weighted by the draw's water body's share of it (WaveSlope, WaveHeight), and by the share the shallows leave it.
	 * @param position Absolute world position, game units
	 * @param fineSlopeGain Scale on the finest cascade's slopes
	 * @param cascadeKeep Share of each cascade's waves the shallows leave, where the shore waves take over (ShoreWaves::CascadeKeep)
	 */
	Surface SampleSurface(float2 position, SamplerState samplerState, float mipBias, float fineSlopeGain, float3 cascadeKeep)
	{
		Surface surface = (Surface)0;
		float waveVariance = 0.0;
		[unroll] for (uint cascade = 0; cascade < kCascades; cascade++)
		{
			const float4 scale = CascadeScale[cascade];
			const float slopeWeight = WaveSlope[cascade] * NormalStrength * (cascade + 1 == kCascades ? fineSlopeGain : 1.0) * cascadeKeep[cascade];
			const float heightWeight = WaveHeight[cascade] * cascadeKeep[cascade];
			const float3 uv = float3(position * scale.x, cascade);
			const float4 texel = Slope.SampleBias(samplerState, uv, mipBias);
			const float height = WaveDisplacement.SampleBias(samplerState, uv, mipBias).z;
			surface.slope += texel.xy * slopeWeight;
			surface.variance += max(texel.z - dot(texel.xy, texel.xy), 0.0) * slopeWeight * slopeWeight;
			float foam = texel.w * heightWeight;
			[branch] if (foam > kMinVariedFoam)
				foam *= FoamVariation(uv.xy, cascade);
			surface.foam += foam;
			surface.height += height * heightWeight;
			waveVariance += scale.y * scale.y * WaveHeight[cascade] * WaveHeight[cascade];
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
	 * variance and does not flatten between them; slow currents, whose copies lie too close to differ, are not.
	 * Faster currents roughen the finest waves and the ripples finer still, as turbulence does.
	 *
	 * The ripples finer than the finest cascade, which no tile resolves, come as a slope variance alone (WaveSlope.w):
	 * capillary waves a centimetre or two long that the wind raises in seconds, which blur the water's reflections.
	 * @param positionWS Camera-relative world position, game units
	 * @param cameraPosition Absolute camera position, game units
	 * @param flowVelocity The current, game units per second; zero on still water
	 * @param flowClock FlowClock, seconds
	 * @param cascadeKeep Share of each cascade's waves the shallows leave (ShoreWaves::CascadeKeep)
	 */
	Surface GetSurface(float3 positionWS, float3 cameraPosition, float2 flowVelocity, float flowClock, SamplerState samplerState, float mipBias, float3 cascadeKeep)
	{
		const float2 position = positionWS.xy + cameraPosition.xy;
		Surface surface;
		float gain = 1.0;
		[branch] if (dot(flowVelocity, flowVelocity) < kStillSpeed * kStillSpeed)
		{
			surface = SampleSurface(position, samplerState, mipBias, gain, cascadeKeep);
		}
		else
		{
			const float phaseA = frac(flowClock / kFlowCycle);
			const float phaseB = frac(phaseA + 0.5);
			const float weightA = 1.0 - abs(2.0 * phaseA - 1.0);
			const float weightB = 1.0 - weightA;
			gain = 1.0 + saturate(length(flowVelocity) / kRapidsSpeed);
			const Surface copyA = SampleSurface(position - flowVelocity * ((phaseA - 0.5) * kFlowCycle), samplerState, mipBias, gain, cascadeKeep);
			const Surface copyB = SampleSurface(position - flowVelocity * ((phaseB - 0.5) * kFlowCycle), samplerState, mipBias, gain, cascadeKeep);
			const float decorrelation = saturate(length(flowVelocity) * 0.5 * kFlowCycle / kFlowDecorrelation);
			const float rescale = lerp(1.0, rsqrt(weightA * weightA + weightB * weightB), decorrelation);
			surface.slope = (copyA.slope * weightA + copyB.slope * weightB) * rescale;
			surface.variance = (copyA.variance * weightA * weightA + copyB.variance * weightB * weightB) * rescale * rescale;
			surface.foam = copyA.foam * weightA + copyB.foam * weightB;
			surface.height = (copyA.height * weightA + copyB.height * weightB) * rescale;
			surface.waveHeight = copyA.waveHeight;
		}
		const float rippleSlope = NormalStrength * gain;
		surface.ripples = WaveSlope.w * rippleSlope * rippleSlope;
		surface.foam = saturate(surface.foam);
		return surface;
	}

	/**
	 * Mean slope of the simulated waves over a square of the given width, each cascade read at the mip whose texels are
	 * that wide.
	 * @param position Absolute world position, game units
	 * @param width Side of the square, game units
	 * @param fineSlopeGain Scale on the finest cascade's slopes
	 * @param cascadeKeep Share of each cascade's waves the shallows leave (ShoreWaves::CascadeKeep)
	 */
	float2 SmoothedSlope(float2 position, float width, SamplerState samplerState, float fineSlopeGain, float3 cascadeKeep)
	{
		float2 slope = 0.0;
		[unroll] for (uint cascade = 0; cascade < kCascades; cascade++)
		{
			const float scale = CascadeScale[cascade].x;
			const float lod = log2(max(width * scale * kTextureSize, 1.0));
			const float weight = WaveSlope[cascade] * NormalStrength * (cascade + 1 == kCascades ? fineSlopeGain : 1.0) * cascadeKeep[cascade];
			slope += Slope.SampleLevel(samplerState, float3(position * scale, cascade), lod).xy * weight;
		}
		return slope;
	}

	/**
	 * Mean slope of the waves over a square, carried along by the current as GetSurface carries them.
	 * @param position Absolute world position, game units
	 * @param width Side of the square, game units
	 * @param flowVelocity Current, game units per second
	 * @param cascadeKeep Share of each cascade's waves the shallows leave (ShoreWaves::CascadeKeep)
	 */
	float2 GetSmoothedSlope(float2 position, float width, float2 flowVelocity, float flowClock, SamplerState samplerState, float3 cascadeKeep)
	{
		// One exit: fxc reports an early return from the branch as a possibly uninitialized result
		float2 slope;
		[branch] if (dot(flowVelocity, flowVelocity) < kStillSpeed * kStillSpeed)
		{
			slope = SmoothedSlope(position, width, samplerState, 1.0, cascadeKeep);
		}
		else
		{
			// Mirrors GetSurface
			const float phaseA = frac(flowClock / kFlowCycle);
			const float phaseB = frac(phaseA + 0.5);
			const float weightA = 1.0 - abs(2.0 * phaseA - 1.0);
			const float weightB = 1.0 - weightA;
			const float gain = 1.0 + saturate(length(flowVelocity) / kRapidsSpeed);
			const float2 slopeA = SmoothedSlope(position - flowVelocity * ((phaseA - 0.5) * kFlowCycle), width, samplerState, gain, cascadeKeep);
			const float2 slopeB = SmoothedSlope(position - flowVelocity * ((phaseB - 0.5) * kFlowCycle), width, samplerState, gain, cascadeKeep);
			const float decorrelation = saturate(length(flowVelocity) * 0.5 * kFlowCycle / kFlowDecorrelation);
			const float rescale = lerp(1.0, rsqrt(weightA * weightA + weightB * weightB), decorrelation);
			slope = (slopeA * weightA + slopeB * weightB) * rescale;
		}
		return slope;
	}

	/** The flow simulation's water at a point: its current, the slope of its rise above its level, and its whitewater. */
	struct ShallowFlow
	{
		float2 velocity;  // game units per second
		float2 slope;
		float foam;
		float weight;  // 0 outside the simulation's water, 1 where it replaces the river's own current
	};

	/**
	 * The flow simulation around the camera at a point on a water draw. Only a draw at the simulation's water level
	 * shows it, so another water plane above or below, such as a pool under a waterfall, keeps its own surface.
	 * @param positionWS Camera-relative world position, game units
	 * @param cameraPosition Absolute camera position, game units
	 */
	ShallowFlow GetShallowFlow(float3 positionWS, float3 cameraPosition, SamplerState samplerState)
	{
		ShallowFlow flow;
		flow.velocity = 0.0;
		flow.slope = 0.0;
		flow.foam = 0.0;
		flow.weight = 0.0;
		const float3 position = positionWS + cameraPosition;
		const float2 uv = (position.xy - ShallowWindow.xy) * ShallowWindow.z;
		[branch] if (ShallowWindow.w > 0.0 && all(uv > 0.0) && all(uv < 1.0))
		{
			const float4 cover = ShallowCover.SampleLevel(samplerState, uv, 0);
			const float levelGap = abs(position.z / kUnitsPerMetre - (ShallowLevelBase + cover.z));
			flow.weight = cover.y * saturate(2.0 - levelGap / kShallowLevelTolerance);
			[branch] if (flow.weight > 0.0)
			{
				const float4 surface = ShallowSurface.SampleLevel(samplerState, uv, 0);
				flow.velocity = surface.xy * kUnitsPerMetre;
				flow.slope = surface.zw;
				flow.foam = cover.x;
			}
		}
		return flow;
	}
}

#endif  // PHYSICAL_WATER_HLSLI
