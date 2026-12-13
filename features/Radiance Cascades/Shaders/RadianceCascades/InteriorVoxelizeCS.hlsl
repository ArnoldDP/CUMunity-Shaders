// interior voxels: the cell's static triangles into the brick grid
// stage 0 marks the bricks a triangle touches, 1 numbers them, 2 writes the light pass's dispatch, 3 sets the voxel bits
// stage 4 sums each cell's vertex colour and keeps a mesh covering it, 5 averages the colour
// a region build clears its bricks first (stage 6), then runs the same stages clipped to them

#include "Common/ColorManagement.hlsli"
#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

struct Mesh
{
	uint vertexOffset;  // bytes into Vertices
	uint indexOffset;   // bytes into Indices
	uint stride;
	uint flags;  // bit 1 normals, bit 2 colours, bits 8-15 normal offset, 16-23 colour offset
};

struct Instance
{
	float4 rows[3];  // world = rows * (local, 1), scale folded in
	uint mesh;
	uint triangleStart;
	uint flags;  // bit 0 two-sided, bit 1 vertex colours tint it
	uint pad;
};

ByteAddressBuffer Vertices : register(t0);
ByteAddressBuffer Indices : register(t1);
StructuredBuffer<Mesh> Meshes : register(t2);
StructuredBuffer<Instance> Instances : register(t3);

RWTexture3D<uint> BrickMap : register(u0);  // brick index + 1, 0 empty
RWStructuredBuffer<uint> Occupancy : register(u1);
RWStructuredBuffer<uint> CellInfo : register(u2);  // bits 0-7 solid voxels, 8-13 faces a surface looks out of
RWStructuredBuffer<uint> BrickCoords : register(u3);
RWByteAddressBuffer Args : register(u4);               // brick count, 1, 1
RWStructuredBuffer<uint> TintSums : register(u5);      // per cell r, g, b, count in its first four radiance words, before the first relight
RWStructuredBuffer<uint> CellInstance : register(u6);  // instance + 1 of a mesh covering the cell
RWStructuredBuffer<uint> CellTint : register(u7);      // RGB9E5

static const uint kModeMark = 0;
static const uint kModeFill = 1;
static const uint kModeTint = 2;

static const float kFrontSlope = 0.3;  // normal share along an axis before that face counts

uint FindInstance(uint tri)
{
	uint lo = 0;
	uint hi = InstanceCount - 1;
	[loop] while (lo < hi)
	{
		const uint mid = (lo + hi + 1) >> 1;
		if (Instances[mid].triangleStart <= tri) {
			lo = mid;
		} else {
			hi = mid - 1;
		}
	}
	return lo;
}

uint ReadIndex(uint offset, uint k)
{
	const uint word = Indices.Load(offset + ((k * 2) & ~3u));
	return (k & 1u) ? word >> 16 : word & 0xFFFFu;
}

// skyrim se positions are always float3 + bitangent x; the full precision flag is fallout 4's
float3 ReadPosition(Mesh mesh, uint vertex)
{
	return asfloat(Vertices.Load3(mesh.vertexOffset + vertex * mesh.stride));
}

float3 ReadNormal(Mesh mesh, uint vertex)
{
	const uint w = Vertices.Load(mesh.vertexOffset + vertex * mesh.stride + ((mesh.flags >> 8) & 0xFFu));
	return float3(w & 255u, (w >> 8) & 255u, (w >> 16) & 255u) / 127.5 - 1.0;
}

float3 ToWorld(Instance instance, float3 p)
{
	return float3(dot(instance.rows[0], float4(p, 1)), dot(instance.rows[1], float4(p, 1)), dot(instance.rows[2], float4(p, 1)));
}

float3 ReadColour(Mesh mesh, uint vertex)
{
	const uint w = Vertices.Load(mesh.vertexOffset + vertex * mesh.stride + ((mesh.flags >> 16) & 0xFFu));
	return float3(w & 255u, (w >> 8) & 255u, (w >> 16) & 255u) / 255.0;
}

float3 RotateToWorld(Instance instance, float3 n)
{
	return float3(dot(instance.rows[0].xyz, n), dot(instance.rows[1].xyz, n), dot(instance.rows[2].xyz, n));
}

// triangle against a box of half size h at the origin, separating axis test (Akenine-Moller)
bool AxisSeparates(float3 axis, float3 v0, float3 v1, float3 v2, float h)
{
	const float p0 = dot(axis, v0);
	const float p1 = dot(axis, v1);
	const float p2 = dot(axis, v2);
	const float r = h * (abs(axis.x) + abs(axis.y) + abs(axis.z));
	return min(p0, min(p1, p2)) > r || max(p0, max(p1, p2)) < -r;
}

