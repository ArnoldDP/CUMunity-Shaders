// Shared definitions for the Physical Water wave simulation compute passes.
//
// The sea surface is a sum of linear waves whose amplitudes follow an empirical
// directional spectrum (Tessendorf, "Simulating Ocean Water", 2001; Horvath,
// "Empirical Directional Wave Spectra for Computer Graphics", 2015). Each cascade
// is a periodic tile of side Length metres resolved on a kN x kN grid, and covers
// only the wavenumbers in [KMin, KMax) so that cascades add up without counting
// a wave twice.
//
// Spectrum texels are stored in FFT order: texel n holds wavenumber index
// m = n for n < kN/2 and m = n - kN otherwise, so the inverse DFT needs no shift.

#ifndef PHYSICAL_WATER_SIMULATION_HLSLI
#define PHYSICAL_WATER_SIMULATION_HLSLI

#define kN 256
#define kLog2N 8
#define kCascades 3

static const float kPi = 3.14159265;
static const float kGravity = 9.81;
static const float kSurfaceTension = 7.4e-5;  // surface tension over density of clean water near 10 degrees C, m^3/s^2

struct CascadeParams
{
	float Length;  // tile side, metres
	float KMin;    // lowest wavenumber this cascade carries, rad/m
	float KMax;    // first wavenumber left to the next cascade, rad/m
	float Pad;
};

cbuffer SimulationCB : register(b0)
{
	CascadeParams Cascades[kCascades];
	float WindSpeed;       // m/s at 10 m above the surface
	float Fetch;           // m of open water upwind
	float Depth;           // m, for the TMA shallow-water attenuation
	float Swell;           // 0..1, narrows the directional spread
	float2 WindDirection;  // unit vector in world xy that the waves travel along
	float PeakSharpening;  // JONSWAP gamma
	float Amplitude;       // multiplier on wave height
	float Time;            // seconds, wrapped to LoopPeriod
	float LoopPeriod;      // seconds; frequencies are quantised to repeat exactly over it
	float Choppiness;      // horizontal displacement scale (Tessendorf lambda)
	float FoamBias;        // Jacobian below which foam is generated
	float FoamDecay;       // per-frame foam multiplier
	float FoamGain;        // foam added per unit of Jacobian below FoamBias
	uint DebugCascade;
	uint DebugMode;
	float DebugScale;  // height debug view: metres mapped to full brightness
	float3 Pad0;
};

float2 ComplexMul(float2 a, float2 b)
{
	return float2(a.x * b.x - a.y * b.y, a.x * b.y + a.y * b.x);
}

// i * z
float2 ComplexMulI(float2 z)
{
	return float2(-z.y, z.x);
}

// Signed wavenumber index of a spectrum texel, in [-kN/2, kN/2)
int2 WaveIndex(uint2 texel)
{
	return int2(texel) - int2(texel >= kN / 2) * kN;
}

float2 WaveVector(uint2 texel, uint cascade)
{
	return float2(WaveIndex(texel)) * (2.0 * kPi / Cascades[cascade].Length);
}

// Finite-depth dispersion relation of gravity-capillary waves: omega^2 = (g k + T k^3) tanh(k h), with T the surface
// tension over the density. Surface tension speeds up waves shorter than about 10 cm and rules those under 1.7 cm.
float Dispersion(float k)
{
	return sqrt((kGravity + kSurfaceTension * k * k) * k * tanh(min(k * Depth, 20.0)));
}

// Group velocity d(omega)/dk of the waves of wavenumber k, whose angular frequency is omega = Dispersion(k)
float GroupVelocity(float k, float omega)
{
	const float th = tanh(min(k * Depth, 20.0));
	const float restoring = kGravity + kSurfaceTension * k * k;
	return ((restoring + 2.0 * kSurfaceTension * k * k) * th + restoring * k * Depth * (1.0 - th * th)) / (2.0 * omega);
}

// Angular frequency rounded down to a multiple of 2 pi / LoopPeriod, so every wave
// completes a whole number of cycles over the loop and the wrapped time never jumps.
float QuantisedCycles(float k)
{
	const float baseFrequency = 2.0 * kPi / LoopPeriod;
	return floor(Dispersion(k) / baseFrequency);
}

#endif  // PHYSICAL_WATER_SIMULATION_HLSLI
