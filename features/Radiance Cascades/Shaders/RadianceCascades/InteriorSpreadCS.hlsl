// Averages the light each open face of the voxel interior gathered with the same faces beside it.

#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> BrickCoords : register(t0);
StructuredBuffer<uint> CellInfo : register(t1);
Texture3D<uint> BrickMap : register(t2);
StructuredBuffer<uint> Faces : register(t3);
StructuredBuffer<uint> FaceStart : register(t4);
StructuredBuffer<uint> FaceGather : register(t5);

RWStructuredBuffer<uint> CellBounce : register(u0);  // RGB9E5, kCellFaces per cell; read where a face is open

#include "RadianceCascades/VoxelGrid.hlsli"

[numthreads(kFaceThreads, 1, 1)] void main(uint entry : SV_DispatchThreadID) {
	if (entry >= FaceCount)
		return;
	const uint listed = Faces[entry] & kFaceMask;
	const uint cell = listed / kCellFaces;
	const uint face = listed % kCellFaces;
	const int3 at = CellCoord(BrickCoords[cell / kBrickCells], cell);
	uint left = Faces[entry] >> kFaceBits;
	float4 sum = float4(UnpackRadiance(FaceGather[entry]), 1.0);
	[loop] while (left != 0)
	{
		uint next;
		FindCell(InPlane(at, face >> 1, kLinkStep[firstbitlow(left)]), next);
		left &= left - 1u;
		const uint beside = ListedFace(FaceStart[next], CellInfo[next], face);
		[branch] if (beside < FaceCount)
			sum += float4(UnpackRadiance(FaceGather[beside]), 1.0);
	}
	CellBounce[listed] = PackRadiance(sum.rgb / sum.w);
}
