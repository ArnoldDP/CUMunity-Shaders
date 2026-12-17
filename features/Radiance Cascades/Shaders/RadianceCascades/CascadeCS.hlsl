// One radiance cascade per dispatch, top down; rgb = merged radiance, a = near-field visibility for AO.

#include "RadianceCascades/Common.hlsli"
#include "RadianceCascades/Environment.hlsli"
#include "RadianceCascades/Interior.hlsli"

Texture2D<float4> DepthNormal : register(t0);
Texture2D<float4> Radiance : register(t1);
Texture2D<float4> Parent : register(t2);  // merged output of cascade CascadeIndex + 1
Texture2D<float2> DepthSlope : register(t3);
Texture2D<float4> ParentMoment : register(t4);

SamplerState samplerLinearWrap : register(s2);
Texture2D<float4> ParentEnv : register(t12);
Texture3D<float3> FarRadiance : register(t14);  // exterior far layer, six ambient-cube faces stacked along z (FarUpdateCS)

#define FAR_ZENITH_REGISTER t19
#include "RadianceCascades/FarLayer.hlsli"

Texture2D<float> ParentShare : register(t20);

// voxel interior: the light every surface cell gathered (InteriorGatherCS), and the cones that light what no cell covers
#include "RadianceCascades/Voxels.hlsli"
Texture3D<uint> BrickMap : register(t21);
StructuredBuffer<uint> CellInfo : register(t22);
StructuredBuffer<uint> CellRadiance : register(t23);
StructuredBuffer<uint> BrickMip : register(t24);
StructuredBuffer<uint> BlockMip : register(t25);
StructuredBuffer<uint> CellBounce : register(t26);
StructuredBuffer<uint> Occupancy : register(t27);
#include "RadianceCascades/VoxelCone.hlsli"

bool SolidVoxel(int3 v)
{
	if (any(v < 0) || any(v >= (int3)(GridDims * kBrickVoxels))) {
		return false;
	}
	const uint brick = BrickMap.Load(int4((uint3)v >> 3, 0));
	if (brick == 0) {
		return false;
	}
	const uint bit = VoxelBit((uint3)v & 7u);
	return (Occupancy[(brick - 1) * kBrickWords + (bit >> 5)] & (1u << (bit & 31u))) != 0;
}

// surface walk: the light a voxel's cell gathered for the side facing n; w 0 when the cell has none that way
float4 FaceLight(int3 v, float3 n)
{
	float4 light = 0;
	const int3 ci = v >> 1;
	const uint brick = BrickMap.Load(int4(ci >> 2, 0));
	if (brick != 0) {
		const uint3 inBrick = (uint3)ci & 3u;
		const uint cell = (brick - 1) * kBrickCells + inBrick.x + 4 * (inBrick.y + 4 * inBrick.z);
		const uint front = (CellInfo[cell] >> 8) & 63u;
		if (front != 0) {
			const uint side = SideFacing(front, n);
			if (dot(SideNormal(front, side), n) > 0.0) {
				light = float4(UnpackRadiance(CellBounce[cell * kCellSides + side]), 1.0);
			}
		}
	}
	return light;
}

// the solid voxel whose face along e meets air, in the column through c, the one nearest depth d along e's axis; w 0 when the column has none within a voxel
int4 ExposedVoxel(int3 c, int3 e, float d)
{
	const bool b0 = SolidVoxel(c - e);
	const bool b1 = SolidVoxel(c);
	const bool b2 = SolidVoxel(c + e);
	const bool b3 = SolidVoxel(c + 2 * e);
	const int axisValue = dot(c, abs(e));
	const int sign = dot(e, int3(1, 1, 1));
	const float faceShift = sign > 0 ? 1.0 : 0.0;
	int4 result = 0;
	float best = 1e9;
	if (b1 && !b2) {
		best = abs(axisValue + faceShift - d);
		result = int4(c, 1);
	}
	if (b2 && !b3 && abs(axisValue + sign + faceShift - d) < best) {
		best = abs(axisValue + sign + faceShift - d);
		result = int4(c + e, 1);
	}
	if (b0 && !b1 && abs(axisValue - sign + faceShift - d) < best) {
		result = int4(c - e, 1);
	}
	return result;
}

