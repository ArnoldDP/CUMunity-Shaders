// How much of a rapids mesh Physical Water's flow simulation draws in its place (Lighting.hlsl, Effect.hlsl).
//
// The simulation takes over the game's rapids, waterfall pool and creek meshes inside its window, making their
// whitewater and turbulence itself (PhysicalWater/Rapids.h). Their foam and water shapes carry
// Permutation::ExtraFlags::ShallowWaterMesh, and fade out where the simulation covers the water they float on.

#ifndef PHYSICAL_WATER_MESH_COVER_HLSLI
#define PHYSICAL_WATER_MESH_COVER_HLSLI

#include "PhysicalWater/ShallowWater.hlsli"

namespace PhysicalWater
{
	// Mirrors PhysicalWater::kMeshCoverSlot: the simulation's cover (ShallowWaterCS.hlsl's CoverOut). The slot is
	// Landscape Seams' Normal0, which only landscape shaders read; Lighting.hlsl leaves the cover out of those, and
	// each feature binds the slot right before its own draws.
	Texture2D<float4> ShallowMeshCover : register(t107);

	static const float kMeshLevelTolerance = 1.0;  // metres a mesh may lie off the simulated water level and still float on it

	/**
	 * Share of a flagged mesh the simulation replaces at a point: its weight on the water there, bilinear between its
	 * cells, for a mesh lying at that water's level (the cells' levels averaged by their weight, so dry cells add none).
	 * A mesh spanning a step in the river keeps the part off both levels.
	 * @param positionWS Camera-relative world position, game units
	 */
	float GetMeshCover(float3 positionWS)
	{
		const float4 window = SharedData::physicalWaterSettings.ShallowWindow;
		const float3 position = positionWS + FrameBuffer::CameraPosAdjust.xyz;
		const float2 texel = (position.xy - window.xy) * window.z * ShallowWater::kSize - 0.5;
		float cover = 0.0;
		[branch] if (window.w > 0.0 && all(texel > -0.5) && all(texel < ShallowWater::kSize - 0.5))
		{
			const int2 corner = int2(floor(texel));
			const float2 blend = texel - corner;
			float weight = 0.0;
			float level = 0.0;
			[unroll] for (int y = 0; y < 2; y++)
			{
				[unroll] for (int x = 0; x < 2; x++)
				{
					const float2 data = ShallowMeshCover.Load(int3(clamp(corner + int2(x, y), 0, int(ShallowWater::kSize) - 1), 0)).yz;
					const float share = (x ? blend.x : 1.0 - blend.x) * (y ? blend.y : 1.0 - blend.y);
					weight += data.x * share;
					level += data.y * data.x * share;
				}
			}
			level = weight > 1e-4 ? level / weight : 0.0;
			const float levelGap = abs(position.z / ShallowWater::kUnitsPerMetre - (SharedData::physicalWaterSettings.ShallowLevelBase + level));
			cover = weight * saturate(2.0 - levelGap / kMeshLevelTolerance);
		}
		return cover;
	}
}

#endif  // PHYSICAL_WATER_MESH_COVER_HLSLI
