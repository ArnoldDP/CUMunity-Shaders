// The light arriving at every open face of the voxel interior: trace shoots a fan of rays from each, pick records some of its hits and of those the same faces round it found far away, hits sums the record.

#include "Common/Math.hlsli"
#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> BrickCoords : register(t0);
StructuredBuffer<uint> CellInfo : register(t1);
Texture3D<uint> BrickMap : register(t2);
StructuredBuffer<uint> Faces : register(t3);         // InteriorFacesCS
StructuredBuffer<uint> FaceStart : register(t4);     // per cell, the place of its first open face in Faces
StructuredBuffer<uint> CellRadiance : register(t5);  // RGB9E5, kCellFaces per cell
StructuredBuffer<uint> Fan : register(t6);           // kRays words per face of the slice
ByteAddressBuffer Hits : register(t7);               // kPicks words per listed face: the face met and its share

RWStructuredBuffer<uint> OutFan : register(u0);
RWByteAddressBuffer OutHits : register(u1);
RWStructuredBuffer<uint> FaceGather : register(u2);  // RGB9E5, by place in Faces

#include "RadianceCascades/VoxelGrid.hlsli"

static const uint kRings = 8;  // a face's rays: one in each bin of equal cosine
static const uint kTurns = 16;
static const uint kRays = kRings * kTurns;
static const uint kRaySteps = 256;

// a fan's word: the face met, kFaceMask for no lit one; for how many cells' distance the hit can stand; the log2 of its light
static const uint kFarShift = 24;
static const uint kLightShift = 27;
static const float kFarStep = kCellSize * 1.5;  // a hit this far away, per cell between two faces, looks the same to both
static const float kLightLog = 18.0;

// a hit's word: the face met, then its share in nine bits, at most 1/4, over 16 powers of two
static const uint kShareBase = 0xDA0u;

static const int kRoundReach = 3;  // cells
static const uint kRoundWidth = 2 * kRoundReach + 1;
static const uint kRound = kRoundWidth * kRoundWidth;
static const uint kNoFace = 0xFFFFFFFFu;
static const float kMostOfOne = 0.2;  // of a face's light by one hit: a bright patch only one ray in the round found would make a blotch

uint Hash(uint x)
{
	x = (x ^ (x >> 16)) * 0x7feb352du;
	x = (x ^ (x >> 15)) * 0x846ca68bu;
	return x ^ (x >> 16);
}

float Random(uint x)
{
	return (Hash(x) & 0xFFFFu) / 65536.0;
}

uint PackShare(float share)
{
	const uint code = max((asuint(share) + 0x20000u) >> 18, kShareBase);
	return min(code - kShareBase, 0x1FFu);
}

float4 UnpackShares(uint4 hits)
{
	return asfloat(((hits >> kFaceBits) + kShareBase) << 18);
}

float FanLight(uint word)
{
	const uint code = word >> kLightShift;
	return code != 0 ? exp2(code - kLightLog) : 0.0;
}

// A ray's direction: 4 x 4 cells side by side look through different points of its bin.
float3 RayDirection(uint ray, uint face, int3 at)
{
	static const uint order[16] = { 0, 8, 2, 10, 12, 4, 14, 6, 3, 11, 1, 9, 15, 7, 13, 5 };
	const uint axis = face >> 1;
	const uint3 pattern = (uint3)at & 3u;
	const uint cell = pattern[(axis + 1) % 3] + 4 * pattern[(axis + 2) % 3];
	const float2 jitter = (float2(order[cell], order[(cell * 7 + 5) & 15u]) + 0.5) / 16.0;
	const uint ring = ray / kTurns;
	const float r2 = (ring + jitter.x) / kRings;
	const float phi = (ray % kTurns + jitter.y + ring * 0.5) * (Math::TAU / kTurns);
	const float3 ea = AxisStep(axis);
	return (ea.zxy * cos(phi) + ea.yzx * sin(phi)) * sqrt(r2) + kFaceNormal[face] * sqrt(1.0 - r2);
}

// The middle of the air voxel before one of a face's open voxels, the pick-th of them, in voxels.
float3 StartVoxel(uint open, uint pick, uint face, int3 at)
{
	[loop] for (uint i = 0; i < pick; ++i)
		open &= open - 1u;
	const uint bit = firstbitlow(open);
	return at * 2 + int3(bit & 1u, (bit >> 1) & 1u, bit >> 2) + kFaceNormal[face] + 0.5;
}

