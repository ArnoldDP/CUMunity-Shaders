// interior voxels: which surface cells a new or moved light reaches, one group per brick around the light, one thread per cell

#include "LightLimitFix/Attenuation.hlsli"
#include "RadianceCascades/Voxels.hlsli"

struct Job
{
	uint slot;
	uint key;         // as kept in a brick's light list
	uint groupStart;  // this light's first group
	uint brickMin;    // packed
	uint brickDims;   // packed
	uint mapSlice;    // the engine's shadow map slice of a spot shadow light, kNoMap for the voxel walk
	float mapBias;
	uint pad;
	float4 mapRows[4];  // world to the light's clip space, row vectors (shadowmapDescriptors[0].lightTransform)
};

Texture3D<uint> BrickMap : register(t0);
StructuredBuffer<uint> Occupancy : register(t1);
StructuredBuffer<uint> CellInfo : register(t2);
StructuredBuffer<LightLimitFix::Light> Lights : register(t3);  // by slot
StructuredBuffer<Job> Jobs : register(t4);
StructuredBuffer<uint> SlotKeys : register(t5);   // the key each slot holds this frame, 0 when free
Texture2DArray<float> ShadowMaps : register(t6);  // the engine's shadow maps, drawn earlier this frame

RWStructuredBuffer<uint> BrickLights : register(u0);     // per brick, kBrickLights keys
RWStructuredBuffer<uint> CellVisibility : register(u1);  // per cell, kVisibilityWords words: the share of each brick light arriving, four bits each
RWStructuredBuffer<uint> VoxelTotals : register(u2);     // debug counters since the build

// the sun pass: one group per brick, one thread per cell
StructuredBuffer<uint> BrickCoords : register(t7);
RWStructuredBuffer<uint> CellSun : register(u3);     // per cell, the sun's share reaching each side, a byte each
StructuredBuffer<uint> CellInstance : register(t8);  // instance + 1 of the mesh covering the cell

static const uint kMaxShadowSteps = 256;
static const int kFixtureReach = 2;  // voxels searched around a light sitting inside its lantern or sconce
static const uint kNoMap = 0xFFFFFFFFu;
static const uint kMapSamples = 4;     // per axis over the lit face
static const float kFacingMin = 0.05;  // a face this edge-on to a light takes no part in the cell's share

groupshared uint gEntry;
groupshared float3 gStart;

uint FindJob(uint group)
{
	uint lo = 0;
	uint hi = JobCount;
	[loop] while (hi - lo > 1)
	{
		const uint mid = (lo + hi) >> 1;
		if (Jobs[mid].groupStart <= group) {
			lo = mid;
		} else {
			hi = mid;
		}
	}
	return lo;
}

bool Solid(int3 v)
{
	const uint brick = BrickMap.Load(int4((uint3)v >> 3, 0));
	if (brick == 0) {
		return false;
	}
	const uint bit = VoxelBit((uint3)v & 7u);
	return (Occupancy[(brick - 1) * kBrickWords + (bit >> 5)] & (1u << (bit & 31u))) != 0;
}

// how much a voxel stops: 0 open, 1 solid, an alpha tested cutout its texture's kept share; cell is the voxel's cell
float Block(int3 v, out uint cell)
{
	cell = 0xFFFFFFFFu;
	const uint brick = BrickMap.Load(int4((uint3)v >> 3, 0));
	if (brick == 0) {
		return 0.0;
	}
	const uint bit = VoxelBit((uint3)v & 7u);
	if ((Occupancy[(brick - 1) * kBrickWords + (bit >> 5)] & (1u << (bit & 31u))) == 0) {
		return 0.0;
	}
	cell = (brick - 1) * kBrickCells + CellIndex((uint3)v & 7u);
	return 1.0 - CellOpen(CellInfo[cell]);
}

// the surface a cutout voxel belongs to: its mesh, so a ray crossing one alpha tested sheet through several cells loses its share once
uint CutKey(uint cell)
{
	const uint instance = CellInstance[cell];
	return instance != 0 ? instance : (0x80000000u | cell);
}

