// interior voxels: every surface cell gathers the light arriving over its hemisphere, six cones, every frame; a thin cell gathers each side on its own
// stored as cosine-weighted mean radiance; the light pass bounces it, the cascades read it in place of probes

#include "Common/Math.hlsli"
#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> BrickCoords : register(t0);
StructuredBuffer<uint> CellInfo : register(t1);
StructuredBuffer<uint> CellRadiance : register(t2);
Texture3D<uint> BrickMap : register(t3);
StructuredBuffer<uint> BrickMip : register(t4);
StructuredBuffer<uint> BlockMip : register(t5);

RWStructuredBuffer<uint> CellBounce : register(u0);  // RGB9E5, kCellSides per cell

// the surface sides listed each frame, so only cells with a surface run cones: gather groups, spread groups, then the count
ByteAddressBuffer ListCount : register(t6);
StructuredBuffer<uint> SideList : register(t7);  // cell * kCellSides + side
RWByteAddressBuffer ListArgs : register(u1);
RWStructuredBuffer<uint> SideListOut : register(u2);

static const uint kListWidth = 1024;    // groups per row of an indirect dispatch
static const uint kGatherSides = 10;    // sides per gather group, one thread per cone
static const uint kGatherThreads = 64;
static const uint kSpreadThreads = 64;

#include "RadianceCascades/VoxelCone.hlsli"

static const uint kSideCones = 5;
static const float kCentreWeight = Math::PI / 4.0;  // the diffuse cone set: one along the normal, five at 60 degrees, weights summing to pi
static const float kSideWeight = 3.0 * Math::PI / 20.0;

static const uint kBayer[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };

// a cone is one ray through bricks at most 128 wide, so every cell takes its own point within each cone from a 4x4 pattern across the surface and the spread rounds average them over the cone
float3 ConeDirection(float3 n, uint k, int3 cell)
{
	const float3 up = abs(n.z) < 0.9 ? float3(0, 0, 1) : float3(1, 0, 0);
	const float3 tu = normalize(cross(n, up));
	const float3 tv = cross(n, tu);
	float3 dir = n;
	float3 across = tu;
	if (k > 0) {
		const float a = (k - 1) * (Math::TAU / kSideCones);
		dir = normalize(0.5 * n + 0.8660254 * (cos(a) * tu + sin(a) * tv));
		across = -sin(a) * tu + cos(a) * tv;
	}
	if (FixedCones) {
		return dir;
	}
	const float3 an = abs(n);
	const int3 m = an.x >= an.y && an.x >= an.z ? cell.yzx : (an.y >= an.z ? cell.zxy : cell);
	const uint s = kBayer[((uint)(m.x + k) & 3u) + 4u * ((uint)(m.y + (k >> 2)) & 3u)];
	const float2 p = (float2(s & 3u, s >> 2) + 0.5) * 0.5 - 1.0;
	const bool wide = abs(p.x) > abs(p.y);
	const float r = wide ? p.x : p.y;
	const float phi = wide ? (Math::PI / 4.0) * (p.y / p.x) : Math::PI / 2.0 - (Math::PI / 4.0) * (p.x / p.y);
	return normalize(dir + kConeTan * r * (cos(phi) * across + sin(phi) * cross(dir, across)));
}

// a cone's share of the cosine-weighted hemisphere, its weight scaled by the cosine its point leans to over its axis'
float ConeWeight(float3 n, float3 dir, uint k)
{
	return k == 0 ? kCentreWeight * saturate(dot(dir, n)) : kSideWeight * saturate(dot(dir, n)) * 2.0;
}

float ConeWeightSum(float3 n, int3 cell)
{
	float sum = 0;
	[unroll] for (uint k = 0; k <= kSideCones; ++k)
	{
		sum += ConeWeight(n, ConeDirection(n, k, cell), k);
	}
	return max(sum, 1e-4);
}

