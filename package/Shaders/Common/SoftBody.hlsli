#ifndef __SOFT_BODY_DEPENDENCY_HLSL__
#define __SOFT_BODY_DEPENDENCY_HLSL__

// Soft skin. SoftBody/Cage.cpp solves a sparse cage of nodes on a body, and every skinned vertex blends the few nodes
// around it. SoftBody/Bodies.cpp binds the buffers for the draws of that body only. With nothing bound every read below is skipped and the vertex keeps its skinned position and frame.

namespace SoftBody
{
	static const uint kStride = 32;  // SkinCage::Binding in SoftBody/Cage.h: eight uint16 nodes, then eight unorm16 weights

	ByteAddressBuffer Bindings : register(t93);
	Buffer<float4> Nodes : register(t94);          // per node: world offset, then rotation vector
	Buffer<float4> PreviousNodes : register(t96);  // the same as drawn last frame

	struct Deformation
	{
		float3 Offset;          // world axes, added after skinning
		float3 PreviousOffset;  // added to last frame's skinned position
		float3x3 Rotation;      // turns the skinned tangent frame with the surface
	};

	float3x3 RotationFromVector(float3 v)
	{
		float angle = length(v);
		if (angle < 1e-5)
			return float3x3(1, 0, 0, 0, 1, 0, 0, 0, 1);
		float3 axis = v / angle;
		float s, c;
		sincos(angle, s, c);
		float3 t = axis * (1.0 - c);
		return float3x3(
			t.x * axis.x + c, t.x * axis.y - s * axis.z, t.x * axis.z + s * axis.y,
			t.y * axis.x + s * axis.z, t.y * axis.y + c, t.y * axis.z - s * axis.x,
			t.z * axis.x - s * axis.y, t.z * axis.y + s * axis.x, t.z * axis.z + c);
	}

	Deformation Load(uint vertexID)
	{
		precise float3 offset = 0.0;
		precise float3 previousOffset = 0.0;
		float3 turn = 0.0;

		uint size;
		Bindings.GetDimensions(size);
		if ((vertexID + 1) * kStride <= size) {
			const uint4 packedNodes = Bindings.Load4(vertexID * kStride);
			const uint4 packedWeights = Bindings.Load4(vertexID * kStride + 16);
			[loop] for (uint i = 0; i < 8; ++i)
			{
				const uint shift = (i & 1) * 16;
				const float weight = ((packedWeights[i >> 1] >> shift) & 0xFFFF) / 65535.0;
				// Weights are sorted, so the first empty one ends the list
				if (weight == 0.0)
					break;
				const uint node = ((packedNodes[i >> 1] >> shift) & 0xFFFF) * 2;
				offset += Nodes.Load(node).xyz * weight;
				turn += Nodes.Load(node + 1).xyz * weight;
				previousOffset += PreviousNodes.Load(node).xyz * weight;
			}
		}

		Deformation deformation;
		deformation.Offset = offset;
		deformation.PreviousOffset = previousOffset;
		deformation.Rotation = RotationFromVector(turn);
		return deformation;
	}
}

#endif  // __SOFT_BODY_DEPENDENCY_HLSL__
