// interior voxels: spreads each surface cell's gathered light along its surface, one round per dispatch
// a side averages with the neighbouring cells its surface carries on into, never through solid, so walls keep the light apart

#include "Common/Math.hlsli"
#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> BrickCoords : register(t0);
StructuredBuffer<uint> CellInfo : register(t1);
Texture3D<uint> BrickMap : register(t2);
StructuredBuffer<uint> SourceBounce : register(t3);  // RGB9E5, kCellSides per cell

RWStructuredBuffer<uint> DestBounce : register(u0);

// the surface sides the gather listed this frame
ByteAddressBuffer ListCount : register(t4);
StructuredBuffer<uint> SideList : register(t5);  // cell * kCellSides + side
StructuredBuffer<uint> Links : register(t6);     // per listed side: bits 0-3 the neighbours its surface carries on into, bits 4-7 the side each one reads
RWStructuredBuffer<uint> LinksOut : register(u1);

static const uint kListWidth = 1024;
static const uint kSpreadThreads = 64;

// a cell's info by grid cell coordinate, 0 when there is none
uint CellAt(int3 ci, out uint index)
{
	uint info = 0;
	index = 0;
	if (all(ci >= 0) && all(ci < (int3)(GridDims * 4))) {
		const uint brick = BrickMap.Load(int4(ci >> 2, 0));
		if (brick != 0) {
			const uint3 inBrick = (uint3)ci & 3u;
			index = (brick - 1) * kBrickCells + inBrick.x + 4 * (inBrick.y + 4 * inBrick.z);
			info = CellInfo[index];
		}
	}
	return info;
}

// a cell's voxels that are solid with air in front along +a or -a: front is the cell beyond it on that side
uint Exposed(uint solid, uint beyond, uint axis, bool up)
{
	uint result = 0;
	[unroll] for (uint v = 0; v < 8; ++v)
	{
		const uint bit = (v >> axis) & 1u;
		const uint other = v ^ (1u << axis);
		const bool inside = up ? bit == 0 : bit == 1;
		const bool solidFront = inside ? ((solid >> other) & 1u) != 0 : ((beyond >> other) & 1u) != 0;
		if (((solid >> v) & 1u) != 0 && !solidFront) {
			result |= 1u << v;
		}
	}
	return result;
}

// true when an exposed voxel on c's boundary toward d meets an exposed voxel of the neighbour, at most one layer apart along the normal
bool Carries(uint exposedC, uint exposedN, uint axis, uint dAxis, bool dUp)
{
	const uint wAxis = 3 - axis - dAxis;
	bool result = false;
	[unroll] for (uint w = 0; w < 2; ++w)
	{
		[unroll] for (uint lc = 0; lc < 2; ++lc)
		{
			[unroll] for (uint ln = 0; ln < 2; ++ln)
			{
				const uint vc = ((dUp ? 1u : 0u) << dAxis) | (w << wAxis) | (lc << axis);
				const uint vn = ((dUp ? 0u : 1u) << dAxis) | (w << wAxis) | (ln << axis);
				if (((exposedC >> vc) & 1u) != 0 && ((exposedN >> vn) & 1u) != 0) {
					result = true;
				}
			}
		}
	}
	return result;
}

// the neighbour cell along in-plane step k (+u -u +w -w) of a side whose normal is along axis
int3 NeighbourStep(uint axis, uint k)
{
	const uint dAxis = (axis + 1 + (k >> 1)) % 3;
	return int3(dAxis == 0, dAxis == 1, dAxis == 2) * ((k & 1u) == 0 ? 1 : -1);
}

// the neighbours a side's surface carries on into, worked out once a frame: bits 0-3 which, bits 4-7 the side each one reads
uint SideLinks(int3 cellCoord, uint solid, float3 n)
{
	const float3 an = abs(n);
	if (max(an.x, max(an.y, an.z)) < 0.99) {
		return 0;
	}
	const uint axis = an.x > 0.99 ? 0 : (an.y > 0.99 ? 1 : 2);
	const int3 e = int3(axis == 0, axis == 1, axis == 2);
	const bool up = dot(n, (float3)e) > 0.0;
	const int3 front = up ? e : -e;
	uint frontIndex;
	const uint exposedC = Exposed(solid, CellAt(cellCoord + front, frontIndex) & 255u, axis, up);
	uint links = 0;
	[unroll] for (uint k = 0; k < 4; ++k)
	{
		const uint dAxis = (axis + 1 + (k >> 1)) % 3;
		const bool dUp = (k & 1u) == 0;
		const int3 d = NeighbourStep(axis, k);
		uint index;
		const uint info = CellAt(cellCoord + d, index);
		const uint frontN = (info >> 8) & 63u;
		if (frontN != 0) {
			const uint side = dot(SideNormal(frontN, 1), n) > 0.9 ? 1u : 0u;
			if (dot(SideNormal(frontN, side), n) > 0.9) {
				uint beyondIndex;
				const uint exposedN = Exposed(info & 255u, CellAt(cellCoord + d + front, beyondIndex) & 255u, axis, up);
				if (Carries(exposedC, exposedN, axis, dAxis, dUp)) {
					links |= (1u << k) | (side << (4 + k));
				}
			}
		}
	}
	return links;
}