// cosine-weighted mean radiance over the hemisphere round n, the cones starting one voxel out from the surface
float3 Gather(float3 centre, float3 n, uint cell, int3 cellCoord)
{
	const float3 origin = centre + n * kVoxelSize;
	float3 sum = 0;
	float weights = 0;
	[unroll] for (uint k = 0; k <= kSideCones; ++k)
	{
		const float3 dir = ConeDirection(n, k, cellCoord);
		const float w = ConeWeight(n, dir, k);
		sum += w * ConeTrace(origin, dir, cell);
		weights += w;
	}
	return sum / max(weights, 1e-4);
}

// a cell's solid voxels in the neighbouring cell along a, 0 when there is none
uint NeighbourSolid(int3 cell, int3 a)
{
	const int3 ci = cell + a;
	uint solid = 0;
	if (all(ci >= 0) && all(ci < (int3)(GridDims * 4))) {
		const uint brick = BrickMap.Load(int4(ci >> 2, 0));
		if (brick != 0) {
			const uint3 inBrick = (uint3)ci & 3u;
			solid = CellInfo[(brick - 1) * kBrickCells + inBrick.x + 4 * (inBrick.y + 4 * inBrick.z)] & 255u;
		}
	}
	return solid;
}

// where a side's cones start, in voxels from the cell's corner: the middle of its solid voxels with air in front along n; the middle of all of them when n isn't along one axis or none have air in front
float3 SideCentre(int3 cell, uint solid, float3 n)
{
	float3 result = SolidCentre(solid);
	const float3 an = abs(n);
	if (!OldLeaks && max(an.x, max(an.y, an.z)) > 0.99) {
		const uint axis = an.x > 0.99 ? 0 : (an.y > 0.99 ? 1 : 2);
		const int3 e = int3(axis == 0, axis == 1, axis == 2);
		const bool up = dot(n, (float3)e) > 0.0;
		const uint beyond = NeighbourSolid(cell, up ? e : -e);
		float3 sum = 0;
		uint count = 0;
		[unroll] for (uint v = 0; v < 8; ++v)
		{
			const uint bit = (v >> axis) & 1u;
			const uint other = v ^ (1u << axis);
			const bool inside = up ? bit == 0 : bit == 1;
			const bool solidHere = ((solid >> v) & 1u) != 0;
			const bool solidFront = inside ? ((solid >> other) & 1u) != 0 : ((beyond >> other) & 1u) != 0;
			if (solidHere && !solidFront) {
				sum += float3(v & 1u, (v >> 1) & 1u, v >> 2) + 0.5;
				++count;
			}
		}
		if (count > 0) {
			result = sum / count;
		}
	}
	return result;
}

[numthreads(kBrickCells, 1, 1)] void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint brick = gid.x;
	const uint cell = brick * kBrickCells + gi;
	const uint info = CellInfo[cell];
	const uint front = (info >> 8) & 63u;
	if (front == 0) {
		return;
	}
	const uint3 c = uint3(gi & 3u, (gi >> 2) & 3u, gi >> 4);
	const uint3 brickCoord = UnpackBrick(BrickCoords[brick]);
	const float3 brickMin = GridOrigin + (float3)brickCoord * kBrickSize;
	const int3 cellCoord = (int3)(brickCoord * 4 + c);
	// each side's cones start on its own side of the cell, in the air in front of that side's surface, so nothing passes through a thin wall and no cone starts inside the step it sits on
	const float3 n0 = SideNormal(front, 0);
	const float3 n1 = SideNormal(front, 1);
	float3 b0 = 0;
	if (dot(n0, n0) > 0.5) {
		b0 = Gather(brickMin + (c * 2 + SideCentre(cellCoord, info & 255u, n0)) * kVoxelSize, n0, cell, cellCoord);
	}
	float3 b1 = b0;
	if (dot(n1, n1) > 0.5) {
		b1 = Gather(brickMin + (c * 2 + SideCentre(cellCoord, info & 255u, n1)) * kVoxelSize, n1, cell, cellCoord);
	}
	CellBounce[cell * kCellSides] = PackRadiance(b0);
	CellBounce[cell * kCellSides + 1] = PackRadiance(b1);
}