// a light inside solid starts from the nearest open voxel, so its own fixture doesn't block it and the wall behind still does
float3 LightStart(float3 light)
{
	const int3 v = (int3)floor(light);
	if (!Solid(v)) {
		return light;
	}
	float best = 1e30;
	float3 start = light;
	[loop] for (int z = -kFixtureReach; z <= kFixtureReach; ++z)
	{
		[loop] for (int y = -kFixtureReach; y <= kFixtureReach; ++y)
		{
			[loop] for (int x = -kFixtureReach; x <= kFixtureReach; ++x)
			{
				const int3 n = v + int3(x, y, z);
				const float3 d = n + 0.5 - light;
				if (dot(d, d) < best && !Solid(n)) {
					best = dot(d, d);
					start = n + 0.5;
				}
			}
		}
	}
	return start;
}

// voxel walk from the light to the cell, the share of light arriving; reaching one voxel around the cell counts as lit, like a shadow bias
// a_solidFirst: a solid voxel blocks even inside the target box, so a wall beside the cell still shadows it
// a cutout lets its open share through, once per mesh it crosses
float Visible(float3 from, float3 to, int3 targetMin, int3 targetMax, bool a_solidFirst)
{
	float share = 1.0;
	uint lastCut = 0xFFFFFFFFu;
	float3 dir = to - from;
	const float tEnd = length(dir) + 2.0;
	dir = dir / max(length(dir), 1e-4);
	dir = abs(dir) < 1e-4 ? 1e-4 : dir;
	const float3 invDir = 1.0 / dir;
	const int3 stepDir = dir > 0 ? 1 : -1;
	const float3 tDelta = abs(invDir);
	int3 v = (int3)floor(from);
	float3 tMax = (v + (dir > 0 ? 1.0 : 0.0) - from) * invDir;
	[loop] for (uint i = 0; i < kMaxShadowSteps; ++i)
	{
		uint cell;
		const float block = Block(v, cell);
		const bool solid = block >= 1.0;
		if (a_solidFirst && solid) {
			return 0.0;
		}
		if (all(v >= targetMin) && all(v <= targetMax)) {
			return share;
		}
		if (solid) {
			return 0.0;
		}
		if (block > 0.0 && CutKey(cell) != lastCut) {
			share *= 1.0 - block;
			lastCut = CutKey(cell);
		}
		const int3 axis = tMax.x <= tMax.y && tMax.x <= tMax.z ? int3(1, 0, 0) : (tMax.y <= tMax.z ? int3(0, 1, 0) : int3(0, 0, 1));
		if (dot(tMax, axis) > tEnd) {
			return share;
		}
		v += stepDir * axis;
		tMax += tDelta * axis;
	}
	return share;
}

// a cell with no single open side: each face toward the light walks from its own open voxels and the cell takes the darkest, so a wall's room side never borrows its outside's light
float FacesVisible(float3 lightPos, uint info, int3 c)
{
	const uint front = (info >> 8) & 63u;
	const uint solid = info & 255u;
	const float3 toLight = normalize(lightPos - (GridOrigin + (c + 1.0) * kVoxelSize));
	float share = 1.0;
	bool facing = false;
	[loop] for (uint f = 0; f < kCellFaces; ++f)
	{
		if ((front & (1u << f)) == 0 || dot(kFaceNormal[f], toLight) <= kFacingMin) {
			continue;
		}
		float sum = 0.0;
		uint count = 0;
		[loop] for (uint v = 0; v < 8; ++v)
		{
			const int3 air = c + int3(v & 1u, (v >> 1) & 1u, v >> 2) + (int3)kFaceNormal[f];
			if (((solid >> v) & 1u) == 0 || Solid(air)) {
				continue;
			}
			sum += Visible(gStart, air + 0.5, air - 1, air + 1, true);
			++count;
		}
		if (count > 0) {
			share = min(share, sum / count);
			facing = true;
		}
	}
	return facing ? share : 0.0;
}

