// interior voxels: sparse 8^3 bricks of 16-unit voxels, one bit each, lit per 2^3-voxel cell and face
// mirrors InteriorVoxels.h

#ifndef RC_VOXELS_HLSLI
#define RC_VOXELS_HLSLI

static const float kVoxelSize = 16.0;
static const uint kBrickVoxels = 8;
static const float kBrickSize = kVoxelSize * kBrickVoxels;
static const uint kBrickWords = 16;  // 512 bits
static const uint kBrickCells = 64;  // 4^3 cells of 2^3 voxels
static const uint kCellFaces = 6;    // +X -X +Y -Y +Z -Z
static const uint kBrickMarked = 0x80000000u;
static const uint kBrickLights = 32;  // lights a brick keeps visibility for, one bit each per cell
static const uint kSlotBits = 11;     // a light key: slot + 1 in the low bits, the slot's generation above

static const float3 kFaceNormal[6] = { float3(1, 0, 0), float3(-1, 0, 0), float3(0, 1, 0), float3(0, -1, 0), float3(0, 0, 1), float3(0, 0, -1) };

cbuffer RCVoxels : register(b2)
{
	float3 GridOrigin;  // world position of brick 0
	uint Stage;         // voxelize: 0 mark, 1 compact, 2 args, 3 fill, 4 tint, 5 tint resolve, 6 region clear
	uint3 GridDims;     // bricks per axis
	uint BrickCap;
	uint InstanceCount;
	uint TriangleCount;
	uint GroupsX;
	uint LightCount;  // light slots uploaded
	uint Warm;        // 1 on the frame the grid was built
	float Albedo;     // assumed until the diffuse textures are read
	uint JobCount;    // lights whose visibility is traced this frame
	uint CellCount;   // bricks * cells, for the per-cell passes
	uint TextureIndex;  // albedo stage 0: the texture being averaged
	uint TextureFlags;  // bit 0 pbr, bit 1 glow map
	uint NoSpotCone;    // dev flag tmp::noSpotCone
	uint Stats;         // 1 while the debug section is open: the light pass counts into VoxelStats
	float3 CameraPosition;
	float BounceScale;  // RadianceCascades MultiBounce
	uint3 BlockDims;    // blocks of 4^3 bricks per axis
	uint OldLeaks;      // dev flag tmp::oldLeaks: the cones and the screen blend as they were before the leak fixes
	uint VoxelDirect;   // dev flag tmp::voxelDirect: the cascades read each pixel's own cell light (direct, bounce, emit) in place of its gather
	uint SunOn;         // 1 in a cell Interior Sun lights
	uint HitSlice;      // recordHits: slice of the sides this frame
	uint HitWrite;      // recordHits: 0 counts, 1 writes
	float3 SunDirection;  // toward the sun, as the sun pass traced it
	uint FixedCones;      // dev flag tmp::fixedCones: every cell's gather cones along the same six lines
	uint3 RegionMin;    // voxelize: lowest brick the stages write, 0 on a full build
	uint InstanceBase;  // voxelize: index of this upload's first instance in the instance tables
	uint3 RegionMax;    // voxelize: brick past the highest the stages write, GridDims on a full build
	uint RegionBuild;   // voxelize: 1 when only the region is built again (a door moved)
	float4 SunWindowRows[12];  // world to light space of the near, far and distant sun cascades, row vectors
	uint SunWindows;           // bit per cascade with an Interior Sun window entry map
	uint3 SunWindowPad;
};

static const uint kNoTexture = 0xFFFFFFFFu;
static const uint kVisibilityWords = 4;  // per cell: kBrickLights shares of four bits
static const uint kBlockBricks = 4;
static const float kBlockSize = kBrickSize * kBlockBricks;
static const uint kMipWords = 9;  // a brick or block: premultiplied light met travelling along each axis direction (RGB9E5), then the six opacities as halves

// debug counters, InteriorVoxels::Stats; VoxelStats is cleared every counted frame, VoxelTotals at the build
static const uint kStatBricks = 0;
static const uint kStatSurfaceCells = 1;
static const uint kStatDefaultAlbedo = 2;
static const uint kStatUnlitCells = 3;
static const uint kStatSlots = 8;  // then reach, visible, lit cells per light slot
static const uint kStatClaimFails = 0;

