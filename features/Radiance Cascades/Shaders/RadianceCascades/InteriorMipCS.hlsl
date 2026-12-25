// interior voxels: the two prefiltered levels the cones read, rebuilt every frame from the lit cells
// stage 0 a brick from its 4^3 cells, one group per brick; stage 1 a block from its 4^3 bricks, one group per block
// a thread per travel direction and column composites its four children front to back, then the columns are averaged

#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> CellInfo : register(t0);
StructuredBuffer<uint> CellRadiance : register(t1);
Texture3D<uint> BrickMap : register(t2);

RWStructuredBuffer<uint> BrickMip : register(u0);
RWStructuredBuffer<uint> BlockMip : register(u1);

#include "RadianceCascades/VoxelCone.hlsli"

static const uint kColumns = 16;

groupshared float4 gColumn[kCellFaces * kColumns];
groupshared float gAlpha[kCellFaces];

float4 ChildSample(uint parent, uint3 child, uint s)
{
	float4 sample = 0;
	if (Stage == 0) {
		sample = CellSample(parent * kBrickCells + child.x + 4 * (child.y + 4 * child.z), s);
	} else {
		const uint3 block = uint3(parent % BlockDims.x, (parent / BlockDims.x) % BlockDims.y, parent / (BlockDims.x * BlockDims.y));
		const uint3 b = block * kBlockBricks + child;
		if (all(b < GridDims)) {
			const uint brick = BrickMap.Load(int4(b, 0));
			if (brick != 0) {
				sample = BrickSample(brick - 1, s);
			}
		}
	}
	return sample;
}

[numthreads(kCellFaces * kColumns, 1, 1)] void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint parent = gid.x;
	const uint s = gi / kColumns;
	const uint column = gi % kColumns;
	const uint axis = s >> 1;
	float4 acc = 0;
	[unroll] for (uint k = 0; k < 4; ++k)
	{
		const uint depth = (s & 1u) ? 3 - k : k;
		const uint u = column & 3u;
		const uint v = column >> 2;
		uint3 child = uint3(depth, u, v);
		if (axis == 1) {
			child = uint3(v, depth, u);
		}
		if (axis == 2) {
			child = uint3(u, v, depth);
		}
		const float4 sample = ChildSample(parent, child, s);
		acc.rgb += (1.0 - acc.a) * sample.rgb;
		acc.a += (1.0 - acc.a) * sample.a;
	}
	gColumn[gi] = acc;
	GroupMemoryBarrierWithGroupSync();

	if (gi < kCellFaces) {
		float4 sum = 0;
		[unroll] for (uint c = 0; c < kColumns; ++c)
		{
			sum += gColumn[gi * kColumns + c];
		}
		sum /= kColumns;
		gAlpha[gi] = sum.a;
		if (Stage == 0) {
			BrickMip[parent * kMipWords + gi] = PackRadiance(sum.rgb);
		} else {
			BlockMip[parent * kMipWords + gi] = PackRadiance(sum.rgb);
		}
	}
	GroupMemoryBarrierWithGroupSync();

	if (gi < 3) {
		const uint packed = f32tof16(gAlpha[gi * 2]) | (f32tof16(gAlpha[gi * 2 + 1]) << 16);
		if (Stage == 0) {
			BrickMip[parent * kMipWords + 6 + gi] = packed;
		} else {
			BlockMip[parent * kMipWords + 6 + gi] = packed;
		}
	}
}
