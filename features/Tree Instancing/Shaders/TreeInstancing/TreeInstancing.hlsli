#ifndef __TREE_INSTANCING_HLSLI__
#define __TREE_INSTANCING_HLSLI__

// Per-instance constants for Tree Instancing's vertex shaders, which draw one group of trees or static objects with one
// draw. Each instance is a run of float4 rows, in the order below (Mirrors kStaticRows, kUtilityTreeRows,
// kLightingRows, kLightingStaticRows and their projected counterparts in TreeInstancing.cpp). TREE_INSTANCING is defined only for those variants.
namespace TreeInstancing
{
	// The draw's window into a larger buffer, bound by offset. SV_InstanceID starts at zero for every draw.
	cbuffer Instances : register(b3)
	{
		float4 Rows[4096];
	};

	// One leaf chunk's draw: where its visible instances start in VisibleInstances, plus one. Zero, or nothing bound,
	// means the draw covers every instance in order.
	cbuffer InstanceChunk : register(b8)
	{
		uint FirstVisible;
	};

	// Instance indices that CullChunksCS.hlsl kept
	Buffer<uint> VisibleInstances : register(t95);

	// a * b built from whole rows of b, in the order fxc evaluates mul(a, b) when b is a row_major cbuffer matrix. The
	// instanced shaders hold the per-instance matrix in registers, where fxc would build mul(a, b) from dp4s instead, and
	// a dp4 rounds differently: the depth prepass and the main pass would then disagree in the last bit wherever one
	// draws a tree instanced and the other does not, and the main pass would fail its depth test there. The same goes for
	// a product worked out on the CPU, whose rounding matches only on hardware that does not fuse the multiply and add.
	float4x4 MulRows(float4x4 a, float4x4 b)
	{
		float4x4 r;
		[unroll] for (uint i = 0; i < 4; ++i)
		{
			r[i] = a[i].x * b[0] + a[i].y * b[1] + a[i].z * b[2] + a[i].w * b[3];
		}
		return r;
	}

	// Utility.hlsl, for the shadow maps and the depth prepass
	struct UtilityInstance
	{
		float4x4 World;
		float4 TreeParams;
	};

	UtilityInstance LoadUtility(uint instanceID)
	{
#if defined(TREE_ANIM)
		const uint first = instanceID * 4;
#else
		const uint first = instanceID * 3;
#endif
		UtilityInstance instance;
		instance.World = float4x4(Rows[first], Rows[first + 1], Rows[first + 2], float4(0, 0, 0, 1));
#if defined(TREE_ANIM)
		// x holds the product of the engine's x, y and w, which is all the shader reads them for
		const float4 wind = Rows[first + 3];
		instance.TreeParams = float4(wind.x, 1, wind.z, 1);
#else
		instance.TreeParams = 0;
#endif
		return instance;
	}

	// Lighting.hlsl, for the main deferred pass
	struct LightingInstance
	{
		float3x4 World;
		float3x4 PreviousWorld;
		float4 TreeParams;
		float2 WindTimers;
		float3x4 TextureProj;
	};

	LightingInstance LoadLighting(uint instanceID)
	{
		if (FirstVisible)
			instanceID = VisibleInstances[FirstVisible - 1 + instanceID];
#if defined(TREE_ANIM)
		const uint sharedRows = 5;
#else
		const uint sharedRows = 4;
#endif
#if defined(PROJECTED_UV)
		const uint first = instanceID * (sharedRows + 3);
#else
		const uint first = instanceID * sharedRows;
#endif
		const float4 previous = Rows[first + 3];

		LightingInstance instance;
		instance.World = float3x4(Rows[first], Rows[first + 1], Rows[first + 2]);
		// Only objects whose rotation and scale held since the last frame are grouped
		instance.PreviousWorld = float3x4(
			float4(instance.World[0].xyz, previous.x),
			float4(instance.World[1].xyz, previous.y),
			float4(instance.World[2].xyz, previous.z));
#if defined(TREE_ANIM)
		// The timers come multiplied by the engine's y and w, which is all the shader reads those for
		instance.TreeParams = float4(0, 1, previous.w, 1);
		instance.WindTimers = Rows[first + 4].xy;
#else
		instance.TreeParams = 0;
		instance.WindTimers = 0;
#endif
#if defined(PROJECTED_UV)
		instance.TextureProj = float3x4(Rows[first + sharedRows], Rows[first + sharedRows + 1], Rows[first + sharedRows + 2]);
#else
		instance.TextureProj = (float3x4)0;
#endif
		return instance;
	}
}

#endif  // __TREE_INSTANCING_HLSLI__
