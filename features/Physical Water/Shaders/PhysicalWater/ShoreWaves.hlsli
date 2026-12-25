// Waves coming ashore, for the displacement and the shading of Physical Water.
//
// Out at sea the simulated cascades carry the waves. A wave starts to feel the bed once the water is shallower than
// about half its length: it slows, so its crest turns to run along the depth contours and the crests crowd together
// (refraction), and it carries its energy more slowly, so it grows taller (shoaling) until it is about 0.78 times as
// tall as the water is deep and breaks (McCowan 1894). The simulated cascades are periodic tiles that cannot do any of
// that, so in the shallows they give way to waves built from the travel times to the shore that ShoreWavesCS.hlsl
// solves over the terrain: their crests lie where the travel time matches the water body's wave clock, and they run
// down its gradient.
//
// Each wave is a finite-depth Gerstner wave (Fournier and Reeves 1986): every point of the rest surface moves on an
// orbit as tall as the wave and 1 / tanh(kh) times as wide, which sharpens the crest and flattens the trough as the
// water shallows. Approaching its breaking point the orbit tilts, so the crest leans shoreward over the trough ahead
// of it and the face steepens, and once broken the wave runs in as a bore no taller than the depth allows. Each wave
// has its own height, which varies along the shore, as in a real set.
//
// Where waves from two shores meet, as across a channel, a narrow lake or behind a bar, the travel time peaks along a
// ridge and the waves' direction turns about within a texel. The crests still meet there, but the orbits' sideways
// sway follows the direction averaged over most of a wavelength, so it dies away smoothly into the ridge instead of
// tearing the surface apart, and the wavelength comes from the depth rather than from the travel time's gradient.

#ifndef PHYSICAL_WATER_SHORE_WAVES_HLSLI
#define PHYSICAL_WATER_SHORE_WAVES_HLSLI

#include "PhysicalWater/PhysicalWater.hlsli"
#include "PhysicalWater/ShoreField.hlsli"

namespace ShoreWaves
{
	static const float kBreakingRatio = 0.78;      // wave height over water depth at which a wave breaks (McCowan 1894)
	static const float kBreakingOnset = 0.3;       // share of its breaking depth a wave runs in before it has broken through
	static const float kSetMin = 0.45;             // height of the smallest wave of a set, relative to the sea's significant wave height ...
	static const float kSetMax = 1.35;             // ... and of the tallest
	static const float kSetSize = 20.0;            // metres along the shore over which a wave keeps its height
	static const float kSetBlend = 0.25;           // share of the period around each trough over which one wave's height gives way to the next
	static const float kBend = 0.5;                // waves by which the bed's unevenness lets the crests lead or lag along the shore
	static const float kBendSize = 30.0;           // metres over which the crests' lead or lag changes
	static const float kWaveIndexPeriod = 4096.0;  // Mirrors PhysicalWater::kShorePhaseLoop: waves after which the clock and the wave heights repeat
	static const uint kSeed = 0x6A09E667u;
	// Depth, in deep-water wavelengths, below which waves start to feel the bed and the shore waves take over from the
	// cascades, and where they have taken over completely
	static const float kFeelDepth = 0.5;
	static const float kShallowDepth = 0.12;
	static const float kMaxShoaling = 3.0;  // largest growth of a wave in the shallows before it breaks
	static const float kMaxLean = 0.55;     // tilt of the orbit of a breaking wave, as the share of a wavelength / 2 pi its crest leads by
	static const float kLeanOnset = 0.6;    // share of its breaking height a wave reaches before it starts to lean
	static const float kMinStretch = 0.12;  // least the waves may compress the surface, so its faces never fold over
	// Share of a wavelength either side over which the orbits' sideways direction is averaged. From about half a
	// wavelength up, the sway's turn where two fronts meet compresses the surface no more than one wave alone may.
	static const float kSwayReach = 0.75;
	static const float kMaxReachTexels = 12.0;  // widest the sway's direction is averaged, texels; the window's edge keeps this margin
	static const float kEdgeTexels = 16.0;      // texels inside that margin over which the shore waves fade out
	static const float kLevelTolerance = 0.5;   // metres a water draw may lie from the field's water level and still take its waves
	static const float kMinWaveHeight = 0.05;   // significant wave height, metres, below which water forms no shore waves
	static const float kFarTime = 1.0e5;        // travel time, seconds, past which no shore has reached a texel yet

