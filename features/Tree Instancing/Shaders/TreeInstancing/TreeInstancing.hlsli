#ifndef __TREE_INSTANCING_HLSLI__
#define __TREE_INSTANCING_HLSLI__

// Per-tree constants for the instanced Utility vertex shader that draws one batch of trees into a sun shadow
// cascade. Each record holds exactly what the engine wrote to that tree's PerGeometry constants
// (TreeInstancing::Instance in TreeInstancing.h). TREE_INSTANCING is defined only for that variant.
namespace TreeInstancing
{
	struct Instance
	{
		row_major float4x4 World;
		float4 TreeParams;
	};

	StructuredBuffer<Instance> Instances : register(t95);

	// The batch's first record in Instances. SV_InstanceID starts at zero for every draw.
	cbuffer Batch : register(b3)
	{
		uint FirstInstance;
		uint3 pad;
	};

	Instance Load(uint instanceID)
	{
		return Instances[FirstInstance + instanceID];
	}
}

#endif  // __TREE_INSTANCING_HLSLI__