// one side's light averaged with the cells its surface carries on into
float3 Spread(int3 cellCoord, uint solid, float3 n, float3 own)
{
	const float3 an = abs(n);
	if (max(an.x, max(an.y, an.z)) < 0.99) {
		return own;
	}
	const uint axis = an.x > 0.99 ? 0 : (an.y > 0.99 ? 1 : 2);
	const int3 e = int3(axis == 0, axis == 1, axis == 2);
	const bool up = dot(n, (float3)e) > 0.0;
	const int3 front = up ? e : -e;
	uint frontIndex;
	const uint exposedC = Exposed(solid, CellAt(cellCoord + front, frontIndex) & 255u, axis, up);
	float3 sum = own;
	float count = 1.0;
	[unroll] for (uint k = 0; k < 4; ++k)
	{
		const uint dAxis = (axis + 1 + (k >> 1)) % 3;
		const bool dUp = (k & 1u) == 0;
		const int3 d = int3(dAxis == 0, dAxis == 1, dAxis == 2) * (dUp ? 1 : -1);
		uint index;
		const uint info = CellAt(cellCoord + d, index);
		const uint frontN = (info >> 8) & 63u;
		if (frontN != 0) {
			const uint side = dot(SideNormal(frontN, 1), n) > 0.9 ? 1u : 0u;
			if (dot(SideNormal(frontN, side), n) > 0.9) {
				uint beyondIndex;
				const uint exposedN = Exposed(info & 255u, CellAt(cellCoord + d + front, beyondIndex) & 255u, axis, up);
				if (Carries(exposedC, exposedN, axis, dAxis, dUp)) {
					sum += UnpackRadiance(SourceBounce[index * kCellSides + side]);
					count += 1.0;
				}
			}
		}
	}
	return sum / count;
}

[numthreads(kBrickCells, 1, 1)] void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
	const uint brick = gid.x;
	const uint cell = brick * kBrickCells + gi;
	const uint info = CellInfo[cell];
	const uint front = (info >> 8) & 63u;
	if (front == 0) {
		return;
	}
	const uint3 c = uint3(gi & 3u, (gi >> 2) & 3u, gi >> 4);
	const int3 cellCoord = (int3)(UnpackBrick(BrickCoords[brick]) * 4 + c);
	const float3 own0 = UnpackRadiance(SourceBounce[cell * kCellSides]);
	const float3 own1 = UnpackRadiance(SourceBounce[cell * kCellSides + 1]);
	const float3 n0 = SideNormal(front, 0);
	const float3 n1 = SideNormal(front, 1);
	float3 b0 = own0;
	if (dot(n0, n0) > 0.5) {
		b0 = Spread(cellCoord, info & 255u, n0, own0);
	}
	float3 b1 = own1;
	if (dot(n1, n1) > 0.5) {
		b1 = Spread(cellCoord, info & 255u, n1, own1);
	}
	DestBounce[cell * kCellSides] = PackRadiance(b0);
	DestBounce[cell * kCellSides + 1] = PackRadiance(b1);
}

	// the listed sides' links, one thread each, before the rounds
	[numthreads(kSpreadThreads, 1, 1)] void links(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint entry = (gid.y * kListWidth + gid.x) * kSpreadThreads + gi;
	if (entry >= ListCount.Load(24)) {
		return;
	}
	const uint e = SideList[entry];
	const uint cell = e / kCellSides;
	const uint info = CellInfo[cell];
	const uint brick = cell / kBrickCells;
	const uint local = cell - brick * kBrickCells;
	const uint3 c = uint3(local & 3u, (local >> 2) & 3u, local >> 4);
	const int3 cellCoord = (int3)(UnpackBrick(BrickCoords[brick]) * 4 + c);
	const float3 n = SideNormal((info >> 8) & 63u, e - cell * kCellSides);
	uint result = 0;
	if (dot(n, n) > 0.5) {
		result = SideLinks(cellCoord, info & 255u, n);
	}
	LinksOut[entry] = result;
}

// the listed sides, one thread each, through the links: the same sum as main
[numthreads(kSpreadThreads, 1, 1)] void spreadList(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
	const uint entry = (gid.y * kListWidth + gid.x) * kSpreadThreads + gi;
	if (entry >= ListCount.Load(24)) {
		return;
	}
	const uint e = SideList[entry];
	const uint cell = e / kCellSides;
	const uint front = (CellInfo[cell] >> 8) & 63u;
	const float3 own = UnpackRadiance(SourceBounce[e]);
	const uint links = Links[entry];
	float3 sum = own;
	float count = 1.0;
	if ((links & 15u) != 0) {
		const uint brick = cell / kBrickCells;
		const uint local = cell - brick * kBrickCells;
		const uint3 c = uint3(local & 3u, (local >> 2) & 3u, local >> 4);
		const int3 cellCoord = (int3)(UnpackBrick(BrickCoords[brick]) * 4 + c);
		const float3 an = abs(SideNormal(front, e - cell * kCellSides));
		const uint axis = an.x > 0.99 ? 0 : (an.y > 0.99 ? 1 : 2);
		[unroll] for (uint k = 0; k < 4; ++k)
		{
			if (links & (1u << k)) {
				uint index;
				CellAt(cellCoord + NeighbourStep(axis, k), index);
				sum += UnpackRadiance(SourceBounce[index * kCellSides + ((links >> (4 + k)) & 1u)]);
				count += 1.0;
			}
		}
	}
	DestBounce[e] = PackRadiance(sum / count);
	// a side 1 with no normal of its own isn't listed: it copies through, as main does
	const float3 n1 = SideNormal(front, 1);
	if (e == cell * kCellSides && dot(n1, n1) <= 0.5) {
		DestBounce[e + 1] = PackRadiance(UnpackRadiance(SourceBounce[e + 1]));
	}
}