	/** The shore field and a water body's wave clock, as one water draw reads them. */
	struct Body
	{
		float phase;           // waves that have come ashore, looping after kWaveIndexPeriod
		float period;          // seconds between waves
		float breakingHeight;  // significant wave height that decides where waves break, metres
	};

	Body MakeBody(float4 shore)
	{
		Body body;
		body.phase = shore.x;
		body.period = max(shore.y, 0.1);
		body.breakingHeight = shore.z;
		return body;
	}

	struct Wave
	{
		float weight;      // how fully the field covers this point: 0 outside it, on another water level, or on unsampled ground
		float depth;       // depth of the bed below the water level, metres
		float phase;       // waves: whole at a crest, rising seaward and with time
		float2 seaward;    // unit direction away from the shore; the waves run the other way
		float wavelength;  // metres
		float share;       // share of the waves the shore waves carry here: 0 where the water is too deep to feel the bed
		float3 offset;     // displacement of the rest point, metres: xy across, z up
		float2 slope;      // slope of the displaced surface
		float elevation;   // height of the displaced point above the water level, metres
	};

	/** A wave's height relative to the sea's significant wave height, the same for the whole wave as it comes ashore. */
	float SetHeight(float2 positionMetres, float index)
	{
		const uint wave = (uint)index % (uint)kWaveIndexPeriod;
		return lerp(kSetMin, kSetMax, PhysicalWater::ValueNoise(positionMetres / kSetSize, kSeed + 1 + wave));
	}

	/**
	 * How much a wave grows from deep water to this depth, as it carries its energy more slowly: the root of the ratio
	 * of the group velocities, which reaches Green's law, h^(-1/4), in shallow water (linear theory).
	 */
	float Shoaling(float depth, float period)
	{
		const float kh = min(ShoreField::RelativeDepth(depth, period), 10.0);
		const float n = 0.5 * (1.0 + 2.0 * kh / sinh(2.0 * kh));
		const float speedRatio = ShoreField::PhaseSpeed(depth, period) * ShoreField::kTwoPi / (ShoreField::kGravity * period);
		return min(rsqrt(max(2.0 * n * speedRatio, 1e-4)), kMaxShoaling);
	}

	/** How far a wave this tall before breaking has broken at this depth: 0 until it is taller than 0.78 of the depth, 1 once broken through. */
	float Broken(float unbrokenHeight, float depth)
	{
		return saturate((1.0 - kBreakingRatio * max(depth, 0.0) / max(unbrokenHeight, 1e-3)) / kBreakingOnset);
	}

	/** Share of the waves the shore waves carry at this depth: none where it is too deep for waves this long to feel the bed. */
	float ShoreShare(float depth, float wavelength)
	{
		return 1.0 - smoothstep(kShallowDepth, kFeelDepth, max(depth, 0.0) / max(wavelength, 1e-3));
	}

	/**
	 * Share of each cascade's waves the shallows leave where the field covers the water, by the root of the share the
	 * shore waves take, so the two together keep the waves' variance. A cascade's waves feel the bed at their own
	 * length: the body's peak wavelength in the longest cascade, and at most a quarter of its tile in the others.
	 * Callers weigh it by the wave's weight against what they use where the field does not reach.
	 */
	float3 CascadeKeep(Wave wave, Body body)
	{
		const float peak = ShoreField::DeepWavelength(body.period);
		float3 keep = 1.0;
		[unroll] for (uint cascade = 0; cascade < PhysicalWater::kCascades; cascade++)
		{
			const float tile = 1.0 / (PhysicalWater::CascadeScale[cascade].x * PhysicalWater::kUnitsPerMetre);
			const float wavelength = cascade == 0 ? peak : min(peak, 0.25 * tile);
			keep[cascade] = sqrt(1.0 - ShoreShare(wave.depth, wavelength));
		}
		return keep;
	}

