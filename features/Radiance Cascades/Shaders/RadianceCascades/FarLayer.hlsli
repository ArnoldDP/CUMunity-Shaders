// Lookup of the exterior far layer built by FarUpdateCS. Include after Common.hlsli with
// FarRadiance declared.

#ifndef RC_FAR_LAYER_HLSLI
#define RC_FAR_LAYER_HLSLI

#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"

static const float kFarFadeMargin = 0.05;  // Mirrors Skylighting::FADE_MARGIN.
static const float kFarMinCellWeight = 1e-3;

// One face of the far layer at uvw, clamped inside the face so filtering never reads its neighbour.
float3 SampleFarFace(float3 uvw, uint face)
{
	float z = clamp(uvw.z * FarDims.z, 0.5, FarDims.z - 0.5) + face * FarDims.z;
	return FarRadiance.SampleLevel(samplerLinearClamp, float3(uvw.xy, z / (6.0 * FarDims.z)), 0);
}

#if defined(SKYLIGHTING) && defined(FAR_ZENITH_REGISTER)
Texture2D<float> FarZenithDepth : register(FAR_ZENITH_REGISTER);

int FarCoverage(float3 positionMS, out float positionDepth, out float occluderDepth)
{
	float gap;
	uint2 dims;
	const bool captured = Skylighting::SampleZenith(FarZenithDepth, positionMS, gap, dims);
	positionDepth = Skylighting::ZenithProject(positionMS).z;
	occluderDepth = captured ? positionDepth - gap : 0;
	if (!captured)
		return -1;
	return gap > 0 ? 1 : 0;
}

static const float kFarCoverFade = 16.0;    // game units under a roof over which a point counts as covered
static const float kFarCoverRadius = 96.0;  // game units the roof test spreads over, so a canopy's gaps and a roof's ragged edge average out
static const uint kFarCoverTaps = 8;

// Covered share at zenith-space position zenith, the four nearest texels blended so a roof's outline gives no hard step; roof gathers covered-weighted occluder depth.
float FarCoveredAt(float3 zenith, float fade, inout float2 roof)
{
	const float2 uv = float2(zenith.x, -zenith.y) * 0.5 + 0.5;
	if (!SharedData::skylightingSettings.ZenithValid || any(uv <= 0) || any(uv >= 1) || zenith.z <= 0 || zenith.z >= 1)
		return 0;
	uint2 dims;
	FarZenithDepth.GetDimensions(dims.x, dims.y);
	const float2 t = uv * dims - 0.5;
	const int2 i = (int2)floor(t);
	const float2 f = t - i;
	const int2 hi = (int2)dims - 1;
	const float4 occluder = float4(
		FarZenithDepth.Load(int3(clamp(i, 0, hi), 0)), FarZenithDepth.Load(int3(clamp(i + int2(1, 0), 0, hi), 0)),
		FarZenithDepth.Load(int3(clamp(i + int2(0, 1), 0, hi), 0)), FarZenithDepth.Load(int3(clamp(i + int2(1, 1), 0, hi), 0)));
	const float4 covered = saturate((zenith.z - occluder) / fade) * float4((1 - f.x) * (1 - f.y), f.x * (1 - f.y), (1 - f.x) * f.y, f.x * f.y);
	roof += float2(dot(covered, occluder), dot(covered, 1));
	return dot(covered, 1);
}

// Share of the ground around positionMS that has a roof above it in Skylighting's zenith capture, over a spiral of taps turned by jitter in [0, 1), and that roof's mean zenith depth.
float FarCoveredShare(float3 positionMS, float jitter, out float roofDepth)
{
	const float4x4 m = SharedData::skylightingSettings.ZenithViewProj;
	const float3 centre = Skylighting::ZenithProject(positionMS);
	const float3 axisX = mul(m, float4(1, 0, 0, 0)).xyz;
	const float3 axisY = mul(m, float4(0, 1, 0, 0)).xyz;
	const float fade = max(abs(mul(m, float4(0, 0, 1, 0)).z) * kFarCoverFade, 1e-8);
	float covered = 0;
	float2 roof = 0;
	[unroll] for (uint k = 0; k < kFarCoverTaps; ++k)
	{
		const float r = kFarCoverRadius * sqrt((k + 0.5) / kFarCoverTaps);
		const float a = k * 2.39996323 + jitter * Math::TAU;
		covered += FarCoveredAt(centre + r * (cos(a) * axisX + sin(a) * axisY), fade, roof);
	}
	roofDepth = roof.y > 1e-6 ? roof.x / roof.y : 0.0;
	return covered / kFarCoverTaps;
}
#endif

