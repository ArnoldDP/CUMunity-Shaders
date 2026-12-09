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

// Stirling series for ln Gamma(z), accurate to about 1e-4 for z >= 1
float LogGamma(float z)
{
	const float zi = rcp(z);
	const float zi2 = zi * zi;
	return (z - 0.5) * log(z) - z + 0.91893853 + zi * (1.0 / 12.0 - zi2 * (1.0 / 360.0 - zi2 / 1260.0));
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

// Hasselmann directional spreading Q(s) cos^2s(theta/2), widened toward the peak and
// narrowed by swell. Normalised so its integral over theta in [-pi, pi] is 1.
float DirectionalSpreading(float omega, float theta, SeaState state)
{
	const float ratio = omega / state.peakOmega;
	float s = ratio <= 1.0 ?
	              6.97 * pow(ratio, 4.06) :
	              9.77 * pow(ratio, -2.33 - 1.45 * (max(WindSpeed, 0.1) * state.peakOmega / kGravity - 1.17));
	s += 16.0 * tanh(state.peakOmega / omega) * Swell * Swell;
	const float logQ = (2.0 * s - 1.0) * 0.69314718 - 1.14472989 + 2.0 * LogGamma(s + 1.0) - LogGamma(2.0 * s + 1.0);
	const float c = abs(cos(0.5 * theta));
	return c > 0.0 ? exp(logQ + 2.0 * s * log(c)) : 0.0;
}

// Directional wavenumber spectrum E(k) = S(w) D(w, theta) (dw/dk) / k, m^4
float WaveSpectrum(float2 waveVector, uint cascade, SeaState state)
{
	const float k = length(waveVector);
	if (k <= 0.0 || k < Cascades[cascade].KMin || k >= Cascades[cascade].KMax)
		return 0.0;

	const float omega = Dispersion(k);
	const float th = tanh(min(k * Depth, 20.0));
	const float omegaSlope = kGravity * (th + k * Depth * (1.0 - th * th)) / (2.0 * omega);
	const float theta = atan2(waveVector.x * WindDirection.y - waveVector.y * WindDirection.x, dot(waveVector, WindDirection));

	return Jonswap(omega, state) * DepthAttenuation(omega) * DirectionalSpreading(omega, theta, state) * omegaSlope / k;
}

// Mode amplitude with mean |h0|^2 = E(k) dk^2 / 2: a mode and its mirror then carry
// E(k) dk^2 of surface variance between them
float2 InitialAmplitude(uint2 texel, uint cascade, SeaState state)
{
	if (any(WaveIndex(texel) == -kN / 2))
		return 0.0;
	const float deltaK = 2.0 * kPi / Cascades[cascade].Length;
	const float energy = WaveSpectrum(WaveVector(texel, cascade), cascade, state);
	return Gaussian(texel, cascade) * (0.5 * sqrt(energy) * deltaK * Amplitude);
}

[numthreads(8, 8, 1)] void main(uint3 id : SV_DispatchThreadID) {
	const uint2 texel = id.xy;
	const uint cascade = id.z;
	const SeaState state = GetSeaState();

	const float2 h0 = InitialAmplitude(texel, cascade, state);
	const float2 h0Mirror = InitialAmplitude((kN - texel) & (kN - 1), cascade, state);

	SpectrumOut[uint3(texel, cascade)] = float4(h0, h0Mirror.x, -h0Mirror.y);
}