bool TriangleBoxOverlap(float3 v0, float3 v1, float3 v2, float h)
{
	const float3 lo = min(v0, min(v1, v2));
	const float3 hi = max(v0, max(v1, v2));
	if (any(lo > h) || any(hi < -h)) {
		return false;
	}
	const float3 e[3] = { v1 - v0, v2 - v1, v0 - v2 };
	[unroll] for (uint i = 0; i < 3; ++i)
	{
		[unroll] for (uint a = 0; a < 3; ++a)
		{
			if (AxisSeparates(cross(kFaceNormal[a * 2], e[i]), v0, v1, v2, h)) {
				return false;
			}
		}
	}
	return !AxisSeparates(cross(e[0], e[1]), v0, v1, v2, h);
}

// every cell of size cellSize (grid units of dims) the triangle overlaps, walked as columns along its dominant axis
void Rasterize(float3 q0, float3 q1, float3 q2, float3 n, int scale, uint mode, uint front, uint3 tint, uint instanceKey)
{
	const int3 cmin = max((int3)floor(min(q0, min(q1, q2))), (int3)RegionMin * scale);
	const int3 cmax = min((int3)floor(max(q0, max(q1, q2))), (int3)RegionMax * scale - 1);
	if (any(cmin > cmax)) {
		return;
	}
	const float3 an = abs(n);
	const uint ax = an.x >= an.y && an.x >= an.z ? 0 : (an.y >= an.z ? 1 : 2);
	const uint au = (ax + 1) % 3;
	const uint aw = (ax + 2) % 3;
	const float d = dot(n, q0);
	const float h = 0.5 + 1e-4;
	[loop] for (int iu = cmin[au]; iu <= cmax[au]; ++iu)
	{
		[loop] for (int iw = cmin[aw]; iw <= cmax[aw]; ++iw)
		{
			const float4 corners = (d - n[au] * float4(iu, iu + 1, iu, iu + 1) - n[aw] * float4(iw, iw, iw + 1, iw + 1)) / n[ax];
			const int lo = max((int)floor(min(min(corners.x, corners.y), min(corners.z, corners.w))), cmin[ax]);
			const int hi = min((int)floor(max(max(corners.x, corners.y), max(corners.z, corners.w))), cmax[ax]);
			[loop] for (int ia = lo; ia <= hi; ++ia)
			{
				const int3 cell = ax == 0 ? int3(ia, iu, iw) : (ax == 1 ? int3(iw, ia, iu) : int3(iu, iw, ia));
				const float3 centre = cell + 0.5;
				if (!TriangleBoxOverlap(q0 - centre, q1 - centre, q2 - centre, h)) {
					continue;
				}
				if (mode == kModeMark) {
					InterlockedOr(BrickMap[(uint3)cell], kBrickMarked);
					continue;
				}
				const uint brick = BrickMap[(uint3)cell >> 3];
				if (brick == 0) {
					continue;
				}
				const uint3 local = (uint3)cell & 7u;
				const uint cellIndex = (brick - 1) * kBrickCells + CellIndex(local);
				if (mode == kModeTint) {
					InterlockedAdd(TintSums[cellIndex * kCellFaces], tint.x);
					InterlockedAdd(TintSums[cellIndex * kCellFaces + 1], tint.y);
					InterlockedAdd(TintSums[cellIndex * kCellFaces + 2], tint.z);
					InterlockedAdd(TintSums[cellIndex * kCellFaces + 3], 1u);
					InterlockedMax(CellInstance[cellIndex], instanceKey);
					continue;
				}
				const uint bit = VoxelBit(local);
				InterlockedOr(Occupancy[(brick - 1) * kBrickWords + (bit >> 5)], 1u << (bit & 31u));
				InterlockedOr(CellInfo[cellIndex], (1u << VoxelInCell(local)) | (front << 8));
			}
		}
	}
}