// a spot shadow light's cone: forward is the camera's column 0, right column 2, up column 1 (NiCamera::UpdateWorldData); right.w 0 for every other light
struct LightCone
{
	float4 Forward;  // w: falloff exponent
	float4 Right;    // w: 1 / semi width
	float4 Up;       // w: 1 / semi height
};

// the vanilla spot shadow mask: dark behind the light, 1 - |ndc.xy|^falloff inside the frustum
float SpotCone(LightCone cone, float3 fromLight)
{
	if (cone.Right.w == 0) {
		return 1;
	}
	const float z = dot(fromLight, cone.Forward.xyz);
	if (z <= 0) {
		return 0;
	}
	const float2 ndc = float2(dot(fromLight, cone.Right.xyz) * cone.Right.w, dot(fromLight, cone.Up.xyz) * cone.Up.w) / z;
	return saturate(1 - pow(length(ndc), cone.Forward.w));
}
static const float kTintScale = 1024.0;  // vertex colour sums kept as fixed point

uint SlotOf(uint key)
{
	return (key & ((1u << kSlotBits) - 1u)) - 1u;
}

uint VoxelBit(uint3 local)
{
	return local.x + kBrickVoxels * (local.y + kBrickVoxels * local.z);
}

uint CellIndex(uint3 local)
{
	const uint3 c = local >> 1;
	return c.x + 4 * (c.y + 4 * c.z);
}

uint VoxelInCell(uint3 local)
{
	const uint3 v = local & 1u;
	return v.x + 2 * (v.y + 2 * v.z);
}

// the sum of a cell's front face normals; near zero for a thin wall facing both ways
float3 FrontNormal(uint front)
{
	float3 n = 0;
	[unroll] for (uint f = 0; f < 6; ++f)
	{
		if (front & (1u << f)) {
			n += kFaceNormal[f];
		}
	}
	return n;
}

// a cell keeps two gathers: a thin cell (front faces both ways along an axis) one per side of that axis, any other cell its summed normal's in both
static const uint kCellSides = 2;

// the first axis a cell has front faces both ways along, 3 for none
uint ThinAxis(uint front)
{
	[unroll] for (uint a = 0; a < 3; ++a)
	{
		const uint pair = 3u << (2 * a);
		if ((front & pair) == pair) {
			return a;
		}
	}
	return 3;
}

// the normal a cell gathers along for a side; zero for side 1 of a cell that isn't thin
float3 SideNormal(uint front, uint side)
{
	const float3 n = FrontNormal(front);
	float3 result = 0;
	const uint thin = ThinAxis(front);
	// a corner (two faces at a right angle) gathers each face on its own, so neither sees round the corner
	if (!OldLeaks && countbits(front) == 2 && dot(n, n) > 1.5) {
		const uint first = firstbitlow(front);
		result = kFaceNormal[side == 0 ? first : firstbithigh(front)];
	} else if (!OldLeaks && thin < 3) {
		// a thin cell keeps its two sides apart even with more faces (a wall's top edge): the face outside never shares the inside's gather
		result = kFaceNormal[2 * thin + side];
	} else if (dot(n, n) > 0.25) {
		if (side == 0) {
			result = normalize(n);
		}
	} else {
		[unroll] for (uint a = 0; a < 3; ++a)
		{
			const uint pair = 3u << (2 * a);
			if (dot(result, result) == 0.0 && (front & pair) == pair) {
				result = kFaceNormal[2 * a + side];
			}
		}
	}
	return result;
}

// the side whose gather a surface facing dir reads
uint SideFacing(uint front, float3 dir)
{
	return dot(SideNormal(front, 1), dir) > dot(SideNormal(front, 0), dir) ? 1u : 0u;
}

// a cell's lit point, in voxels from the cell's corner: the middle of its solid voxels
float3 SolidCentre(uint solid)
{
	float3 sum = 0;
	[unroll] for (uint v = 0; v < 8; ++v)
	{
		sum += (solid >> v) & 1u ? float3(v & 1u, (v >> 1) & 1u, v >> 2) : 0.0;
	}
	return sum / max(countbits(solid), 1u) + 0.5;
}

// a cutout cell's share of light let through, from its texture's alpha test (CellInfo bits 24-31, 0 opaque)
float CellOpen(uint info)
{
	return (info >> 24) / 255.0;
}

uint PackBrick(uint3 b)
{
	return b.x | (b.y << 8) | (b.z << 16);
}

uint3 UnpackBrick(uint packed)
{
	return uint3(packed & 255u, (packed >> 8) & 255u, (packed >> 16) & 255u);
}

#endif