RWTexture2D<float4> OutCascade : register(u0);
RWTexture2D<float4> OutMoment : register(u1);  // luminance arriving: xyz summed by view direction, w total, not cosine-weighted
RWTexture2D<float4> OutEnv : register(u2);     // a: this direction's share of the probe's unoccluded environment light, rgb: a times the part of it left unblocked
RWTexture2D<float> OutShare : register(u4);

// Linear luminance above which a single sample is compressed (lit diffuse surfaces sit well below).
static const float kMaxSampleLuminance = 8.0;

static const float kPatchDepthRatio = 2.0;

// Marks the elevation range [lo, hi] (0 = along the normal, 1 = along the tangent plane) in a 32-bit mask.
uint ElevationBits(float lo, float hi)
{
	uint a = (uint)round(saturate(lo) * 32.0);
	uint b = (uint)round(saturate(hi) * 32.0);
	uint width = b > a ? b - a : 0;
	return width >= 32 ? 0xFFFFFFFFu : (((1u << width) - 1u) << a);
}

float CosineWeight(uint bits)
{
	const float count = countbits(bits);
	const float indexSum = countbits(bits & 0xAAAAAAAAu) + 2.0 * countbits(bits & 0xCCCCCCCCu) + 4.0 * countbits(bits & 0xF0F0F0F0u) +
	                       8.0 * countbits(bits & 0xFF00FF00u) + 16.0 * countbits(bits & 0xFFFF0000u);
	return (count - (indexSum + 0.5 * count) / 32.0) / 32.0;
}

float Elevation(float3 offset, float3 N, float minLength2)
{
	const float length2 = dot(offset, offset);
	return length2 > minLength2 ? 1.0 - dot(offset * rsqrt(length2), N) : 1.0;
}

// voxel interior: the eight surface cells round the point, each as much as its side faces like the surface; where few do (actors, clutter) the light fades with their weight
static const float kSurfaceFull = 0.25;  // cell weight below which the light fades; a point on a wall or floor has about 0.5
static const uint kOpenSteps = 4;        // samples between a point and the air over a cell, under a voxel apart
static const float kTopSlack = 0.5;      // voxels a point may sit under a top's solid centre; the surface lies anywhere in its voxel

// nothing solid between two points a cell or so apart, in voxels
bool OpenBetween(float3 a, float3 b)
{
	bool open = true;
	[loop] for (uint i = 1; i <= kOpenSteps && open; ++i)
	{
		open = !SolidVoxel((int3)floor(lerp(a, b, i / (float)kOpenSteps)));
	}
	return open;
}

// debug view tmp::voxelDirect: the light the voxel cell under the point sends out of its face closest to the surface's
float3 CellOwnRadiance(float3 surfaceAbs, float3 nWS)
{
	const int3 ci = (int3)floor((surfaceAbs - nWS * (kVoxelSize * 0.5) - GridOrigin) / kCellSize);
	float3 light = 0;
	if (all(ci >= 0) && all(ci < (int3)(GridDims * 4))) {
		const uint brick = BrickMap.Load(int4(ci >> 2, 0));
		if (brick != 0) {
			const uint3 inBrick = (uint3)ci & 3u;
			const uint cell = (brick - 1) * kBrickCells + inBrick.x + 4 * (inBrick.y + 4 * inBrick.z);
			const uint front = (CellInfo[cell] >> 8) & 63u;
			float best = 0.0;
			[unroll] for (uint f = 0; f < kCellFaces; ++f)
			{
				const float d = dot(kFaceNormal[f], nWS);
				if ((front & (1u << f)) != 0 && d > best) {
					best = d;
					light = UnpackRadiance(CellRadiance[cell * kCellFaces + f]);
				}
			}
		}
	}
	return light;
}

