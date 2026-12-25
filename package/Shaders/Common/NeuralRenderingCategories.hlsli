#ifndef COMMON_NEURAL_RENDERING_CATEGORIES
#define COMMON_NEURAL_RENDERING_CATEGORIES

namespace NeuralRenderingCategories
{
	// Material categories, mirrored by NeuralRendering::MaterialCategory.
	static const uint EverythingElse = 0;
	static const uint Skin = 1;
	static const uint Hair = 2;
	static const uint Eyes = 3;
	static const uint Foliage = 4;
	static const uint Landscape = 5;
	static const uint Equipment = 6;
	static const uint MaterialCount = 7;

	// Object groups, stored beside the material: who the geometry belongs to rather than what it is made
	// of. Every pixel has one; its strengths multiply the material's.
	static const uint EverythingElseGroup = 0;  // Geometry no actor owns.
	static const uint Player = 1;               // The player's body and equipment.
	static const uint Npc = 2;                  // Other actors whose race has the ActorTypeNPC keyword.
	static const uint Creature = 3;             // Actors whose race lacks the ActorTypeNPC keyword.
	/// Settings slot of group g is GroupSlotBase + g, after the seven materials.
	static const uint GroupSlotBase = MaterialCount;

	static const uint MaterialMask = 0x7;
	static const uint GroupShift = 3;
	static const uint GroupMask = 0x3;
	static const uint CodeMask = 0x1F;
	static const float R16UnormMaximum = 65535.0;

	/**
	 * Stores a material category and object group in the low five bits of the
	 * R16_UNORM Masks2.x value while preserving the upper eleven bits of its vertex-AO value.
	 */
	float Pack(float vertexAOStorage, uint category, uint group = EverythingElseGroup)
	{
		uint packed = (uint)round(saturate(vertexAOStorage) * R16UnormMaximum);
		uint code = min(category, MaterialMask) | (min(group, GroupMask) << GroupShift);
		packed = (packed & ~CodeMask) | code;
		return packed / R16UnormMaximum;
	}

	/** Extracts the material category written by Pack(). */
	uint Unpack(float packedVertexAO)
	{
		uint packed = (uint)round(saturate(packedVertexAO) * R16UnormMaximum);
		return packed & MaterialMask;
	}

	/** Extracts the object group written by Pack(). */
	uint UnpackGroup(float packedVertexAO)
	{
		uint packed = (uint)round(saturate(packedVertexAO) * R16UnormMaximum);
		return (packed >> GroupShift) & GroupMask;
	}

	/**
	 * Fixed debug colors for material categories; invalid IDs fall back to EverythingElse.
	 */
	float3 DebugColor(uint category)
	{
		switch (category) {
		case Skin:
			return float3(1.0, 0.0, 0.0);
		case Hair:
			return float3(1.0, 0.5, 0.0);
		case Eyes:
			return float3(1.0, 1.0, 0.0);
		case Foliage:
			return float3(0.0, 1.0, 0.0);
		case Landscape:
			return float3(0.0, 1.0, 1.0);
		case Equipment:
			return float3(0.5, 0.0, 1.0);
		default:
			return float3(0.05, 0.05, 0.05);
		}
	}

	/** Fixed debug stripe colors for object groups; EverythingElseGroup has none. */
	float3 GroupDebugColor(uint group)
	{
		switch (group) {
		case Player:
			return float3(1.0, 1.0, 1.0);
		case Npc:
			return float3(1.0, 0.0, 1.0);
		default:
			return float3(0.0, 0.3, 1.0);
		}
	}
}

#endif
