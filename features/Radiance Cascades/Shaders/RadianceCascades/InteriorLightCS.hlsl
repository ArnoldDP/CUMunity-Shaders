// interior voxels: every surface cell's faces lit by the lights that reach it, its own glow and last frame's gathered light, one group per brick, one thread per cell

#include "Common/ColorManagement.hlsli"
#include "Common/WindowShadow.hlsli"
#include "LightLimitFix/Attenuation.hlsli"
#include "RadianceCascades/Common.hlsli"
#include "RadianceCascades/Interior.hlsli"
#include "RadianceCascades/Voxels.hlsli"

StructuredBuffer<uint> BrickCoords : register(t0);
StructuredBuffer<uint> CellInfo : register(t1);
StructuredBuffer<LightLimitFix::Light> Lights : register(t2);  // by slot
StructuredBuffer<uint> SlotKeys : register(t3);
StructuredBuffer<uint> BrickLights : register(t4);
StructuredBuffer<uint> CellVisibility : register(t5);  // per cell, kVisibilityWords words: each brick light's arriving share, four bits
StructuredBuffer<uint> CellAlbedo : register(t6);  // RGB9E5
StructuredBuffer<LightCone> Cones : register(t7);  // by slot
StructuredBuffer<uint> CellBounce : register(t8);     // last frame's gather, RGB9E5
StructuredBuffer<uint> CellInstance : register(t9);   // instance + 1 of the mesh covering the cell
StructuredBuffer<float4> InstanceEmit : register(t10);  // rgb the material's emit colour, w its glow map's index into TextureAlbedo
StructuredBuffer<float4> TextureAlbedo : register(t11);
StructuredBuffer<uint> CellSun : register(t12);  // per cell, the sun's share reaching each side, a byte each

RWStructuredBuffer<uint> CellRadiance : register(u0);  // per cell and face, RGB9E5
RWStructuredBuffer<uint> VoxelStats : register(u1);    // debug counters, bound while Stats

groupshared uint gSlot[kBrickLights];  // slot + 1, 0 for an entry whose light is gone

// Mirrors Lighting.hlsl's windowVisibility: outside every cascade, and in a distant cascade without a map, the sun is shut out
float SunWindowVisibility(float3 positionWS)
{
	float visibility = 0.0;
	bool found = false;
	[unroll] for (uint i = 0; i < 3; ++i)
	{
		const float3 ls = positionWS.x * SunWindowRows[i * 4].xyz + positionWS.y * SunWindowRows[i * 4 + 1].xyz + positionWS.z * SunWindowRows[i * 4 + 2].xyz + SunWindowRows[i * 4 + 3].xyz;
		if (!found && all(ls.xy >= 0.0) && all(ls.xy < 1.0)) {
			found = true;
			visibility = (i < 2 || (SunWindows & 4u)) ? WindowShadow::Visibility(i, ls, false) : 0.0;
		}
	}
	return visibility;
}