// the eight cells round the point, each as much as its side faces like the surface; where few do (actors, clutter) the tops they stand on fill in
// a surface tilted from a top sees (1 + cos) / 2 of the light arriving at it and the top itself over the rest
float3 CellBlend(float3 surfaceAbs, float3 nWS)
{
	const float3 grid = (surfaceAbs - GridOrigin) / kCellSize - 0.5;
	const int3 base = (int3)floor(grid);
	const float3 f = grid - base;
	const int3 cellDims = (int3)(GridDims * 4);
	const float3 pv = (surfaceAbs - GridOrigin) / kVoxelSize;
	const int3 v = (int3)floor(pv);
	const int3 up = int3(0, 0, 1);
	// the voxels' own surfaces (posts, beams, walls) carry on above or below the point and keep to the sides they face
	const bool inside = SolidVoxel(v);
	const bool loose = !inside || (!SolidVoxel(v - up) && !SolidVoxel(v + up));
	const float3 start = inside ? pv + up : pv;
	float3 sum = 0;
	float weightSum = 0;
	[loop] for (uint corner = 0; corner < 8; ++corner)
	{
		const int3 o = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
		const int3 ci = base + o;
		if (any(ci < 0) || any(ci >= cellDims)) {
			continue;
		}
		const uint brick = BrickMap.Load(int4(ci >> 2, 0));
		if (brick == 0) {
			continue;
		}
		const uint3 inBrick = (uint3)ci & 3u;
		const uint cell = (brick - 1) * kBrickCells + inBrick.x + 4 * (inBrick.y + 4 * inBrick.z);
		const uint info = CellInfo[cell];
		const uint front = (info >> 8) & 63u;
		if (front == 0) {
			continue;
		}
		const uint side = SideFacing(front, nWS);
		const float facing = saturate(dot(SideNormal(front, side), nWS));
		const float3 tri = lerp(1.0 - f, f, (float3)o);
		const float w = tri.x * tri.y * tri.z * facing * facing;
		[branch] if (w > 0.0)
		{
			sum += w * UnpackRadiance(CellBounce[cell * kCellSides + side]);
			weightSum += w;
		}
		const float rest = tri.x * tri.y * tri.z - w;
		const uint top = SideFacing(front, (float3)up);
		[branch] if (loose && rest > 1e-4 && SideNormal(front, top).z > 0.9)
		{
			const float3 centre = (float3)(ci * 2) + SolidCentre(info & 255u);
			const float slack = ThinAxis(front) < 3 ? 0.0 : kTopSlack;
			[branch] if (pv.z - centre.z > -slack && OpenBetween(start, centre + up))
			{
				const float3 arriving = UnpackRadiance(CellBounce[cell * kCellSides + top]);
				const float3 leaving = UnpackRadiance(CellRadiance[cell * kCellFaces + 4]);
				sum += rest * lerp(leaving, arriving, 0.5 + 0.5 * nWS.z);
				weightSum += rest;
			}
		}
	}
	return sum / max(weightSum, kSurfaceFull);
}

static const float kFaceFull = 0.25;  // surface walk weight from which the point's own faces carry all its light; below it the cell blend fills in (actors, clutter)

