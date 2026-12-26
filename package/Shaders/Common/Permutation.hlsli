#ifndef __PERMUTATION_DEPENDENCY_HLSL__
#define __PERMUTATION_DEPENDENCY_HLSL__

namespace Permutation
{

	namespace SkyTechnique
	{
		static const uint SunOcclude = 0;
		static const uint SunGlare = 1;
		static const uint MoonAndStarsMask = 2;
		static const uint Stars = 3;
		static const uint Clouds = 4;
		static const uint CloudsLerp = 5;
		static const uint CloudsFade = 6;
		static const uint Texture = 7;
		static const uint Sky = 8;
	}

	namespace LightingTechnique
	{
		static const uint Glowmap = 2;
		static const uint TreeAnim = 12;
		static const uint MTLandLODBlend = 19;
	}

	namespace LightingFlags
	{
		static const uint VertexColor = (1 << 0);
		static const uint Skinned = (1 << 1);
		static const uint ModelSpaceNormals = (1 << 2);
		// Flags 3 to 8 are unused by vanilla
		static const uint LandscapeSeams = (1 << 5);
		static const uint Specular = (1 << 9);
		static const uint SoftLighting = (1 << 10);
		static const uint RimLighting = (1 << 11);
		static const uint BackLighting = (1 << 12);
		static const uint ShadowDir = (1 << 13);
		static const uint DefShadow = (1 << 14);
		static const uint ProjectedUV = (1 << 15);
		static const uint DepthWriteDecals = (1 << 15);  // (HAIR technique only)
		static const uint AnisoLighting = (1 << 16);
		static const uint AmbientSpecular = (1 << 17);
		static const uint WorldMap = (1 << 18);
		static const uint BaseObjectIsSnow = (1 << 19);
		static const uint DoAlphaTest = (1 << 20);
		static const uint Snow = (1 << 21);
		static const uint CharacterLight = (1 << 22);
		static const uint AdditionalAlphaMask = (1 << 23);
	}

	namespace WaterFlags
	{
		static const uint Vc = (1 << 0);
		static const uint NormalTexCoord = (1 << 1);
		static const uint Reflections = (1 << 2);
		static const uint Refractions = (1 << 3);
		static const uint Depth = (1 << 4);
		static const uint Interior = (1 << 5);
		static const uint Wading = (1 << 6);
		static const uint VertexAlphaDepth = (1 << 7);
		static const uint Cubemap = (1 << 8);
		static const uint Flowmap = (1 << 9);
		static const uint BlendNormals = (1 << 10);
	}

	namespace EffectFlags
	{
		static const uint GrayscaleToColor = (1 << 19);
		static const uint GrayscaleToAlpha = (1 << 20);
		static const uint IgnoreTexAlpha = (1 << 21);
		static const uint SkyObject = (1 << 24);
	}

	namespace ExtraFlags
	{
		static const uint InWorld = (1 << 0);
		static const uint InReflection = (1 << 1);
		static const uint IsBeastRace = (1 << 2);
		static const uint GrassSphereNormal = (1 << 3);
		static const uint IsSun = (1 << 4);
		static const uint SuppressExternalEmittance = (1 << 5);
		static const uint AdditiveLighting = (1 << 6);
		// Eyes, lashes and brows.
		static const uint IsEye = (1 << 7);
		static const uint NoSnow = (1 << 8);
		static const uint NoFoliageTint = (1 << 9);
		static const uint WaterFlowmapAtlas = (1 << 10);
		static const uint IsMoon = (1 << 11);
		static const uint NoSkyScattering = (1 << 12);
		// Allocated downward from bit 31; keep in sync with State::ExtraShaderDescriptors (State.h).
		// Geometry of a humanoid (ActorTypeNPC) actor; see NeuralRenderingCategories::Equipment.
		static const uint IsHumanoidActor = (1u << 31);
		// Hair or facial-hair head part, whatever its shader type; see NeuralRenderingCategories::Hair.
		static const uint IsHair = (1u << 30);
		// Two-bit NeuralRenderingCategories object group (bit 28 low, bit 27 high), set by
		// NeuralRendering::SetupGeometryCategory. Bit 27 is shared with PlacedFire: the group
		// is read only in Lighting.hlsl, PlacedFire only in Effect.hlsl.
		static const uint NeuralObjectGroupLow = (1u << 28);
		static const uint NeuralObjectGroupHigh = (1u << 27);
		static const uint SnowRooftop = (1 << 13);
		static const uint SnowLODTree = (1 << 14);
		static const uint SourceAlphaBlend = (1 << 15);
		static const uint NightEyeEyeshine = (1 << 16);
		static const uint NightEyeMask = (1 << 17);
		static const uint NightEyeActor = (1 << 18);
		static const uint NightEyeEnemy = (1 << 19);
		static const uint NightEyeAlly = (1 << 20);
		static const uint ProjectedTextureIsSRGB = (1 << 21);
		static const uint GrassPBR = (1 << 22);
		static const uint IsSecunda = (1 << 23);
		static const uint IsStarField = (1 << 24);
		static const uint IsGalaxyLayer = (1 << 25);
		static const uint PlacedEffect = (1 << 26);
		static const uint PlacedFire = (1 << 27);  // Shares bit 27 with NeuralObjectGroupHigh (Effect.hlsl only).
		static const uint HairNormalFlow = (1 << 25);  // Shares bit 25 with IsGalaxyLayer (Lighting.hlsl only).
		static const uint SnowInactive = (1u << 29);
	}