[numthreads(kBrickCells, 1, 1)] void main(uint3 gid : SV_GroupID, uint gi : SV_GroupIndex)
{
	const uint brick = gid.x;
	const float3 brickMin = GridOrigin + (float3)UnpackBrick(BrickCoords[brick]) * kBrickSize;
	if (gi < kBrickLights) {
		const uint key = BrickLights[brick * kBrickLights + gi];
		const bool live = key != 0 && SlotOf(key) < LightCount && SlotKeys[SlotOf(key)] == key;
		gSlot[gi] = live ? SlotOf(key) + 1 : 0;
	}
	GroupMemoryBarrierWithGroupSync();
	if (Stats && gi == 0) {
		InterlockedAdd(VoxelStats[kStatBricks], 1u);
	}

	const uint info = CellInfo[brick * kBrickCells + gi];
	const uint front = (info >> 8) & 63u;
	if (front == 0) {
		return;
	}
	if (Stats) {
		InterlockedAdd(VoxelStats[kStatSurfaceCells], 1u);
		[loop] for (uint s = 0; s < kBrickLights; ++s)
		{
			if (gSlot[s] != 0) {
				InterlockedAdd(VoxelStats[kStatSlots + (gSlot[s] - 1) * 3], 1u);
			}
		}
	}
	const uint3 c = uint3(gi & 3u, (gi >> 2) & 3u, gi >> 4);
	const float3 p = brickMin + (c * 2 + SolidCentre(info & 255u)) * kVoxelSize;

	float3 sum[6] = { float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0), float3(0, 0, 0) };
	bool anyLit = false;
	[loop] for (uint w = 0; w < kVisibilityWords; ++w)
	{
		uint reached = CellVisibility[(brick * kBrickCells + gi) * kVisibilityWords + w];
		[loop] while (reached != 0)
		{
			const uint nibble = firstbitlow(reached) >> 2;
			const float share = ((reached >> (nibble * 4)) & 15u) / 15.0;
			reached &= ~(15u << (nibble * 4));
			const uint e = w * 8 + nibble;
			if (gSlot[e] == 0) {
				continue;
			}
			if (Stats) {
				InterlockedAdd(VoxelStats[kStatSlots + (gSlot[e] - 1) * 3 + 1], 1u);
			}
			const LightLimitFix::Light light = Lights[gSlot[e] - 1];
			const float3 toLight = light.positionWS.xyz - p;
			const float distance = length(toLight);
			const float cone = NoSpotCone ? 1.0 : SpotCone(Cones[gSlot[e] - 1], -toLight);
			const float attenuation = LightLimitFix::GetAttenuation(distance, light) * cone * share;
			if (attenuation < 1e-5) {
				continue;
			}
			if (Stats) {
				InterlockedAdd(VoxelStats[kStatSlots + (gSlot[e] - 1) * 3 + 2], 1u);
			}
			anyLit = true;
			const float3 color = Color::PointLight(light.color) * attenuation * light.fade;
			const float3 l = toLight / max(distance, 1e-3);
			[unroll] for (uint f = 0; f < kCellFaces; ++f)
			{
				sum[f] += color * saturate(dot(kFaceNormal[f], l));
			}
		}
	}
	if (Stats && !anyLit) {
		InterlockedAdd(VoxelStats[kStatUnlitCells], 1u);
	}
	const uint packedAlbedo = CellAlbedo[brick * kBrickCells + gi];
	if (Stats && packedAlbedo == 0) {
		InterlockedAdd(VoxelStats[kStatDefaultAlbedo], 1u);
	}
	const float3 albedo = packedAlbedo != 0 ? UnpackRadiance(packedAlbedo) : Albedo.xxx;

	// the lighting shader's sum: lights, then its emit colour (times the glow map), all times the base colour (Lighting.hlsl, diffuseColor)
	const uint cell = brick * kBrickCells + gi;
	float3 emit = 0;
	const uint instance = CellInstance[cell];
	if (instance != 0) {
		const float4 material = InstanceEmit[instance - 1];
		emit = material.rgb;
		if (asuint(material.w) != kNoTexture) {
			emit *= TextureAlbedo[asuint(material.w)].rgb;
		}
	}
	// Interior Sun: the sun's colour and direction as the lighting shaders take them, through the share the sun pass found
	const uint sunShares = SunOn ? CellSun[cell] : 0u;
	const float sunWindow = (sunShares != 0 && (SunWindows & 1u)) ? SunWindowVisibility(p) : 1.0;
	const float3 sunColor = Color::DirectionalLight(SharedData::DirLightColor.xyz) * sunWindow;
	[unroll] for (uint f = 0; f < kCellFaces; ++f)
	{
		if (front & (1u << f)) {
			const uint side = SideFacing(front, kFaceNormal[f]);
			const float3 bounce = UnpackRadiance(CellBounce[cell * kCellSides + side]) * BounceScale;
			const float3 sunLight = sunColor * saturate(dot(kFaceNormal[f], SharedData::DirLightDirection.xyz)) * (((sunShares >> (8 * side)) & 255u) / 255.0);
			CellRadiance[cell * kCellFaces + f] = PackRadiance((sum[f] + sunLight + bounce + emit) * albedo);
		}
	}
}