// surface walk: the four exposed voxel faces round the point in its own plane, bilinear; a face under a wall has solid in front of it and isn't one, so light never crosses a wall
float3 SurfaceRadiance(float3 P, float3 N)
{
	const float3 nWS = normalize(FrameBuffer::ViewToWorld(N, false));
	const float3 surfaceAbs = FrameBuffer::ViewToWorld(P) + FrameBuffer::CameraPosAdjust.xyz;
	float3 light = 0;
	[branch] if (VoxelDirect)
	{
		light = CellOwnRadiance(surfaceAbs, nWS);
	}
	else if (OldLeaks)
	{
		light = CellBlend(surfaceAbs, nWS);
	}
	else
	{
		const float3 an = abs(nWS);
		const uint axis = an.x >= an.y && an.x >= an.z ? 0 : (an.y >= an.z ? 1 : 2);
		const int3 ea = int3(axis == 0, axis == 1, axis == 2);
		const int3 eu = int3(axis == 2, axis == 0, axis == 1);
		const int3 ew = int3(axis == 1, axis == 2, axis == 0);
		const int sign = dot(nWS, (float3)ea) >= 0.0 ? 1 : -1;
		const float3 faceNormal = (float3)(ea * sign);
		const float3 pv = (surfaceAbs - GridOrigin) / kVoxelSize;
		const float depth = dot(pv, (float3)ea);
		const float2 grid = float2(dot(pv, (float3)eu), dot(pv, (float3)ew)) - 0.5;
		const int2 base = (int2)floor(grid);
		const float2 f = grid - base;
		const int layer = (int)floor(depth);
		float3 sum = 0;
		float weightSum = 0;
		[unroll] for (uint corner = 0; corner < 4; ++corner)
		{
			const int2 o = int2(corner & 1, corner >> 1);
			const int3 c = ea * layer + eu * (base.x + o.x) + ew * (base.y + o.y);
			const int4 exposed = ExposedVoxel(c, ea * sign, depth);
			if (exposed.w == 0) {
				continue;
			}
			const float4 face = FaceLight(exposed.xyz, faceNormal);
			const float2 bi = lerp(1.0 - f, f, (float2)o);
			const float w = bi.x * bi.y * face.w;
			sum += w * face.rgb;
			weightSum += w;
		}
		light = weightSum > 0.0 ? sum / weightSum : 0.0;
		[branch] if (weightSum < kFaceFull)
		{
			light = lerp(CellBlend(surfaceAbs, nWS), light, weightSum / kFaceFull);
		}
	}
	return light;
}

// interior light: the voxel surface cells
float3 InteriorLight(float3 P, float3 N)
{
	return SurfaceRadiance(P, N) * InteriorStrength;
}

static const float kOffscreenCoverLift = 16.0;  // game units off the surface before the roof test, so a roof's own top stays open

// Off-screen light outdoors along direction from the far layer, which skips cells across a roof from the surface by the share of the ground around it that Skylighting's zenith capture sees covered.
float3 OffscreenRadiance(float3 P, float3 N, float3 direction, float jitter)
{
	float3 L = 0;
	[branch] if (FarEnabled)
	{
#if defined(SKYLIGHTING) && defined(FAR_ZENITH_REGISTER)
		float roofDepth;
		const float covered = FarCoveredShare(FrameBuffer::ViewToWorld(P) + normalize(FrameBuffer::ViewToWorld(N, false)) * kOffscreenCoverLift, jitter, roofDepth);
#else
		const float covered = -1.0;
		const float roofDepth = 0.0;
#endif
		L = FarLight(P, N, direction, covered, roofDepth);
	}
	return L;
}

float3 SliceTangent(float3 P, float3 N, float3 rayStep)
{
	const float3 tangent = P * dot(N, rayStep) - rayStep * dot(N, P);
	return tangent * ((dot(tangent, rayStep) < 0 ? -1.0 : 1.0) * rsqrt(max(dot(tangent, tangent), 1e-20)));
}

static const float kMeanCosine = 0.65625;  // cosine-weighted mean of the four elevation bands below
static const float3 kLuminance = float3(0.2126, 0.7152, 0.0722);

static const float kParentRingThreshold = 0.25;  // weight of same-surface parents below which the outer ring is read
static const float kParentRingWeight = 0.5;

// Parent probe pp's merged light toward this direction: the four child directions of `local`, one filtered read each.
void ReadParent(int2 pp, uint2 local, uint parentTile, float2 parentSize, bool traceAmbient,
	out float4 sum, out float4 sumMoment, out float4 sumEnv, out float sumShare)
{
	const float2 parentUV = ((uint2)pp * parentTile + 2 * local + 1) / parentSize;
	sum = Parent.SampleLevel(samplerLinearClamp, parentUV, 0);
	sumMoment = ParentMoment.SampleLevel(samplerLinearClamp, parentUV, 0);
	sumEnv = 0;
	[branch] if (traceAmbient)
		sumEnv = ParentEnv.SampleLevel(samplerLinearClamp, parentUV, 0);
	sumShare = ParentShare.SampleLevel(samplerLinearClamp, parentUV, 0);
}

