// rgb9e5 radiance packing shared by the interior voxel layer

#ifndef RC_INTERIOR_HLSLI
#define RC_INTERIOR_HLSLI

uint PackRadiance(float3 rgb)
{
	rgb = clamp(rgb, 0.0, 65408.0);
	const float peak = max(rgb.r, max(rgb.g, rgb.b));
	float exponent = max(-16.0, floor(log2(max(peak, 1e-20)))) + 1.0;
	float scale = exp2(9.0 - exponent);
	if (round(peak * scale) >= 512.0) {
		exponent += 1.0;
		scale *= 0.5;
	}
	const uint3 mantissa = (uint3)round(rgb * scale);
	return mantissa.r | (mantissa.g << 9) | (mantissa.b << 18) | (((uint)(exponent + 15.0)) << 27);
}

float3 UnpackRadiance(uint packed)
{
	const float3 mantissa = float3(packed & 511u, (packed >> 9) & 511u, (packed >> 18) & 511u);
	return mantissa * exp2((float)(packed >> 27) - 24.0);
}

#endif
