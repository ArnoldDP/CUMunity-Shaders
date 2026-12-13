// Builds the initial wave amplitudes h0(k) of every cascade from the directional
// wave spectrum. Output texel: xy = h0(k), zw = conj(h0(-k)), so the time step can
// form the Hermitian sum h0(k) e^{iwt} + conj(h0(-k)) e^{-iwt} from one load.

#include "PhysicalWater/Simulation.hlsli"

RWTexture2DArray<float4> SpectrumOut : register(u0);

uint3 Pcg3d(uint3 v)
{
	v = v * 1664525u + 1013904223u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	v ^= v >> 16u;
	v.x += v.y * v.z;
	v.y += v.z * v.x;
	v.z += v.x * v.y;
	return v;
}

// Standard complex Gaussian (unit variance per component), fixed per texel and cascade
float2 Gaussian(uint2 texel, uint cascade)
{
	const uint3 h = Pcg3d(uint3(texel, cascade + 0x9E37u));
	const float u1 = (float(h.x >> 8) + 1.0) / 16777216.0;
	const float u2 = float(h.y >> 8) / 16777216.0;
	float s, c;
	sincos(2.0 * kPi * u2, s, c);
	return sqrt(-2.0 * log(u1)) * float2(c, s);
}

struct SeaState
{
	float alpha;      // JONSWAP energy scale
	float peakOmega;  // rad/s
};

SeaState GetSeaState()
{
	const float u = max(WindSpeed, 0.1);
	const float fetch = max(Fetch, 1.0);
	SeaState state;
	state.alpha = 0.076 * pow(u * u / (fetch * kGravity), 0.22);
	// Fetch-limited peak, never below the fully developed (Pierson-Moskowitz) peak
	state.peakOmega = max(22.0 * pow(kGravity * kGravity / (u * fetch), 1.0 / 3.0), 0.855 * kGravity / u);
	return state;
}

// JONSWAP frequency spectrum S(w), m^2 s
float Jonswap(float omega, SeaState state)
{
	const float sigma = omega <= state.peakOmega ? 0.07 : 0.09;
	const float offset = omega - state.peakOmega;
	const float r = exp(-offset * offset / (2.0 * sigma * sigma * state.peakOmega * state.peakOmega));
	const float ratio = state.peakOmega / omega;
	const float ratio2 = ratio * ratio;
	const float omega2 = omega * omega;
	return state.alpha * kGravity * kGravity / (omega2 * omega2 * omega) * exp(-1.25 * ratio2 * ratio2) * pow(max(PeakSharpening, 1.0), r);
}

// Kitaigorodskii depth attenuation (TMA spectrum)
float DepthAttenuation(float omega)
{
	const float omegaH = omega * sqrt(Depth / kGravity);
	if (omegaH <= 1.0)
		return 0.5 * omegaH * omegaH;
	if (omegaH < 2.0) {
		const float t = 2.0 - omegaH;
		return 1.0 - 0.5 * t * t;
	}
	return 1.0;
}

// Directional spreading of the waves of one frequency (Horvath 2015): Donelan-Banner sech^2(beta theta), times
// |cos(theta / 2)|^2s with s = 16 tanh(wp / w) swell^2, which lines the waves up with the wind as swell rises.
// Donelan, Hamilton and Hui (1985) measured beta from 0.56 to 1.6 times the peak frequency, and Banner (1990)
// above it; the spread is narrowest just below the peak and widens with frequency on either side.
struct Spreading
{
	float beta;      // sharpness of the sech^2 lobe around the wind direction
	float swellPow;  // power 2s of the swell factor |cos(theta / 2)|
	float scale;     // reciprocal of the shape's integral over theta in [-pi, pi]
};

static const uint kSpreadingSteps = 16;  // midpoint steps of the normalising integral; within 0.1% for every sea state

// Unnormalised spreading at angle theta from the wind
float SpreadingShape(Spreading spreading, float theta)
{
	const float sech = rcp(cosh(spreading.beta * theta));
	const float c = abs(cos(0.5 * theta));
	return sech * sech * (c > 0.0 ? exp(spreading.swellPow * log(c)) : float(spreading.swellPow <= 0.0));
}

Spreading GetSpreading(float omega, SeaState state)
{
	const float ratio = omega / state.peakOmega;
	Spreading spreading;
	spreading.beta = ratio < 0.95 ? 2.61 * pow(ratio, 1.3) :
	                 ratio < 1.6  ? 2.28 * pow(ratio, -1.3) :
	                                pow(10.0, -0.4 + 0.8393 * pow(ratio, -1.134));
	spreading.swellPow = 32.0 * tanh(rcp(ratio)) * Swell * Swell;

	// The shape is even in theta, so integrate over [0, pi] and double
	float integral = 0.0;
	[unroll] for (uint i = 0; i < kSpreadingSteps; i++)
		integral += SpreadingShape(spreading, (float(i) + 0.5) * (kPi / kSpreadingSteps));
	spreading.scale = float(kSpreadingSteps) / (2.0 * kPi * integral);
	return spreading;
}

// Directional wavenumber spectrum E(k) = S(w) D(w, theta) (dw/dk) / k, m^4, of the mode at texel (x) and of its
// mirror -k (y). Both share w and its spreading, and the mirror lies pi - |theta| from the wind.
float2 WaveSpectrum(uint2 texel, uint cascade)
{
	if (any(WaveIndex(texel) == -kN / 2))
		return 0.0;
	const float2 waveVector = WaveVector(texel, cascade);
	const float k = length(waveVector);
	if (k <= 0.0 || k < Cascades[cascade].KMin || k >= Cascades[cascade].KMax)
		return 0.0;

	const SeaState state = GetSeaState();
	const float omega = Dispersion(k);
	const float spectrum = Jonswap(omega, state) * DepthAttenuation(omega) * GroupVelocity(k, omega) / k;
	const Spreading spreading = GetSpreading(omega, state);
	const float theta = abs(atan2(waveVector.x * WindDirection.y - waveVector.y * WindDirection.x, dot(waveVector, WindDirection)));

	return spectrum * spreading.scale * float2(SpreadingShape(spreading, theta), SpreadingShape(spreading, kPi - theta));
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
	const uint2 texel = id.xy;
	const uint cascade = id.z;

	// Mode amplitudes with mean |h0|^2 = E(k) dk^2 / 2: a mode and its mirror then carry
	// E(k) dk^2 of surface variance between them
	const float2 energy = WaveSpectrum(texel, cascade);
	const float scale = 0.5 * (2.0 * kPi / Cascades[cascade].Length) * Amplitude;
	const float2 h0 = Gaussian(texel, cascade) * (scale * sqrt(energy.x));
	const float2 h0Mirror = Gaussian((kN - texel) & (kN - 1), cascade) * (scale * sqrt(energy.y));

	SpectrumOut[uint3(texel, cascade)] = float4(h0, h0Mirror.x, -h0Mirror.y);
}
