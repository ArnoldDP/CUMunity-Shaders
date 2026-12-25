// How much of the waves frozen water leaves, read alike by the displacement and the shading.
//
// The wind raises waves only over open water. A frozen lake has none: the sheet keeps the wind off the water, its
// stiffness and weight damp whatever reaches it, and a hole broken in it, or the strip of water left along its shore,
// is too small for the wind to raise waves on. So the waves stop over the whole of water Ice Cover freezes (a still
// lake under its snow line, or distant water past the loaded land, as IceCover::GetSurface decides), holes and shore
// included. Rivers freeze only along their banks, and their open water keeps its waves.
//
// The frozen state is read on a lattice fixed in the world and blended between its points, so the share of the waves
// is continuous: a displaced vertex shared by two patches lands in one place, and where open water meets the ice the
// waves fade over one lattice step. That is about the distance over which an ice sheet bends to waves at its edge, its
// flexural length (D / (rho g))^(1/4): 2 to 6 m for lake ice 10 to 30 cm thick.
//
// Ice Cover's tests are rewritten here because IceCover.hlsli serves the pixel stage, and the domain stage cannot
// include it. Both stages read these, so the shading always matches the displacement.

#ifndef PHYSICAL_WATER_ICE_CALM_HLSLI
#define PHYSICAL_WATER_ICE_CALM_HLSLI

#if defined(SNOW_COVER)
#	include "Common/SharedData.hlsli"

#	if !defined(PSHADER)
namespace IceCover
{
	// The snow map Ice Cover freezes the lakes by, as IceCover.hlsli declares it for the pixel stage; Physical Water
	// binds it to the domain stage (PhysicalWater::ApplyDrawState)
	Texture2D<float> FarSnowMap : register(t44);
}
#	endif
#endif

namespace PhysicalWater
{
#if defined(SNOW_COVER)
	static const float kIceLatticeUnits = 256.0;   // game units between the points the frozen state is read at
	static const float kIceLandSpacing = 128.0;    // Mirrors IceCover::LandSpacing
	static const float kIceLevelFull = 1.0;        // Mirrors IceCover::LevelFull
	static const float kIceLevelFade = 4.0;        // Mirrors IceCover::LevelFade
	static const float kFreezeSnowAmount = 0.5;    // Mirrors IceCover::FreezeSnowAmount
	static const float kSeaHeightTolerance = 1.0;  // Mirrors IceCover::SeaHeightTolerance

	/** The lake whose bounds and level hold a point, or -1. Mirrors IceCover::FindLake. */
	int FindIceLake(float3 position)
	{
		int found = -1;
		[loop] for (uint i = 0; i < SharedData::iceCoverSettings.LakeCount && found < 0; i++)
		{
			const float4 bounds = SharedData::iceCoverSettings.LakeBounds[i];
			const float height = SharedData::iceCoverSettings.LakeHeights[i >> 2][i & 3];
			const float level = SharedData::iceCoverSettings.LakeLevels[i >> 2][i & 3];
			if (all(position.xy >= bounds.xy) && all(position.xy <= bounds.zw) && abs(position.z - height) < level + kIceLevelFade)
				found = int(i);
		}
		return found;
	}

	/** Whole on the lake's own level, gone a few units past it. Mirrors IceCover::GetLevelFade. */
	float IceLevelFade(float z, int lake)
	{
		const float height = SharedData::iceCoverSettings.LakeHeights[lake >> 2][lake & 3];
		const float level = SharedData::iceCoverSettings.LakeLevels[lake >> 2][lake & 3];
		return 1.0 - smoothstep(level + kIceLevelFull, level + kIceLevelFade, abs(z - height));
	}

	/** Past the land Ice Cover has loaded, where only distant water draws. Mirrors IceCover::IsPastLand. */
	bool PastIceLand(float2 position)
	{
		const float2 local = position / kIceLandSpacing - float2(SharedData::iceCoverSettings.LandOrigin);
		return any(local < 0.0) || any(local >= float(SharedData::iceCoverSettings.LandSize));
	}