	/** True where a field sample is water of this level that a shore has reached. */
	bool OpenWater(float4 sample, float level)
	{
		return sample.x < kFarTime && sample.y > 0.0 && sample.w > 0.5 && abs(sample.z - level) <= kLevelTolerance;
	}

	/**
	 * Mean rate of change of the travel time along one axis over @p reach metres either side of a point, from the sides
	 * that are open water of its level.
	 */
	float SpanGradient(float4 ahead, float4 behind, float centre, float level, float reach)
	{
		const bool aheadOpen = OpenWater(ahead, level);
		const bool behindOpen = OpenWater(behind, level);
		if (aheadOpen && behindOpen)
			return (ahead.x - behind.x) / (2.0 * reach);
		if (aheadOpen)
			return (ahead.x - centre) / reach;
		if (behindOpen)
			return (centre - behind.x) / reach;
		return 0.0;
	}

	/**
	 * The shore waves at a rest point of a water draw.
	 * @param field The shore field (ShoreWavesCS.hlsl's RELAX output)
	 * @param fieldSampler A linear sampler that wraps
	 * @param position Absolute rest position, game units
	 * @param levelMetres The draw's water level, metres
	 * @param body The draw's water body
	 */
	Wave Evaluate(Texture2D<float4> field, SamplerState fieldSampler, float2 position, float levelMetres, Body body)
	{
		Wave wave = (Wave)0;
		wave.depth = 1.0e3;
		wave.wavelength = ShoreField::DeepWavelength(body.period);

		const float4 window = PhysicalWater::ShoreWindow;
		const float2 texel = position / ShoreField::kTexelUnits;
		const float2 inside = texel - 0.5 - window.xy;
		const float fromEdge = min(min(inside.x, inside.y), min(ShoreField::kSize - 1 - inside.x, ShoreField::kSize - 1 - inside.y));
		const float edge = saturate((fromEdge - kMaxReachTexels) / kEdgeTexels);
		[branch] if (window.w > 0.0 && edge > 0.0)
		{
			const float2 uv = texel / ShoreField::kSize;
			const float4 here = field.SampleLevel(fieldSampler, uv, 0);
			const float texelUv = 1.0 / ShoreField::kSize;
			const float east = field.SampleLevel(fieldSampler, uv + float2(texelUv, 0.0), 0).x;
			const float west = field.SampleLevel(fieldSampler, uv - float2(texelUv, 0.0), 0).x;
			const float north = field.SampleLevel(fieldSampler, uv + float2(0.0, texelUv), 0).x;
			const float south = field.SampleLevel(fieldSampler, uv - float2(0.0, texelUv), 0).x;
			const float latest = max(max(here.x, max(east, west)), max(north, south));
			const float levelMatch = saturate(2.0 - abs(levelMetres - here.z) / kLevelTolerance);
			wave.weight = latest < kFarTime ? saturate(edge * here.w * levelMatch) : 0.0;
			[branch] if (wave.weight > 0.0)
			{
				wave.depth = here.y;

				// Seconds per metre toward the open water. Its length is the inverse of the waves' speed where one front
				// passes, but falls to nothing where two meet, so the wavelength comes from the speed at this depth.
				const float2 gradient = float2(east - west, north - south) / (2.0 * ShoreField::kTexelMetres);
				const float gradientLength = length(gradient);
				const float slowness = 1.0 / ShoreField::PhaseSpeed(wave.depth, window.z > 0.0 ? window.z : body.period);
				const float deepWavelength = ShoreField::DeepWavelength(body.period);
				wave.seaward = gradientLength > 1e-6 ? gradient / gradientLength : 0.0;
				wave.wavelength = min(body.period / slowness, deepWavelength);
				wave.share = ShoreShare(wave.depth, deepWavelength);

				const float2 positionMetres = position / PhysicalWater::kUnitsPerMetre;
				wave.phase = body.phase + here.x / body.period + kBend * PhysicalWater::ValueNoise(positionMetres / kBendSize, kSeed);
				[branch] if (body.breakingHeight >= kMinWaveHeight && wave.share > 0.0)
				{
					// This wave's height, giving way to its neighbours' at the troughs on either side
					const float index = floor(wave.phase + 0.5);
					const float alongWave = frac(wave.phase + 0.5);
					const float own = SetHeight(positionMetres, index);
					// Only the wave past the nearer trough shows, and only near that trough
					const bool nearAhead = alongWave < 0.5;
					const float neighbourShare = 0.5 * (1.0 - smoothstep(0.0, kSetBlend, min(alongWave, 1.0 - alongWave)));
					float set = own;
					[branch] if (neighbourShare > 0.0)
						set += neighbourShare * (SetHeight(positionMetres, max(nearAhead ? index - 1.0 : index + 1.0, 0.0)) - own);

					const float unbroken = body.breakingHeight * set * Shoaling(wave.depth, body.period);
					const float height = min(unbroken, kBreakingRatio * max(wave.depth, 0.0));
					const float breaking = Broken(unbroken, wave.depth);
					const float amplitude = 0.5 * height * sqrt(wave.share);

					// Orbits as wide as the depth allows, tilting forward as the wave nears its breaking height
					const float k = ShoreField::kTwoPi / wave.wavelength;
					const float pinch = amplitude * k / max(tanh(k * max(wave.depth, ShoreField::kMinDepth)), 1e-3);
					const float lean = kMaxLean * max(smoothstep(kLeanOnset, 1.0, unbroken / max(kBreakingRatio * wave.depth, 1e-3)), breaking);
					const float tilt = sqrt(pinch * pinch + lean * lean);
					const float limit = tilt > 1.0 - kMinStretch ? (1.0 - kMinStretch) / tilt : 1.0;

					// The direction the orbits sway in: the travel time's mean gradient over kSwayReach wavelengths
					// either side, as a share of its full length. It is the seaward direction where one front passes and
					// shrinks to nothing across a ridge where two meet. Shaped by c (3 - c^2) / 2, it reaches full
					// strength without a kink.
					const float reach = min(kSwayReach * wave.wavelength, kMaxReachTexels * ShoreField::kTexelMetres);
					const float reachUv = reach / (ShoreField::kTexelMetres * ShoreField::kSize);
					const float4 eastFar = field.SampleLevel(fieldSampler, uv + float2(reachUv, 0.0), 0);
					const float4 westFar = field.SampleLevel(fieldSampler, uv - float2(reachUv, 0.0), 0);
					const float4 northFar = field.SampleLevel(fieldSampler, uv + float2(0.0, reachUv), 0);
					const float4 southFar = field.SampleLevel(fieldSampler, uv - float2(0.0, reachUv), 0);
					float2 sway = float2(SpanGradient(eastFar, westFar, here.x, here.z, reach), SpanGradient(northFar, southFar, here.x, here.z, reach)) / slowness;
					sway /= max(length(sway), 1.0);
					const float coherence = length(sway);
					sway *= 1.5 - 0.5 * coherence * coherence;

					// The phase rises along the travel time's own gradient, no steeper than the waves' speed allows, and
					// levels off across a ridge where fronts meet
					const float2 phaseGradient = gradient * min(slowness / max(gradientLength, 1e-6), 1.0);

					float sine, cosine;
					sincos(ShoreField::kTwoPi * wave.phase, sine, cosine);
					const float across = -(pinch * sine + lean * cosine) * limit / k;
					const float stretch = 1.0 - length(sway) * (pinch * cosine - lean * sine) * limit;
					wave.elevation = amplitude * cosine * wave.weight;
					wave.offset = float3(sway * across, amplitude * cosine) * wave.weight;
					wave.slope = phaseGradient * (-amplitude * ShoreField::kTwoPi * sine / (body.period * stretch)) * wave.weight;
				}
			}
		}
		return wave;
	}

	/** Shore waves at a rest point of a water draw: none where the field is off, as in interiors. */
	Wave Evaluate(Texture2D<float4> field, SamplerState fieldSampler, float3 positionWS, float3 cameraPosition, Body body)
	{
		const float3 position = positionWS + cameraPosition;
		return Evaluate(field, fieldSampler, position.xy, position.z / PhysicalWater::kUnitsPerMetre, body);
	}
}

#endif  // PHYSICAL_WATER_SHORE_WAVES_HLSLI
