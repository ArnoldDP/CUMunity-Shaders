#ifndef BLUE_NOISE_HLSLI
#define BLUE_NOISE_HLSLI

#include "Common/Random.hlsli"

#ifndef BLUE_NOISE_REGISTER
#	error "Define BLUE_NOISE_REGISTER as the slot State::GetBlueNoiseSRV() is bound to"
#endif

namespace BlueNoise
{
	Texture2DArray<unorm float> Noise : register(BLUE_NOISE_REGISTER);

	static const uint kTileSize = 64;
	static const uint kSlices = 32;

	/** @brief Spatiotemporal blue noise in (0, 1); values of different dimensions are independent of each other. */
	float Sample(uint2 pixel, uint frame, uint dimension = 0)
	{
		const uint2 offset = uint2(Random::R2Sequence(float(dimension)) * kTileSize);
		return Noise[uint3((pixel + offset) % kTileSize, frame % kSlices)] * (255.0 / 256.0) + 0.5 / 256.0;
	}
}

#endif
