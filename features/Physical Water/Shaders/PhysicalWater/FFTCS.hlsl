// Two-pass inverse 2D FFT of the evolving wave spectrum, one thread group per line.
//
// ROWS: advances every mode to the current time, forms the eight spectra below and
// transforms each row along x.
// COLUMNS: transforms each column along y, then writes the surface maps and foam.
//
// Each spectrum below is Hermitian, so its inverse transform is real, and two of them
// share one complex transform as F_a + i F_b -> a + i b:
//   AB.xy = Dx  + i Dy    horizontal displacement, i (k/|k|) h
//   AB.zw = H   + i Sx    height h, and its x slope  i kx h
//   CD.xy = Sy  + i Dxx   y slope i ky h, and d(Dx)/dx = -kx^2/|k| h
//   CD.zw = Dyy + i Dxy   d(Dy)/dy = -ky^2/|k| h, and d(Dx)/dy = -kx ky/|k| h
//
// The surface is h(x) = sum of h(k) e^{ik.x}, so D = i (k/|k|) h moves every point toward
// the nearest crest, as the water of a Gerstner wave moves: x + lambda D with lambda > 0
// sharpens the crests and flattens the troughs (Tessendorf 2001, section 4.6).
//
// The transform is a radix-2 Stockham autosort in groupshared memory: natural order
// in and out, kN/2 butterflies per stage, one butterfly per thread.

#include "PhysicalWater/Simulation.hlsli"

#if defined(ROWS)
Texture2DArray<float4> Spectrum : register(t0);
RWTexture2DArray<float4> OutAB : register(u0);
RWTexture2DArray<float4> OutCD : register(u1);
#else
Texture2DArray<float4> InAB : register(t0);
Texture2DArray<float4> InCD : register(t1);
RWTexture2DArray<float4> Displacement : register(u0);
RWTexture2DArray<float4> Slope : register(u1);
RWTexture2DArray<float> Foam : register(u2);
#endif

groupshared float4 sharedAB[2][kN];
groupshared float4 sharedCD[2][kN];

#if defined(ROWS)
void LoadSpectrum(uint2 texel, uint cascade)
{
	const float4 h0 = Spectrum.Load(int4(texel, cascade, 0));
	const float2 waveVector = WaveVector(texel, cascade);
	const float k = length(waveVector);

	float2 rotation;
	sincos(2.0 * kPi * frac(QuantisedCycles(k) * Time / LoopPeriod), rotation.y, rotation.x);
	const float2 h = ComplexMul(h0.xy, rotation) + ComplexMul(h0.zw, float2(rotation.x, -rotation.y));

	const float2 direction = k > 0.0 ? waveVector / k : 0.0;
	const float2 displacement = ComplexMulI(h * direction.x) - h * direction.y;
	const float2 heightSlopeX = h * (1.0 - waveVector.x);
	const float2 slopeYDxx = ComplexMulI(h * (waveVector.y - waveVector.x * direction.x));
	const float2 dyyDxy = -(h * (waveVector.y * direction.y) + ComplexMulI(h * (waveVector.x * direction.y)));

	sharedAB[0][texel.x] = float4(displacement, heightSlopeX);
	sharedCD[0][texel.x] = float4(slopeYDxx, dyyDxy);
}
#endif

// Runs the kLog2N butterfly stages; the result ends in sharedAB/CD[kLog2N & 1]
void InverseFFT(uint thread)
{
	// A loop rather than unrolled stages, which take fxc about seven times as long to compile
	[loop] for (uint stage = 0; stage < kLog2N; stage++)
	{
		GroupMemoryBarrierWithGroupSync();

		const uint src = stage & 1;
		const uint dst = src ^ 1;
		const uint span = 1u << stage;
		const uint index = thread & (span - 1);

		float2 twiddle;
		sincos(kPi * float(index) / float(span), twiddle.y, twiddle.x);

		const float4 ab0 = sharedAB[src][thread];
		const float4 cd0 = sharedCD[src][thread];
		float4 ab1 = sharedAB[src][thread + kN / 2];
		float4 cd1 = sharedCD[src][thread + kN / 2];
		ab1 = float4(ComplexMul(ab1.xy, twiddle), ComplexMul(ab1.zw, twiddle));
		cd1 = float4(ComplexMul(cd1.xy, twiddle), ComplexMul(cd1.zw, twiddle));

		const uint output = ((thread - index) << 1) + index;
		sharedAB[dst][output] = ab0 + ab1;
		sharedAB[dst][output + span] = ab0 - ab1;
		sharedCD[dst][output] = cd0 + cd1;
		sharedCD[dst][output + span] = cd0 - cd1;
	}
	GroupMemoryBarrierWithGroupSync();
}

static const uint kResult = kLog2N & 1;

#if !defined(ROWS)
void WriteSurface(uint2 texel, uint cascade, float4 ab, float4 cd)
{
	const float height = ab.z;
	const float2 slope = float2(ab.w, cd.x);

	// Tangents of the displaced surface (x + lambda D, H) give its exact slope
	const float jxx = 1.0 + Choppiness * cd.y;
	const float jyy = 1.0 + Choppiness * cd.z;
	const float jxy = Choppiness * cd.w;
	const float jacobian = jxx * jyy - jxy * jxy;
	const float2 displacedSlope = float2(slope.x * jyy - slope.y * jxy, slope.y * jxx - slope.x * jxy) / max(jacobian, 0.2);

	// Foam forms where the surface folds or nearly folds (small Jacobian) and fades over time
	const uint3 index = uint3(texel, cascade);
	const float foam = saturate(Foam[index] * FoamDecay + saturate(FoamBias - jacobian) * FoamGain);
	Foam[index] = foam;

	Displacement[index] = float4(Choppiness * ab.xy, height, jacobian);
	Slope[index] = float4(displacedSlope, dot(displacedSlope, displacedSlope), foam);
}
#endif

[numthreads(kN / 2, 1, 1)] void main(uint3 group : SV_GroupID, uint thread : SV_GroupIndex) {
	const uint lineIndex = group.y;
	const uint cascade = group.z;

#if defined(ROWS)
	LoadSpectrum(uint2(thread, lineIndex), cascade);
	LoadSpectrum(uint2(thread + kN / 2, lineIndex), cascade);

	InverseFFT(thread);

	OutAB[uint3(thread, lineIndex, cascade)] = sharedAB[kResult][thread];
	OutCD[uint3(thread, lineIndex, cascade)] = sharedCD[kResult][thread];
	OutAB[uint3(thread + kN / 2, lineIndex, cascade)] = sharedAB[kResult][thread + kN / 2];
	OutCD[uint3(thread + kN / 2, lineIndex, cascade)] = sharedCD[kResult][thread + kN / 2];
#else
	sharedAB[0][thread] = InAB.Load(int4(lineIndex, thread, cascade, 0));
	sharedCD[0][thread] = InCD.Load(int4(lineIndex, thread, cascade, 0));
	sharedAB[0][thread + kN / 2] = InAB.Load(int4(lineIndex, thread + kN / 2, cascade, 0));
	sharedCD[0][thread + kN / 2] = InCD.Load(int4(lineIndex, thread + kN / 2, cascade, 0));

	InverseFFT(thread);

	WriteSurface(uint2(lineIndex, thread), cascade, sharedAB[kResult][thread], sharedCD[kResult][thread]);
	WriteSurface(uint2(lineIndex, thread + kN / 2), cascade, sharedAB[kResult][thread + kN / 2], sharedCD[kResult][thread + kN / 2]);
#endif
}
