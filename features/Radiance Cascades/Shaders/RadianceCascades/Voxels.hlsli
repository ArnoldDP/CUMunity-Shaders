// The voxel interior: sparse 8^3 bricks of 16-unit voxels in cells of 2^3, lit per cell and face; mirrors InteriorVoxels.h.

#ifndef RC_VOXELS_HLSLI
#define RC_VOXELS_HLSLI

static const float kVoxelSize = 16.0;
static const float kCellSize = kVoxelSize * 2.0;
static const uint kBrickVoxels = 8;
static const float kBrickSize = kVoxelSize * kBrickVoxels;
static const uint kBrickCells = 64;
static const uint kCellFaces = 6;        // +X -X +Y -Y +Z -Z
static const uint kBrickLights = 32;     // lights a brick keeps visibility for
static const uint kVisibilityWords = 4;  // per cell: kBrickLights shares of four bits
static const uint kSlotBits = 11;        // a light key: slot + 1 in the low bits, the slot's generation above
static const uint kNoTexture = 0xFFFFFFFFu;
static const uint kFaceThreads = 64;   // the passes over the listed faces run one thread a face
static const uint kPicks = 16;         // a face's hits, a word each
static const uint kSliceFaces = 8192;  // faces recorded in one dispatch

static const float3 kFaceNormal[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

// debug counters, InteriorVoxels::Stats; VoxelStats is cleared every counted frame, VoxelTotals at the build
static const uint kStatBricks = 0;
static const uint kStatSurfaceCells = 1;
static const uint kStatDefaultAlbedo = 2;
static const uint kStatUnlitCells = 3;
static const uint kStatSlots = 8;  // then reach, visible, lit cells per light slot
static const uint kStatClaimFails = 0;

cbuffer RCVoxels : register(b2)
{
	float3 GridOrigin;  // world position of brick 0
	uint Stage;         // of InteriorVoxelizeCS and InteriorFacesCS
	uint3 GridDims;     // bricks per axis
	uint BrickCap;      // bricks the per-cell buffers hold
	uint InstanceCount;
	uint TriangleCount;
	uint GroupsX;
	uint LightCount;           // light slots uploaded
	uint JobCount;             // lights whose visibility is traced this frame
	uint CellCount;            // bricks * cells, for the per-cell passes
	float Albedo;              // of a mesh without a readable texture
	float BounceScale;         // RadianceCascades MultiBounce
	uint TextureIndex;         // the texture being averaged
	uint TextureFlags;         // bit 0 true pbr, bit 1 glow map, bits 8-15 the alpha test's reference
	uint SliceFirst;           // InteriorGatherCS trace, pick: the first listed face of the slice
	uint Stats;                // 1 while the debug section is open: the light pass counts into VoxelStats
	uint3 RegionMin;           // voxelize: lowest brick the stages write, 0 on a full build; slide: lowest one that stays
	uint CutSides;             // where the grid ends before the cell does: bit 2 * axis its low side, the next its high side
	uint3 RegionMax;           // voxelize: brick past the highest the stages write, GridDims on a full build
	uint RegionBuild;          // voxelize: 1 when only the region is built: a door moved, or the grid did
	float3 SunDirection;       // toward the sun, as the sun pass traced it
	uint SunOn;                // 1 in a cell Interior Sun lights
	float4 SunWindowRows[12];  // world to light space of the near, far and distant sun cascades, row vectors
	uint SunWindows;           // bit per cascade with an Interior Sun window entry map
	uint FaceCount;            // listed faces whose hits are recorded; for trace and pick, all listed
	uint2 _padFaceCount;
};

uint SlotOf(uint key)
{
	return (key & ((1u << kSlotBits) - 1u)) - 1u;
}

uint PackBrick(uint3 b)
{
	return b.x | (b.y << 8) | (b.z << 16);
}

uint3 UnpackBrick(uint packed)
{
	return uint3(packed & 255u, (packed >> 8) & 255u, (packed >> 16) & 255u);
}

uint CellInBrick(uint3 c)
{
	return c.x + 4 * (c.y + 4 * c.z);
}

uint VoxelInCell(uint3 voxel)
{
	const uint3 v = voxel & 1u;
	return v.x + 2 * (v.y + 2 * v.z);
}

// Grid cell coordinate of a cell, from its brick's packed coordinate.
int3 CellCoord(uint packedBrick, uint cell)
{
	return (int3)(UnpackBrick(packedBrick) * 4 + uint3(cell & 3u, (cell >> 2) & 3u, (cell >> 4) & 3u));
}

// CellInfo: bits 0-7 the solid voxels, 8-13 the faces a surface looks out of, 14-19 those of them with air in front (InteriorFacesCS), 24-31 how much of a cutout its texture leaves open
uint CellSolid(uint info)
{
	return info & 255u;
}

uint CellFront(uint info)
{
	return (info >> 8) & 63u;
}

uint CellOpenFaces(uint info)
{
	return (info >> 14) & 63u;
}

// A face's place in the list, from its cell's FaceStart.
uint ListedFace(uint start, uint info, uint face)
{
	return start + countbits(CellOpenFaces(info) & ((1u << face) - 1u));
}

float CellOpen(uint info)
{
	return (info >> 24) / 255.0;
}

// The four voxels of a cell with the lower coordinate along an axis.
uint LowLayer(uint axis)
{
	return (0x0F3355u >> (8 * axis)) & 255u;
}

// Solid voxels with air in front of them, looking up or down an axis; beyond: the solid voxels of the next cell that way.
uint Exposed(uint solid, uint beyond, uint axis, bool up)
{
	const uint shift = 1u << axis;
	const uint low = LowLayer(axis);
	const uint blocked = up ? ((solid >> shift) & low) | ((beyond & low) << shift) : ((solid & low) << shift) | ((beyond >> shift) & low);
	return solid & ~blocked;
}

// The middle of a set of a cell's voxels, in voxels from the cell's corner.
float3 VoxelCentre(uint voxels)
{
	return float3(countbits(voxels & 0xAAu), countbits(voxels & 0xCCu), countbits(voxels & 0xF0u)) / max(countbits(voxels), 1u) + 0.5;
}

// The sum of a cell's face normals; zero for a wall thin enough to face both ways.
float3 FrontNormal(uint front)
{
	const int3 up = int3(front & 1u, (front >> 2) & 1u, (front >> 4) & 1u);
	const int3 down = int3((front >> 1) & 1u, (front >> 3) & 1u, (front >> 5) & 1u);
	return up - down;
}

int3 AxisStep(uint axis)
{
	return int3(axis == 0, axis == 1, axis == 2);
}

// A listed face: cell * kCellFaces + face, above it a bit per link, the same face open in the cells round it in its plane.
static const uint kFaceBits = 23;
static const uint kFaceMask = (1u << kFaceBits) - 1u;  // past every face
static const uint kFaceLinks = 8;
static const int2 kLinkStep[kFaceLinks] = { int2(1, 0), int2(-1, 0), int2(0, 1), int2(0, -1), int2(1, 1), int2(1, -1), int2(-1, 1), int2(-1, -1) };

// A cell in a face's plane, by the axis the face looks along.
int3 InPlane(int3 at, uint axis, int2 offset)
{
	const int3 ea = AxisStep(axis);
	return at + ea.zxy * offset.x + ea.yzx * offset.y;
}

#endif