// one entry per surface side: side 1 only where it has a normal of its own
[numthreads(kBrickCells, 1, 1)] void collect(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint cell = gid.x * kBrickCells + gi;
	const uint front = (CellInfo[cell] >> 8) & 63u;
	if (front == 0) {
		return;
	}
	const float3 n1 = SideNormal(front, 1);
	const uint sides = dot(n1, n1) > 0.5 ? 2u : 1u;
	uint at;
	ListArgs.InterlockedAdd(24, sides, at);
	const uint cap = BrickCap * kBrickCells;
	if (at < cap) {
		SideListOut[at] = cell * kCellSides;
	}
	if (sides == 2 && at + 1 < cap) {
		SideListOut[at + 1] = cell * kCellSides + 1;
	}
}

uint3 ListGroups(uint groups)
{
	return uint3(min(groups, kListWidth), (groups + kListWidth - 1) / kListWidth, 1);
}

[numthreads(1, 1, 1)] void args()
{
	const uint count = min(ListArgs.Load(24), BrickCap * kBrickCells);
	ListArgs.Store(24, count);
	ListArgs.Store3(0, ListGroups((count + kGatherSides - 1) / kGatherSides));
	ListArgs.Store3(12, ListGroups((count + kSpreadThreads - 1) / kSpreadThreads));
}

// what each side's cones hit, kept until the grid changes; per side the bricks (a word: direction, share) then the faces (two words: index, share)
ByteAddressBuffer Hits : register(t8);
StructuredBuffer<uint2> HitSpans : register(t9);  // per listed side: first word, bricks | faces << 16
RWStructuredBuffer<uint2> HitSpansOut : register(u3);
RWStructuredBuffer<uint> HitWords : register(u4);
RWByteAddressBuffer HitsOut : register(u5);

static const uint kHitSlices = 4;  // mirrors InteriorVoxels.h
static const uint kShareShift = 17;
static const uint kShareBase = 0x36800u;  // shares are at most 1/4; 15 bits cover 16 powers of two below that

static uint brickHits = 0;
static uint faceHits = 0;
static uint2 hitStart = 0;
static uint2 hitRoom = 0;

uint PackShare(float share)
{
	return (uint)clamp((int)((asuint(share) + 0x800u) >> 12) - (int)kShareBase, 0, 0x7FFF);
}

float4 UnpackShares(uint4 hits)
{
	return asfloat(((hits >> kShareShift) + kShareBase) << 12);
}

void AddBrick(uint brick, uint s, float share)
{
	const uint packed = PackShare(share);
	[branch] if (packed != 0) {
		[branch] if (HitWrite && brickHits < hitRoom.x) {
			HitsOut.Store((hitStart.x + brickHits) * 4, brick * 8 + s + (packed << kShareShift));
		}
		++brickHits;
	}
}

void AddFace(uint face, float share)
{
	[branch] if (HitWrite && faceHits < hitRoom.y) {
		HitsOut.Store2((hitStart.y + faceHits * 2) * 4, uint2(face, asuint(share)));
	}
	++faceHits;
}