// How much parent probe pp lies on the plane of, and faces like, the surface at P with normal N.
float ParentAffinity(int2 pp, float3 P, float3 N, float viewZ)
{
	const uint2 parentPixel = (uint2)clamp(ProbeCentre((uint2)pp, ProbeSpacing * 2), 0.5, (float2)WorkSize - 0.5);
	const float4 parentDN = DepthNormal[parentPixel];
	const float3 parentP = WorkToViewPosition(parentPixel + 0.5, parentDN.x);
	const float facing = saturate(dot(parentDN.yzw, N));
	return exp(-abs(dot(parentP - P, N)) / max(viewZ * 0.05, 1.0)) * (facing * facing + 0.02);
}

groupshared float4 gNormalTaps[64];
groupshared float gParentAffinity[256];

float4 TopEnvironment(float3 P, float3 N, float3 rayStep, uint mask)
{
	const float3 nWS = normalize(FrameBuffer::ViewToWorld(N, false));
	const float3 tWS = normalize(FrameBuffer::ViewToWorld(SliceTangent(P, N, rayStep), false));
	const Environment environment = LoadEnvironment(FrameBuffer::ViewToWorld(P), nWS);

	float3 open = 0;
	float3 full = 0;
	[unroll] for (uint k = 0; k < 4; ++k)
	{
		const uint band = 0xFFu << (8 * k);
		const float cosine = 0.875 - 0.25 * k;
		const float3 L = EnvironmentRadiance(environment, cosine * nWS + sqrt(1.0 - cosine * cosine) * tWS);
		open += CosineWeight(band & ~mask) * L;
		full += CosineWeight(band) * L;
	}
	const float fullLuminance = dot(full, kLuminance);
	const float3 share = (open + 0.02 * dot(open, kLuminance)) / max(full + 0.02 * fullLuminance, 1e-12);
	const float weight = fullLuminance / max(dot(EnvironmentRadiance(environment, kMeanCosine * nWS), kLuminance), 1e-6);
	return float4(share * weight, weight);
}

