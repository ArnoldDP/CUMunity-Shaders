// The light the voxel interior gathered, read at a point on a surface; include where VoxelGrid.hlsli can be, with CellRadiance and CellBounce declared.

#ifndef RC_VOXEL_SURFACE_HLSLI
#define RC_VOXEL_SURFACE_HLSLI

#include "RadianceCascades/VoxelGrid.hlsli"

static const uint kWalkCorners = 4;
static const uint kBlendCells = 8;
static const float kFaceFull = 0.25;      // walk weight from which the point's own faces carry all its light; below it the cell blend fills in (actors, clutter)
static const float kFaceReach = 2.5;      // voxels between a point and a face at which the face no longer counts
static const float kFaceShare = 0.02;     // squared cosine under which a face is not worth a read
static const uint kNearestSteps = 10;     // voxels to the surface behind a point or below it, the height of an actor
static const float kNearestLift = 0.25;   // voxels off the point's own surface at which those start
static const float kBehindWeight = 0.03;  // against a full blend's 1: they only tell where the blend has nothing
static const float kBelowWeight = 0.1;

// The light a cell's open faces gathered, for a surface facing n; w the share of n they cover.
float4 CellLight(uint cell, uint open, float3 n)
{
	float4 light = 0;
	[unroll] for (uint axis = 0; axis < 3; ++axis)
	{
		const uint face = 2 * axis + (n[axis] < 0.0 ? 1u : 0u);
		const float w = n[axis] * n[axis];
		[branch] if (w > kFaceShare && ((open >> face) & 1u))
			light += w * float4(UnpackRadiance(CellBounce[cell * kCellFaces + face]), 1.0);
	}
	return light;
}

// One of the four columns of cells round the point in its own plane: the two cells at its depth, each as much as its voxels' faces lie near the point.
float4 WalkSurface(float3 surfaceAbs, float3 nWS, uint corner)
{
	const float3 an = abs(nWS);
	const uint axis = an.x >= an.y && an.x >= an.z ? 0 : (an.y >= an.z ? 1 : 2);
	const int3 ea = AxisStep(axis);
	const int3 eu = ea.zxy;
	const int3 ew = ea.yzx;
	const float3 pv = (surfaceAbs - GridOrigin) / kVoxelSize;
	const bool up = dot(nWS, (float3)ea) >= 0.0;
	const uint face = 2 * axis + (up ? 0u : 1u);
	const float2 grid = float2(dot(pv, (float3)eu), dot(pv, (float3)ew)) * 0.5 - 0.5;
	const int2 base = (int2)floor(grid);
	const int2 o = int2(corner & 1, corner >> 1);
	const float2 weight = lerp(1.0 - (grid - base), grid - base, (float2)o);
	const float depth = dot(pv, (float3)ea);
	const int layer = ((int)floor(depth) - 1) >> 1;
	const uint low = LowLayer(axis);
	float4 light = 0;
	float faces = 0;
	[unroll] for (int i = 0; i < 2; ++i)
	{
		uint cell;
		[branch] if (FindCell(ea * (layer + i) + eu * (base.x + o.x) + ew * (base.y + o.y), cell))
		{
			const uint info = CellInfo[cell];
			const uint open = CellOpenFaces(info);
			const uint seen = Exposed(CellSolid(info), 0, axis, up);
			const float2 off = abs(float2(0, 1) + (layer + i) * 2 + (up ? 1.0 : 0.0) - depth);
			const float near = dot(float2(countbits(seen & low), countbits(seen & ~low)), saturate(1.0 - off / kFaceReach));
			[branch] if (((open >> face) & 1u) && near > 0.0)
			{
				const float4 cellLight = CellLight(cell, open, nWS);
				light.rgb += cellLight.rgb * (near / cellLight.w);
				faces += near;
			}
		}
	}
	return faces > 0.0 ? float4(light.rgb / faces, 1.0) * (weight.x * weight.y * min(faces * 0.25, 1.0)) : 0.0;
}

