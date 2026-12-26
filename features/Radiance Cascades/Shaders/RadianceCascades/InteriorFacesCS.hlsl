// Lists the voxel interior's open faces, those a lit surface looks out of into air: collect finds each cell's and their place in the list, links writes them there with the faces beside each in its plane. One group per brick, one thread per cell.

#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> BrickCoords : register(t0);
Texture3D<uint> BrickMap : register(t2);

RWStructuredBuffer<uint> ListedFaces : register(u0);  // how many there are
RWStructuredBuffer<uint> FaceStart : register(u1);    // per cell, the place of its first open face
RWStructuredBuffer<uint> CellInfo : register(u2);
RWStructuredBuffer<uint> OutFaces : register(u3);

#include "RadianceCascades/VoxelGrid.hlsli"

static const uint kCollectNew = 0;  // Stage of collect: the bricks last built, or the others

[numthreads(kBrickCells, 1, 1)] void collect(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
	const uint cell = gid.x * kBrickCells + gi;
	const uint info = CellInfo[cell];
	const uint3 brick = UnpackBrick(BrickCoords[gid.x]);
	const bool isNew = all(brick >= RegionMin) && all(brick < RegionMax);
	if (CellFront(info) == 0 || isNew != (Stage == kCollectNew))
		return;
	const int3 at = CellCoord(BrickCoords[gid.x], gi);
	uint open = 0;
	[loop] for (uint face = 0; face < kCellFaces; ++face)
	{
		[branch] if (((CellFront(info) >> face) & 1u) && OpenVoxels(info, at, face) != 0)
			open |= 1u << face;
	}
	// the cells beside it only read the solid voxels, which stay
	CellInfo[cell] = (info & ~(63u << 14)) | (open << 14);
	uint first;
	InterlockedAdd(ListedFaces[0], countbits(open), first);
	FaceStart[cell] = first;
}

	[numthreads(kBrickCells, 1, 1)] void links(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint cell = gid.x * kBrickCells + gi;
	const int3 at = CellCoord(BrickCoords[gid.x], gi);
	uint open = CellOpenFaces(CellInfo[cell]);
	uint entry = FaceStart[cell];
	[loop] while (open != 0 && entry < BrickCap * kBrickCells)
	{
		const uint face = firstbitlow(open);
		open &= open - 1u;
		uint beside = 0;
		[loop] for (uint k = 0; k < kFaceLinks; ++k)
			beside |= ((CellOpenFaces(CellInfoAt(InPlane(at, face >> 1, kLinkStep[k]))) >> face) & 1u) << k;
		OutFaces[entry++] = (cell * kCellFaces + face) | (beside << kFaceBits);
	}
}