// The first solid voxel along a ray, a step for an empty brick, a step for an empty cell; a cutout lets through what its texture leaves open.
// Returns the face met, kFaceMask for one no surface looks out of or none at all, and the distance.
uint WalkRay(float3 p, float3 dir, uint ownCell, float chance, out float distance)
{
	dir = (dir >= 0.0 ? 1.0 : -1.0) * max(abs(dir), 1e-6);
	const float3 inverse = 1.0 / dir;
	int3 voxel = (int3)floor(p);
	uint face = kFaceMask;
	uint axis = 0;
	float t = 0;
	float open = 1;
	distance = 1e9;
	[loop] for (uint i = 0; i < kRaySteps; ++i)
	{
		if (any(voxel < 0) || any(voxel >= (int3)(GridDims * kBrickVoxels)))
			break;
		uint cell;
		int size = kBrickVoxels;
		[branch] if (FindCell(voxel >> 1, cell))
		{
			const uint info = cell == ownCell ? 0u : CellInfo[cell];
			if ((info >> VoxelInCell((uint3)voxel)) & 1u) {
				open *= CellOpen(info);
				if (open <= chance) {
					const uint seen = 2 * axis + (dir[axis] > 0.0 ? 1u : 0u);
					face = (CellFront(info) >> seen) & 1u ? cell * kCellFaces + seen : kFaceMask;
					distance = t * kVoxelSize;
					break;
				}
			}
			size = CellSolid(info) == 0 ? 2 : 1;
		}
		const int3 low = voxel & ~(size - 1);
		const float3 exits = (low + (dir > 0.0 ? size : 0) - p) * inverse;
		axis = exits.x < exits.y && exits.x < exits.z ? 0 : (exits.y < exits.z ? 1 : 2);
		t = min(exits.x, min(exits.y, exits.z));
		voxel = AxisStep(axis) != 0 ? (dir > 0.0 ? low + size : low - 1) : clamp((int3)floor(p + dir * t), low, low + size - 1);
	}
	return face;
}

[numthreads(kRays, 1, 1)] void trace(uint3 gid : SV_GroupID, uint ray : SV_GroupIndex) {
	const uint entry = SliceFirst + gid.x;
	if (entry >= FaceCount)
		return;
	const uint listed = Faces[entry] & kFaceMask;
	const uint cell = listed / kCellFaces;
	const uint face = listed % kCellFaces;
	const int3 at = CellCoord(BrickCoords[cell / kBrickCells], cell);
	const uint open = OpenVoxels(CellInfo[cell], at, face);
	const float3 start = StartVoxel(open, (ray + (Hash(listed) >> 5)) % max(countbits(open), 1u), face, at);
	float distance;
	const uint met = WalkRay(start, RayDirection(ray, face, at), cell, Random(Hash(listed) + ray * 77u + 5u), distance);
	uint light = 0;
	[branch] if (met != kFaceMask)
	{
		const float luminance = dot(UnpackRadiance(CellRadiance[met]), float3(0.2126, 0.7152, 0.0722));
		light = luminance > 0.0 ? (uint)clamp(floor(log2(luminance) + 0.5) + kLightLog, 1.0, 31.0) : 0u;
	}
	OutFan[gid.x * kRays + ray] = met | ((uint)min(distance / kFarStep, 7.0) << kFarShift) | (light << kLightShift);
}

groupshared uint gRound[kRound];  // the faces whose hits a face takes: place in the slice | distance in cells << 16
groupshared uint gCount;
groupshared float2 gBin[kRays];  // the share of the rays that met a lit face, the light they bring

bool SeeEachOther(float3 a, float3 b)
{
	bool open = true;
	[unroll] for (uint i = 1; i <= 3; ++i)
		open = open && !SolidVoxel((int3)floor(lerp(a, b, i * 0.25)));
	return open;
}

// The word a face of the round has for a ray, and whether it can stand for the face's own.
bool TakeWord(uint slot, uint ray, uint own, out uint word)
{
	const uint other = gRound[slot];
	word = Fan[(other & 0xFFFFu) * kRays + ray];
	return min((own >> kFarShift) & 7u, (word >> kFarShift) & 7u) >= (other >> 16);
}