// NearWalk, hits only
bool RecordNear(float3 origin, float3 dir, uint ownCell, float weight, inout float alpha)
{
	const float3 p = (origin - GridOrigin) / kVoxelSize;
	int3 v = (int3)floor(p);
	const int3 stepDir = int3(dir.x > 0.0 ? 1 : -1, dir.y > 0.0 ? 1 : -1, dir.z > 0.0 ? 1 : -1);
	const float3 tDelta = kVoxelSize / max(abs(dir), 1e-6);
	float3 tMax = (dir > 0.0 ? floor(p) + 1.0 - p : p - floor(p)) * tDelta;
	const int3 dims = (int3)(GridDims * kBrickVoxels);
	bool open = true;
	[loop] for (uint i = 0; open && i < kNearSteps; ++i)
	{
		uint axis = 2;
		if (tMax.x < tMax.y && tMax.x < tMax.z) {
			axis = 0;
		} else if (tMax.y < tMax.z) {
			axis = 1;
		}
		const float3 pick = float3(axis == 0, axis == 1, axis == 2);
		if (dot(tMax, pick) >= kNearReach) {
			break;
		}
		v += stepDir * (int3)pick;
		tMax += tDelta * pick;
		if (any(v < 0) || any(v >= dims)) {
			open = false;
			break;
		}
		const uint brick = BrickMap.Load(int4(v >> 3, 0));
		if (brick == 0) {
			continue;
		}
		const uint3 local = (uint3)v & 7u;
		const uint cell = (brick - 1) * kBrickCells + CellIndex(local);
		const uint info = CellInfo[cell];
		const uint bit = (local.x & 1u) | ((local.y & 1u) << 1) | ((local.z & 1u) << 2);
		if (cell == ownCell || ((info >> bit) & 1u) == 0) {
			continue;
		}
		const uint seen = (2 * axis + (dot(dir, pick) < 0.0 ? 1u : 0u)) ^ 1u;
		const float a = 1.0 - CellOpen(info);
		[branch] if ((info >> 8) & (1u << seen)) {
			AddFace(cell * kCellFaces + seen, weight * (1.0 - alpha) * a);
		}
		alpha += (1.0 - alpha) * a;
		open = alpha < kConeOpaque;
	}
	return open;
}

// EnteredSample, opacity only
float EnteredAlpha(uint info, uint s, float cellMin, float3 origin, uint axis)
{
	const float normal = kFaceNormal[s ^ 1u][axis];
	const float plane = cellMin + (normal > 0.0 ? kCellSize : 0.0);
	uint solid = info & 255u;
	if ((origin[axis] - plane) * normal <= 0.0) {
		const float local = (origin[axis] - cellMin) / kVoxelSize;
		const bool ahead = normal < 0.0 ? local < 1.0 : local > 1.0;
		const uint layerMask = axis == 0 ? 0x55u : (axis == 1 ? 0x33u : 0x0Fu);
		solid = ahead && local >= 0.0 && local <= 2.0 ? solid & (normal < 0.0 ? layerMask << (1u << axis) : layerMask) : 0u;
	}
	return CellCoverage(solid, axis) * (1.0 - CellOpen(info));
}

// ConeTrace, hits only
void RecordCone(float3 origin, float3 dir, uint ownCell, float weight)
{
	float alpha = 0;
	const bool open = RecordNear(origin, dir, ownCell, weight, alpha);
	float t = kNearReach;
	const uint3 s = uint3(0, 2, 4) + (dir < 0.0 ? 1u : 0u);
	const float3 w = saturate(abs(dir) * 2.0);
	[loop] for (uint i = 0; open && i < kConeSteps && t < kConeReach && alpha < kConeOpaque; ++i)
	{
		const float3 pos = origin + dir * t;
		const bool coarse = 2.0 * kConeTan * t >= kBrickSize && !OriginInsideBrick(pos, dir, origin);
		t += coarse ? kBrickSize : kCellSize;
		const float3 g = (pos - GridOrigin) / kBrickSize;
		if (any(g < 0.0) || any(g >= (float3)GridDims)) {
			break;
		}
		const uint3 b = (uint3)g;
		const uint brick = BrickMap.Load(int4(b, 0));
		if (brick == 0) {
			continue;
		}
		const uint3 local = min((uint3)((g - b) * kBrickVoxels), kBrickVoxels - 1);
		const uint cell = (brick - 1) * kBrickCells + CellIndex(local);
		const float3 cellMin = GridOrigin + (float3)b * kBrickSize + (float3)(local >> 1) * kCellSize;
		const uint info = CellInfo[cell];
		float3 a = 0;
		[unroll] for (uint x = 0; x < 3; ++x)
		{
			if (dir[x] != 0.0) {
				a[x] = coarse ? MipAlpha(BrickMip[(brick - 1) * kMipWords + 6 + x], s[x]) : EnteredAlpha(info, s[x], cellMin[x], origin, x);
			}
		}
		const float stopped = max(max(a.x * w.x, a.y * w.y), a.z * w.z);
		const float share = weight * (1.0 - alpha) * stopped / max(dot(w, a), 1e-4);
		[unroll] for (uint y = 0; y < 3; ++y)
		{
			const uint seen = s[y] ^ 1u;
			[branch] if (coarse && a[y] > 0.0) {
				AddBrick(brick - 1, s[y], share * w[y]);
			}
			[branch] if (!coarse && a[y] > 0.0 && ((info >> 8) & (1u << seen)) != 0) {
				AddFace(cell * kCellFaces + seen, share * w[y] * a[y]);
			}
		}
		alpha += (1.0 - alpha) * stopped;
	}
}