	/** Seasonal snow at a point, which freezes water from kFreezeSnowAmount. Mirrors IceCover::GetSeasonalSnow. */
	float SeasonalSnow(float3 position)
	{
		uint width, height;
		IceCover::FarSnowMap.GetDimensions(width, height);
		const int2 last = int2(width, height) - 1;
		const float2 texel = clamp((position.xy * SharedData::snowCoverSettings.mapScale + SharedData::snowCoverSettings.mapOffset) * float2(width, height) - 0.5, 0.0, float2(last));
		const int2 corner = int2(texel);
		const int2 next = min(corner + 1, last);
		const float2 f = texel - float2(corner);
		const float top = lerp(IceCover::FarSnowMap.Load(int3(corner, 0)), IceCover::FarSnowMap.Load(int3(next.x, corner.y, 0)), f.x);
		const float bottom = lerp(IceCover::FarSnowMap.Load(int3(corner.x, next.y, 0)), IceCover::FarSnowMap.Load(int3(next, 0)), f.x);
		const float map = lerp(top, bottom, f.y);
		return (position.z - SharedData::snowCoverSettings.SnowHeightOffset + (map - 0.5) * SharedData::snowCoverSettings.mapZscale + SharedData::snowCoverSettings.SeasonalAltitude) / SharedData::snowCoverSettings.BlendSmoothness;
	}

	/**
	 * 1 where Ice Cover freezes still water at a point of the water surface, else 0: the lake and distant-water tests of
	 * IceCover::GetSurface, without the holes and the shore strip, which carry no waves either.
	 * @param position Absolute world position, game units
	 * @param level Height of the water surface, game units
	 */
	float StillIce(float2 position, float level)
	{
		// One exit: fxc reports an early return from a branch as a possibly uninitialized result
		float ice = 0.0;
		const float3 surfacePoint = float3(position, level);
		const int lake = FindIceLake(surfacePoint);
		[branch] if (lake >= 0)
		{
			// A river's ice grows out from its banks, and its open water keeps its waves
			[branch] if (SharedData::iceCoverSettings.LakeShelves[lake >> 2][lake & 3] < 0.0)
			{
				const float height = SharedData::iceCoverSettings.LakeHeights[lake >> 2][lake & 3];
				if (SeasonalSnow(float3(position, height)) >= kFreezeSnowAmount)
					ice = IceLevelFade(level, lake);
			}
		}
		else if (SharedData::iceCoverSettings.FarIce && PastIceLand(position) && abs(level - SharedData::iceCoverSettings.SeaHeight) >= kSeaHeightTolerance)
		{
			if (SeasonalSnow(surfacePoint) >= kFreezeSnowAmount)
				ice = 1.0;
		}
		return ice;
	}

	/**
	 * Share of the waves frozen water leaves at a point of the water's rest surface: 0 on a frozen lake, 1 on open water.
	 * @param position Absolute world position, game units
	 */
	float IceCalm(float3 position)
	{
		float calm = 1.0;
		[branch] if (SharedData::iceCoverSettings.LakeCount != 0 || SharedData::iceCoverSettings.FarIce)
		{
			const float2 lattice = position.xy / kIceLatticeUnits;
			const float2 corner = floor(lattice);
			const float2 blend = lattice - corner;
			// Sums the open water, so water frozen all round has exactly no waves
			calm = 0.0;
			[loop] for (uint i = 0; i < 4; i++)
			{
				const float2 side = float2(i & 1, i >> 1);
				const float2 share = lerp(1.0 - blend, blend, side);
				calm += share.x * share.y * (1.0 - StillIce((corner + side) * kIceLatticeUnits, position.z));
			}
		}
		return calm;
	}
#else
	float IceCalm(float3 position)
	{
		return 1.0;
	}
#endif
}

#endif