void VoxelizeTriangle(uint tri, uint mode)
{
	const uint instanceIndex = FindInstance(tri);
	const Instance instance = Instances[instanceIndex];
	const Mesh mesh = Meshes[instance.mesh];
	const uint local = tri - instance.triangleStart;
	const uint i0 = ReadIndex(mesh.indexOffset, local * 3);
	const uint i1 = ReadIndex(mesh.indexOffset, local * 3 + 1);
	const uint i2 = ReadIndex(mesh.indexOffset, local * 3 + 2);
	const float3 p0 = ToWorld(instance, ReadPosition(mesh, i0));
	const float3 p1 = ToWorld(instance, ReadPosition(mesh, i1));
	const float3 p2 = ToWorld(instance, ReadPosition(mesh, i2));
	float3 n = cross(p1 - p0, p2 - p0);
	const float area = length(n);
	if (area < 1e-6) {
		return;
	}
	n /= area;

	// faces the surface looks out of; the vertex normals settle the winding, two-sided or unknown counts both ways
	const bool bothSides = (instance.flags & 1u) != 0 || (mesh.flags & 2u) == 0;
	if (!bothSides) {
		const float3 vn = RotateToWorld(instance, ReadNormal(mesh, i0) + ReadNormal(mesh, i1) + ReadNormal(mesh, i2));
		n = dot(n, vn) < 0.0 ? -n : n;
	}
	uint front = 0;
	[unroll] for (uint a = 0; a < 3; ++a)
	{
		front |= (n[a] > kFrontSlope || (bothSides && n[a] < -kFrontSlope)) ? 1u << (a * 2) : 0u;
		front |= (n[a] < -kFrontSlope || (bothSides && n[a] > kFrontSlope)) ? 1u << (a * 2 + 1) : 0u;
	}

	// the lighting shader tints the diffuse by the vertex colour (Lighting.hlsl, vertexColor)
	float3 tint = 1.0;
	if (mode == kModeTint && (instance.flags & 2u) != 0 && (mesh.flags & 4u) != 0) {
		tint = ColorManagement::SRGBToWorking((ReadColour(mesh, i0) + ReadColour(mesh, i1) + ReadColour(mesh, i2)) / 3.0);
	}

	const float cellSize = mode == kModeMark ? kBrickSize : kVoxelSize;
	const int scale = mode == kModeMark ? 1 : (int)kBrickVoxels;
	Rasterize((p0 - GridOrigin) / cellSize, (p1 - GridOrigin) / cellSize, (p2 - GridOrigin) / cellSize, n, scale, mode, front, (uint3)(clamp(tint, 0.0, 4.0) * kTintScale + 0.5), InstanceBase + instanceIndex + 1);
}

// the region's bricks in x, y, z order
uint RegionVolume()
{
	const uint3 dims = RegionMax - RegionMin;
	return dims.x * dims.y * dims.z;
}

uint3 RegionBrick(uint index)
{
	const uint3 dims = RegionMax - RegionMin;
	return RegionMin + uint3(index % dims.x, (index / dims.x) % dims.y, index / (dims.x * dims.y));
}

[numthreads(64, 1, 1)] void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex) {
	const uint id = (gid.y * GroupsX + gid.x) * 64 + gi;
	if (Stage == 0 || Stage == 3 || Stage == 4) {
		if (id < TriangleCount) {
			VoxelizeTriangle(id, Stage == 0 ? kModeMark : (Stage == 3 ? kModeFill : kModeTint));
		}
		return;
	}
	// a region build's cells start over: their voxels, faces, tint sums and covering mesh
	if (Stage == 6) {
		if (id >= RegionVolume() * kBrickCells) {
			return;
		}
		const uint brick = BrickMap[RegionBrick(id / kBrickCells)] & ~kBrickMarked;
		if (brick == 0) {
			return;
		}
		const uint local = id % kBrickCells;
		const uint cell = (brick - 1) * kBrickCells + local;
		CellInfo[cell] = 0;
		CellInstance[cell] = 0;
		[unroll] for (uint w = 0; w < 4; ++w)
		{
			TintSums[cell * kCellFaces + w] = 0;
		}
		if (local < kBrickWords) {
			Occupancy[(brick - 1) * kBrickWords + local] = 0;
		}
		return;
	}
	if (Stage == 5) {
		uint cell = id;
		if (RegionBuild != 0) {
			if (id >= RegionVolume() * kBrickCells) {
				return;
			}
			const uint brick = BrickMap[RegionBrick(id / kBrickCells)];
			if (brick == 0) {
				return;
			}
			cell = (brick - 1) * kBrickCells + id % kBrickCells;
		} else if (id >= CellCount) {
			return;
		}
		const uint count = TintSums[cell * kCellFaces + 3];
		const float3 sum = float3(TintSums[cell * kCellFaces], TintSums[cell * kCellFaces + 1], TintSums[cell * kCellFaces + 2]);
		CellTint[cell] = PackRadiance(count != 0 ? sum / (count * kTintScale) : 1.0);
		return;
	}
	if (Stage == 1) {
		if (id >= RegionVolume()) {
			return;
		}
		const uint3 b = RegionBrick(id);
		const uint held = BrickMap[b];
		if ((held & kBrickMarked) == 0) {
			return;
		}
		// a brick a region build touches again keeps its slot
		if (held != kBrickMarked) {
			BrickMap[b] = held & ~kBrickMarked;
			return;
		}
		uint slot;
		Args.InterlockedAdd(0, 1, slot);
		BrickMap[b] = slot < BrickCap ? slot + 1 : 0;
		if (slot < BrickCap) {
			BrickCoords[slot] = PackBrick(b);
		}
		return;
	}
	if (id == 0) {
		Args.Store3(0, uint3(min(Args.Load(0), BrickCap), 1, 1));
	}
}
