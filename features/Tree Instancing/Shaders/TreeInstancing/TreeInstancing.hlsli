#ifndef __TREE_INSTANCING_HLSLI__
#define __TREE_INSTANCING_HLSLI__

// Per-tree constants for Tree Instancing's instanced vertex shaders, which draw one batch of trees with one draw.
// Each tree is a run of float4 rows holding exactly what the engine wrote to that tree's PerGeometry constants,
// in the order below (Mirrors kUtilityRows and kLightingRows in TreeInstancing.cpp). TREE_INSTANCING is defined only
// for those variants.
namespace TreeInstancing
{
	StructuredBuffer<float4> Rows : register(t95);

	// The batch's first row in Rows. SV_InstanceID starts at zero for every draw.
	cbuffer Batch : register(b3)
	{
		uint FirstRow;
		uint3 pad;
	};

	float4 Row(uint instanceID, uint rowsPerTree, uint row)
	{
		return Rows[FirstRow + instanceID * rowsPerTree + row];
	}

	// a * b built from whole rows of b, in the order fxc evaluates mul(a, b) when b is a row_major cbuffer matrix. The
	// instanced shaders hold the per-tree matrix in registers, where fxc would build mul(a, b) from dp4s instead, and
	// a dp4 rounds differently: the depth prepass and the main pass would then disagree in the last bit wherever one
	// draws a tree instanced and the other does not, and the main pass would fail its depth test there.
	float4x4 MulRows(float4x4 a, float4x4 b)
	{
		float4x4 r;
		[unroll] for (uint i = 0; i < 4; ++i)
		{
			r[i] = a[i].x * b[0] + a[i].y * b[1] + a[i].z * b[2] + a[i].w * b[3];
		}
		return r;
	}

	// Utility.hlsl, for the sun shadow cascades and the depth prepass: World, TreeParams
	struct UtilityInstance
	{
		float4x4 World;
		float4 TreeParams;
	};

	UtilityInstance LoadUtility(uint instanceID)
	{
		const uint rows = 5;
		UtilityInstance instance;
		instance.World = float4x4(Row(instanceID, rows, 0), Row(instanceID, rows, 1), Row(instanceID, rows, 2), Row(instanceID, rows, 3));
		instance.TreeParams = Row(instanceID, rows, 4);
		return instance;
	}

	// Lighting.hlsl, for the main deferred pass: World, PreviousWorld, TreeParams, WindTimers, TextureProj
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
		const uint rows = 11;
		LightingInstance instance;
		instance.World = float3x4(Row(instanceID, rows, 0), Row(instanceID, rows, 1), Row(instanceID, rows, 2));
		instance.PreviousWorld = float3x4(Row(instanceID, rows, 3), Row(instanceID, rows, 4), Row(instanceID, rows, 5));
		instance.TreeParams = Row(instanceID, rows, 6);
		instance.WindTimers = Row(instanceID, rows, 7).xy;
		instance.TextureProj = float3x4(Row(instanceID, rows, 8), Row(instanceID, rows, 9), Row(instanceID, rows, 10));
		return instance;
	}
}

#endif  // __TREE_INSTANCING_HLSLI__
