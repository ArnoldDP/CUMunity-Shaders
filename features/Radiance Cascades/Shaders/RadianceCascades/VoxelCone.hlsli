// interior voxels: cones through three prefiltered levels, cell 32, brick 128, block 512; light and opacity kept per travel direction so a wall's back stays dark
// needs BrickMap, CellInfo, CellRadiance, BrickMip and BlockMip declared before the include

#ifndef RC_VOXEL_CONE_HLSLI
#define RC_VOXEL_CONE_HLSLI

static const float kCellSize = kVoxelSize * 2.0;
static const float kConeTan = 0.57735027;  // 60 degree cones, the diffuse set
static const float kConeStart = kVoxelSize * 1.5;
static const float kConeReach = 2048.0;
static const float kConeOpaque = 0.95;
static const uint kConeSteps = 40;  // cell steps near the start are shorter than brick steps
static const uint kOldConeSteps = 24;
static const float kNearReach = kConeStart + 3.0 * kCellSize;  // voxel by voxel up to here, where cones widen past a brick
static const uint kNearSteps = 24;

// share of a cell seen along an axis: its 2x2 columns of voxels holding anything solid
float CellCoverage(uint solid, uint axis)
{
	uint columns = (solid | (solid >> 4)) & 15u;
	if (axis == 0) {
		columns = (solid | (solid >> 1)) & 0x55u;
	}
	if (axis == 1) {
		columns = (solid | (solid >> 2)) & 0x33u;
	}
	return countbits(columns) * 0.25;
}

// travelling along s (+X -X +Y -Y +Z -Z) a ray meets the face looking back, s ^ 1; a back face blocks unlit
float4 CellSample(uint cell, uint info, uint s)
{
	const float alpha = CellCoverage(info & 255u, s >> 1) * (1.0 - CellOpen(info));
	const uint seen = s ^ 1u;
	float3 light = 0;
	if ((info >> 8) & (1u << seen)) {
		light = UnpackRadiance(CellRadiance[cell * kCellFaces + seen]);
	}
	return float4(light * alpha, alpha);
}

float4 CellSample(uint cell, uint s)
{
	return CellSample(cell, CellInfo[cell], s);
}

float MipAlpha(uint packed, uint s)
{
	return f16tof32((s & 1u) ? (packed >> 16) : (packed & 0xFFFFu));
}

float4 BrickSample(uint brick, uint s)
{
	const uint base = brick * kMipWords;
	return float4(UnpackRadiance(BrickMip[base + s]), MipAlpha(BrickMip[base + 6 + (s >> 1)], s));
}

float4 BlockSample(uint block, uint s)
{
	const uint base = block * kMipWords;
	return float4(UnpackRadiance(BlockMip[base + s]), MipAlpha(BlockMip[base + 6 + (s >> 1)], s));
}

// the three axis samples as one: a ray crossing a slab is stopped by it at any angle, so opacity is the strongest axis the ray crosses
float4 AxisBlend(float4 sx, float4 sy, float4 sz, float3 dir)
{
	if (OldLeaks) {
		const float3 w2 = dir * dir;
		return w2.x * sx + w2.y * sy + w2.z * sz;
	}
	const float3 w = saturate(abs(dir) * 2.0);
	const float alpha = max(max(sx.a * w.x, sy.a * w.y), sz.a * w.z);
	const float weight = w.x * sx.a + w.y * sy.a + w.z * sz.a;
	const float3 light = (w.x * sx.rgb + w.y * sy.rgb + w.z * sz.rgb) / max(weight, 1e-4);
	return float4(light * alpha, alpha);
}

// a cone only sees a face it came through: its origin lies on the face's outer side
float4 EnteredSample(uint cell, uint info, uint s, float cellMin, float3 origin, uint axis)
{
	const float normal = kFaceNormal[s ^ 1u][axis];
	const float plane = cellMin + (normal > 0.0 ? kCellSize : 0.0);
	uint seenInfo = info;
	if (!OldLeaks && (origin[axis] - plane) * normal <= 0.0) {
		// the cone starts within the cell's span: only the voxel layer ahead of its start can stop it, so a one voxel wall in the far half still blocks
		const float local = (origin[axis] - cellMin) / kVoxelSize;
		const bool ahead = normal < 0.0 ? local < 1.0 : local > 1.0;
		const uint layerMask = axis == 0 ? 0x55u : (axis == 1 ? 0x33u : 0x0Fu);
		const uint solid = (info & 255u) & (normal < 0.0 ? layerMask << (1u << axis) : layerMask);
		seenInfo = ahead && local >= 0.0 && local <= 2.0 ? (info & ~255u) | solid : (info & ~255u);
	}
	return CellSample(cell, seenInfo, s);
}

// a brick's prefiltered light holds everything from its far side, so a cone that starts inside its span would see what lies behind it
bool OriginInsideBrick(float3 pos, float3 dir, float3 origin)
{
	const float3 brickMin = GridOrigin + floor((pos - GridOrigin) / kBrickSize) * kBrickSize;
	const bool3 inside = dir > 0.0 ? origin > brickMin : origin < brickMin + kBrickSize;
	return any(inside && abs(dir) > 1e-3);
}