	namespace ExtraFeatureFlags
	{
		static const int THLand0HasDisplacement = (1 << 0);
		static const int THLand1HasDisplacement = (1 << 1);
		static const int THLand2HasDisplacement = (1 << 2);
		static const int THLand3HasDisplacement = (1 << 3);
		static const int THLand4HasDisplacement = (1 << 4);
		static const int THLand5HasDisplacement = (1 << 5);
		static const int THLandHasDisplacement = (1 << 9);
		static const int TVMeshVariation = (1 << 10);
		static const int TerrainNoBlend = (1 << 11);  // the mesh opts out of Terrain Blending
		static const int ShallowWaterMesh = (1 << 12);  // a rapids foam or water shape Physical Water's flow simulation takes over
		static const int Waterfall = (1 << 13);  // a waterfall shape whose water Physical Water draws (PhysicalWater/Waterfall.hlsli)
	}

	cbuffer PerShader : register(b4)
	{
		uint VertexShaderDescriptor;
		uint PixelShaderDescriptor;
		uint ExtraShaderDescriptor;
		uint ExtraFeatureDescriptor;

		float EffectRadius;
		uint BaseTextureIsWorking;
		uint RenderToUI;
		float GrassCanopyHeight;  // Model-space height of the grass mesh being drawn
		// Physical Water's falling water (ExtraFeatureFlags::Waterfall): x = absolute world height of the lip, game units;
		// y = 1 for the churn where a falls lands, 0 for falling water; zw unused
		float4 WaterfallData;

		// Extended Materials height pyramid slices of the draw's height sources, two 16-bit
		// slices per component (ExtendedMaterials::HeightPyramidSlice).
		uint4 HeightPyramidSlices;

		float MaterialEmissiveMultiplier;  // Interior Sun window glow scale for this lighting draw, 1 otherwise
		float DecalDepthOffset;            // The game's depth offset for this decal, 0 for everything else
		float DecalDepthLimit;             // Furthest world distance it may move the decal, times the near plane distance
		float PerShaderPadding;
	};

	/** @brief Moves a decal towards the camera by the game's depth offset. That offset grows with distance squared, so it is capped to a world distance: far decals would show through objects in front of them. Expects reversed clip space, leaves other draws untouched. */
	float4 OffsetDecalDepth(float4 clipPosition)
	{
		float offset = min(DecalDepthOffset * (clipPosition.w - clipPosition.z), DecalDepthLimit / max(clipPosition.w, 1.0));
		clipPosition.z = DecalDepthOffset > 0.0 ? clipPosition.z + offset : clipPosition.z;
		return clipPosition;
	}
}

// Scene encoding depends on the draw permutation, so it lives here.
#include "Common/PreExposure.hlsli"

namespace PreExposure
{
	// Reflection captures and menu models are lighting/UI data, not scene color.
	float3 EncodeScene(float3 value)
	{
		return !Permutation::RenderToUI && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection) ? Encode(value) : value;
	}
}
#endif  // __PERMUTATION_DEPENDENCY_HLSL__