// Far-layer radiance along dWS, read half a far cell off the surface, skipping cells behind it or across a roof or deck from it; side faces above ~15 degrees are bounded by the up face.
float3 FarLightMS(float3 positionMS, float3 nWS, float3 dWS, float covered = -1.0, float roofDepth = 0.0)
{
	const float3 cell = kSkyVolumeSize / FarDims;
	const float3 posMS = positionMS + nWS * cell * 0.5;
	const float3 uvw = (posMS - SharedData::skylightingSettings.PosOffset.xyz) / kSkyVolumeSize + 0.5;
	const float3 edge = min(uvw, 1 - uvw);
	const float fade = saturate(min(edge.x, min(edge.y, edge.z)) / kFarFadeMargin);
	float3 L = 0;
	[branch] if (fade > 0)
	{
#if defined(SKYLIGHTING) && defined(FAR_ZENITH_REGISTER)
		float receiverDepth, receiverOccluder;
		const bool receiverCaptured = FarCoverage(posMS, receiverDepth, receiverOccluder) >= 0;
		float receiverRoof = roofDepth;
		const float receiverCovered = covered >= 0 ? covered : (receiverCaptured ? FarCoveredShare(posMS, 0.0, receiverRoof) : 0.0);
		const float roofBand = max(abs(mul(SharedData::skylightingSettings.ZenithViewProj, float4(0, 0, 1, 0)).z) * cell.z * 0.5, 1e-8);
#endif
		const float3 phase = (float3)FarPhase() / (float3)kSkyDims;
		const float3 grid = (uvw + phase) * (float3)FarDims - 0.5;
		const int3 base = (int3)floor(grid);
		const float3 f = grid - base;
		float3 shift = 0;
		float wsum = 0;
		[unroll] for (uint k = 0; k < 8; ++k)
		{
			const int3 o = int3(k & 1, (k >> 1) & 1, k >> 2);
			const int3 c = clamp(base + o, 0, (int3)FarDims - 1);
			const float3 tri = lerp(1.0 - f, f, (float3)o);
			const float3 cellMS = (((float3)c + 0.5) / (float3)FarDims - phase - 0.5) * kSkyVolumeSize + SharedData::skylightingSettings.PosOffset.xyz;
			const float3 offset = cellMS - posMS;
			const float facing = 0.5 * (1.0 + dot(offset, nWS) * rsqrt(max(dot(offset, offset), 1e-4)));
			float w = tri.x * tri.y * tri.z * (facing * facing + kFarMinCellWeight);
#if defined(SKYLIGHTING) && defined(FAR_ZENITH_REGISTER)
			[branch] if (receiverCaptured)
			{
				float cellDepth, cellOccluder;
				const int cellCoverage = FarCoverage(cellMS, cellDepth, cellOccluder);
				const float aboveRoof = saturate((receiverRoof - cellDepth) / roofBand + 0.5);
				const float skip = cellCoverage == 1 ? 1.0 - receiverCovered : (cellCoverage == 0 ? receiverCovered * aboveRoof : 0.0);
				w *= lerp(1.0, kFarMinCellWeight, skip);
			}
#endif
			shift += w * (float3)o;
			wsum += w;
		}
		// The weights folded into one trilinear read: exact when whole layers of cells drop out.
		const float3 at = (base + shift / max(wsum, 1e-8) + 0.5) / (float3)FarDims;
		const float3 vertical = SampleFarFace(at, dWS.z >= 0 ? 4 : 5);
		const float3 sideX = SampleFarFace(at, dWS.x >= 0 ? 0 : 1);
		const float3 sideY = SampleFarFace(at, dWS.y >= 0 ? 2 : 3);
		// Ambient cube: each axis contributes the face it points toward, weighted by the direction squared.
		const float3 w = dWS * dWS;
		const float aboveHorizon = saturate(dWS.z * 4.0);
		L = w.x * lerp(sideX, min(sideX, vertical), aboveHorizon);
		L += w.y * lerp(sideY, min(sideY, vertical), aboveHorizon);
		L += w.z * vertical;
		L *= fade;
	}
	[branch] if (FarSky > 0 && fade < 1)
		L += (1 - fade) * FarSky * ColorManagement::SceneToLinear(Color::Ambient(max(0, SharedData::GetAmbient(dWS))));
	return L;
}

// FarLightMS at view-space position P, normal N and direction; covered and roofDepth, when given, are the receiver's FarCoveredShare.
float3 FarLight(float3 P, float3 N, float3 direction, float covered = -1.0, float roofDepth = 0.0)
{
	return FarLightMS(FrameBuffer::ViewToWorld(P), normalize(FrameBuffer::ViewToWorld(N, false)), normalize(FrameBuffer::ViewToWorld(direction, false)), covered, roofDepth);
}

#endif