// premultiplied light and opacity met at pos travelling along dir from origin; false outside the grid
bool VoxelSample(float3 pos, float3 dir, float3 origin, uint level, out float4 sample)
{
	sample = 0;
	const float3 g = (pos - GridOrigin) / kBrickSize;
	if (any(g < 0.0) || any(g >= (float3)GridDims)) {
		return false;
	}
	const uint3 s = uint3(0, 2, 4) + (dir < 0.0 ? 1u : 0u);
	const uint3 b = (uint3)g;
	if (level == 2) {
		const uint3 k = b / kBlockBricks;
		const uint block = k.x + BlockDims.x * (k.y + BlockDims.y * k.z);
		float4 bx = 0;
		float4 by = 0;
		float4 bz = 0;
		if (dir.x != 0.0) {
			bx = BlockSample(block, s.x);
		}
		if (dir.y != 0.0) {
			by = BlockSample(block, s.y);
		}
		if (dir.z != 0.0) {
			bz = BlockSample(block, s.z);
		}
		sample = AxisBlend(bx, by, bz, dir);
		return true;
	}
	const uint brick = BrickMap.Load(int4(b, 0));
	if (brick == 0) {
		return true;
	}
	if (level == 1) {
		float4 bx = 0;
		float4 by = 0;
		float4 bz = 0;
		if (dir.x != 0.0) {
			bx = BrickSample(brick - 1, s.x);
		}
		if (dir.y != 0.0) {
			by = BrickSample(brick - 1, s.y);
		}
		if (dir.z != 0.0) {
			bz = BrickSample(brick - 1, s.z);
		}
		sample = AxisBlend(bx, by, bz, dir);
		return true;
	}
	const uint3 local = min((uint3)((g - b) * kBrickVoxels), kBrickVoxels - 1);
	const uint cell = (brick - 1) * kBrickCells + CellIndex(local);
	const float3 cellMin = GridOrigin + (float3)b * kBrickSize + (float3)(local >> 1) * kCellSize;
	// one read of the cell's info for all three axes; an axis the cone doesn't move along weighs nothing and isn't read
	const uint info = CellInfo[cell];
	float4 cx = 0;
	float4 cy = 0;
	float4 cz = 0;
	if (dir.x != 0.0) {
		cx = EnteredSample(cell, info, s.x, cellMin.x, origin, 0);
	}
	if (dir.y != 0.0) {
		cy = EnteredSample(cell, info, s.y, cellMin.y, origin, 1);
	}
	if (dir.z != 0.0) {
		cz = EnteredSample(cell, info, s.z, cellMin.z, origin, 2);
	}
	sample = AxisBlend(cx, cy, cz, dir);
	return true;
}

// the near field voxel by voxel: samples a cell apart skip the one voxel wall beside a surface, so the first solid voxel stops the cone with the face it enters; false once the cone is done
bool NearWalk(float3 origin, float3 dir, uint ownCell, inout float3 light, inout float alpha)
{
	const float3 p = (origin - GridOrigin) / kVoxelSize;
	int3 v = (int3)floor(p);
	const int3 stepDir = int3(dir.x > 0.0 ? 1 : -1, dir.y > 0.0 ? 1 : -1, dir.z > 0.0 ? 1 : -1);
	const float3 tDelta = kVoxelSize / max(abs(dir), 1e-6);
	float3 tMax = (dir > 0.0 ? floor(p) + 1.0 - p : p - floor(p)) * tDelta;
	const int3 dims = (int3)(GridDims * kBrickVoxels);
	[loop] for (uint i = 0; i < kNearSteps; ++i)
	{
		uint axis = 2;
		if (tMax.x < tMax.y && tMax.x < tMax.z) {
			axis = 0;
		} else if (tMax.y < tMax.z) {
			axis = 1;
		}
		const float3 pick = float3(axis == 0, axis == 1, axis == 2);
		if (dot(tMax, pick) >= kNearReach) {
			return true;
		}
		v += stepDir * (int3)pick;
		tMax += tDelta * pick;
		if (any(v < 0) || any(v >= dims)) {
			return false;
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
		float3 face = 0;
		if ((info >> 8) & (1u << seen)) {
			face = UnpackRadiance(CellRadiance[cell * kCellFaces + seen]);
		}
		light += (1.0 - alpha) * face * a;
		alpha += (1.0 - alpha) * a;
		if (alpha >= kConeOpaque) {
			return false;
		}
	}
	return true;
}

// light arriving at origin from a cone along dir, front to back through the coarsest level the cone's width allows
// bricks are the coarsest: the 512 blocks averaged both sides of a wall, and 24 brick steps already cover the reach
float3 ConeTrace(float3 origin, float3 dir, uint ownCell)
{
	float3 light = 0;
	float alpha = 0;
	float t = kConeStart;
	bool open = true;
	if (!OldLeaks) {
		open = NearWalk(origin, dir, ownCell, light, alpha);
		t = kNearReach;
	}
	const uint steps = OldLeaks ? kOldConeSteps : kConeSteps;
	[loop] for (uint i = 0; open && i < steps && t < kConeReach && alpha < kConeOpaque; ++i)
	{
		const float width = 2.0 * kConeTan * t;
		uint level = 0;
		float size = kCellSize;
		if (width >= kBrickSize && (OldLeaks || !OriginInsideBrick(origin + dir * t, dir, origin))) {
			level = 1;
			size = kBrickSize;
		}
		if (OldLeaks && width >= kBlockSize) {
			level = 2;
			size = kBlockSize;
		}
		float4 sample;
		if (!VoxelSample(origin + dir * t, dir, origin, level, sample)) {
			break;
		}
		light += (1.0 - alpha) * sample.rgb;
		alpha += (1.0 - alpha) * sample.a;
		t += size;
	}
	return light;
}

#endif
