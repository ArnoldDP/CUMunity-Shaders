// Tree Instancing: tests each leaf chunk of each tree against the view and the depth prepass's Hi-Z pyramid, and writes
// one indirect draw per chunk with the trees it is visible on. The pyramid holds the farthest depth of every tile.

#ifdef REVERSE_Z
#	define NEAREST_DEPTH(low, high) ((high).z + 1e-6)
#	define BEHIND_NEAR(clip) ((clip).z > (clip).w)
#	define IS_HIDDEN(nearest, tile) ((nearest) < (tile))
#else
#	define NEAREST_DEPTH(low, high) ((low).z - 1e-6)
#	define BEHIND_NEAR(clip) ((clip).z < 0)
#	define IS_HIDDEN(nearest, tile) ((nearest) > (tile))
#endif

// Mirrors ChunkRecord in TreeInstancing.cpp
struct Chunk
{
	float3 Center;
	uint FirstMember;
	float3 Extent;
	uint MemberCount;
	float Sway;  // how far the wind can move its vertices, per unit of wind strength
	uint FirstVisible;
	uint IndexCount;
	uint StartIndex;
};

// Mirrors ChunkMember in TreeInstancing.cpp
struct Member
{
	float4 Clip[4];  // ViewProj * World
	float Wind;
	float Padding;
};

StructuredBuffer<Chunk> Chunks : register(t0);
StructuredBuffer<Member> Members : register(t1);
Texture2D<float> DepthPyramid : register(t2);

RWByteAddressBuffer Arguments : register(u0);  // DrawIndexedInstancedIndirect, 20 bytes a chunk
RWBuffer<uint> Visible : register(u1);         // each chunk's visible members, from its FirstVisible

// Mirrors ChunkParams in TreeInstancing.cpp
cbuffer CullParams : register(b0)
{
	float2 PyramidScale;  // the view's size in pyramid texels
	uint PyramidMips;
	uint ChunkCount;
};

bool IsVisible(Chunk chunk, Member member)
{
	const float3 extent = chunk.Extent + chunk.Sway * member.Wind + member.Padding;
	float3 low = 1e30;
	float3 high = -1e30;
	uint outside = 63;
	bool crossesNear = false;
	[unroll] for (uint i = 0; i < 8; ++i)
	{
		const float4 corner = float4(chunk.Center + extent * (float3(i & 1, (i >> 1) & 1, i >> 2) * 2 - 1), 1);
		const float4 clip = float4(dot(member.Clip[0], corner), dot(member.Clip[1], corner), dot(member.Clip[2], corner), dot(member.Clip[3], corner));
		uint planes = clip.x < -clip.w ? 1 : 0;
		planes |= clip.x > clip.w ? 2 : 0;
		planes |= clip.y < -clip.w ? 4 : 0;
		planes |= clip.y > clip.w ? 8 : 0;
		planes |= clip.z < 0 ? 16 : 0;
		planes |= clip.z > clip.w ? 32 : 0;
		outside &= planes;
		crossesNear = crossesNear || clip.w < 1e-3 || BEHIND_NEAR(clip);
		const float3 projected = clip.xyz / max(clip.w, 1e-3);
		low = min(low, projected);
		high = max(high, projected);
	}
	if (outside)
		return false;
	if (crossesNear)
		return true;

	const float2 from = saturate(float2(low.x, -high.y) * 0.5 + 0.5) * PyramidScale;
	const float2 to = saturate(float2(high.x, -low.y) * 0.5 + 0.5) * PyramidScale;
	const uint2 size = uint2(ceil(PyramidScale));
	const uint2 first = min(uint2(max(from - 0.05, 0)), size - 1);
	const uint2 last = min(uint2(to + 0.05), size - 1);
	// The finest level where the chunk spans at most four texels a side
	uint mip = 0;
	while (mip + 1 < PyramidMips && any((last >> mip) - (first >> mip) > 3))
		++mip;
	const uint2 begin = first >> mip;
	const uint2 end = last >> mip;
	if (any(end - begin > 3))
		return true;

	const float nearest = NEAREST_DEPTH(low, high);
	for (uint y = begin.y; y <= end.y; ++y) {
		for (uint x = begin.x; x <= end.x; ++x) {
			if (!IS_HIDDEN(nearest, DepthPyramid.Load(int3(x, y, mip))))
				return true;
		}
	}
	return false;
}

[numthreads(32, 1, 1)] void main(uint index : SV_DispatchThreadID) {
	if (index >= ChunkCount)
		return;
	const Chunk chunk = Chunks[index];
	uint count = 0;
	for (uint i = 0; i < chunk.MemberCount; ++i) {
		if (IsVisible(chunk, Members[chunk.FirstMember + i])) {
			Visible[chunk.FirstVisible + count] = i;
			++count;
		}
	}
	Arguments.Store4(index * 20, uint4(chunk.IndexCount, count, chunk.StartIndex, 0));
	Arguments.Store(index * 20 + 16, 0);
}