[numthreads(8, 8, 1)] void main(uint3 dtid : SV_DispatchThreadID, uint3 gtid : SV_GroupThreadID) {
	const uint tile = TileSize;
	const uint dirCount = tile * tile;
	const uint2 probe = dtid.xy / tile;
	const uint2 local = dtid.xy % tile;
	const uint j = DirectionIndex(local);
	const bool inRange = all(probe * ProbeSpacing < WorkSize);

	const uint span = min(tile, 8u);
	const uint2 slotXY = gtid.xy / span;
	const uint slot = slotXY.x + slotXY.y * (8u / span);
	const uint2 inProbe = gtid.xy % span;
	const uint lane = inProbe.x + inProbe.y * span;
	const uint lanes = span * span;

	const float2 probePos = clamp(ProbeCentre(probe, ProbeSpacing), 0.5, (float2)WorkSize - 0.5);
	const uint2 probePixel = (uint2)probePos;

	const float4 dn = DepthNormal[probePixel];
	const float viewZ = dn.x;
	const bool firstPerson = viewZ < kFirstPersonDepth;
	float3 N = dn.yzw;
	const float3 P = WorkToViewPosition(probePixel + 0.5, viewZ);

	const bool smoothNormal = ProbeSpacing > kProbeSpacing0 && viewZ > SharedData::CameraData.y && viewZ <= 1e6;
	[branch] if (smoothNormal && lane < 16)
	{
		const float2 offset = (float2(lane & 3, lane >> 2) - 1.5) * (ProbeSpacing * 0.25);
		const uint2 q = (uint2)clamp(probePos + offset, 0.5, (float2)WorkSize - 0.5);
		const float4 qdn = DepthNormal[q];
		const float3 Q = WorkToViewPosition(q + 0.5, qdn.x);
		const float w = (qdn.x <= 1e6) * exp(-abs(dot(Q - P, dn.yzw)) / max(viewZ * 0.05, 1.0)) * saturate(dot(qdn.yzw, dn.yzw) + 0.5);
		gNormalTaps[slot * 16 + lane] = float4(qdn.yzw, w);
	}
	GroupMemoryBarrierWithGroupSync();
	[branch] if (smoothNormal)
	{
		float3 normalSum = 0;
		[unroll] for (uint k = 0; k < 16; ++k)
		{
			const float4 tap = gNormalTaps[slot * 16 + k];
			normalSum += tap.w * tap.xyz;
		}
		N = dot(normalSum, normalSum) > 1e-8 ? normalize(normalSum) : N;
	}

	const bool hasParent = CascadeIndex + 1 < CascadeCount;
	const float2 parentGrid = probePos / (ProbeSpacing * 2) - 0.5;
	const int2 base = (int2)floor(parentGrid);
	[branch] if (hasParent)
	{
		[loop] for (uint i = lane; i < 16; i += lanes)
		{
			const int2 pp = clamp(base + int2(i & 3, i >> 2) - 1, 0, (int2)ParentProbes - 1);
			gParentAffinity[slot * 16 + i] = ParentAffinity(pp, P, N, viewZ);
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if (!inRange) {
		OutCascade[dtid.xy] = float4(0, 0, 0, 1);
		OutMoment[dtid.xy] = 0;
		OutEnv[dtid.xy] = 0.5;
		OutShare[dtid.xy] = 0;
		return;
	}

	const float2 dir = DirectionFromIndex(j, dirCount);

	// Sky / first-person / invalid: nothing to gather.
	if (viewZ <= SharedData::CameraData.y || viewZ > 1e6) {
		OutCascade[dtid.xy] = float4(0, 0, 0, 1);
		OutMoment[dtid.xy] = 0;
		OutEnv[dtid.xy] = 0.5;
		OutShare[dtid.xy] = 0;
		return;
	}

	// Jitter the start per frame so the fixed sample count doesn't band.
	const float ign = frac(frac(52.9829189 * frac(dot(probePos, float2(0.06711056, 0.00583715)))) + (reversebits(FrameIndex & 3u) >> 30) * 0.25);
	const float jitter = frac(ign + j * 0.61803399);
	const float stepLen = IntervalLength / StepCount;
	const float3 rayStep = float3(NDCToViewMul * dir * RcpWorkSize, 0);
	const float minLength2 = viewZ * viewZ * 1e-6;

	// past the reach the voxel surface cells take over from the screen trace
	float screenReach2 = 1e30;
	[branch] if (InteriorEnabled && InteriorReach > 0)
	{
		screenReach2 = InteriorReach * InteriorReach;
	}

	uint mask = 0;
	float3 light = 0;
	float4 moment = 0;
	float aoHidden = 0;
	[loop] for (uint s = 0; s < StepCount; ++s)
	{
		const float tLo = IntervalStart + s * stepLen;
		const float t = max(tLo + jitter * stepLen, 1.0);
		float2 samplePos = probePos + dir * t;
		if (any(samplePos < 0) || any(samplePos >= (float2)WorkSize))
			break;

		const uint2 samplePixel = (uint2)samplePos;
		if (all(samplePixel == probePixel))
			continue;

		const float4 sampleDN = DepthNormal[samplePixel];
		const float sampleZ = sampleDN.x;
		// Sky, and the first-person body or weapon seen from a world probe: neither blocks nor lights it.
		if (sampleZ > 1e6 || (sampleZ < kFirstPersonDepth && !firstPerson))
			continue;

		float3 S = WorkToViewPosition(samplePixel + 0.5, sampleZ);
		const float3 toSample = S - P;
		const float distance2 = dot(toSample, toSample);
		if (distance2 > screenReach2)
			continue;

		const float slope = dot(DepthSlope[samplePixel], dir);
		const float2 limit = float2(1.0 / kPatchDepthRatio - 1.0, kPatchDepthRatio - 1.0) / (abs(slope) < 1e-6 ? 1e-6 : slope);
		const float2 reach = clamp(float2(tLo - t, max(tLo + stepLen - t, 0.0)), min(limit.x, limit.y), max(limit.x, limit.y));
		const float3 nearEnd = (S + reach.x * sampleZ * rayStep) / (1.0 + slope * reach.x);
		const float3 farEnd = (S + reach.y * sampleZ * rayStep) / (1.0 + slope * reach.y);

		// Elevation from the normal, 0..1 over the visible half (cos 1 -> 0, cos 0 -> 1).
		const float4 e = float4(
			Elevation(nearEnd - P, N, minLength2),
			Elevation(farEnd - P, N, minLength2),
			Elevation(nearEnd + normalize(nearEnd) * Thickness - P, N, minLength2),
			Elevation(farEnd + normalize(farEnd) * Thickness - P, N, minLength2));
		const float eSample = Elevation(toSample, N, minLength2);
		uint bits = ElevationBits(min(min(max(e.x, eSample), e.y), min(max(e.z, eSample), e.w)), max(max(e.x, e.y), max(e.z, e.w))) & ~mask;
		if (bits == 0)
			continue;

		const float weight = CosineWeight(bits);
		// Mip from the width of this direction's cone at distance t, so the lookup covers the
		// footprint the ray stands for whatever the step count.
		float mip = log2(max(t * Math::TAU / dirCount, 1.0));
		float4 filtered = Radiance.SampleLevel(samplerLinearClamp, samplePos * RcpTextureSize, mip);
		float3 L = filtered.rgb / max(filtered.a, 1e-3);
		// Firefly guard: a few rays hitting a fire or the sun's highlight would otherwise dominate
		// a probe and show as a speckled grid. Compress luminance above kMaxSampleLuminance.
		float lum = dot(L, float3(0.2126, 0.7152, 0.0722));
		L *= kMaxSampleLuminance / max(lum, kMaxSampleLuminance);

		const float facesProbe = saturate(0.5 - 10.0 * dot(sampleDN.yzw, toSample) * rsqrt(max(distance2, 1e-8)));
		light += L * weight * facesProbe;
		moment += float4(toSample * rsqrt(max(distance2, 1e-8)), 1.0) * (min(lum, kMaxSampleLuminance) * facesProbe * countbits(bits) / 32.0);
		aoHidden += 2.0 * weight * saturate(1.0 - distance2 / (AORadius * AORadius));
		mask |= bits;
	}

	const float transmittance = 1.0 - 2.0 * CosineWeight(mask);
	float3 merged = light;
	float visibility = saturate(1.0 - aoHidden);
	const bool traceAmbient = AmbientAmount > 0;
	float4 env = 0.5;
	float share = 0;

	if (hasParent) {
		// Parent probes are twice as far apart and have four directions per direction here.
		const uint parentTile = tile * 2;
		float2 parentSize;
		Parent.GetDimensions(parentSize.x, parentSize.y);
		const float2 f = parentGrid - base;

		float4 acc = 0;
		float4 plain = 0;
		float4 accMoment = 0;
		float4 plainMoment = 0;
		float4 accEnv = 0;
		float4 plainEnv = 0;
		float accShare = 0;
		float plainShare = 0;
		float wsum = 0;
		[unroll] for (uint k = 0; k < 4; ++k)
		{
			const int2 pp = clamp(base + int2(k & 1, k >> 1), 0, (int2)ParentProbes - 1);
			float w = ((k & 1) ? f.x : 1 - f.x) * ((k >> 1) ? f.y : 1 - f.y);
			float4 sum, sumMoment, sumEnv;
			float sumShare;
			ReadParent(pp, local, parentTile, parentSize, traceAmbient, sum, sumMoment, sumEnv, sumShare);
			const float affinity = gParentAffinity[slot * 16 + 5 + (k & 1) + 4 * (k >> 1)];
			plain += w * sum;
			plainMoment += w * sumMoment;
			plainEnv += w * sumEnv;
			plainShare += w * sumShare;
			w *= affinity;
			acc += w * sum;
			accMoment += w * sumMoment;
			accEnv += w * sumEnv;
			accShare += w * sumShare;
			wsum += w;
		}
		// The four nearest parents all sit on another surface (a railing post or pillar in front of a
		// wall): look one ring further out for parents on this one before falling back to the plain
		// blend, which would hand this probe the light of whatever is in front.
		[branch] if (wsum < kParentRingThreshold)
		{
			[loop] for (uint k = 0; k < 16; ++k)
			{
				const int2 offset = int2(k & 3, k >> 2) - 1;
				const int2 pp = base + offset;
				if (all(offset >= 0 && offset <= 1) || any(pp < 0) || any(pp >= (int2)ParentProbes))
					continue;
				float4 sum, sumMoment, sumEnv;
				float sumShare;
				ReadParent(pp, local, parentTile, parentSize, traceAmbient, sum, sumMoment, sumEnv, sumShare);
				const float affinity = gParentAffinity[slot * 16 + k];
				const float2 d = (float2)pp - parentGrid;
				const float w = kParentRingWeight * rcp(1.0 + dot(d, d)) * affinity;
				acc += w * sum;
				accMoment += w * sumMoment;
				accEnv += w * sumEnv;
				accShare += w * sumShare;
				wsum += w;
			}
		}
		acc = wsum > 1e-3 ? acc / wsum : plain;
		accMoment = wsum > 1e-3 ? accMoment / wsum : plainMoment;
		accEnv = wsum > 1e-3 ? accEnv / wsum : plainEnv;
		env = float4(transmittance * accEnv.rgb, accEnv.a);
		share = transmittance * (wsum > 1e-3 ? accShare / wsum : plainShare);

		merged += transmittance * acc.rgb;
		moment += (1.0 - countbits(mask) / 32.0) * accMoment;
		if (CascadeIndex + 1 < AOCascades)
			visibility *= acc.a;
	} else {
		const bool offscreen = InteriorEnabled || FarEnabled;
		[branch] if (offscreen && mask != 0xFFFFFFFFu)
		{
			const uint open = ~mask;
			const float openShare = countbits(open) / 32.0;
			const float openCosine = CosineWeight(open);
			[branch] if (CascadeIndex == 0)
			{
				const float meanCosine = openCosine / openShare;
				const float3 direction = meanCosine * N + sqrt(saturate(1.0 - meanCosine * meanCosine)) * SliceTangent(P, N, rayStep);
				float3 L;
				[branch] if (InteriorEnabled)
					L = InteriorLight(P, N);
				else L = OffscreenRadiance(P, N, direction, jitter);
				merged += openCosine * L;
				moment += float4(direction, 1.0) * (dot(L, kLuminance) * openShare);
			}
			else share = openCosine;
		}
		[branch] if (traceAmbient)
			env = TopEnvironment(P, N, rayStep, mask);
	}

	[branch] if (CascadeIndex == 0 && share > 1e-4)
	{
		const float meanCosine = 0.5 * (1.0 + sqrt(saturate(1.0 - 2.0 * share)));
		const float3 direction = meanCosine * N + sqrt(1.0 - meanCosine * meanCosine) * SliceTangent(P, N, rayStep);
		float3 L = 0;
		[branch] if (InteriorEnabled)
			L = InteriorLight(P, N);
		else if (FarEnabled)
			L = OffscreenRadiance(P, N, direction, jitter);
		merged += share * L;
		moment += float4(direction, 1.0) * (dot(L, kLuminance) * 2.0 * share);
	}

	OutCascade[dtid.xy] = float4(merged, visibility);
	OutShare[dtid.xy] = share;
	OutMoment[dtid.xy] = moment;
	OutEnv[dtid.xy] = env;
}