// the share of the cell's face toward the light that the engine's own shadow map lights, as LightLimitFix's spot shadow reads it: outside the frustum is dark
float MapLit(Job job, float3 lightPos, uint info, int3 c, float3 lit)
{
	const uint front = (info >> 8) & 63u;
	const float3 toLight = normalize(lightPos - (GridOrigin + lit * kVoxelSize));
	uint face = kCellFaces;
	float best = 0.0;
	[unroll] for (uint f = 0; f < kCellFaces; ++f)
	{
		const float d = dot(kFaceNormal[f], toLight);
		if ((front & (1u << f)) != 0 && d > best) {
			best = d;
			face = f;
		}
	}
	if (face == kCellFaces) {
		return 0.0;
	}
	const float3 n = kFaceNormal[face];
	const uint axis = face >> 1;
	const float3 normalAxis = kFaceNormal[axis * 2];
	const float3 tangentU = kFaceNormal[((axis + 1) % 3) * 2];
	const float3 tangentV = kFaceNormal[((axis + 2) % 3) * 2];
	const float side = dot(n, normalAxis);
	// the surface is where the solid meets the open voxel along the face; samples sit just off it
	float plane = dot(lit, normalAxis) + side * 0.55;
	[unroll] for (uint k = 1; k <= 2; ++k)
	{
		const float3 air = lit + n * k;
		if (!Solid((int3)floor(air))) {
			plane = floor(dot(air, normalAxis)) + (side > 0.0 ? 0.05 : 0.95);
			break;
		}
	}
	uint width;
	uint height;
	uint slices;
	ShadowMaps.GetDimensions(width, height, slices);
	uint litCount = 0;
	[loop] for (uint s = 0; s < kMapSamples * kMapSamples; ++s)
	{
		const float3 p = (float3)c * (1.0 - normalAxis) + normalAxis * plane + tangentU * ((s % kMapSamples + 0.5) * (2.0 / kMapSamples)) + tangentV * ((s / kMapSamples + 0.5) * (2.0 / kMapSamples));
		const float3 w = GridOrigin + p * kVoxelSize;
		const float4 clip = w.x * job.mapRows[0] + w.y * job.mapRows[1] + w.z * job.mapRows[2] + job.mapRows[3];
		if (clip.w <= 1e-4) {
			continue;
		}
		const float3 ndc = clip.xyz / clip.w;
		if (any(abs(ndc.xy) >= 1.0) || ndc.z < 0.0) {
			continue;
		}
		const uint2 texel = min((uint2)((ndc.xy * 0.5 + 0.5) * float2(width, height)), uint2(width - 1, height - 1));
		litCount += ShadowMaps.Load(int4(texel, job.mapSlice, 0)) >= ndc.z - job.mapBias ? 1u : 0u;
	}
	return litCount / (float)(kMapSamples * kMapSamples);
}

// the brick's entry for this light: the one its slot already holds, else a free or dead one
uint Claim(uint brick, Job job)
{
	const uint base = brick * kBrickLights;
	[loop] for (uint e = 0; e < kBrickLights; ++e)
	{
		const uint key = BrickLights[base + e];
		if (key != 0 && SlotOf(key) == job.slot) {
			uint was;
			InterlockedCompareExchange(BrickLights[base + e], key, job.key, was);
			if (was == key) {
				return e;
			}
		}
	}
	[loop] for (uint f = 0; f < kBrickLights; ++f)
	{
		const uint key = BrickLights[base + f];
		if (key == 0 || SlotOf(key) >= LightCount || SlotKeys[SlotOf(key)] != key) {
			uint was;
			InterlockedCompareExchange(BrickLights[base + f], key, job.key, was);
			if (was == key) {
				return f;
			}
		}
	}
	return kBrickLights;
}