// Through air to the first solid voxel, or from inside a solid to its last; false when that is over kNearestSteps away.
bool NearestSurface(float3 from, float3 dir, out int3 solid)
{
	int3 voxel = (int3)floor(from);
	const bool inside = SolidVoxel(voxel);
	const int3 stepDir = dir > 0.0 ? 1 : -1;
	const float3 tDelta = 1.0 / max(abs(dir), 1e-6);
	float3 tMax = (dir > 0.0 ? floor(from) + 1.0 - from : from - floor(from)) * tDelta;
	bool found = false;
	solid = voxel;
	[loop] for (uint i = 0; i < kNearestSteps && !found; ++i)
	{
		const int3 along = AxisStep(tMax.x < tMax.y && tMax.x < tMax.z ? 0 : (tMax.y < tMax.z ? 1 : 2));
		solid = voxel;
		voxel += stepDir * along;
		tMax += tDelta * along;
		found = SolidVoxel(voxel) != inside;
	}
	solid = inside ? solid : voxel;
	return found;
}

// A point no cell was built for hangs before a surface or stands on one: it takes some of the light of the one behind it (part 0) and of the top below it (part 1).
float4 NearestLight(float3 surfaceAbs, float3 nWS, uint part)
{
	const float3 up = float3(0, 0, 1);
	float3 from = (surfaceAbs - GridOrigin) / kVoxelSize + nWS * kNearestLift;
	const bool inside = SolidVoxel((int3)floor(from));
	from += part != 0 && inside ? up : 0.0;
	const float3 dir = part != 0 ? -up : (inside ? nWS : -nWS);
	int3 solid;
	uint cell;
	float4 light = 0;
	[branch] if (NearestSurface(from, dir, solid) && FindCell(solid >> 1, cell))
	{
		const uint open = CellOpenFaces(CellInfo[cell]);
		if (part == 0) {
			light = CellLight(cell, open, nWS);
			light *= light.w > 0.0 ? kBehindWeight / light.w : 0.0;
		} else if (open & 16u) {
			// a surface tilted from a top sees (1 + cos) / 2 of the light arriving at it and the top itself over the rest
			light = kBelowWeight * float4(lerp(UnpackRadiance(CellRadiance[cell * kCellFaces + 4]), UnpackRadiance(CellBounce[cell * kCellFaces + 4]), 0.5 + 0.5 * nWS.z), 1.0);
		}
	}
	return light;
}

// Some of the eight cells round the point, each as much as its open faces look the surface's way, and in the first parts the surfaces nearest to it.
float4 BlendSurface(float3 surfaceAbs, float3 nWS, uint first, uint count)
{
	const float3 grid = (surfaceAbs - GridOrigin) / kCellSize - 0.5;
	const int3 base = (int3)floor(grid);
	const float3 f = grid - base;
	const uint part = first / count;
	float4 sum = 0;
	[branch] if (part < 2)
		sum = NearestLight(surfaceAbs, nWS, part);
	[loop] for (uint corner = first; corner < first + count; ++corner)
	{
		const int3 o = int3(corner & 1, (corner >> 1) & 1, corner >> 2);
		uint cell;
		[branch] if (FindCell(base + o, cell))
		{
			const float3 tri = lerp(1.0 - f, f, (float3)o);
			sum += CellLight(cell, CellOpenFaces(CellInfo[cell]), nWS) * (tri.x * tri.y * tri.z);
		}
	}
	return sum;
}

// The point's light from the sums over WalkSurface and BlendSurface; the blend is only read under kFaceFull of walk weight.
float3 SurfaceLight(float4 walk, float4 blend)
{
	const float3 own = walk.rgb / max(walk.w, 1e-6);
	return walk.w < kFaceFull ? lerp(blend.rgb / max(blend.w, 1e-3), own, walk.w / kFaceFull) : own;
}

#endif