[numthreads(kRays, 1, 1)] void pick(uint3 gid : SV_GroupID, uint ray : SV_GroupIndex) {
	const uint entry = SliceFirst + gid.x;
	if (entry >= FaceCount)
		return;
	const uint listed = Faces[entry] & kFaceMask;
	const uint cell = listed / kCellFaces;
	const uint face = listed % kCellFaces;
	const int3 at = CellCoord(BrickCoords[cell / kBrickCells], cell);
	const uint open = OpenVoxels(CellInfo[cell], at, face);

	// the same faces round this one, in its plane, that it can see
	[branch] if (ray < kRound)
	{
		const int2 offset = int2(ray % kRoundWidth, ray / kRoundWidth) - kRoundReach;
		const int3 next = InPlane(at, face >> 1, offset);
		uint found = kNoFace;
		uint beside;
		[branch] if (all(offset == 0))
			found = gid.x;
		else if (FindCell(next, beside) && ((CellOpenFaces(CellInfo[beside]) >> face) & 1u))
		{
			const uint place = ListedFace(FaceStart[beside], CellInfo[beside], face) - SliceFirst;
			const uint nextOpen = OpenVoxels(CellInfo[beside], next, face);
			[branch] if (place < min(kSliceFaces, FaceCount - SliceFirst))
				found = SeeEachOther(StartVoxel(open, countbits(open) / 2, face, at), StartVoxel(nextOpen, countbits(nextOpen) / 2, face, next)) ? place | ((uint)round(length((float2)offset)) << 16) : kNoFace;
		}
		gRound[ray] = found;
	}
	GroupMemoryBarrierWithGroupSync();
	[branch] if (ray == 0)
	{
		uint count = 0;
		[loop] for (uint i = 0; i < kRound; ++i)
		{
			const uint found = gRound[i];
			if (found != kNoFace)
				gRound[count++] = found;
		}
		gCount = count;
	}
	// a word no hit takes reads past the faces' end, as nothing
	if (ray < kPicks)
		OutHits.Store((entry * kPicks + ray) * 4, kFaceMask);
	AllMemoryBarrierWithGroupSync();

	const uint count = gCount;
	const uint own = Fan[gid.x * kRays + ray];
	uint word;
	float hits = 0;
	float2 bin = 0;
	[loop] for (uint j = 0; j < count; ++j)
	{
		if (TakeWord(j, ray, own, word)) {
			hits += 1.0;
			bin += (word & kFaceMask) != kFaceMask ? float2(1.0, FanLight(word)) : 0.0;
		}
	}
	gBin[ray] = bin / hits;
	GroupMemoryBarrierWithGroupSync();

	float2 all = 0;
	[loop] for (uint k = 0; k < kRays; ++k)
		all += gBin[k];
	const float most = kMostOfOne * all.y * hits;
	bin.y = 0;
	[loop] for (uint l = 0; l < count; ++l)
	{
		if (TakeWord(l, ray, own, word) && (word & kFaceMask) != kFaceMask)
			bin.y += min(FanLight(word), most);
	}
	GroupMemoryBarrierWithGroupSync();
	gBin[ray].y = bin.y / hits;
	GroupMemoryBarrierWithGroupSync();

	float2 before = 0;
	all = 0;
	[loop] for (uint m = 0; m < kRays; ++m)
	{
		before += m < ray ? gBin[m] : 0.0;
		all += gBin[m];
	}
	if (all.x <= 0.0)
		return;

	// kPicks steps of equal size through the hits, half of each by the light they bring and half by their number alone: lights may come and go later
	const float even = max(all.y / all.x, 1e-7);
	const float stride = (all.y + even * all.x) / kPicks;
	float to = (before.y + even * before.x) / stride - Random(listed + 99u);
	[loop] for (uint i = 0; i < count; ++i)
	{
		if (!TakeWord(i, ray, own, word) || (word & kFaceMask) == kFaceMask)
			continue;
		const float found = FanLight(word);
		const float light = found + even;
		const float from = to;
		to += min(1.0, most / max(found, 1e-20)) * light / (hits * stride);
		const uint last = min((uint)max(ceil(to), 0.0), kPicks);
		[loop] for (uint p = (uint)max(ceil(from), 0.0); p < last; ++p)
			OutHits.Store((entry * kPicks + p) * 4, (word & kFaceMask) | (PackShare(stride / (light * kRays)) << kFaceBits));
	}
}

	[numthreads(kFaceThreads, 1, 1)] void hits(uint entry : SV_DispatchThreadID)
{
	if (entry >= FaceCount)
		return;
	float3 sum = 0;
	// four reads at once, waiting on memory is most of the cost
	[loop] for (uint i = 0; i < kPicks; i += 4)
	{
		const uint4 words = Hits.Load4((entry * kPicks + i) * 4);
		const float4 shares = UnpackShares(words);
		const uint4 met = words & kFaceMask;
		sum += UnpackRadiance(CellRadiance[met.x]) * shares.x;
		sum += UnpackRadiance(CellRadiance[met.y]) * shares.y;
		sum += UnpackRadiance(CellRadiance[met.z]) * shares.z;
		sum += UnpackRadiance(CellRadiance[met.w]) * shares.w;
	}
	FaceGather[entry] = PackRadiance(sum);
}
