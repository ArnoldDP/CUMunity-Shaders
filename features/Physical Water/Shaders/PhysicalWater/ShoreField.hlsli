// The grid the shore waves' travel times are solved on (ShoreWavesCS.hlsl), shared with the shaders that read it.
//
// The grid follows the camera. It is stored toroidally: the texel at world texel w (w = floor(position / kTexelUnits))
// lives at w mod kSize, so the window moves without its contents being copied and a wrapping sampler reads any
// position inside it at uv = position / (kTexelUnits * kSize). Each texel holds the bed at its centre.

#ifndef PHYSICAL_WATER_SHORE_FIELD_HLSLI
#define PHYSICAL_WATER_SHORE_FIELD_HLSLI

namespace ShoreField
{
	static const uint kSize = 256;                   // Mirrors ShoreWaves::kSize: texels along each side of the window
	static const float kTexelUnits = 128.0;          // Mirrors ShoreWaves::kTexelUnits: the terrain's vertex spacing
	static const float kTexelMetres = 128.0 / 70.0;  // the same, metres
	static const float kNoLevel = -1.0e6;            // Mirrors ShoreWaves::kNoLevel: no water at a texel
	static const float kUnknownLand = -1.0e7;        // Mirrors ShoreWaves::kUnknownLand: a texel not sampled yet
	static const float kGravity = 9.81;
	static const float kTwoPi = 6.2831853;
	static const float kMinDepth = 0.05;  // metres; shallower water is taken this deep, so a wave's speed never reaches zero

	/** Length of a wave of this period in deep water, metres. */
	float DeepWavelength(float period)
	{
		return kGravity * period * period / kTwoPi;
	}

	/**
	 * kh of a wave of this period at this depth, from the linear dispersion relation w^2 = g k tanh(kh), by Eckart's
	 * approximation kh = k0 h / sqrt(tanh(k0 h)) (Eckart 1952), within a few percent everywhere.
	 * @param depth Metres
	 * @param period Seconds
	 */
	float RelativeDepth(float depth, float period)
	{
		const float k0h = kTwoPi * max(depth, kMinDepth) / DeepWavelength(period);
		return k0h / sqrt(tanh(min(k0h, 20.0)));
	}

	/** Phase speed of a wave of this period at this depth, metres per second: sqrt(g h) in shallow water, g T / 2 pi in deep water. */
	float PhaseSpeed(float depth, float period)
	{
		return kTwoPi * max(depth, kMinDepth) / (period * RelativeDepth(depth, period));
	}
}

#endif  // PHYSICAL_WATER_SHORE_FIELD_HLSLI