// a side's six cones, as gatherList
void RecordSide(uint e)
{
	const uint cell = e / kCellSides;
	const uint info = CellInfo[cell];
	const float3 n = SideNormal((info >> 8) & 63u, e - cell * kCellSides);
	if (dot(n, n) <= 0.5) {
		return;
	}
	const uint brick = cell / kBrickCells;
	const uint local = cell - brick * kBrickCells;
	const uint3 c = uint3(local & 3u, (local >> 2) & 3u, local >> 4);
	const uint3 brickCoord = UnpackBrick(BrickCoords[brick]);
	const float3 brickMin = GridOrigin + (float3)brickCoord * kBrickSize;
	const int3 cellCoord = (int3)(brickCoord * 4 + c);
	const float3 origin = brickMin + (c * 2 + SideCentre(cellCoord, info & 255u, n)) * kVoxelSize + n * kVoxelSize;
	const float weights = ConeWeightSum(n, cellCoord);
	[loop] for (uint cone = 0; cone <= kSideCones; ++cone)
	{
		const float3 dir = ConeDirection(n, cone, cellCoord);
		RecordCone(origin, dir, cell, ConeWeight(n, dir, cone) / weights);
	}
}

// counts every side's hits first, then writes them once the buffer is made; one shader so both walk the same
[numthreads(kSpreadThreads, 1, 1)] void recordHits(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint count = ListCount.Load(24);
	const uint group = gid.y * kListWidth + gid.x;
	const uint groups = (count + kSpreadThreads - 1) / kSpreadThreads;
	const uint entry = group * kSpreadThreads + gi;
	// whole ranges, every nth group leaves most of the gpu idle
	if (entry >= count || group * kHitSlices / groups != HitSlice) {
		return;
	}
	if (HitWrite) {
		const uint2 span = HitSpansOut[entry];
		// a driver can swap the shader between counting and writing, never write past what was counted
		hitRoom = uint2(span.y & 0xFFFFu, span.y >> 16);
		hitStart = uint2(span.x, span.x + hitRoom.x);
	}
	RecordSide(SideList[entry]);
	[branch] if (!HitWrite) {
		uint start;
		InterlockedAdd(HitWords[0], brickHits + faceHits * 2, start);
		HitSpansOut[entry] = uint2(start, brickHits | (faceHits << 16));
	}
}