[numthreads(kBrickCells, 1, 1)] void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
	const uint group = gid.y * GroupsX + gid.x;
	const Job job = Jobs[FindJob(group)];
	const uint local = group - job.groupStart;
	const uint3 dims = UnpackBrick(job.brickDims);
	if (local >= dims.x * dims.y * dims.z) {
		return;
	}
	const uint3 b = UnpackBrick(job.brickMin) + uint3(local % dims.x, (local / dims.x) % dims.y, local / (dims.x * dims.y));
	const uint brickId = BrickMap.Load(int4(b, 0));
	if (brickId == 0) {
		return;
	}
	const LightLimitFix::Light light = Lights[job.slot];
	const float3 brickMin = GridOrigin + (float3)b * kBrickSize;
	const float3 d = light.positionWS.xyz - clamp(light.positionWS.xyz, brickMin, brickMin + kBrickSize);
	if (dot(d, d) >= light.radius * light.radius) {
		return;
	}
	const uint brick = brickId - 1;
	if (gi == 0) {
		gEntry = Claim(brick, job);
		gStart = LightStart((light.positionWS.xyz - GridOrigin) / kVoxelSize);
	}
	GroupMemoryBarrierWithGroupSync();
	const uint entry = gEntry;
	if (entry >= kBrickLights) {
		if (gi == 0) {
			InterlockedAdd(VoxelTotals[kStatClaimFails], 1u);
		}
		return;
	}

	const uint cell = brick * kBrickCells + gi;
	const uint info = CellInfo[cell];
	float arriving = 0.0;
	if (((info >> 8) & 63u) != 0 && job.mapSlice != kNoMap) {
		const int3 c = (int3)(b * kBrickVoxels) + 2 * int3(gi & 3u, (gi >> 2) & 3u, gi >> 4);
		arriving = MapLit(job, light.positionWS.xyz, info, c, c + SolidCentre(info & 255u));
	} else if (((info >> 8) & 63u) != 0) {
		const int3 c = (int3)(b * kBrickVoxels) + 2 * int3(gi & 3u, (gi >> 2) & 3u, gi >> 4);
		const float3 lit = c + SolidCentre(info & 255u);
		// the open voxel in front of the surface; a thin wall's cell, facing both ways, keeps the box round the cell
		const float3 n = FrontNormal((info >> 8) & 63u);
		bool aimed = false;
		float3 air = lit;
		if (dot(n, n) > 0.25) {
			const float3 dir = normalize(n);
			[unroll] for (uint k = 1; k <= 2 && !aimed; ++k)
			{
				air = lit + dir * k;
				aimed = !Solid((int3)floor(air));
			}
		}
		if (aimed) {
			const int3 a = (int3)floor(air);
			arriving = Visible(gStart, air, a - 1, a + 1, true);
		} else {
			arriving = FacesVisible(light.positionWS.xyz, info, c);
		}
	}
	// only this light's job writes its four bits of the cell
	const uint word = cell * kVisibilityWords + (entry >> 3);
	const uint shift = (entry & 7u) * 4;
	InterlockedAnd(CellVisibility[word], ~(15u << shift));
	InterlockedOr(CellVisibility[word], ((uint)round(saturate(arriving) * 15.0)) << shift);
}

// the sun's share reaching a point: a voxel walk toward it until it leaves the grid, cutouts letting their open share through
float SunShare(float3 from, float3 dir)
{
	float share = 1.0;
	uint lastCut = 0xFFFFFFFFu;
	dir = abs(dir) < 1e-4 ? 1e-4 : dir;
	const float3 invDir = 1.0 / dir;
	const int3 stepDir = dir > 0 ? 1 : -1;
	const float3 tDelta = abs(invDir);
	const int3 gridMax = (int3)(GridDims * kBrickVoxels);
	int3 v = (int3)floor(from);
	float3 tMax = (v + (dir > 0 ? 1.0 : 0.0) - from) * invDir;
	[loop] for (uint i = 0; i < kMaxShadowSteps * 2; ++i)
	{
		if (any(v < 0) || any(v >= gridMax)) {
			return share;
		}
		uint cell;
		const float block = Block(v, cell);
		if (block >= 1.0) {
			return 0.0;
		}
		if (block > 0.0 && CutKey(cell) != lastCut) {
			share *= 1.0 - block;
			lastCut = CutKey(cell);
		}
		const int3 axis = tMax.x <= tMax.y && tMax.x <= tMax.z ? int3(1, 0, 0) : (tMax.y <= tMax.z ? int3(0, 1, 0) : int3(0, 0, 1));
		v += stepDir * axis;
		tMax += tDelta * axis;
	}
	return share;
}

// each surface side facing the sun walks toward it from the open voxel in front of it; traced on the build and when the sun moves
[numthreads(kBrickCells, 1, 1)] void sun(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
	const uint brick = gid.x;
	const uint cell = brick * kBrickCells + gi;
	const uint info = CellInfo[cell];
	const uint front = (info >> 8) & 63u;
	uint result = 0;
	if (front != 0) {
		const int3 c = (int3)(UnpackBrick(BrickCoords[brick]) * kBrickVoxels) + 2 * int3(gi & 3u, (gi >> 2) & 3u, gi >> 4);
		const float3 lit = c + SolidCentre(info & 255u);
		[unroll] for (uint side = 0; side < kCellSides; ++side)
		{
			const float3 n = SideNormal(front, side);
			if (dot(n, n) > 0.5 && dot(n, SunDirection) > 0.0) {
				const float3 dir = normalize(n);
				float3 air = lit;
				bool aimed = false;
				[unroll] for (uint k = 1; k <= 2 && !aimed; ++k)
				{
					air = lit + dir * k;
					aimed = !Solid((int3)floor(air));
				}
				if (aimed) {
					result |= (uint)round(SunShare(air, SunDirection) * 255.0) << (8 * side);
				}
			}
		}
	}
	CellSun[cell] = result;
}