// the same light as gatherList, from the recorded hits
[numthreads(kSpreadThreads, 1, 1)] void gatherHits(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint entry = (gid.y * kListWidth + gid.x) * kSpreadThreads + gi;
	if (entry >= ListCount.Load(24)) {
		return;
	}
	const uint2 span = HitSpans[entry];
	const uint bricks = span.y & 0xFFFFu;
	const uint faces = span.y >> 16;
	float3 sum = 0;
	// four reads at once, waiting on memory is most of the cost
	[loop] for (uint i = 0; i < bricks; i += 4)
	{
		const uint4 hits = Hits.Load4((span.x + i) * 4);
		const float4 shares = i + uint4(0, 1, 2, 3) < bricks ? UnpackShares(hits) : 0.0;
		const uint4 at = ((hits >> 3) & (BrickCap - 1)) * kMipWords + (hits & 7u);
		sum += UnpackRadiance(BrickMip[at.x]) * shares.x;
		sum += UnpackRadiance(BrickMip[at.y]) * shares.y;
		sum += UnpackRadiance(BrickMip[at.z]) * shares.z;
		sum += UnpackRadiance(BrickMip[at.w]) * shares.w;
	}
	[loop] for (uint j = 0; j < faces; j += 2)
	{
		const uint4 hits = Hits.Load4((span.x + bricks + j * 2) * 4);
		const bool pair = j + 1 < faces;
		sum += UnpackRadiance(CellRadiance[hits.x]) * asfloat(hits.y);
		sum += UnpackRadiance(CellRadiance[pair ? hits.z : hits.x]) * (pair ? asfloat(hits.w) : 0.0);
	}
	const uint packed = PackRadiance(sum);
	const uint e = SideList[entry];
	const uint cell = e / kCellSides;
	CellBounce[e] = packed;
	// no side 1 of its own: side 0 fills both
	const float3 n1 = SideNormal((CellInfo[cell] >> 8) & 63u, 1);
	if (e == cell * kCellSides && dot(n1, n1) <= 0.5) {
		CellBounce[e + 1] = packed;
	}
}

groupshared float3 sideOrigin[kGatherSides];
groupshared int3 sideCell[kGatherSides];
groupshared float3 coneLight[kGatherThreads];
groupshared float coneWeight[kGatherThreads];

// the listed sides, ten to a group, one thread per cone; the cones summed in the same order as main
[numthreads(kGatherThreads, 1, 1)] void gatherList(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint slot = gi / 6;
	const uint cone = gi - slot * 6;
	const uint entry = (gid.y * kListWidth + gid.x) * kGatherSides + slot;
	const bool valid = slot < kGatherSides && entry < ListCount.Load(24);
	uint e = 0;
	uint cell = 0;
	uint front = 0;
	float3 n = 0;
	if (valid) {
		e = SideList[entry];
		cell = e / kCellSides;
		front = (CellInfo[cell] >> 8) & 63u;
		n = SideNormal(front, e - cell * kCellSides);
		if (cone == 0) {
			const uint brick = cell / kBrickCells;
			const uint local = cell - brick * kBrickCells;
			const uint3 c = uint3(local & 3u, (local >> 2) & 3u, local >> 4);
			const uint3 brickCoord = UnpackBrick(BrickCoords[brick]);
			const float3 brickMin = GridOrigin + (float3)brickCoord * kBrickSize;
			const int3 cellCoord = (int3)(brickCoord * 4 + c);
			sideOrigin[slot] = brickMin + (c * 2 + SideCentre(cellCoord, CellInfo[cell] & 255u, n)) * kVoxelSize;
			sideCell[slot] = cellCoord;
		}
	}
	GroupMemoryBarrierWithGroupSync();
	float3 light = 0;
	float weight = 0;
	if (valid && dot(n, n) > 0.5) {
		const float3 origin = sideOrigin[slot] + n * kVoxelSize;
		const float3 dir = ConeDirection(n, cone, sideCell[slot]);
		weight = ConeWeight(n, dir, cone);
		light = ConeTrace(origin, dir, cell);
	}
	coneLight[gi] = light;
	coneWeight[gi] = weight;
	GroupMemoryBarrierWithGroupSync();
	if (valid && cone == 0) {
		const uint first = slot * 6;
		float3 sum = 0;
		float weights = 0;
		[unroll] for (uint k = 0; k <= kSideCones; ++k)
		{
			sum += coneWeight[first + k] * coneLight[first + k];
			weights += coneWeight[first + k];
		}
		const uint packed = PackRadiance(sum / max(weights, 1e-4));
		CellBounce[e] = packed;
		// a side 0 without a side 1 of its own fills both, as main does
		const float3 n1 = SideNormal(front, 1);
		if (e == cell * kCellSides && dot(n1, n1) <= 0.5) {
			CellBounce[e + 1] = packed;
		}
	}
}
