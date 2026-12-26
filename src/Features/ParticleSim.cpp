#include "ParticleSim.h"

#include "Deferred.h"
#include "Features/CloudShadows.h"
#include "Features/Effects11.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/IBL.h"
#include "Features/InteriorSun.h"
#include "Features/LightLimitFix.h"
#include "Features/LinearLighting.h"
#include "Features/PhysicalSky.h"
#include "Features/ReverseZ.h"
#include "Features/Skylighting.h"
#include "Features/SnowCover.h"
#include "Features/SnowDeformation.h"
#include "Features/TerrainBlending.h"
#include "Features/TerrainShadows.h"
#include "Features/UnifiedWater.h"
#include "Features/VolumetricShadows.h"
#include "Features/WetnessEffects.h"
#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/DebugSection.h"
#include "Utils/Game.h"
#include "Utils/UI.h"
#include "Wind.h"

#include "RE/B/bhkPickData.h"

#define I18N_KEY_PREFIX "feature.particle_sim."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ParticleSim::Settings,
	Enabled,
	IncludeNPCs,
	UseWetnessEffects,
	UseSnowCover,
	MaxDistance,
	DustIntensity,
	SnowIntensity,
	SplashIntensity,
	WadeIntensity,
	BreathIntensity,
	SnowDriftIntensity,
	LeafIntensity,
	LeafSize,
	LeafGroundTime,
	LeavesReact,
	LeavesInWind,
	FallingLeafIntensity,
	SeedPuffIntensity,
	AmbientDistance,
	FireflyIntensity,
	FireflyBrightness,
	FirefliesWarmMonthsOnly,
	ForceIntensity,
	PollenIntensity,
	DustMoteIntensity,
	InsectIntensity,
	ButterflyIntensity,
	MothIntensity,
	DragonflyIntensity,
	BirdIntensity,
	BatIntensity,
	EmberIntensity,
	EmberBrightness,
	FireBrightness,
	FireSaturation,
	FireTint,
	FireSmoke,
	BloodInWater,
	UndeadBleed,
	MountainClouds,
	CloudOpacity,
	CloudDistance,
	RiverMist,
	OrderIndependentBlending,
	ParticleSize,
	Lifetime,
	Opacity,
	SurfaceOverride)

namespace
{
	constexpr uint32_t kSlotsPerEvent = 64;
	constexpr uint32_t kMaxParticles = 16384;
	constexpr uint32_t kMaxEventsPerFrame = 256;
	constexpr uint32_t kMaxPendingFootsteps = 256;
	constexpr float kGravity = 686.0f;
	constexpr float kMaxDeltaTime = 0.1f;
	constexpr float kMaxParticleLifetime = 2.2f;
	constexpr float kTeleportDistance = 4096.0f;
	constexpr float kSoftDistance = 12.0f;
	constexpr uint32_t kWadeSlots = 32;
	constexpr uint32_t kMaxWadesPerOwner = 2;
	constexpr uint32_t kMaxWadeEventsPerFrame = 32;
	constexpr uint32_t kWadeForgetFrames = 30;
	constexpr float kWadeSpacing = 32.0f;
	constexpr float kWadeMinSpeed = 60.0f;
	constexpr float kMaxWadeSpeed = 900.0f;
	constexpr float kWadeFrontMargin = 3.0f;
	constexpr float kWadeSpeedSmoothing = 0.08f;
	constexpr float kWadePowder = 11.0f;
	constexpr float kWadeClods = 5.0f;
	constexpr uint32_t kBreathSlots = 4;
	constexpr uint32_t kBreathForgetFrames = 120;
	constexpr float kBreathMaxDistance = 2048.0f;
	constexpr float kBreathInterval = 3.4f;
	constexpr float kBreathExhale = 0.55f;
	constexpr float kBreathEmitInterval = 0.09f;
	constexpr float kBreathSnowThreshold = 0.15f;
	constexpr uint32_t kMaxLeaves = 16384;
	constexpr uint32_t kMaxBuffered = kMaxParticles + kMaxLeaves;
	constexpr uint32_t kMaxLeavesPerEvent = 24;
	constexpr float kLeavesPerStep = 9.0f;
	constexpr float kLeafFlightTime = 6.0f;
	constexpr float kBirdFlightTime = 48.0f;  // longest bird Lifetime in SpawnCS
	constexpr float kMoverMinSpeed = 25.0f;
	constexpr float kNoWater = -1.0e9f;
	constexpr uint32_t kDyeSize = 512;
	constexpr float kDyeExtent = 4096.0f;
	constexpr float kDyeSnap = 64.0f;
	constexpr float kDyeHalfLife = 14.0f;
	constexpr float kDyeLifetime = 110.0f;
	constexpr float kDyeDiffusionRate = 3.0f;
	constexpr float kDyeFlowSpeed = 45.0f;
	constexpr float kDyeLeakTime = 9.0f;
	constexpr float kDyeLeakRate = 0.8f;
	constexpr float kDyeLeakRadius = 30.0f;
	constexpr float kDyeWoundTime = 2.0f;
	constexpr float kDyeWoundRate = 2.5f;
	constexpr float kDyeWoundRadius = 24.0f;
	constexpr float kDyeWoundReach = 16.0f;
	constexpr uint32_t kMaxDyeLeaks = 8;
	constexpr float kDeathLeakDelay = 2.5f;
	constexpr float kDeathBoneClearance = 3.0f;
	constexpr uint32_t kDyeTextureSlot = 13;
	constexpr uint32_t kLeafFlagReact = 1u << 0;
	constexpr uint32_t kLeafFlagHighlight = 1u << 1;
	constexpr uint32_t kLeafEventLandSlope = 1u << 0;
	constexpr float kLandSlopeProbe = 48.0f;
	constexpr float kMaxLandSlope = 1.2f;
	constexpr uint32_t kLeafEventAmbient = 1u << 1;
	constexpr float kAmbientAttemptsPerSecond = 40.0f;
	constexpr uint32_t kMaxAmbientPerFrame = 6;
	constexpr uint32_t kMaxAmbientPerFrameCap = 12;
	constexpr float kSeedPuffShare = 0.35f;
	constexpr float kAmbientCluster = 10.0f;
	constexpr uint32_t kMaxAmbientCluster = 24;
	constexpr float kAmbientNear = 80.0f;
	constexpr float kAmbientFar = 700.0f;
	constexpr float kAmbientHalfAngle = 1.0f;
	constexpr float kGrassHeight = 45.0f;
	constexpr float kCanopyHeight = 380.0f;
	constexpr float kFireflyProbesPerSecond = 8.0f;
	constexpr uint32_t kMaxFireflyPerFrame = 2;
	constexpr float kFireflyCluster = 4.0f;
	constexpr uint32_t kMaxFireflyCluster = 8;
	constexpr float kPollenProbesPerSecond = 10.0f;
	constexpr float kMoteProbesPerSecond = 6.0f;
	constexpr uint32_t kMoteCluster = 20;
	constexpr float kMoteNear = 60.0f;
	constexpr float kMoteFar = 500.0f;
	constexpr float kMoteHover = 260.0f;
	constexpr float kGnatProbesPerSecond = 1.2f;
	constexpr uint32_t kMaxPollenCluster = 16;
	constexpr float kPollenHover = 160.0f;
	constexpr uint32_t kMaxPendingHits = 64;
	constexpr float kHitMaxOffset = 600.0f;
	constexpr uint32_t kMaxForceSources = 16;
	constexpr float kPollenNear = 40.0f;
	constexpr float kPollenFar = 500.0f;
	constexpr float kGnatNear = 60.0f;
	constexpr float kGnatFar = 650.0f;
	constexpr float kButterflyProbesPerSecond = 1.6f;
	constexpr float kDragonflyProbesPerSecond = 0.8f;
	constexpr float kMothProbesPerSecond = 0.6f;
	constexpr float kButterflyNear = 80.0f;
	constexpr float kButterflyFar = 700.0f;
	constexpr float kDragonflyNear = 100.0f;
	constexpr float kDragonflyFar = 800.0f;
	constexpr float kMothFar = 900.0f;
	constexpr float kMothMinRadius = 96.0f;
	constexpr float kMothMaxRadius = 1400.0f;
	constexpr float kMothLightDrift = 24.0f;
	constexpr float kMothLightSettle = 3.0f;
	constexpr float kMothLightForget = 2.0f;
	constexpr size_t kMaxMothLights = 32;
	constexpr float kBirdFlocksPerSecond = 1.0f / 30.0f;
	constexpr float kBirdTestRate = 10.0f;
	constexpr float kBatFlocksPerSecond = 1.0f / 10.0f;
	constexpr float kEmberReach = 1800.0f;
	constexpr float kEmberMergeDistance = 60.0f;
	constexpr uint32_t kMaxEmberSources = 24;
	constexpr uint32_t kMaxSmokeSources = 24;
	constexpr uint32_t kMaxSmokePuffs = 480;
	constexpr uint32_t kSmokeLightTexels = 8;
	constexpr uint32_t kSmokeIndexFlag = 0x40000000u;
	constexpr float kSmokeReach = 5000.0f;
	constexpr float kSmokeAcquireReach = kSmokeReach * 0.9f;
	constexpr float kSmokeHoldBias = 0.8f;
	constexpr size_t kMaxLoadedRefs = 4096;
	constexpr size_t kMaxLoadedCloudRefs = 65536;
	constexpr uint32_t kMaxSettlingFrames = 120;
	constexpr float kSmokePuffsPerSecond = 1.6f;
	constexpr float kSmokeDriftSpread = 0.3f;
	constexpr float kSmokeCeilingReach = 3000.0f;
	constexpr float kSmokeMaxRadius = 320.0f;
	constexpr float kSmokeMinOpacity = 0.002f;
	constexpr float kSmokeVanishDepth = 0.015f;
	constexpr float kSmokeCastRise = 10.0f;
	constexpr float kSmokeHoodGap = 60.0f;
	constexpr float kSmokeCeilingRecheck = 0.4f;
	constexpr float kSmokeOpenSky = 1.0e6f;
	constexpr float kSmokeRoofShift = 200.0f;
	constexpr float kSmokeRoofFadePerSecond = 0.5f;
	constexpr float kSmokeThroughRoofFadePerSecond = 2.0f;
	constexpr float kSmokeRoofProbe = 60.0f;
	constexpr float kEmberSourcesPerSecond = 2.5f;
	constexpr float kEmberCrackleChance = 0.08f;
	constexpr float kEmberScanInterval = 0.5f;
	constexpr uint32_t kMaxCloudSprites = 4096;
	constexpr float kCloudScanInterval = 1.0f;
	constexpr float kCloudScanReach = 1.0e6f;
	constexpr int32_t kCloudOffsetFlag = 0x100;
	constexpr int32_t kCloudOpacityShift = 9;
	constexpr const char* kCloudSheetPath = "textures\\sky\\skyrimcloudsheet01.dds";
	constexpr const char* kMistTilePath = "textures\\effects\\cloudtile.dds";
	constexpr uint32_t kMaxMistPatches = 48;
	constexpr uint32_t kMistProbesPerFrame = 6;
	constexpr uint32_t kMistIndexFlag = 0x80000000u;
	constexpr float kMistNear = 250.0f;
	constexpr float kMistReach = 6000.0f;

	// Extents of the vanilla Sky\CloudShape0N / CloudDistant0N cards (then their INV_ mirrors) in the placed ref's space, from their vertices plus the shape transform (the NIF root's own rotation is replaced by the ref's): long horizontal axis (0 = x, 1 = y), centre, half length, half thickness, half height, sheet band (-1 = composite of all bands).
	struct CloudModel
	{
		uint32_t longAxis;
		float center[3];
		float length;
		float thickness;
		float height;
		int32_t band;
	};
	constexpr uint32_t kCloudModelCount = 13;
	constexpr std::array<CloudModel, kCloudModelCount * 2> kCloudModels{ {
		{ 1, { 0.0f, 0.0f, 0.0f }, 3894.0f, 706.0f, 2812.0f, 0 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 3907.0f, 624.0f, 2643.0f, 1 },
		{ 0, { 0.0f, 0.0f, 0.0f }, 6972.0f, 1365.0f, 3015.0f, 2 },
		{ 0, { 0.0f, 0.0f, 0.0f }, 3914.0f, 599.0f, 2466.0f, 3 },
		{ 0, { -310.0f, -91.0f, -88.0f }, 3914.0f, 533.0f, 2555.0f, 4 },
		{ 0, { 0.0f, 0.0f, 0.0f }, 3694.0f, 698.0f, 2875.0f, 5 },
		{ 1, { 0.0f, -240.0f, 376.0f }, 11222.0f, 2293.0f, 4978.0f, -1 },
		{ 1, { -1070.0f, 20.0f, -272.0f }, 6495.0f, 1642.0f, 2850.0f, -1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 6869.0f, 1512.0f, 3336.0f, -1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 9990.0f, 1694.0f, 4402.0f, -1 },
		{ 1, { -639.0f, -486.0f, 114.0f }, 7900.0f, 1657.0f, 3330.0f, -1 },
		{ 1, { -1248.0f, -213.0f, 0.0f }, 9471.0f, 2411.0f, 3714.0f, -1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 6972.0f, 1354.0f, 3015.0f, 2 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 3894.0f, 706.0f, 2812.0f, 0 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 3907.0f, 624.0f, 2643.0f, 1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 6972.0f, 1365.0f, 3015.0f, 2 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 3914.0f, 599.0f, 2466.0f, 3 },
		{ 1, { 91.0f, 310.0f, -88.0f }, 3914.0f, 533.0f, 2555.0f, 4 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 3694.0f, 698.0f, 2875.0f, 5 },
		{ 1, { 0.0f, 240.0f, 376.0f }, 11222.0f, 2293.0f, 4978.0f, -1 },
		{ 1, { -1070.0f, -20.0f, -272.0f }, 6495.0f, 1642.0f, 2850.0f, -1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 6869.0f, 1512.0f, 3336.0f, -1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 9990.0f, 1694.0f, 4402.0f, -1 },
		{ 1, { -639.0f, 486.0f, 114.0f }, 7900.0f, 1657.0f, 3330.0f, -1 },
		{ 1, { -1248.0f, 213.0f, 0.0f }, 9471.0f, 2411.0f, 3714.0f, -1 },
		{ 1, { 0.0f, 0.0f, 0.0f }, 6972.0f, 1354.0f, 3015.0f, 2 },
	} };
	// Top and height in v of the six cloud strips stacked in skyrimcloudsheet01.dds, matching CloudShape01-06's UVs.
	constexpr std::array<std::array<float, 2>, 6> kCloudBands{ { { 0.009f, 0.152f }, { 0.210f, 0.117f }, { 0.357f, 0.136f }, { 0.539f, 0.103f }, { 0.688f, 0.106f }, { 0.834f, 0.166f } } };

	int32_t ClassifyCloudModel(const char* a_model)
	{
		if (!a_model)
			return -1;
		// Runs for every static that gets 3D, so anything that is not under sky\cloud or sky\inv_cloud leaves before the string copy.
		const char* tail = _strnicmp(a_model, "meshes\\", 7) == 0 || _strnicmp(a_model, "meshes/", 7) == 0 ? a_model + 7 : a_model;
		if (_strnicmp(tail, "sky\\", 4) != 0 && _strnicmp(tail, "sky/", 4) != 0)
			return -1;
		if (_strnicmp(tail + 4, "cloud", 5) != 0 && _strnicmp(tail + 4, "inv_cloud", 9) != 0)
			return -1;
		std::string path = a_model;
		std::ranges::transform(path, path.begin(), [](char a_char) { return a_char == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(a_char))); });
		if (path.starts_with("meshes\\"))
			path.erase(0, 7);
		const bool inverted = path.starts_with("sky\\inv_");
		if (inverted)
			path.erase(4, 4);
		size_t digitAt = 0;
		uint32_t first = 0;
		if (path.starts_with("sky\\cloudshape0")) {
			digitAt = 15;
		} else if (path.starts_with("sky\\clouddistant0")) {
			digitAt = 17;
			first = 6;
		} else {
			return -1;
		}
		if (path.size() <= digitAt + 1 || path[digitAt] < '1' || path[digitAt] > '6')
			return -1;
		const std::string_view suffix = std::string_view(path).substr(digitAt + 1);
		if (!suffix.starts_with('.') && !suffix.starts_with('_'))
			return -1;
		uint32_t index = first + static_cast<uint32_t>(path[digitAt] - '1');
		const bool offset = suffix.starts_with("_o");
		if (offset && index == 2)
			index = 12;
		if (inverted)
			index += kCloudModelCount;
		const int32_t opacity = suffix.find("_25") != std::string_view::npos ? 2 : (suffix.find("_50") != std::string_view::npos ? 1 : 0);
		return static_cast<int32_t>(index) | (offset ? kCloudOffsetFlag : 0) | (opacity << kCloudOpacityShift);
	}
	void CollectFlameBounds(RE::NiAVObject* a_object, std::vector<RE::NiBound>& a_bounds)
	{
		if (!a_object || a_object->GetAppCulled())
			return;
		if (auto* geometry = a_object->AsGeometry()) {
			auto& data = geometry->GetGeometryRuntimeData();
			auto* property = data.shaderProperty.get();
			auto* alpha = data.alphaProperty.get();
			if (property && alpha && property->GetRTTI() == globals::rtti::BSEffectShaderPropertyRTTI.get() && (alpha->alphaFlags & 0x1E0) == 0 && geometry->worldBound.radius > 0.0f)
				a_bounds.push_back(geometry->worldBound);
			return;
		}
		if (auto* node = a_object->AsNode()) {
			for (auto& child : node->GetChildren())
				CollectFlameBounds(child.get(), a_bounds);
		}
	}
	bool GetNodePosition(RE::NiAVObject* a_root, const RE::BSFixedString& a_name, RE::NiPoint3& o_position)
	{
		const auto node = a_root ? a_root->GetObjectByName(a_name) : nullptr;
		if (!node || !std::isfinite(node->world.translate.x) || !std::isfinite(node->world.translate.y) || !std::isfinite(node->world.translate.z))
			return false;
		o_position = node->world.translate;
		return true;
	}

	RE::NiPoint3 GetTorsoPosition(RE::Actor* a_actor)
	{
		static const RE::BSFixedString spine{ "NPC Spine2 [Spn2]" };
		RE::NiPoint3 position;
		if (GetNodePosition(a_actor->Get3D(false), spine, position) && position.GetDistance(a_actor->GetPosition()) < 1000.0f)
			return position;
		const float height = a_actor->GetHeight();
		return a_actor->GetPosition() + RE::NiPoint3{ 0.0f, 0.0f, (std::isfinite(height) && height > 0.0f ? height : 128.0f) * 0.55f };
	}
	constexpr float kFireflyNear = 120.0f;
	constexpr float kFireflyFar = 900.0f;
	constexpr float kFireflyHover = 110.0f;
	constexpr float kCellSize = 4096.0f;
	constexpr float kQuadSize = 2048.0f;
	constexpr float kLandVertexSpacing = 128.0f;
	constexpr int kLandGridSize = 17;
	constexpr int kLandLayers = 6;

	constexpr uint32_t kTagLeft = 1u << 0;
	constexpr uint32_t kTagRight = 1u << 1;
	constexpr uint32_t kTagFront = 1u << 2;
	constexpr uint32_t kTagBack = 1u << 3;
	constexpr uint32_t kTagSprint = 1u << 4;
	constexpr uint32_t kTagJump = 1u << 5;
	constexpr uint32_t kTagLand = 1u << 6;
	constexpr uint32_t kTagScuff = 1u << 7;

	constexpr uint32_t kFrameFlagWetness = 1u << 0;
	constexpr uint32_t kFrameFlagSnowCover = 1u << 1;
	constexpr uint32_t kFrameFlagFog = 1u << 2;
	constexpr uint32_t kFrameFlagInterior = 1u << 3;
	constexpr uint32_t kFrameFlagBlanket = 1u << 4;
	constexpr uint32_t kFrameFlagField = 1u << 5;
	constexpr uint32_t kFrameFlagWBOIT = 1u << 6;
	constexpr uint32_t kFrameFlagSolidPass = 1u << 7;
	constexpr uint32_t kFrameFlagFrontPass = 1u << 8;
	constexpr uint32_t kFrameFlagSmokeLightPass = 1u << 9;
	constexpr float kNoFrontDepth = 1.0e9f;
	constexpr uint32_t kEventFlagLanding = 1u << 0;
	constexpr uint32_t kEventFlagWade = 1u << 1;
	constexpr uint32_t kEventFlagBreath = 1u << 2;
	constexpr uint32_t kEventFlagDrift = 1u << 4;
	constexpr float kDriftProbesPerSecond = 36.0f;
	constexpr uint32_t kDriftSlots = 40;
	constexpr uint32_t kMaxDriftPerFrame = 6;
	constexpr float kDriftNear = 60.0f;
	constexpr float kDriftFar = 1200.0f;
	constexpr float kDriftBankStep = 64.0f;
	constexpr float kDriftBankReach = 768.0f;
	constexpr float kDriftBankFalloff = 450.0f;
	constexpr float kDriftOpenIce = 0.25f;

	enum class HitBody
	{
		Unknown,
		Flesh,
		Other
	};

	HitBody ClassifyHitBody(const RE::BGSMaterialType* a_material)
	{
		if (!a_material)
			return HitBody::Unknown;
		switch (a_material->materialID) {
		case RE::MATERIAL_ID::kSkinMetalLarge:
		case RE::MATERIAL_ID::kSkinMetalSmall:
		case RE::MATERIAL_ID::kMetalSolid:
		case RE::MATERIAL_ID::kMetalHeavy:
		case RE::MATERIAL_ID::kMetalLight:
		case RE::MATERIAL_ID::kChainMetal:
		case RE::MATERIAL_ID::kDraugrSkeleton:
		case RE::MATERIAL_ID::kSkinSkeleton:
		case RE::MATERIAL_ID::kBoneActor:
		case RE::MATERIAL_ID::kBone:
		case RE::MATERIAL_ID::kGhost:
		case RE::MATERIAL_ID::kIce:
		case RE::MATERIAL_ID::kIceForm:
		case RE::MATERIAL_ID::kStone:
		case RE::MATERIAL_ID::kStoneHeavy:
		case RE::MATERIAL_ID::kStoneBroken:
		case RE::MATERIAL_ID::kWood:
		case RE::MATERIAL_ID::kWoodHeavy:
		case RE::MATERIAL_ID::kWoodLight:
			return HitBody::Other;
		case RE::MATERIAL_ID::kSkin:
		case RE::MATERIAL_ID::kSkinSmall:
		case RE::MATERIAL_ID::kSkinLarge:
		case RE::MATERIAL_ID::kMeat:
		case RE::MATERIAL_ID::kOrganic:
		case RE::MATERIAL_ID::kOrganicLarge:
		case RE::MATERIAL_ID::kDragon:
		case RE::MATERIAL_ID::kAlduin:
		case RE::MATERIAL_ID::kInsect:
		case RE::MATERIAL_ID::kDLC1DeerSkin:
		case RE::MATERIAL_ID::kDLC1SabreCatPelt:
			return HitBody::Flesh;
		default:
			break;
		}

		const char* rawName = a_material->materialName.c_str();
		std::string name = rawName ? rawName : "";
		std::ranges::transform(name, name.begin(), [](unsigned char a_char) { return static_cast<char>(std::tolower(a_char)); });
		const auto has = [&name](std::string_view a_part) { return name.find(a_part) != std::string::npos; };
		if (has("metal") || has("chain") || has("skeleton") || has("bone") || has("ghost") || has("ice") || has("stone") || has("wood"))
			return HitBody::Other;
		if (has("skin") || has("meat") || has("organic") || has("flesh") || has("dragon") || has("insect") || has("pelt") || has("fur"))
			return HitBody::Flesh;
		return HitBody::Unknown;
	}

	enum class BloodType : uint32_t
	{
		Red = 0,
		Green = 1,
		None = 2
	};

	BloodType ClassifyBlood(RE::Actor* a_actor, bool a_undeadBleed)
	{
		const auto race = a_actor->GetRace();
		if (!race)
			return BloodType::Red;
		if (a_actor->HasKeywordString("ActorTypeDwarven") || a_actor->HasKeywordString("ActorTypeGhost"))
			return BloodType::None;

		const char* rawRaceName = race->GetFormEditorID();
		std::string raceName = rawRaceName ? rawRaceName : "";
		std::ranges::transform(raceName, raceName.begin(), [](unsigned char a_char) { return static_cast<char>(std::tolower(a_char)); });
		const auto named = [&raceName](std::string_view a_part) { return raceName.find(a_part) != std::string::npos; };
		if (named("skeleton") || named("ghost") || named("dwarven") || named("atronach") || named("wisp") || named("spriggan"))
			return BloodType::None;
		if (a_actor->HasKeywordString("ActorTypeUndead") && !a_actor->HasKeywordString("ActorTypeNPC"))
			return a_undeadBleed ? BloodType::Red : BloodType::None;

		const auto material = race->bloodImpactMaterial;
		if (named("spider") || named("chaurus") || (material && material->materialID == RE::MATERIAL_ID::kInsect))
			return BloodType::Green;
		const HitBody body = ClassifyHitBody(material);
		if (body == HitBody::Other)
			return BloodType::None;
		if (body == HitBody::Unknown && race->data.flags.any(RE::RACE_DATA::Flag::kDontShowBloodSpray))
			return BloodType::None;
		return BloodType::Red;
	}

	bool IsFinite(const RE::NiPoint3& a_point)
	{
		return std::isfinite(a_point.x) && std::isfinite(a_point.y) && std::isfinite(a_point.z);
	}

	RE::NiPoint3 Normalized(const RE::NiPoint3& a_vector, const RE::NiPoint3& a_fallback)
	{
		const float length = a_vector.Length();
		return length > 1e-3f && std::isfinite(length) ? a_vector / length : a_fallback;
	}

	constexpr uint32_t kConstantSlots = 13;
	constexpr uint32_t kCSResourceSlots = 8;
	constexpr uint32_t kVSResourceSlots = 2;
	constexpr uint32_t kPSResourceSlots = 6;
	constexpr uint32_t kPSSamplerSlots = 3;

	constexpr std::array<const char*, static_cast<size_t>(ParticleSim::Surface::Count) + 1> kSurfaceNames{
		"Auto", "Hard", "Dirt", "Gravel", "Sand", "Grass", "Mud", "Snow", "Ice", "Ash", "Water"
	};

	class DeathEventSink final : public RE::BSTEventSink<RE::TESDeathEvent>
	{
	public:
		static DeathEventSink* GetSingleton()
		{
			static DeathEventSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::TESDeathEvent* a_event, RE::BSTEventSource<RE::TESDeathEvent>*) override
		{
			if (a_event && a_event->dead && a_event->actorDying) {
				if (const auto actor = a_event->actorDying->As<RE::Actor>())
					globals::features::particleSim.QueueDeath(actor->GetHandle());
			}
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	class FootstepEventSink final : public RE::BSTEventSink<RE::BGSFootstepEvent>
	{
	public:
		static FootstepEventSink* GetSingleton()
		{
			static FootstepEventSink sink;
			return &sink;
		}

		RE::BSEventNotifyControl ProcessEvent(const RE::BGSFootstepEvent* a_event, RE::BSTEventSource<RE::BGSFootstepEvent>*) override
		{
			if (a_event)
				globals::features::particleSim.QueueFootstep(a_event->actor, a_event->tag);
			return RE::BSEventNotifyControl::kContinue;
		}
	};

	// Every path that gives a ref its 3D (Set3D, Load3D, distant attach) ends here; TESObjectLoadedEvent is only sent from it for scripted or alias-filled refs.
	struct TESObjectREFR_SetLoaded3D
	{
		static std::uint64_t thunk(RE::TESObjectREFR* a_ref, RE::NiAVObject* a_3D)
		{
			const auto result = func(a_ref, a_3D);
			if (a_ref && a_3D) {
				const auto* base = a_ref->GetBaseObject();
				const auto* model = base && (base->Is(RE::FormType::Static) || base->Is(RE::FormType::MovableStatic)) ? base->As<RE::TESModel>() : nullptr;
				globals::features::particleSim.QueueLoadedRef(a_ref->GetFormID(), model && ClassifyCloudModel(model->GetModel()) >= 0);
			}
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	namespace PrecisionInterop
	{
		enum class InterfaceVersion : uint8_t
		{
			V1,
			V2,
			V3,
			V4
		};

		enum class APIResult : uint8_t
		{
			OK,
			AlreadyRegistered,
			NotRegistered
		};

		struct PrecisionHitData
		{
			RE::Actor* attacker;
			RE::TESObjectREFR* target;
			RE::hkpRigidBody* hitRigidBody;
			RE::hkpRigidBody* hittingRigidBody;
			RE::NiPoint3 hitPos;
			RE::NiPoint3 separatingNormal;
			RE::NiPoint3 hitPointVelocity;
			RE::hkpShapeKey hitBodyShapeKey;
			RE::hkpShapeKey hittingBodyShapeKey;
		};

		using PostHitCallback = std::function<void(const PrecisionHitData&, const RE::HitData&)>;

		class IVPrecision1
		{
		public:
			virtual APIResult AddPreHitCallback(SKSE::PluginHandle a_handle, void* a_unused) noexcept = 0;
			virtual APIResult AddPostHitCallback(SKSE::PluginHandle a_handle, PostHitCallback&& a_callback) noexcept = 0;
		};

		using RequestPluginAPI = void* (*)(InterfaceVersion);
	}

	uint64_t HitPairKey(const RE::ActorHandle& a_aggressor, const RE::ActorHandle& a_target)
	{
		return (static_cast<uint64_t>(a_aggressor.native_handle()) << 32) | a_target.native_handle();
	}

	struct BGSImpactManager_ProcessCombatImpact
	{
		static RE::BSEventNotifyControl thunk(RE::BSTEventSink<RE::BGSCombatImpactEvent>* a_this, const RE::BGSCombatImpactEvent* a_event, RE::BSTEventSource<RE::BGSCombatImpactEvent>* a_source)
		{
			if (a_event) {
				if (const auto hit = *reinterpret_cast<const RE::HitData* const*>(a_event))
					globals::features::particleSim.QueueCombatImpact(*hit);
			}
			return func(a_this, a_event, a_source);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSTempEffectParticle_Spawn
	{
		static RE::BSTempEffectParticle* thunk(RE::TESObjectCELL* a_cell, float a_lifetime, const char* a_modelName, const RE::NiMatrix3& a_rotation, const RE::NiPoint3& a_position, float a_scale, uint32_t a_flags, RE::NiAVObject* a_target)
		{
			globals::features::particleSim.NoteEffectSpawn(a_modelName, a_position);
			return func(a_cell, a_lifetime, a_modelName, a_rotation, a_position, a_scale, a_flags, a_target);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSWaterShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags)
		{
			func(a_shader, a_pass, a_renderFlags);
			globals::features::particleSim.BindWaterDye();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShaderAccumulator_RenderEffects
	{
		static void thunk(RE::BSShaderAccumulator* a_accumulator, uint32_t a_renderFlags)
		{
			globals::features::particleSim.Render(a_accumulator);
			func(a_accumulator, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct PipelineBackup
	{
		PipelineBackup() = default;
		PipelineBackup(const PipelineBackup&) = delete;
		PipelineBackup& operator=(const PipelineBackup&) = delete;
		~PipelineBackup() { Release(); }

		ID3D11ComputeShader* cs = nullptr;
		ID3D11Buffer* csConstants[kConstantSlots] = {};
		ID3D11ShaderResourceView* csResources[kCSResourceSlots] = {};
		ID3D11UnorderedAccessView* csUAV = nullptr;
		ID3D11SamplerState* csSampler = nullptr;

		ID3D11VertexShader* vs = nullptr;
		ID3D11Buffer* vsConstants[kConstantSlots] = {};
		ID3D11ShaderResourceView* vsResources[kVSResourceSlots] = {};

		ID3D11PixelShader* ps = nullptr;
		ID3D11Buffer* psConstants[kConstantSlots] = {};
		ID3D11ShaderResourceView* psResources[kPSResourceSlots] = {};
		ID3D11SamplerState* psSamplers[kPSSamplerSlots] = {};

		ID3D11InputLayout* inputLayout = nullptr;
		D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;

		ID3D11RasterizerState* rasterizer = nullptr;
		UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE] = {};

		ID3D11RenderTargetView* renderTargets[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT] = {};
		ID3D11DepthStencilView* depthStencil = nullptr;
		ID3D11BlendState* blend = nullptr;
		FLOAT blendFactor[4] = {};
		UINT sampleMask = 0;
		ID3D11DepthStencilState* depthState = nullptr;
		UINT stencilRef = 0;

		void Save(ID3D11DeviceContext* a_context)
		{
			a_context->CSGetShader(&cs, nullptr, nullptr);
			a_context->CSGetConstantBuffers(0, kConstantSlots, csConstants);
			a_context->CSGetShaderResources(0, kCSResourceSlots, csResources);
			a_context->CSGetUnorderedAccessViews(0, 1, &csUAV);
			a_context->CSGetSamplers(0, 1, &csSampler);

			a_context->VSGetShader(&vs, nullptr, nullptr);
			a_context->VSGetConstantBuffers(0, kConstantSlots, vsConstants);
			a_context->VSGetShaderResources(0, kVSResourceSlots, vsResources);

			a_context->PSGetShader(&ps, nullptr, nullptr);
			a_context->PSGetConstantBuffers(0, kConstantSlots, psConstants);
			a_context->PSGetShaderResources(0, kPSResourceSlots, psResources);
			a_context->PSGetSamplers(0, kPSSamplerSlots, psSamplers);

			a_context->IAGetInputLayout(&inputLayout);
			a_context->IAGetPrimitiveTopology(&topology);

			a_context->RSGetState(&rasterizer);
			viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
			a_context->RSGetViewports(&viewportCount, viewports);

			a_context->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets, &depthStencil);
			a_context->OMGetBlendState(&blend, blendFactor, &sampleMask);
			a_context->OMGetDepthStencilState(&depthState, &stencilRef);
		}

		void Restore(ID3D11DeviceContext* a_context)
		{
			a_context->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, renderTargets, depthStencil);
			a_context->OMSetBlendState(blend, blendFactor, sampleMask);
			a_context->OMSetDepthStencilState(depthState, stencilRef);

			a_context->CSSetShader(cs, nullptr, 0);
			a_context->CSSetConstantBuffers(0, kConstantSlots, csConstants);
			a_context->CSSetShaderResources(0, kCSResourceSlots, csResources);
			a_context->CSSetUnorderedAccessViews(0, 1, &csUAV, nullptr);
			a_context->CSSetSamplers(0, 1, &csSampler);

			a_context->VSSetShader(vs, nullptr, 0);
			a_context->VSSetConstantBuffers(0, kConstantSlots, vsConstants);
			a_context->VSSetShaderResources(0, kVSResourceSlots, vsResources);

			a_context->PSSetShader(ps, nullptr, 0);
			a_context->PSSetConstantBuffers(0, kConstantSlots, psConstants);
			a_context->PSSetShaderResources(0, kPSResourceSlots, psResources);
			a_context->PSSetSamplers(0, kPSSamplerSlots, psSamplers);

			a_context->IASetInputLayout(inputLayout);
			a_context->IASetPrimitiveTopology(topology);

			a_context->RSSetState(rasterizer);
			a_context->RSSetViewports(viewportCount, viewports);

			Release();
		}

		void Release()
		{
			auto release = [](auto*& a_pointer) {
				if (a_pointer) {
					a_pointer->Release();
					a_pointer = nullptr;
				}
			};
			release(cs);
			for (auto& buffer : csConstants)
				release(buffer);
			for (auto& view : csResources)
				release(view);
			release(csUAV);
			release(csSampler);
			release(vs);
			for (auto& buffer : vsConstants)
				release(buffer);
			for (auto& view : vsResources)
				release(view);
			release(ps);
			for (auto& buffer : psConstants)
				release(buffer);
			for (auto& view : psResources)
				release(view);
			for (auto*& sampler : psSamplers)
				release(sampler);
			release(inputLayout);
			release(rasterizer);
			for (auto& view : renderTargets)
				release(view);
			release(depthStencil);
			release(blend);
			release(depthState);
		}
	};

	bool ContainsNoCase(std::string_view a_haystack, std::string_view a_needle)
	{
		if (a_needle.empty() || a_haystack.size() < a_needle.size())
			return false;
		auto it = std::search(a_haystack.begin(), a_haystack.end(), a_needle.begin(), a_needle.end(), [](char a, char b) {
			return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b));
		});
		return it != a_haystack.end();
	}

	uint32_t ClassifyTag(std::string_view a_tag)
	{
		uint32_t flags = 0;
		if (ContainsNoCase(a_tag, "left"))
			flags |= kTagLeft;
		if (ContainsNoCase(a_tag, "right"))
			flags |= kTagRight;
		if (ContainsNoCase(a_tag, "front"))
			flags |= kTagFront;
		if (ContainsNoCase(a_tag, "back"))
			flags |= kTagBack;
		if (ContainsNoCase(a_tag, "sprint"))
			flags |= kTagSprint;
		if (ContainsNoCase(a_tag, "jumpup"))
			flags |= kTagJump;
		if (ContainsNoCase(a_tag, "jumpdown") || ContainsNoCase(a_tag, "land"))
			flags |= kTagLand;
		if (ContainsNoCase(a_tag, "scuff"))
			flags |= kTagScuff;
		return flags;
	}

	ParticleSim::Surface ClassifyMaterial(RE::MATERIAL_ID a_material)
	{
		using Surface = ParticleSim::Surface;
		switch (a_material) {
		case RE::MATERIAL_ID::kDirt:
			return Surface::Dirt;
		case RE::MATERIAL_ID::kGravel:
			return Surface::Gravel;
		case RE::MATERIAL_ID::kSand:
			return Surface::Sand;
		case RE::MATERIAL_ID::kGrass:
			return Surface::Grass;
		case RE::MATERIAL_ID::kMud:
			return Surface::Mud;
		case RE::MATERIAL_ID::kSnow:
		case RE::MATERIAL_ID::kSnowStairs:
			return Surface::Snow;
		case RE::MATERIAL_ID::kIce:
		case RE::MATERIAL_ID::kIceForm:
			return Surface::Ice;
		case RE::MATERIAL_ID::kAsh:
			return Surface::Ash;
		case RE::MATERIAL_ID::kWater:
		case RE::MATERIAL_ID::kWaterPuddle:
			return Surface::Water;
		default:
			return Surface::Hard;
		}
	}

	bool CanBreathe(RE::Actor* a_actor)
	{
		auto race = a_actor->GetRace();
		if (!race)
			return false;
		for (const auto keyword : { "ActorTypeUndead", "ActorTypeDaedra", "ActorTypeDwarven", "ActorTypeGhost", "Vampire" }) {
			if (race->HasKeywordString(keyword))
				return false;
		}
		return true;
	}

	bool IsColdAt(RE::Actor* a_actor, const RE::NiPoint3& a_position)
	{
		auto sky = globals::game::sky;
		if (sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kSnow))
			return true;
		auto& snowCover = globals::features::snowCover;
		if (snowCover.SeasonalSnowAt(a_position).value_or(0.0f) > kBreathSnowThreshold)
			return true;
		auto controller = a_actor->GetCharController();
		return controller && (controller->surfaceMaterial == RE::MATERIAL_ID::kSnow || controller->surfaceMaterial == RE::MATERIAL_ID::kSnowStairs);
	}

	float4 ToFloat4(const RE::NiColor& a_color)
	{
		return { a_color.red, a_color.green, a_color.blue, 1.0f };
	}

	bool GetLandSlope(RE::TES* a_tes, const RE::NiPoint3& a_position, float2& o_slope)
	{
		float heights[4] = { a_position.z, a_position.z, a_position.z, a_position.z };
		const RE::NiPoint3 probes[4] = {
			{ a_position.x - kLandSlopeProbe, a_position.y, a_position.z },
			{ a_position.x + kLandSlopeProbe, a_position.y, a_position.z },
			{ a_position.x, a_position.y - kLandSlopeProbe, a_position.z },
			{ a_position.x, a_position.y + kLandSlopeProbe, a_position.z }
		};
		for (int i = 0; i < 4; ++i) {
			if (!a_tes->GetLandHeight(probes[i], heights[i]) || !std::isfinite(heights[i]))
				return false;
		}
		o_slope = { (heights[1] - heights[0]) / (2.0f * kLandSlopeProbe), (heights[3] - heights[2]) / (2.0f * kLandSlopeProbe) };
		const float slopeLength = std::sqrt(o_slope.x * o_slope.x + o_slope.y * o_slope.y);
		if (slopeLength > kMaxLandSlope) {
			o_slope.x *= kMaxLandSlope / slopeLength;
			o_slope.y *= kMaxLandSlope / slopeLength;
		}
		return true;
	}

	ParticleSim::LeafCover ClassifyLeafPath(std::string a_path)
	{
		ParticleSim::LeafCover cover{};
		std::transform(a_path.begin(), a_path.end(), a_path.begin(), [](unsigned char a_c) { return static_cast<char>(std::tolower(a_c)); });
		const auto has = [&a_path](std::initializer_list<std::string_view> a_keys) {
			return std::any_of(a_keys.begin(), a_keys.end(), [&a_path](std::string_view a_key) { return a_path.find(a_key) != std::string::npos; });
		};

		const bool rocky = has({ "rock", "stone", "gravel", "cliff", "boulder", "pebble" });
		const bool paved = has({ "road", "cobble", "street", "paving", "brick", "tile" });
		if (has({ "snow", "glacier", "frost" })) {
			cover.snow = paved ? 0.0f : (rocky ? 0.6f : 1.0f);
			return cover;
		}
		if (paved)
			return cover;

		const bool leafy = has({ "leaves", "leaf", "litter" });
		if (!has({ "moss" })) {
			if (has({ "grass", "meadow", "hay" }))
				cover.grass = rocky ? 0.5f : 1.0f;
			else if (has({ "tundra", "field", "plain", "farm", "steppe" }))
				cover.grass = rocky ? 0.4f : 0.8f;
		}
		if (has({ "fallforest", "autumn", "aspen" })) {
			cover.autumn = leafy ? 1.0f : has({ "grass" })   ? 0.55f :
			                          has({ "dirt", "mud" }) ? 0.45f :
			                          rocky                  ? 0.25f :
			                                                   0.5f;
		} else if (has({ "pineforest", "forestfloor", "conifer", "needle" })) {
			cover.green = (leafy || has({ "needle" })) ? 1.0f : has({ "moss" })    ? 0.4f :
			                                                rocky                  ? 0.2f :
			                                                has({ "dirt", "mud" }) ? 0.5f :
			                                                                         0.6f;
			cover.needles = 1.0f;
		} else if (leafy) {
			if (has({ "fall", "rift" })) {
				cover.autumn = 0.8f;
			} else {
				cover.green = 0.8f;
			}
		}
		return cover;
	}
}

const ParticleSim::LeafCover& ParticleSim::ClassifyLeafTexture(RE::TESLandTexture* a_texture)
{
	static const LeafCover none{};
	auto textureSet = a_texture ? Util::GetSeasonalSwap(a_texture->textureSet) : nullptr;
	if (!textureSet)
		return none;

	auto [it, inserted] = leafTextureCache.try_emplace(textureSet);
	if (inserted) {
		const char* path = textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse);
		if (path && *path)
			it->second = ClassifyLeafPath(path);
	}
	return it->second;
}

ParticleSim::LeafCover ParticleSim::GetLeafCover(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_position, std::string* o_dominant)
{
	LeafCover cover{};
	if (o_dominant)
		o_dominant->clear();
	if (!a_cell || !a_cell->IsExteriorCell())
		return cover;

	auto land = a_cell->GetRuntimeData().cellLand;
	const auto* coordinates = a_cell->GetCoordinates();
	if (!land || !land->loadedData || !coordinates)
		return cover;

	const float localX = std::clamp(a_position.x - static_cast<float>(coordinates->cellX) * kCellSize, 0.0f, kCellSize - 0.01f);
	const float localY = std::clamp(a_position.y - static_cast<float>(coordinates->cellY) * kCellSize, 0.0f, kCellSize - 0.01f);
	const uint32_t quadX = localX >= kQuadSize ? 1u : 0u;
	const uint32_t quadY = localY >= kQuadSize ? 1u : 0u;
	const uint32_t quad = quadX | (quadY << 1);
	const float gridX = (localX - static_cast<float>(quadX) * kQuadSize) / kLandVertexSpacing;
	const float gridY = (localY - static_cast<float>(quadY) * kQuadSize) / kLandVertexSpacing;
	const int x0 = std::clamp(static_cast<int>(gridX), 0, kLandGridSize - 2);
	const int y0 = std::clamp(static_cast<int>(gridY), 0, kLandGridSize - 2);
	const float fx = std::clamp(gridX - static_cast<float>(x0), 0.0f, 1.0f);
	const float fy = std::clamp(gridY - static_cast<float>(y0), 0.0f, 1.0f);

	const auto& data = *land->loadedData;
	std::array<RE::TESLandTexture*, kLandLayers + 1> slots{ data.defQuadTextures[quad] };
	for (int layer = 0; layer < kLandLayers; ++layer)
		slots[layer + 1] = data.quadTextures[quad][layer];

	std::array<float, kLandLayers + 1> weights{};
	const float cornerWeights[4] = { (1.0f - fx) * (1.0f - fy), fx * (1.0f - fy), (1.0f - fx) * fy, fx * fy };
	for (int corner = 0; corner < 4; ++corner) {
		const int vertex = (y0 + (corner >> 1)) * kLandGridSize + x0 + (corner & 1);
		float layerWeights[kLandLayers] = {};
		float sum = 0.0f;
		for (int layer = 0; layer < kLandLayers; ++layer) {
			if (data.quadTextures[quad][layer]) {
				layerWeights[layer] = static_cast<float>(static_cast<uint8_t>(data.percents[quad][vertex][layer])) / 255.0f;
				sum += layerWeights[layer];
			}
		}
		const float base = std::max(0.0f, 1.0f - sum);
		const float total = base + sum;
		if (total <= 0.0f)
			continue;
		weights[0] += cornerWeights[corner] * base / total;
		for (int layer = 0; layer < kLandLayers; ++layer)
			weights[layer + 1] += cornerWeights[corner] * layerWeights[layer] / total;
	}

	float needleWeight = 0.0f;
	int dominant = -1;
	for (int slot = 0; slot < kLandLayers + 1; ++slot) {
		if (!slots[slot] || weights[slot] <= 0.0f)
			continue;
		const auto& texture = ClassifyLeafTexture(slots[slot]);
		cover.autumn += weights[slot] * texture.autumn;
		cover.green += weights[slot] * texture.green;
		cover.grass += weights[slot] * texture.grass;
		cover.snow += weights[slot] * texture.snow;
		needleWeight += weights[slot] * texture.green * texture.needles;
		if (dominant < 0 || weights[slot] > weights[dominant])
			dominant = slot;
	}
	cover.autumn = std::clamp(cover.autumn, 0.0f, 1.0f);
	cover.green = std::clamp(cover.green, 0.0f, 1.0f);
	cover.grass = std::clamp(cover.grass, 0.0f, 1.0f);
	cover.snow = std::clamp(cover.snow, 0.0f, 1.0f);
	cover.needles = cover.green > 1e-4f ? std::clamp(needleWeight / cover.green, 0.0f, 1.0f) : 0.0f;

	if (o_dominant && dominant >= 0) {
		if (auto textureSet = Util::GetSeasonalSwap(slots[dominant]->textureSet)) {
			if (const char* path = textureSet->GetTexturePath(RE::BSTextureSet::Texture::kDiffuse)) {
				std::string_view name(path);
				if (const auto slash = name.find_last_of("\\/"); slash != std::string_view::npos)
					name.remove_prefix(slash + 1);
				*o_dominant = std::string(name);
			}
		}
	}
	return cover;
}

void ParticleSim::SetupResources()
{
	auto device = globals::d3d::device;

	particleBuffer = eastl::make_unique<Buffer>(StructuredBufferDesc<Particle>(kMaxBuffered, true, false), nullptr, "ParticleSim::Particles");
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = kMaxBuffered;
		particleBuffer->CreateSRV(srvDesc);

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = DXGI_FORMAT_UNKNOWN;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.FirstElement = 0;
		uavDesc.Buffer.NumElements = kMaxBuffered;
		particleBuffer->CreateUAV(uavDesc);
	}

	eventBuffer = eastl::make_unique<Buffer>(StructuredBufferDesc<SpawnEvent>(kMaxEventsPerFrame, false, true), nullptr, "ParticleSim::Events");
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = kMaxEventsPerFrame;
		eventBuffer->CreateSRV(srvDesc);
	}

	cloudBuffer = eastl::make_unique<Buffer>(StructuredBufferDesc<CloudSprite>(kMaxCloudSprites, false, true), nullptr, "ParticleSim::CloudSprites");
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = kMaxCloudSprites;
		cloudBuffer->CreateSRV(srvDesc);
	}

	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = kSmokeLightTexels;
		desc.Height = kMaxSmokePuffs;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
		smokeLight = eastl::make_unique<Texture2D>(desc, "ParticleSim::SmokeLight");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		smokeLight->CreateSRV(srvDesc);
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtvDesc.Format = desc.Format;
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		smokeLight->CreateRTV(rtvDesc);
	}

	smokeOccluderBuffer = eastl::make_unique<Buffer>(StructuredBufferDesc<SmokeOccluder>(kMaxSmokePuffs, false, true), nullptr, "ParticleSim::SmokeOccluders");
	{
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = DXGI_FORMAT_UNKNOWN;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srvDesc.Buffer.FirstElement = 0;
		srvDesc.Buffer.NumElements = kMaxSmokePuffs;
		smokeOccluderBuffer->CreateSRV(srvDesc);
	}

	frameConstants = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<FrameData>(), "ParticleSim::FrameData");
	dyeConstants = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<DyeFrameData>(), "ParticleSim::DyeFrame");
	dyeWaterConstants = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<float4>(), "ParticleSim::DyeWater");
	dyeWaterConstants->Update(float4{});
	{
		D3D11_TEXTURE2D_DESC dyeDesc{};
		dyeDesc.Width = kDyeSize;
		dyeDesc.Height = kDyeSize;
		dyeDesc.MipLevels = 1;
		dyeDesc.ArraySize = 1;
		dyeDesc.Format = DXGI_FORMAT_R16G16_FLOAT;
		dyeDesc.SampleDesc.Count = 1;
		dyeDesc.Usage = D3D11_USAGE_DEFAULT;
		dyeDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = dyeDesc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = dyeDesc.Format;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
		const char* names[2]{ "ParticleSim::DyeA", "ParticleSim::DyeB" };
		for (uint32_t i = 0; i < 2; i++) {
			dyeTextures[i] = eastl::make_unique<Texture2D>(dyeDesc, names[i]);
			dyeTextures[i]->CreateSRV(srvDesc);
			dyeTextures[i]->CreateUAV(uavDesc);
		}
	}
	dyeActive = false;

	{
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, linearSampler.put()));
		Util::SetResourceName(linearSampler.get(), "ParticleSim::LinearSampler");

		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_WRAP;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, cloudSampler.put()));
		Util::SetResourceName(cloudSampler.get(), "ParticleSim::CloudSampler");

		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_WRAP;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, mistSampler.put()));
		Util::SetResourceName(mistSampler.get(), "ParticleSim::MistSampler");
	}

	{
		D3D11_BLEND_DESC blendDesc{};
		auto& target = blendDesc.RenderTarget[0];
		target.BlendEnable = TRUE;
		target.SrcBlend = D3D11_BLEND_ONE;
		target.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
		target.BlendOp = D3D11_BLEND_OP_ADD;
		target.SrcBlendAlpha = D3D11_BLEND_ZERO;
		target.DestBlendAlpha = D3D11_BLEND_ONE;
		target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, blendState.put()));
		Util::SetResourceName(blendState.get(), "ParticleSim::BlendState");

		target.DestBlend = D3D11_BLEND_SRC_ALPHA;
		DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, compositeBlendState.put()));
		Util::SetResourceName(compositeBlendState.get(), "ParticleSim::CompositeBlendState");

		D3D11_BLEND_DESC accumulationDesc{};
		accumulationDesc.IndependentBlendEnable = TRUE;
		for (uint32_t i = 0; i < 2; ++i) {
			auto& accumulation = accumulationDesc.RenderTarget[i];
			accumulation.BlendEnable = TRUE;
			accumulation.SrcBlend = D3D11_BLEND_ONE;
			accumulation.DestBlend = D3D11_BLEND_ONE;
			accumulation.BlendOp = D3D11_BLEND_OP_ADD;
			accumulation.SrcBlendAlpha = D3D11_BLEND_ONE;
			accumulation.DestBlendAlpha = D3D11_BLEND_ONE;
			accumulation.BlendOpAlpha = D3D11_BLEND_OP_ADD;
			accumulation.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
		}
		accumulationDesc.RenderTarget[1].SrcBlendAlpha = D3D11_BLEND_ZERO;
		accumulationDesc.RenderTarget[1].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
		DX::ThrowIfFailed(device->CreateBlendState(&accumulationDesc, wboitBlendState.put()));
		Util::SetResourceName(wboitBlendState.get(), "ParticleSim::AccumulationBlendState");

		D3D11_BLEND_DESC frontDesc{};
		auto& front = frontDesc.RenderTarget[0];
		front.BlendEnable = TRUE;
		front.SrcBlend = D3D11_BLEND_ONE;
		front.DestBlend = D3D11_BLEND_ONE;
		front.BlendOp = D3D11_BLEND_OP_MIN;
		front.SrcBlendAlpha = D3D11_BLEND_ONE;
		front.DestBlendAlpha = D3D11_BLEND_ONE;
		front.BlendOpAlpha = D3D11_BLEND_OP_MIN;
		front.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED;
		DX::ThrowIfFailed(device->CreateBlendState(&frontDesc, frontBlendState.put()));
		Util::SetResourceName(frontBlendState.get(), "ParticleSim::FrontDepthBlendState");
	}

	{
		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		rasterizerDesc.DepthClipEnable = TRUE;
		DX::ThrowIfFailed(device->CreateRasterizerState(&rasterizerDesc, rasterizerState.put()));
		Util::SetResourceName(rasterizerState.get(), "ParticleSim::RasterizerState");
	}

	{
		D3D11_DEPTH_STENCIL_DESC depthDesc{};
		depthDesc.DepthEnable = FALSE;
		depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		depthDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
		DX::ThrowIfFailed(device->CreateDepthStencilState(&depthDesc, depthStencilState.put()));
		Util::SetResourceName(depthStencilState.get(), "ParticleSim::DepthStencilState");
	}

	clearRequested = true;
}

void ParticleSim::ClearShaderCache()
{
	shaders.Cancel();
	shadersQueued = false;
	spawnCS = nullptr;
	simulateCS = nullptr;
	particleVS = nullptr;
	particlePS = nullptr;
	dyeCS = nullptr;
	cloudVS = nullptr;
	cloudPS = nullptr;
	smokeLightPS = nullptr;
	compositeVS = nullptr;
	compositePS = nullptr;
	wboitCreateFailed = false;
}

std::vector<std::pair<const char*, const char*>> ParticleSim::GetFeatureDefines() const
{
	std::vector<std::pair<const char*, const char*>> defines;
	if (globals::features::skylighting.loaded)
		defines.push_back({ "SKYLIGHTING", nullptr });
	if (globals::features::terrainBlending.loaded)
		defines.push_back({ "TERRAIN_BLENDING", nullptr });
	if (globals::features::effects11.loaded)
		defines.push_back({ "EFFECTS11", nullptr });
	return defines;
}

void ParticleSim::UpdateShaders()
{
	if (!shadersQueued) {
		shadersQueued = true;
		const auto computeDefines = GetFeatureDefines();
		const auto pixelDefines = GetPixelDefines();
		shaders.Add(spawnCS, L"Data\\Shaders\\ParticleSim\\SpawnCS.hlsl", computeDefines);
		shaders.Add(simulateCS, L"Data\\Shaders\\ParticleSim\\SimulateCS.hlsl", computeDefines);
		shaders.Add(particleVS, L"Data\\Shaders\\ParticleSim\\ParticleVS.hlsl");
		shaders.Add(particlePS, L"Data\\Shaders\\ParticleSim\\ParticlePS.hlsl", pixelDefines);
		shaders.Add(dyeCS, L"Data\\Shaders\\ParticleSim\\DyeCS.hlsl");
		shaders.Add(compositeVS, L"Data\\Shaders\\ParticleSim\\WBOITComposite.hlsl", {}, "VSMain");
		shaders.Add(compositePS, L"Data\\Shaders\\ParticleSim\\WBOITComposite.hlsl", {}, "PSMain");
		if (cloudSheet) {
			auto cloudDefines = pixelDefines;
			cloudDefines.push_back({ "MOUNTAIN_CLOUD", nullptr });
			shaders.Add(cloudVS, L"Data\\Shaders\\ParticleSim\\ParticleVS.hlsl", { { "MOUNTAIN_CLOUD", nullptr } });
			shaders.Add(cloudPS, L"Data\\Shaders\\ParticleSim\\ParticlePS.hlsl", cloudDefines);
			cloudDefines.push_back({ "SMOKE_LIGHT", nullptr });
			shaders.Add(smokeLightPS, L"Data\\Shaders\\ParticleSim\\ParticlePS.hlsl", std::move(cloudDefines));
		}
	}
	shaders.Publish();
}

bool ParticleSim::PrepareWaterDye()
{
	const bool wanted = settings.BloodInWater && simulationTime < dyeEndTime && dyeTextures[0] && dyeTextures[1] && dyeCS;
	if (wanted && !dyeActive) {
		auto context = globals::d3d::context;
		const float clearDye[4]{};
		context->ClearUnorderedAccessViewFloat(dyeTextures[0]->uav.get(), clearDye);
		context->ClearUnorderedAccessViewFloat(dyeTextures[1]->uav.get(), clearDye);
		const auto& frame = globals::game::frameBufferCached.data;
		dyeCentre = { std::round(frame.CameraPosAdjust.x / kDyeSnap) * kDyeSnap, std::round(frame.CameraPosAdjust.y / kDyeSnap) * kDyeSnap };
		dyeCurrent = 0;
		dyeActive = true;
	} else if (!wanted) {
		StopWaterDye();
	}
	return dyeActive;
}

void ParticleSim::StopWaterDye()
{
	if (!dyeActive)
		return;
	dyeActive = false;
	dyeLeaks.clear();
	if (dyeWaterConstants)
		dyeWaterConstants->Update(float4{});
}

void ParticleSim::UpdateWaterDye(float a_deltaTime)
{
	auto context = globals::d3d::context;
	const auto& frame = globals::game::frameBufferCached.data;
	const float2 centre{ std::round(frame.CameraPosAdjust.x / kDyeSnap) * kDyeSnap, std::round(frame.CameraPosAdjust.y / kDyeSnap) * kDyeSnap };

	DyeFrameData data{};
	data.Centre = centre;
	data.PreviousCentre = dyeCentre;
	data.Extent = kDyeExtent;
	data.TexelSize = kDyeExtent / static_cast<float>(kDyeSize);
	data.Diffusion = std::clamp(a_deltaTime * kDyeDiffusionRate, 0.0f, 0.5f);
	data.Decay = std::exp(-a_deltaTime * 0.6931472f / kDyeHalfLife);
	ID3D11ShaderResourceView* flowmap = nullptr;
	if (auto& unifiedWater = globals::features::unifiedWater; unifiedWater.loaded && !Util::IsInterior()) {
		flowmap = unifiedWater.GetFlowmapSRV();
		if (flowmap && unifiedWater.GetFlowmapMapping(data.FlowOffset.x, data.FlowOffset.y, data.FlowSize.x, data.FlowSize.y))
			data.FlowStep = kDyeFlowSpeed * a_deltaTime;
		else
			flowmap = nullptr;
	}
	std::erase_if(dyeLeaks, [this](const DyeLeak& a_leak) { return simulationTime - a_leak.start > a_leak.duration; });
	for (const auto& leak : dyeLeaks) {
		if (data.BlobCount >= kMaxDyeLeaks)
			break;
		const float amount = leak.rate * a_deltaTime * (1.0f - (simulationTime - leak.start) / leak.duration);
		data.Blobs[data.BlobCount++] = { leak.position.x, leak.position.y, leak.radius, leak.green ? -amount : amount };
	}
	dyeConstants->Update(data);

	const uint32_t next = 1 - dyeCurrent;
	ID3D11Buffer* constants = dyeConstants->CB();
	ID3D11ShaderResourceView* resources[2] = { dyeTextures[dyeCurrent]->srv.get(), flowmap };
	ID3D11UnorderedAccessView* output = dyeTextures[next]->uav.get();
	ID3D11SamplerState* sampler = linearSampler.get();
	context->CSSetConstantBuffers(0, 1, &constants);
	context->CSSetShaderResources(0, 2, resources);
	context->CSSetUnorderedAccessViews(0, 1, &output, nullptr);
	context->CSSetSamplers(0, 1, &sampler);
	context->CSSetShader(dyeCS.get(), nullptr, 0);
	context->Dispatch(kDyeSize / 8, kDyeSize / 8, 1);
	ID3D11ShaderResourceView* nullResources[2] = {};
	ID3D11UnorderedAccessView* nullOutput = nullptr;
	context->CSSetShaderResources(0, 2, nullResources);
	context->CSSetUnorderedAccessViews(0, 1, &nullOutput, nullptr);

	dyeCurrent = next;
	dyeCentre = centre;
	dyeWaterConstants->Update(float4{ centre.x, centre.y, kDyeExtent, 1.0f });
}

void ParticleSim::BindWaterDye()
{
	if (!loaded || !dyeWaterConstants)
		return;
	ID3D11Buffer* constants = dyeWaterConstants->CB();
	globals::d3d::context->PSSetConstantBuffers(10, 1, &constants);
	if (dyeActive) {
		auto& shadowState = globals::game::shadowState->GetRuntimeData();
		shadowState.PSTexture[kDyeTextureSlot] = REX::W32::AsW32(dyeTextures[dyeCurrent]->srv.get());
		shadowState.PSResourceModifiedBits |= 1u << kDyeTextureSlot;
	}
}

std::vector<std::pair<const char*, const char*>> ParticleSim::GetPixelDefines() const
{
	auto defines = GetFeatureDefines();
	if (globals::features::ibl.loaded)
		defines.push_back({ "IBL", nullptr });
	if (globals::features::exponentialHeightFog.loaded)
		defines.push_back({ "EXP_HEIGHT_FOG", nullptr });
	if (globals::features::lightLimitFix.loaded)
		defines.push_back({ "LIGHT_LIMIT_FIX", nullptr });
	if (globals::features::terrainShadows.loaded)
		defines.push_back({ "TERRAIN_SHADOWS", nullptr });
	if (globals::features::cloudShadows.loaded)
		defines.push_back({ "CLOUD_SHADOWS", nullptr });
	if (globals::features::physicalSky.loaded)
		defines.push_back({ "PHYSICAL_SKY", nullptr });
	if (globals::features::volumetricShadows.loaded)
		defines.push_back({ "VOLUMETRIC_SHADOWS", nullptr });
	return defines;
}

bool ParticleSim::LoadCloudSheet()
{
	if (!cloudSheetTried) {
		cloudSheetTried = true;
		ImVec2 size{};
		winrt::com_ptr<ID3D11ShaderResourceView> view;
		if (Util::LoadDDSTextureFromFile(globals::d3d::device, kCloudSheetPath, view.put(), size) && size.x >= 64.0f && size.y >= 64.0f) {
			cloudSheet = view;
			cloudSheetAspect = size.y / size.x;
			Util::SetResourceName(cloudSheet.get(), "ParticleSim::CloudSheet SRV");
			logger::info("[ParticleSim] Mountain clouds use {} ({}x{})", kCloudSheetPath, size.x, size.y);
		} else {
			logger::warn("[ParticleSim] Mountain clouds off: {} is missing or blanked ({}x{}); a mod that hides the cloud statics may replace it", kCloudSheetPath, size.x, size.y);
		}
		winrt::com_ptr<ID3D11ShaderResourceView> tile;
		if (Util::LoadDDSTextureFromFile(globals::d3d::device, kMistTilePath, tile.put(), size) && size.x >= 64.0f && size.y >= 64.0f) {
			mistTile = tile;
			Util::SetResourceName(mistTile.get(), "ParticleSim::MistTile SRV");
		} else {
			logger::warn("[ParticleSim] River mist off: {} is missing", kMistTilePath);
		}
	}
	return cloudSheet != nullptr;
}

void ParticleSim::PostPostLoad()
{
	stl::detour_thunk<BSShaderAccumulator_RenderEffects>(REL::RelocationID(99940, 106585));
	stl::detour_thunk<TESObjectREFR_SetLoaded3D>(REL::RelocationID(19304, 19731));
	stl::write_vfunc<0x1, BGSImpactManager_ProcessCombatImpact>(RE::VTABLE_BGSImpactManager[1]);
	stl::write_vfunc<0x6, BSWaterShader_SetupGeometry>(RE::VTABLE_BSWaterShader[0]);
	if (!REL::Module::IsVR())
		stl::detour_thunk<BSTempEffectParticle_Spawn>(REL::RelocationID(29219, 30072));
	logger::info("[ParticleSim] Installed hooks");
}

bool ParticleSim::IsGradedFire(RE::FormID a_base) const
{
	if (!loaded || !settings.Enabled || !fireBasesReady.load(std::memory_order_acquire))
		return false;
	const auto& tint = settings.FireTint;
	if (settings.FireBrightness == 1.0f && settings.FireSaturation == 1.0f && tint.x == 1.0f && tint.y == 1.0f && tint.z == 1.0f)
		return false;
	return fireBaseIds.contains(a_base);
}

void ParticleSim::GetFireGrade(float& o_brightness, float& o_saturation, float4& o_tint) const
{
	if (!loaded || !settings.Enabled)
		return;
	o_brightness = settings.FireBrightness;
	o_saturation = settings.FireSaturation;
	auto toLinear = [](float a_value) { return std::pow(std::clamp(a_value, 0.0f, 1.0f), 2.2f); };
	o_tint = { toLinear(settings.FireTint.x), toLinear(settings.FireTint.y), toLinear(settings.FireTint.z), 0.0f };
}

void ParticleSim::BuildFireBases()
{
	if (!emberFireModelsLoaded) {
		SnowCover::ReadFireModels(emberFireModels);
		emberFireModelsLoaded = true;
	}
	if (fireBasesReady.load(std::memory_order_acquire))
		return;
	auto* dataHandler = RE::TESDataHandler::GetSingleton();
	if (!dataHandler || emberFireModels.empty())
		return;
	for (const auto type : { RE::FormType::Static, RE::FormType::MovableStatic, RE::FormType::Light, RE::FormType::Activator, RE::FormType::TalkingActivator, RE::FormType::Furniture }) {
		for (RE::TESForm* form : dataHandler->GetFormArray(type)) {
			const auto* model = form ? form->As<RE::TESModel>() : nullptr;
			if (model && model->GetModel() && emberFireModels.contains(SnowCover::GetFireModelKey(model->GetModel())))
				fireBaseIds.insert(form->GetFormID());
		}
	}
	fireBasesReady.store(true, std::memory_order_release);
	logger::info("[ParticleSim] {} fire base objects from {} fire models", fireBaseIds.size(), emberFireModels.size());
}

void ParticleSim::DataLoaded()
{
	LoadCloudSheet();
	BuildFireBases();
	if (settings.Enabled)
		UpdateShaders();

	if (const auto module = REX::W32::GetModuleHandleW(L"Precision.dll")) {
		const auto request = reinterpret_cast<PrecisionInterop::RequestPluginAPI>(REX::W32::GetProcAddress(module, "RequestPluginAPI"));
		const auto api = request ? static_cast<PrecisionInterop::IVPrecision1*>(request(PrecisionInterop::InterfaceVersion::V1)) : nullptr;
		if (api) {
			const auto result = api->AddPostHitCallback(SKSE::GetPluginHandle(), [](const PrecisionInterop::PrecisionHitData& a_precision, const RE::HitData& a_hit) {
				globals::features::particleSim.QueuePrecisionHit(a_precision.hitPos, a_precision.separatingNormal, a_precision.hitPointVelocity, a_hit);
			});
			precisionFound = result == PrecisionInterop::APIResult::OK || result == PrecisionInterop::APIResult::AlreadyRegistered;
			logger::info("[ParticleSim] Precision post-hit callback {}", precisionFound ? "registered" : "rejected");
		} else {
			logger::info("[ParticleSim] Precision.dll found but its API is unavailable; hits use estimated contact points");
		}
	}

	if (auto holder = RE::ScriptEventSourceHolder::GetSingleton())
		holder->AddEventSink<RE::TESDeathEvent>(DeathEventSink::GetSingleton());

	if (auto manager = RE::BGSFootstepManager::GetSingleton()) {
		manager->AddEventSink(FootstepEventSink::GetSingleton());
		logger::info("[ParticleSim] Registered footstep event sink");
	} else {
		logger::warn("[ParticleSim] BGSFootstepManager unavailable; footsteps will not spawn particles");
	}
}

void ParticleSim::QueueFootstep(RE::ActorHandle a_actor, const RE::BSFixedString& a_tag)
{
	if (!loaded || !settings.Enabled)
		return;

	const uint32_t tagFlags = ClassifyTag(std::string_view(a_tag.c_str()));
	std::scoped_lock lock(pendingMutex);
	if (pendingFootsteps.size() < kMaxPendingFootsteps)
		pendingFootsteps.push_back({ a_actor, tagFlags });
}

bool ParticleSim::BuildEvent(const PendingFootstep& a_pending, const RE::NiPoint3& a_cameraPosition, SpawnEvent& a_event)
{
	auto actorPointer = a_pending.actor.get();
	auto actor = actorPointer.get();
	if (!actor || !actor->Is3DLoaded() || actor->IsDisabled())
		return false;

	const bool isPlayer = actor->IsPlayerRef();
	if (!isPlayer && !settings.IncludeNPCs)
		return false;

	const RE::NiPoint3 actorPosition = actor->GetPosition();
	const float maxDistance = std::max(settings.MaxDistance, 256.0f);
	if (a_cameraPosition.GetSquaredDistance(actorPosition) > maxDistance * maxDistance)
		return false;

	const uint32_t tag = a_pending.tagFlags;
	const float heading = actor->GetAngleZ();
	const RE::NiPoint3 forward{ std::sin(heading), std::cos(heading), 0.0f };
	const RE::NiPoint3 rightDirection{ std::cos(heading), -std::sin(heading), 0.0f };
	const float height = actor->GetHeight();
	const float scale = std::clamp(std::isfinite(height) && height > 0.0f ? height / 128.0f : 1.0f, 0.35f, 4.0f);

	RE::NiPoint3 footPosition = actorPosition;
	bool foundNode = false;
	auto camera = RE::PlayerCamera::GetSingleton();
	const bool firstPerson = isPlayer && camera && camera->IsInFirstPerson();
	if (!firstPerson && (tag & (kTagLeft | kTagRight))) {
		if (auto root = actor->Get3D(false)) {
			static const RE::BSFixedString leftFoot{ "NPC L Foot [Lft ]" };
			static const RE::BSFixedString rightFoot{ "NPC R Foot [Rft ]" };
			if (auto node = root->GetObjectByName((tag & kTagLeft) ? leftFoot : rightFoot)) {
				footPosition = node->world.translate;
				foundNode = true;
			}
		}
	}
	if (!foundNode) {
		const float side = (tag & kTagLeft) ? -1.0f : ((tag & kTagRight) ? 1.0f : 0.0f);
		const float along = (tag & kTagFront) ? 0.3f : ((tag & kTagBack) ? -0.3f : 0.0f);
		footPosition += rightDirection * (side * 9.0f * scale) + forward * (along * 40.0f * scale);
	}
	footPosition.z = actorPosition.z;

	RE::MATERIAL_ID material = RE::MATERIAL_ID::kNone;
	if (auto controller = actor->GetCharController())
		material = controller->surfaceMaterial;

	auto tes = globals::game::tes;
	bool onLand = false;
	if (tes) {
		float landHeight = 0.0f;
		if (tes->GetLandHeight(footPosition, landHeight)) {
			const float landOffset = std::abs(landHeight - actorPosition.z);
			onLand = landOffset < 12.0f * scale;
			if (onLand)
				footPosition.z = landHeight;
			if (onLand && (material == RE::MATERIAL_ID::kNone || landOffset < 4.0f * scale)) {
				const auto landMaterial = tes->GetLandMaterialType(footPosition);
				if (landMaterial != RE::MATERIAL_ID::kNone)
					material = landMaterial;
			}
		}
	}

	float waterZ = kNoWater;
	if (auto cell = actor->GetParentCell()) {
		float waterHeight = 0.0f;
		if (cell->GetWaterHeight(footPosition, waterHeight) && std::isfinite(waterHeight)) {
			if (waterHeight > footPosition.z + 2.0f)
				return false;
			if (waterHeight > footPosition.z - 400.0f)
				waterZ = waterHeight;
		}
	}

	const Surface surface = settings.SurfaceOverride > 0 && settings.SurfaceOverride <= static_cast<uint>(Surface::Count) ?
	                            static_cast<Surface>(settings.SurfaceOverride - 1) :
	                            ClassifyMaterial(material);

	RE::NiPoint3 velocity;
	actor->GetLinearVelocity(velocity);
	if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z))
		velocity = {};
	const float horizontalSpeed = std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y);

	float strength = std::clamp(0.35f + horizontalSpeed / 420.0f, 0.35f, 1.6f);
	if (tag & kTagSprint)
		strength *= 1.2f;
	if (tag & kTagScuff)
		strength *= 0.5f;
	if (tag & kTagJump)
		strength *= 0.8f;
	if (actor->IsSneaking())
		strength *= 0.6f;

	uint flags = 0;
	if (tag & kTagLand) {
		flags |= kEventFlagLanding;
		strength = std::max(strength, 1.0f);
	}

	if (isPlayer) {
		debug.lastPlayerMaterial = std::string(RE::MaterialIDToString(material));
		debug.lastPlayerSurface = surface;
		debug.lastPlayerLeaves = {};
		debug.lastPlayerTexture.clear();
	}

	uint32_t leafCount = 0;
	uint32_t leafKind = 0;
	uint32_t leafEventFlags = 0;
	float2 landSlope{ 0.0f, 0.0f };
	if (settings.LeafIntensity > 0.0f && (onLand || leafOverride != 0)) {
		LeafCover cover{};
		if (leafOverride == static_cast<uint32_t>(LeafKind::Autumn)) {
			cover.autumn = 1.0f;
		} else if (leafOverride == static_cast<uint32_t>(LeafKind::Green)) {
			cover.green = 1.0f;
			cover.needles = 0.5f;
		} else if (leafOverride == static_cast<uint32_t>(LeafKind::Grass)) {
			cover.grass = 1.0f;
		} else if (tes) {
			cover = GetLeafCover(tes->GetCell(footPosition), footPosition, isPlayer ? &debug.lastPlayerTexture : nullptr);
		}
		if (isPlayer)
			debug.lastPlayerLeaves = cover;

		const float amount = std::max(cover.autumn, cover.green);
		const float count = kLeavesPerStep * amount * settings.LeafIntensity * strength * ((flags & kEventFlagLanding) ? 1.5f : 1.0f);
		leafCount = std::min(kMaxLeavesPerEvent, static_cast<uint32_t>(std::lround(std::max(count, 0.0f))));
		if (leafCount > 0) {
			const auto kind = cover.autumn >= cover.green ? LeafKind::Autumn : LeafKind::Green;
			const auto needles = static_cast<uint32_t>(std::lround(std::clamp(cover.needles, 0.0f, 1.0f) * 255.0f));
			leafKind = static_cast<uint32_t>(kind) | (needles << 8);
			lastLeafTime = simulationTime;
			debug.leavesThisSecond += leafCount;

			if (onLand && tes && GetLandSlope(tes, footPosition, landSlope))
				leafEventFlags |= kLeafEventLandSlope;
		}
	}

	eventSeed = eventSeed * 1664525u + 1013904223u;

	a_event.Position = { footPosition.x, footPosition.y, footPosition.z };
	a_event.FirstSlot = ReserveSlots(kSlotsPerEvent);
	a_event.Velocity = { velocity.x, velocity.y, velocity.z };
	a_event.Surface = static_cast<uint>(surface);
	a_event.Forward = { forward.x, forward.y };
	a_event.Strength = strength;
	a_event.Scale = scale;
	a_event.Seed = eventSeed;
	a_event.Flags = flags;
	a_event.SlotCount = kSlotsPerEvent;
	a_event.Clearance = 0.0f;
	a_event.LeafSlot = leafCount > 0 ? ReserveLeafSlots(leafCount) : 0;
	a_event.LeafCount = leafCount;
	a_event.LeafKind = leafKind;
	a_event.WaterZ = waterZ;
	a_event.LandSlope = landSlope;
	a_event.LeafEventFlags = leafEventFlags;
	return true;
}

uint32_t ParticleSim::ReserveSlots(uint32_t a_count)
{
	const uint32_t first = nextSlot;
	nextSlot = (nextSlot + a_count) % kMaxParticles;
	return first;
}

uint32_t ParticleSim::ReserveLeafSlots(uint32_t a_count)
{
	const uint32_t first = nextLeafSlot;
	nextLeafSlot = (nextLeafSlot + a_count) % kMaxLeaves;
	return first;
}

void ParticleSim::BuildMovers(const RE::NiPoint3& a_cameraPosition)
{
	movers.clear();
	if (!settings.LeavesReact)
		return;

	const float maxDistance = std::max(settings.MaxDistance, 256.0f);
	auto add = [&](RE::Actor* a_actor) {
		if (!a_actor || !a_actor->Is3DLoaded() || a_actor->IsDisabled())
			return;
		const RE::NiPoint3 position = a_actor->GetPosition();
		if (a_cameraPosition.GetSquaredDistance(position) > maxDistance * maxDistance)
			return;
		RE::NiPoint3 velocity;
		a_actor->GetLinearVelocity(velocity);
		if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z))
			return;
		if (velocity.x * velocity.x + velocity.y * velocity.y < kMoverMinSpeed * kMoverMinSpeed)
			return;
		const float height = a_actor->GetHeight();
		const float scale = std::clamp(std::isfinite(height) && height > 0.0f ? height / 128.0f : 1.0f, 0.35f, 4.0f);
		movers.push_back({ position, velocity, 30.0f * scale, 60.0f * scale });
	};

	add(globals::game::player);
	if (settings.IncludeNPCs) {
		for (const auto& actor : nearbyActors)
			add(actor.get());
	}

	if (movers.size() > kMaxMovers) {
		std::partial_sort(movers.begin(), movers.begin() + kMaxMovers, movers.end(), [&a_cameraPosition](const Mover& a_left, const Mover& a_right) {
			return a_cameraPosition.GetSquaredDistance(a_left.position) < a_cameraPosition.GetSquaredDistance(a_right.position);
		});
		movers.resize(kMaxMovers);
	}
}

void ParticleSim::BuildAmbientEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto tes = globals::game::tes;
	auto camera = RE::Main::WorldRootCamera();
	if ((settings.FallingLeafIntensity <= 0.0f && settings.SeedPuffIntensity <= 0.0f) || !tes || !camera || Util::IsInterior()) {
		ambientBudget = 0.0f;
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};

	auto sky = globals::game::sky;
	const auto& ambientWind = Wind::Get();
	const float windStrength = sky ? ambientWind.speed : 0.0f;
	const RE::NiPoint3 windDirection{ ambientWind.direction.x, ambientWind.direction.y, 0.0f };
	const bool precipitation = sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy, RE::TESWeather::WeatherDataFlag::kSnow);
	const auto& rotate = camera->world.rotate;
	const float cameraYaw = std::atan2(rotate.entry[1][0], rotate.entry[0][0]);
	const float farDistance = std::max(settings.AmbientDistance, 200.0f);
	const float nearDistance = std::min(kAmbientNear, farDistance * 0.5f);
	const float rangeScale = farDistance / kAmbientFar;
	const auto perFrame = std::min(kMaxAmbientPerFrameCap, static_cast<uint32_t>(std::ceil(static_cast<float>(kMaxAmbientPerFrame) * std::max(rangeScale, 1.0f))));

	debug.ambientWind = windStrength;
	ambientBudget = std::min(ambientBudget + kAmbientAttemptsPerSecond * rangeScale * a_deltaTime, static_cast<float>(perFrame) * 1.5f);
	uint32_t emitted = 0;
	while (ambientBudget >= 1.0f && emitted < perFrame && frameEvents.size() < kMaxEventsPerFrame) {
		ambientBudget -= 1.0f;
		++debug.ambientProbesThisSecond;
		const float angle = cameraYaw + (random() * 2.0f - 1.0f) * kAmbientHalfAngle;
		const float distance = nearDistance + (farDistance - nearDistance) * random();
		RE::NiPoint3 point{ a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, a_cameraPosition.z };
		point -= windDirection * (std::min(distance * 0.3f, 300.0f) * windStrength);

		float landZ = 0.0f;
		auto cell = tes->GetLandHeight(point, landZ) && std::isfinite(landZ) ? tes->GetCell(RE::NiPoint3{ point.x, point.y, landZ }) : nullptr;
		float waterHeight = 0.0f;
		if (!cell || !cell->IsExteriorCell() || (cell->GetWaterHeight(RE::NiPoint3{ point.x, point.y, landZ }, waterHeight) && std::isfinite(waterHeight) && waterHeight > landZ)) {
			++debug.ambientMissesThisSecond;
			continue;
		}
		point.z = landZ;

		LeafCover cover{};
		if (leafOverride == static_cast<uint32_t>(LeafKind::Autumn)) {
			cover.autumn = 1.0f;
		} else if (leafOverride == static_cast<uint32_t>(LeafKind::Green)) {
			cover.green = 1.0f;
			cover.needles = 0.5f;
		} else if (leafOverride == static_cast<uint32_t>(LeafKind::Grass)) {
			cover.grass = 1.0f;
		} else {
			cover = GetLeafCover(cell, point, &debug.lastAmbientTexture);
		}
		debug.lastAmbientCover = cover;

		const float puffRate = precipitation ? 0.0f : cover.grass * (0.5f + 0.5f * smoothstep(0.05f, 0.4f, windStrength)) * kSeedPuffShare * settings.SeedPuffIntensity;
		const float leafRate = std::max(cover.autumn, cover.green) * (0.6f + 0.4f * windStrength) * settings.FallingLeafIntensity;
		const bool grass = puffRate > leafRate;
		const float rate = std::max(puffRate, leafRate);
		const auto count = std::min(kMaxAmbientCluster, static_cast<uint32_t>(std::lround(kAmbientCluster * rate * (0.6f + 0.8f * random()))));
		if (count == 0) {
			++debug.ambientBareThisSecond;
			continue;
		}

		const auto kind = grass ? LeafKind::Grass : (cover.autumn >= cover.green ? LeafKind::Autumn : LeafKind::Green);
		const auto needles = static_cast<uint32_t>(std::lround(std::clamp(cover.needles, 0.0f, 1.0f) * 255.0f));
		eventSeed = eventSeed * 1664525u + 1013904223u;

		SpawnEvent ambientEvent{};
		ambientEvent.Position = { point.x, point.y, point.z };
		ambientEvent.Surface = static_cast<uint>(ClassifyMaterial(tes->GetLandMaterialType(point)));
		ambientEvent.Forward = { windDirection.x, windDirection.y };
		ambientEvent.Strength = windStrength;
		ambientEvent.Scale = 1.0f;
		ambientEvent.Seed = eventSeed;
		ambientEvent.SlotCount = 0;
		ambientEvent.Clearance = grass ? kGrassHeight : kCanopyHeight;
		ambientEvent.LeafSlot = ReserveLeafSlots(count);
		ambientEvent.LeafCount = count;
		ambientEvent.LeafKind = static_cast<uint32_t>(kind) | (needles << 8);
		ambientEvent.WaterZ = kNoWater;
		ambientEvent.LeafEventFlags = kLeafEventAmbient;
		float2 slope{ 0.0f, 0.0f };
		if (GetLandSlope(tes, point, slope)) {
			ambientEvent.LandSlope = slope;
			ambientEvent.LeafEventFlags |= kLeafEventLandSlope;
		}
		frameEvents.push_back(ambientEvent);

		++emitted;
		lastLeafTime = simulationTime;
		debug.ambientThisSecond += count;
	}
}

void ParticleSim::BuildDriftEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto tes = globals::game::tes;
	auto camera = RE::Main::WorldRootCamera();
	auto sky = globals::game::sky;
	if (settings.SnowDriftIntensity <= 0.0f || !tes || !camera || !sky || Util::IsInterior()) {
		driftBudget = 0.0f;
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};

	const auto& ambientWind = Wind::Get();
	const float windStrength = ambientWind.speed;
	debug.driftWind = windStrength;
	const float windFactor = smoothstep(0.05f, 0.45f, windStrength);
	if (windFactor <= 0.0f) {
		driftBudget = 0.0f;
		return;
	}
	const RE::NiPoint3 windDirection{ ambientWind.direction.x, ambientWind.direction.y, 0.0f };
	const bool snowing = sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kSnow);
	const auto& rotate = camera->world.rotate;
	const float cameraYaw = std::atan2(rotate.entry[1][0], rotate.entry[0][0]);
	const float farDistance = std::clamp(settings.AmbientDistance * 1.3f, kDriftNear * 2.0f, kDriftFar);
	const float rangeScale = farDistance / kDriftFar;

	driftBudget = std::min(driftBudget + kDriftProbesPerSecond * settings.SnowDriftIntensity * rangeScale * a_deltaTime, static_cast<float>(kMaxDriftPerFrame) * 1.5f);
	for (uint32_t emitted = 0; driftBudget >= 1.0f && emitted < kMaxDriftPerFrame && frameEvents.size() < kMaxEventsPerFrame;) {
		driftBudget -= 1.0f;
		const float angle = cameraYaw + (random() * 2.0f - 1.0f) * 1.1f;
		const float distance = kDriftNear + (farDistance - kDriftNear) * random();
		RE::NiPoint3 point{ a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, a_cameraPosition.z };
		point -= windDirection * std::min(distance * 0.4f, 350.0f);

		float landZ = 0.0f;
		auto cell = tes->GetLandHeight(point, landZ) && std::isfinite(landZ) ? tes->GetCell(RE::NiPoint3{ point.x, point.y, landZ }) : nullptr;
		if (!cell || !cell->IsExteriorCell())
			continue;
		point.z = landZ;
		float waterHeight = 0.0f;
		float snow = 0.0f;
		bool onIce = false;
		if (cell->GetWaterHeight(point, waterHeight) && std::isfinite(waterHeight) && waterHeight > landZ) {
			auto& snowCover = globals::features::snowCover;
			const auto iceZ = snowCover.loaded ? snowCover.ice.GetIceHeight(point.x, point.y, waterHeight) : std::nullopt;
			if (!iceZ)
				continue;
			point.z = *iceZ;
			onIce = true;
			float bankDistance = kDriftBankReach;
			for (float step = kDriftBankStep; step <= kDriftBankReach; step += kDriftBankStep) {
				const RE::NiPoint3 upwind = point - windDirection * step;
				float upwindLand = 0.0f;
				if (!tes->GetLandHeight(upwind, upwindLand) || !std::isfinite(upwindLand) || upwindLand >= *iceZ || !snowCover.ice.GetIceHeight(upwind.x, upwind.y, *iceZ)) {
					bankDistance = step;
					break;
				}
			}
			snow = std::max(std::exp(-bankDistance / kDriftBankFalloff), snowing ? 0.7f : kDriftOpenIce);
		} else {
			snow = std::max(GetLeafCover(cell, point, nullptr).snow, snowing ? 0.7f : 0.0f);
		}
		const auto count = std::min(kDriftSlots, static_cast<uint32_t>(std::lround(static_cast<float>(kDriftSlots) * snow * windFactor * (0.6f + 0.6f * random()))));
		if (count < 3)
			continue;

		eventSeed = eventSeed * 1664525u + 1013904223u;
		SpawnEvent driftEvent{};
		driftEvent.Position = { point.x, point.y, point.z };
		driftEvent.FirstSlot = ReserveSlots(count);
		driftEvent.Forward = { windDirection.x, windDirection.y };
		driftEvent.Strength = settings.SnowDriftIntensity;
		driftEvent.Scale = 1.0f;
		driftEvent.Seed = eventSeed;
		driftEvent.Flags = kEventFlagDrift;
		driftEvent.SlotCount = count;
		float2 slope{ 0.0f, 0.0f };
		if (onIce || GetLandSlope(tes, point, slope)) {
			driftEvent.LandSlope = slope;
			driftEvent.LeafEventFlags = kLeafEventLandSlope;
		}
		frameEvents.push_back(driftEvent);
		++emitted;
		debug.driftThisSecond += count;
	}
}

float ParticleSim::GetFireflyActivity()
{
	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};

	debug.fireflyNight = 0.0f;
	debug.fireflySeason = 0.0f;
	auto calendar = RE::Calendar::GetSingleton();
	if (!calendar)
		return 0.0f;

	const float hour = calendar->GetHour();
	const float night = std::max(smoothstep(19.5f, 21.0f, hour), 1.0f - smoothstep(3.5f, 5.0f, hour));
	float season = 1.0f;
	if (settings.FirefliesWarmMonthsOnly) {
		const uint32_t month = calendar->GetMonth();
		season = (month >= 3 && month <= 8) ? 1.0f : ((month == 2 || month == 9) ? 0.5f : 0.0f);
	}
	debug.fireflyNight = night;
	debug.fireflySeason = season;
	return night * season;
}

void ParticleSim::BuildFireflyEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto tes = globals::game::tes;
	auto camera = RE::Main::WorldRootCamera();
	if (settings.FireflyIntensity <= 0.0f || !tes || !camera || Util::IsInterior() || !IsWildlifeWorld()) {
		fireflyBudget = 0.0f;
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	auto sky = globals::game::sky;
	const float windStrength = sky ? std::clamp(sky->windSpeed, 0.0f, 1.0f) : 0.0f;
	const bool precipitation = sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy, RE::TESWeather::WeatherDataFlag::kSnow);
	const float calm = 1.0f - std::clamp((windStrength - 0.3f) / 0.35f, 0.0f, 1.0f);
	const float activity = precipitation ? 0.0f : GetFireflyActivity() * calm;
	if (activity <= 0.0f) {
		fireflyBudget = 0.0f;
		return;
	}

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};

	const auto& rotate = camera->world.rotate;
	const float cameraYaw = std::atan2(rotate.entry[1][0], rotate.entry[0][0]);
	const float farDistance = std::max(settings.AmbientDistance, 200.0f);
	const float nearDistance = std::min(kFireflyNear, farDistance * 0.5f);
	const float rangeScale = farDistance / kFireflyFar;

	fireflyBudget = std::min(fireflyBudget + kFireflyProbesPerSecond * settings.FireflyIntensity * activity * rangeScale * a_deltaTime, 4.0f);
	uint32_t emitted = 0;
	while (fireflyBudget >= 1.0f && emitted < kMaxFireflyPerFrame && frameEvents.size() < kMaxEventsPerFrame) {
		fireflyBudget -= 1.0f;
		const float angle = random() < 0.75f ? cameraYaw + (random() * 2.0f - 1.0f) * 1.2f : random() * 6.2831853f;
		const float distance = nearDistance + (farDistance - nearDistance) * random();
		RE::NiPoint3 point{ a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, a_cameraPosition.z };

		float landZ = 0.0f;
		auto cell = tes->GetLandHeight(point, landZ) && std::isfinite(landZ) ? tes->GetCell(RE::NiPoint3{ point.x, point.y, landZ }) : nullptr;
		if (!cell || !cell->IsExteriorCell())
			continue;
		point.z = landZ;
		float waterZ = kNoWater;
		float waterHeight = 0.0f;
		if (cell->GetWaterHeight(point, waterHeight) && std::isfinite(waterHeight) && waterHeight > landZ - 400.0f)
			waterZ = waterHeight;
		if (waterZ > landZ + 150.0f)
			continue;

		const LeafCover cover = leafOverride == static_cast<uint32_t>(LeafKind::Firefly) ? LeafCover{ 0.0f, 0.0f, 0.0f, 1.0f } : GetLeafCover(cell, point, nullptr);
		const float vegetation = std::max({ cover.grass, cover.green, cover.autumn });
		const auto count = std::min(kMaxFireflyCluster, static_cast<uint32_t>(std::lround(kFireflyCluster * vegetation * (0.5f + random()))));
		if (count == 0)
			continue;

		eventSeed = eventSeed * 1664525u + 1013904223u;
		SpawnEvent fireflyEvent{};
		fireflyEvent.Position = { point.x, point.y, point.z };
		fireflyEvent.Surface = static_cast<uint>(ClassifyMaterial(tes->GetLandMaterialType(point)));
		fireflyEvent.Forward = { 1.0f, 0.0f };
		fireflyEvent.Strength = windStrength;
		fireflyEvent.Scale = 1.0f;
		fireflyEvent.Seed = eventSeed;
		fireflyEvent.SlotCount = 0;
		fireflyEvent.Clearance = kFireflyHover;
		fireflyEvent.LeafSlot = ReserveLeafSlots(count);
		fireflyEvent.LeafCount = count;
		fireflyEvent.LeafKind = static_cast<uint32_t>(LeafKind::Firefly);
		fireflyEvent.WaterZ = waterZ;
		fireflyEvent.LeafEventFlags = kLeafEventAmbient;
		float2 slope{ 0.0f, 0.0f };
		if (GetLandSlope(tes, point, slope)) {
			fireflyEvent.LandSlope = slope;
			fireflyEvent.LeafEventFlags |= kLeafEventLandSlope;
		}
		frameEvents.push_back(fireflyEvent);

		++emitted;
		lastLeafTime = simulationTime;
		debug.firefliesThisSecond += count;
	}
}

void ParticleSim::BuildWadeEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto& snowDeformation = globals::features::snowDeformation;
	const uint32_t frame = globals::state->frameCount;
	if (settings.WadeIntensity <= 0.0f || settings.SnowIntensity <= 0.0f || !snowDeformation.loaded || snowDeformation.GetWadeFrame() != frame) {
		wadeTravel.clear();
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	const auto& emitters = snowDeformation.GetWadeEmitters();
	auto tes = globals::game::tes;
	const float maxDistance = std::max(settings.MaxDistance, 256.0f);
	const RE::FormID playerID = globals::game::player ? globals::game::player->GetFormID() : 0;
	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	uint32_t wadeEvents = 0;

	for (size_t i = 0; i < emitters.size(); ++i) {
		const RE::FormID owner = emitters[i].owner;
		if (std::any_of(emitters.begin(), emitters.begin() + i, [owner](const auto& a_emitter) { return a_emitter.owner == owner; }))
			continue;
		if (owner != playerID && !settings.IncludeNPCs)
			continue;

		const SnowDeformation::WadeEmitter* source = nullptr;
		float sourceScore = -1.0f;
		float sourceMotion = 0.0f;
		float travel = 0.0f;
		for (size_t j = i; j < emitters.size(); ++j) {
			const auto& emitter = emitters[j];
			if (emitter.owner != owner)
				continue;
			const float motion = std::sqrt(emitter.motionX * emitter.motionX + emitter.motionY * emitter.motionY);
			travel = std::max(travel, motion);
			const float score = emitter.trail ? motion * 0.75f : motion;
			if (score > sourceScore) {
				source = &emitter;
				sourceScore = score;
				sourceMotion = motion;
			}
		}
		if (!source)
			continue;

		auto& state = wadeTravel[owner];
		if (state.frame + 1 != frame) {
			state.distance = kWadeSpacing * 0.6f;
			state.speed = 0.0f;
		}
		state.frame = frame;
		const float rawSpeed = std::min(travel / a_deltaTime, kMaxWadeSpeed);
		state.speed += (rawSpeed - state.speed) * (1.0f - std::exp(-a_deltaTime / kWadeSpeedSmoothing));
		state.distance += state.speed * a_deltaTime;

		const RE::NiPoint3 sourcePosition{ source->x, source->y, source->landZ };
		const float speed = state.speed;
		const float strength = std::clamp((speed - kWadeMinSpeed) / 500.0f, 0.0f, 1.5f);
		const float amount = strength * settings.WadeIntensity * settings.SnowIntensity;
		const uint32_t slots = std::min(kWadeSlots, static_cast<uint32_t>(std::lround(kWadePowder * amount) + std::lround(kWadeClods * amount)));
		if (slots == 0 || sourceMotion <= 1e-3f || a_cameraPosition.GetSquaredDistance(sourcePosition) > maxDistance * maxDistance) {
			state.distance = std::min(state.distance, kWadeSpacing);
			continue;
		}

		const float directionX = source->motionX / sourceMotion;
		const float directionY = source->motionY / sourceMotion;
		const float radius = std::max(source->radius, 1.0f);
		const float halfWidth = source->halfWidth > 0.0f ? source->halfWidth : radius;
		float extent = radius;
		if (source->halfWidth > 0.0f) {
			const float along = (directionX * source->forwardX + directionY * source->forwardY) / radius;
			const float across = (directionY * source->forwardX - directionX * source->forwardY) / halfWidth;
			extent = 1.0f / std::max(std::sqrt(along * along + across * across), 1e-3f);
		}
		const float width = std::clamp(halfWidth, 2.0f, 48.0f);
		const float scale = std::clamp((source->trail ? width * 0.5f : width) / 9.0f, 0.6f, 2.5f);
		const float bottomZ = source->landZ + source->clearance;

		uint32_t emitted = 0;
		while (state.distance >= kWadeSpacing && emitted < kMaxWadesPerOwner && wadeEvents < kMaxWadeEventsPerFrame && frameEvents.size() < kMaxEventsPerFrame) {
			state.distance -= kWadeSpacing;
			const float ahead = extent + kWadeFrontMargin * (1.0f + random());
			const float side = (random() - 0.5f) * width * 1.2f;
			RE::NiPoint3 front{ source->x + directionX * ahead + directionY * side, source->y + directionY * ahead - directionX * side, source->landZ };
			float frontLandZ = 0.0f;
			if (tes && tes->GetLandHeight(front, frontLandZ) && std::abs(frontLandZ - source->landZ) < 2.0f * ahead)
				front.z = frontLandZ;

			SpawnEvent wadeEvent{};
			wadeEvent.Position = { front.x, front.y, front.z };
			wadeEvent.FirstSlot = ReserveSlots(slots);
			wadeEvent.Velocity = { directionX * speed, directionY * speed, 0.0f };
			wadeEvent.Surface = static_cast<uint>(Surface::Snow);
			wadeEvent.Forward = { directionX, directionY };
			wadeEvent.Strength = strength;
			wadeEvent.Scale = scale;
			wadeEvent.Seed = eventSeed;
			wadeEvent.Flags = kEventFlagWade;
			wadeEvent.SlotCount = slots;
			wadeEvent.Clearance = bottomZ - front.z;
			frameEvents.push_back(wadeEvent);
			++emitted;
			++wadeEvents;
		}
		state.distance = std::min(state.distance, kWadeSpacing);
		debug.wadesThisSecond += emitted;
	}

	for (auto it = wadeTravel.begin(); it != wadeTravel.end();)
		it = it->second.frame + kWadeForgetFrames < frame ? wadeTravel.erase(it) : std::next(it);
}

void ParticleSim::UpdateActorBreath(RE::Actor* a_actor, const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	if (!a_actor || !a_actor->Is3DLoaded() || a_actor->IsDisabled() || a_actor->IsDead())
		return;
	const RE::NiPoint3 actorPosition = a_actor->GetPosition();
	if (a_cameraPosition.GetSquaredDistance(actorPosition) > kBreathMaxDistance * kBreathMaxDistance)
		return;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};

	const uint32_t frame = globals::state->frameCount;
	auto& breath = actorBreath[a_actor->GetFormID()];
	if (breath.frame == 0) {
		breath.breathes = CanBreathe(a_actor);
		breath.timer = random() * kBreathInterval;
	}
	breath.frame = frame;
	if (!breath.breathes)
		return;

	RE::NiPoint3 velocity;
	a_actor->GetLinearVelocity(velocity);
	if (!std::isfinite(velocity.x) || !std::isfinite(velocity.y) || !std::isfinite(velocity.z))
		velocity = {};
	const float exertion = std::clamp(std::sqrt(velocity.x * velocity.x + velocity.y * velocity.y) / 350.0f, 0.0f, 1.0f);

	breath.timer -= a_deltaTime;
	if (breath.exhale <= 0.0f) {
		if (breath.timer > 0.0f)
			return;
		breath.timer = kBreathInterval * (1.0f - 0.45f * exertion) + (random() - 0.5f) * 0.8f;
		if (!IsColdAt(a_actor, actorPosition))
			return;
		breath.exhale = kBreathExhale;
		breath.emit = 0.0f;
	}

	breath.exhale -= a_deltaTime;
	breath.emit -= a_deltaTime;
	if (breath.emit > 0.0f || frameEvents.size() >= kMaxEventsPerFrame)
		return;
	breath.emit = kBreathEmitInterval;

	static const RE::BSFixedString headNode{ "NPC Head [Head]" };
	static const RE::BSFixedString eyeNode{ "NPCEyeBone" };
	auto root = a_actor->Get3D(false);
	auto head = root ? root->GetObjectByName(headNode) : nullptr;
	if (!head) {
		breath.breathes = false;
		return;
	}

	const float heading = a_actor->GetAngleZ();
	const RE::NiPoint3 forward{ std::sin(heading), std::cos(heading), 0.0f };
	const float height = a_actor->GetHeight();
	const float scale = std::clamp(std::isfinite(height) && height > 0.0f ? height / 128.0f : 1.0f, 0.35f, 4.0f);
	const auto eye = root->GetObjectByName(eyeNode);
	const RE::NiPoint3 mouth = eye ? eye->world.translate + forward * (2.0f * scale) - RE::NiPoint3{ 0.0f, 0.0f, 5.0f * scale } :
	                                 head->world.translate + forward * (8.0f * scale) - RE::NiPoint3{ 0.0f, 0.0f, 1.0f * scale };

	if (auto cell = a_actor->GetParentCell()) {
		float waterHeight = 0.0f;
		if (cell->GetWaterHeight(mouth, waterHeight) && waterHeight > mouth.z)
			return;
	}

	eventSeed = eventSeed * 1664525u + 1013904223u;

	SpawnEvent breathEvent{};
	breathEvent.Position = { mouth.x, mouth.y, mouth.z };
	breathEvent.FirstSlot = ReserveSlots(kBreathSlots);
	breathEvent.Velocity = { velocity.x, velocity.y, velocity.z };
	breathEvent.Forward = { forward.x, forward.y };
	breathEvent.Strength = settings.BreathIntensity * (1.0f + 0.3f * exertion);
	breathEvent.Scale = scale;
	breathEvent.Seed = eventSeed;
	breathEvent.Flags = kEventFlagBreath;
	breathEvent.SlotCount = kBreathSlots;
	frameEvents.push_back(breathEvent);
}

void ParticleSim::BuildBreathEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	if (settings.BreathIntensity <= 0.0f || Util::IsInterior()) {
		actorBreath.clear();
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	auto camera = RE::PlayerCamera::GetSingleton();
	if (auto player = globals::game::player; player && !(camera && camera->IsInFirstPerson()))
		UpdateActorBreath(player, a_cameraPosition, a_deltaTime);

	if (settings.IncludeNPCs) {
		for (const auto& actor : nearbyActors)
			UpdateActorBreath(actor.get(), a_cameraPosition, a_deltaTime);
	}

	const uint32_t frame = globals::state->frameCount;
	for (auto it = actorBreath.begin(); it != actorBreath.end();)
		it = it->second.frame + kBreathForgetFrames < frame ? actorBreath.erase(it) : std::next(it);
}

void ParticleSim::GatherNearbyActors(const RE::NiPoint3& a_cameraPosition)
{
	nearbyActors.clear();
	auto lists = RE::ProcessLists::GetSingleton();
	if (!lists)
		return;
	const float reach = std::max(settings.MaxDistance, kBreathMaxDistance);
	for (auto& handle : lists->highActorHandles) {
		auto actor = handle.get();
		if (!actor || !actor->Is3DLoaded() || actor->IsDisabled())
			continue;
		if (a_cameraPosition.GetSquaredDistance(actor->GetPosition()) <= reach * reach)
			nearbyActors.push_back(std::move(actor));
	}
}

void ParticleSim::NoteWeaponHit(const RE::HitData& a_hit)
{
	if (!spdlog::should_log(spdlog::level::debug))
		return;
	const auto aggressor = a_hit.aggressor.get();
	if (!aggressor || !aggressor->IsPlayerRef() || !IsFinite(a_hit.hitPosition))
		return;
	const bool leftHand = a_hit.flags.any(RE::HitData::Flag::kLeftHand);
	const auto entry = aggressor->GetEquippedEntryData(leftHand);
	const RE::EnchantmentItem* enchantment = entry ? entry->GetEnchantment() : nullptr;
	if (!enchantment && a_hit.weapon)
		enchantment = a_hit.weapon->formEnchanting;
	bool report = false;
	std::vector<std::pair<std::string, float>> earlier;
	{
		std::scoped_lock lock(effectProbeMutex);
		lastWeaponHitTime = std::chrono::steady_clock::now();
		lastWeaponHitPosition = a_hit.hitPosition;
		weaponHitSeen = true;
		report = reportedWeapons.size() < 16 && reportedWeapons.insert(a_hit.weapon ? a_hit.weapon->GetFormID() : 0u).second;
		for (const auto& effect : recentEffects) {
			const float seconds = std::chrono::duration<float>(lastWeaponHitTime - effect.time).count();
			if (effect.model.empty() || seconds > 0.25f || effect.position.GetDistance(a_hit.hitPosition) > 600.0f)
				continue;
			if ((effectSpawnCounts.size() < 64 || effectSpawnCounts.contains(effect.model)) && ++effectSpawnCounts[effect.model] <= 3)
				earlier.emplace_back(effect.model, seconds);
		}
	}
	for (const auto& [model, seconds] : earlier)
		logger::debug("[ParticleSim] Effect mesh '{}' spawned {:.2f} s before a player weapon hit", model, seconds);
	if (!report)
		return;
	const auto name = [](const RE::TESForm* a_form) { return a_form && a_form->GetName() && a_form->GetName()[0] ? a_form->GetName() : "none"; };
	logger::debug("[ParticleSim] Player weapon hit with '{}' (form {:08X}): enchantment '{}', critical effect '{}', attack spell '{}', hit flags {:#x}", name(a_hit.weapon), a_hit.weapon ? a_hit.weapon->GetFormID() : 0u, name(enchantment),
		name(a_hit.criticalEffect), name(a_hit.attackDataSpell), a_hit.flags.underlying());
}

void ParticleSim::NoteEffectSpawn(const char* a_modelName, const RE::NiPoint3& a_position)
{
	if (!a_modelName || !a_modelName[0] || !spdlog::should_log(spdlog::level::debug))
		return;
	float seconds = 0.0f;
	float distance = 0.0f;
	{
		std::scoped_lock lock(effectProbeMutex);
		const auto now = std::chrono::steady_clock::now();
		auto& recent = recentEffects[recentEffectIndex++ % recentEffects.size()];
		recent.model = a_modelName;
		recent.time = now;
		recent.position = a_position;
		if (!weaponHitSeen)
			return;
		seconds = std::chrono::duration<float>(now - lastWeaponHitTime).count();
		if (seconds > 0.75f)
			return;
		distance = a_position.GetDistance(lastWeaponHitPosition);
		if (effectSpawnCounts.size() >= 64 && !effectSpawnCounts.contains(a_modelName))
			return;
		if (++effectSpawnCounts[a_modelName] > 3)
			return;
	}
	logger::debug("[ParticleSim] Effect mesh '{}' spawned {:.2f} s after a player weapon hit, {:.0f} units from the hit point", a_modelName, seconds, distance);
}

void ParticleSim::QueueCombatImpact(const RE::HitData& a_hit)
{
	NoteWeaponHit(a_hit);
	if (!loaded || !settings.Enabled || (settings.ForceIntensity <= 0.0f && !settings.BloodInWater) || !IsFinite(a_hit.hitPosition))
		return;
	std::scoped_lock lock(hitMutex);
	if (pendingHits.size() >= kMaxPendingHits)
		return;
	pendingHits.push_back({ a_hit.hitPosition, IsFinite(a_hit.hitDirection) ? a_hit.hitDirection : RE::NiPoint3{}, a_hit.aggressor, a_hit.target, a_hit.sourceRef, a_hit.flags.underlying() });
}

void ParticleSim::QueuePrecisionHit(const RE::NiPoint3& a_position, const RE::NiPoint3& a_normal, const RE::NiPoint3& a_velocity, const RE::HitData& a_hit)
{
	if (!loaded || !settings.Enabled || (settings.ForceIntensity <= 0.0f && !settings.BloodInWater) || !IsFinite(a_position) || !a_hit.target)
		return;
	RE::NiPoint3 into{};
	if (IsFinite(a_velocity) && a_velocity.Length() > 1.0f) {
		const RE::NiPoint3 normal = IsFinite(a_normal) ? Normalized(a_normal, {}) : RE::NiPoint3{};
		const RE::NiPoint3 reflected = a_velocity - normal * (2.0f * a_velocity.Dot(normal));
		into = Normalized(reflected, {}) * -1.0f;
	}
	std::scoped_lock lock(hitMutex);
	if (pendingHits.size() >= kMaxPendingHits)
		return;
	pendingHits.push_back({ a_position, into, a_hit.aggressor, a_hit.target, {}, a_hit.flags.underlying(), true, false });
}

void ParticleSim::AddForce(const RE::NiPoint3& a_position, const RE::NiPoint3& a_direction, float a_radius, float a_strength, float a_lifetime, uint32_t a_key)
{
	if (settings.ForceIntensity <= 0.0f || !IsFinite(a_position) || !(a_radius > 1.0f) || !(a_lifetime > 0.0f))
		return;
	const RE::NiPoint3 direction = IsFinite(a_direction) ? a_direction : RE::NiPoint3{};
	if (a_key != 0) {
		for (auto& field : forces) {
			if (field.key == a_key) {
				field = { a_position, direction, a_radius, a_strength, 0.0f, a_lifetime, a_key };
				return;
			}
		}
	}
	if (forces.size() >= kMaxForceSources)
		forces.erase(forces.begin());
	forces.push_back({ a_position, direction, a_radius, a_strength, 0.0f, a_lifetime, a_key });
}

void ParticleSim::UpdateForces(float a_deltaTime)
{
	for (auto it = forces.begin(); it != forces.end();) {
		it->age += a_deltaTime;
		it = it->age >= it->lifetime ? forces.erase(it) : std::next(it);
	}
	debug.activeForces = static_cast<uint32_t>(forces.size());
}

void ParticleSim::BuildHitEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	processingHits.clear();
	{
		std::scoped_lock lock(hitMutex);
		processingHits.swap(pendingHits);
	}
	if (a_deltaTime <= 0.0f) {
		deferredHits.clear();
		return;
	}

	const uint32_t frame = globals::state->frameCount;
	for (const auto& hit : processingHits) {
		if (hit.exact)
			recentExactHits.emplace_back(HitPairKey(hit.aggressor, hit.target), frame);
	}
	std::erase_if(recentExactHits, [frame](const auto& a_entry) { return a_entry.second + 3 < frame; });
	auto isDuplicate = [this](const PendingHit& a_hit) {
		const uint64_t key = HitPairKey(a_hit.aggressor, a_hit.target);
		return std::ranges::any_of(recentExactHits, [key](const auto& a_entry) { return a_entry.first == key; });
	};
	for (auto& hit : deferredHits)
		processingHits.push_back(hit);
	deferredHits.clear();
	if (precisionFound) {
		std::erase_if(processingHits, [&](PendingHit& a_hit) {
			if (a_hit.exact || a_hit.source)
				return false;
			if (isDuplicate(a_hit))
				return true;
			if (!a_hit.deferred) {
				a_hit.deferred = true;
				deferredHits.push_back(a_hit);
				return true;
			}
			return false;
		});
	}
	if (processingHits.empty())
		return;

	static const RE::BSFixedString weaponNode{ "WEAPON" };
	static const RE::BSFixedString shieldNode{ "SHIELD" };
	static const RE::BSFixedString rightHandNode{ "NPC R Hand [RHnd]" };
	static const RE::BSFixedString leftHandNode{ "NPC L Hand [LHnd]" };
	const auto player = globals::game::player;
	const float maxDistanceSquared = settings.MaxDistance * settings.MaxDistance;
	for (const auto& hit : processingHits) {
		const auto target = hit.target.get();
		if (!target || !target->Is3DLoaded())
			continue;
		const auto aggressor = hit.aggressor.get();
		const RE::NiPoint3 targetPosition = target->GetPosition();
		if (!(settings.IncludeNPCs || target.get() == player || aggressor.get() == player) || a_cameraPosition.GetSquaredDistance(targetPosition) > maxDistanceSquared)
			continue;

		const auto flags = REX::EnumSet<RE::HitData::Flag, std::uint32_t>(static_cast<RE::HitData::Flag>(hit.flags));
		const bool blocked = flags.any(RE::HitData::Flag::kBlocked);
		const auto race = target->GetRace();
		const BloodType blood = blocked ? BloodType::None : ClassifyBlood(target.get(), settings.UndeadBleed);
		const bool bleeds = blood != BloodType::None;

		RE::NiPoint3 attackerPoint = aggressor ? GetTorsoPosition(aggressor.get()) : targetPosition;
		if (aggressor && !GetNodePosition(aggressor->Get3D(false), flags.any(RE::HitData::Flag::kLeftHand) ? shieldNode : weaponNode, attackerPoint))
			GetNodePosition(aggressor->Get3D(false), flags.any(RE::HitData::Flag::kLeftHand) ? leftHandNode : rightHandNode, attackerPoint);

		RE::NiPoint3 position;
		bool havePosition = false;
		if (hit.position.SqrLength() > 1.0f && hit.position.GetDistance(targetPosition) <= kHitMaxOffset) {
			position = hit.position;
			havePosition = true;
		}
		if (!havePosition) {
			if (const auto source = hit.source.get(); source && source.get() != aggressor.get() && IsFinite(source->GetPosition()) && source->GetPosition().GetDistance(targetPosition) <= kHitMaxOffset) {
				position = source->GetPosition();
				havePosition = true;
			}
		}
		if (!havePosition) {
			const RE::NiPoint3 torso = GetTorsoPosition(target.get());
			const RE::NiPoint3 toAttacker = attackerPoint - torso;
			const float height = target->GetHeight();
			const float reach = std::clamp((std::isfinite(height) ? height : 128.0f) * 0.18f, 12.0f, 60.0f);
			position = torso + Normalized(toAttacker, { 0.0f, 0.0f, 1.0f }) * std::min(toAttacker.Length(), reach);
		}
		if (!IsFinite(position) || position.GetDistance(targetPosition) > kHitMaxOffset)
			continue;

		const bool heavy = flags.any(RE::HitData::Flag::kPowerAttack, RE::HitData::Flag::kBash);
		if (heavy)
			AddForce(position, {}, 110.0f, 450.0f, 0.2f);

		if (diagnosticTimer >= 1.0f) {
			diagnosticTimer = 0.0f;
			const auto raceMaterial = race ? race->bloodImpactMaterial : nullptr;
			const char* raceName = race ? race->GetFormEditorID() : nullptr;
			const char* materialName = raceMaterial ? raceMaterial->materialName.c_str() : nullptr;
			debug.lastHit = std::format("target '{}' race '{}' blood material '{}' ({}), {}{}{}", target->GetName() ? target->GetName() : "", raceName ? raceName : "none", materialName ? materialName : "none",
				raceMaterial ? static_cast<uint32_t>(raceMaterial->materialID) : 0u, bleeds ? "bleeds" : "no blood", blocked ? ", blocked" : "", hit.exact ? ", Precision contact" : "");
			logger::debug("[ParticleSim] Hit: {}", debug.lastHit);
		}
		++debug.hitsThisSecond;
		if (hit.exact)
			++debug.exactHitsThisSecond;

		float waterHeight = 0.0f;
		if (!bleeds || !settings.BloodInWater || dyeLeaks.size() >= kMaxDyeLeaks)
			continue;
		const auto cell = target->GetParentCell();
		if (!cell || !cell->GetWaterHeight(position, waterHeight) || !std::isfinite(waterHeight) || waterHeight < target->GetPositionZ() - kDyeWoundReach)
			continue;
		const float scale = std::clamp(target->GetHeight() / 128.0f, 0.5f, 3.0f);
		dyeLeaks.push_back({ { position.x, position.y, waterHeight }, simulationTime, kDyeWoundRadius * (std::isfinite(scale) ? scale : 1.0f), kDyeWoundTime, kDyeWoundRate * (heavy ? 1.5f : 1.0f), blood == BloodType::Green });
		dyeEndTime = std::max(dyeEndTime, simulationTime + kDyeWoundTime + kDyeLifetime);
		++debug.woundsInWaterThisSecond;
	}
}

void ParticleSim::QueueDeath(RE::ActorHandle a_actor)
{
	if (!loaded || !settings.Enabled || !settings.BloodInWater)
		return;
	std::scoped_lock lock(hitMutex);
	if (pendingDeaths.size() < kMaxPendingHits)
		pendingDeaths.push_back({ a_actor, -1.0f });
}

void ParticleSim::BuildDeathLeaks(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	{
		std::scoped_lock lock(hitMutex);
		for (auto& pending : pendingDeaths) {
			pending.readyTime = simulationTime + kDeathLeakDelay;
			waitingDeaths.push_back(pending);
		}
		pendingDeaths.clear();
	}
	if (a_deltaTime <= 0.0f)
		return;

	static const RE::BSFixedString bones[]{ "NPC Pelvis [Pelv]", "NPC Spine2 [Spn2]", "NPC Head [Head]", "NPC L Hand [LHnd]", "NPC R Hand [RHnd]", "NPC L Foot [Lft ]", "NPC R Foot [Rft ]" };
	const float maxDistanceSquared = settings.MaxDistance * settings.MaxDistance;
	for (auto it = waitingDeaths.begin(); it != waitingDeaths.end();) {
		if (simulationTime < it->readyTime) {
			++it;
			continue;
		}
		const auto actor = it->actor.get();
		it = waitingDeaths.erase(it);
		if (!settings.BloodInWater || dyeLeaks.size() >= kMaxDyeLeaks || !actor || !actor->Is3DLoaded() || !actor->IsDead())
			continue;
		const BloodType blood = ClassifyBlood(actor.get(), settings.UndeadBleed);
		if (blood == BloodType::None)
			continue;
		const RE::NiPoint3 torso = GetTorsoPosition(actor.get());
		if (!IsFinite(torso) || a_cameraPosition.GetSquaredDistance(torso) > maxDistanceSquared)
			continue;

		float groundZ = actor->GetPositionZ();
		float lowest = std::numeric_limits<float>::max();
		const auto root = actor->Get3D(false);
		for (const auto& bone : bones) {
			RE::NiPoint3 bonePosition;
			if (GetNodePosition(root, bone, bonePosition))
				lowest = std::min(lowest, bonePosition.z);
		}
		if (lowest < std::numeric_limits<float>::max())
			groundZ = lowest - kDeathBoneClearance;
		float waterHeight = 0.0f;
		const auto cell = actor->GetParentCell();
		if (!cell || !cell->GetWaterHeight(torso, waterHeight) || !std::isfinite(waterHeight) || waterHeight <= groundZ)
			continue;
		const float height = actor->GetHeight();
		dyeLeaks.push_back({ torso, simulationTime, kDyeLeakRadius * std::clamp((std::isfinite(height) && height > 16.0f ? height : 128.0f) / 128.0f, 0.5f, 3.0f), kDyeLeakTime, kDyeLeakRate, blood == BloodType::Green });
		dyeEndTime = std::max(dyeEndTime, simulationTime + kDyeLeakTime + kDyeLifetime);
	}
}

bool ParticleSim::IsWildlifeWorld()
{
	static constexpr std::array<std::string_view, 18> kLifelessWords{ "apocrypha", "soulcairn", "soul cairn", "boneyard", "oblivion", "deadlands", "coldharbo", "sovngarde", "aetherius", "nightmare", "pocket", "dimension", "quagmire", "moonshadow", "evergloam", "ashpit", "burning wasteland", "underworld" };
	auto player = globals::game::player;
	const RE::TESWorldSpace* world = player ? player->GetWorldspace() : nullptr;
	if (world == wildlifeWorld)
		return wildlifeAllowed;
	wildlifeWorld = world;
	wildlifeAllowed = true;

	for (int depth = 0; world && depth < 4; ++depth, world = world->parentWorld) {
		if (world->flags.any(RE::TESWorldSpace::Flag::kNoSky)) {
			wildlifeAllowed = false;
			break;
		}
		std::string names = std::string(world->editorID.c_str() ? world->editorID.c_str() : "") + '|' + (world->GetFullName() ? world->GetFullName() : "");
		std::transform(names.begin(), names.end(), names.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
		if (std::any_of(kLifelessWords.begin(), kLifelessWords.end(), [&](std::string_view a_word) { return names.find(a_word) != std::string::npos; })) {
			wildlifeAllowed = false;
			break;
		}
	}
	return wildlifeAllowed;
}

void ParticleSim::BuildLifeEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto tes = globals::game::tes;
	auto camera = RE::Main::WorldRootCamera();
	auto calendar = RE::Calendar::GetSingleton();
	debug.daylight = 0.0f;
	const bool anyLife = settings.PollenIntensity > 0.0f || settings.InsectIntensity > 0.0f || settings.ButterflyIntensity > 0.0f || settings.MothIntensity > 0.0f || settings.DragonflyIntensity > 0.0f || settings.BirdIntensity > 0.0f || settings.BatIntensity > 0.0f;
	if (!anyLife || !tes || !camera || !calendar || Util::IsInterior() || !IsWildlifeWorld()) {
		pollenBudget = 0.0f;
		gnatBudget = 0.0f;
		butterflyBudget = 0.0f;
		mothBudget = 0.0f;
		dragonflyBudget = 0.0f;
		birdBudget = 0.0f;
		batBudget = 0.0f;
		debug.mothLights = 0;
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	const float hour = calendar->GetHour();
	const uint32_t month = calendar->GetMonth();
	const float season = (month >= 3 && month <= 8) ? 1.0f : ((month == 2 || month == 9) ? 0.5f : 0.0f);
	const float day = smoothstep(6.0f, 8.0f, hour) * (1.0f - smoothstep(18.0f, 20.0f, hour));
	const float dusk = std::max(1.0f - smoothstep(0.0f, 1.5f, std::abs(hour - 6.5f)), 1.0f - smoothstep(0.0f, 1.5f, std::abs(hour - 19.5f)));
	const float gnatHours = smoothstep(5.0f, 7.0f, hour) * (1.0f - smoothstep(21.0f, 22.5f, hour)) * (0.4f + 0.6f * dusk);
	debug.daylight = day;

	auto sky = globals::game::sky;
	const float windStrength = sky ? std::clamp(sky->windSpeed, 0.0f, 1.0f) : 0.0f;
	const bool precipitation = sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy, RE::TESWeather::WeatherDataFlag::kSnow);
	const float pollenActivity = precipitation ? 0.0f : day * season * (1.0f - smoothstep(0.5f, 0.85f, windStrength));
	const float gnatActivity = precipitation ? 0.0f : gnatHours * season * (1.0f - smoothstep(0.55f, 0.85f, windStrength));
	const auto forced = [this](LeafKind a_kind) { return leafOverride == static_cast<uint32_t>(a_kind); };
	const float butterflyActivity = forced(LeafKind::Butterfly) ? 1.0f : precipitation ? 0.0f : smoothstep(7.0f, 9.0f, hour) * (1.0f - smoothstep(17.0f, 19.0f, hour)) * season * (1.0f - smoothstep(0.4f, 0.7f, windStrength));
	const float dragonflyActivity = forced(LeafKind::Dragonfly) ? 1.0f : precipitation ? 0.0f : smoothstep(8.0f, 10.0f, hour) * (1.0f - smoothstep(17.5f, 19.5f, hour)) * season * (1.0f - smoothstep(0.5f, 0.8f, windStrength));
	const float night = std::max(smoothstep(19.5f, 21.0f, hour), 1.0f - smoothstep(3.5f, 5.0f, hour));
	const float mothActivity = forced(LeafKind::Moth) ? 1.0f : precipitation ? 0.0f : night * (0.25f + 0.75f * season) * (1.0f - smoothstep(0.5f, 0.8f, windStrength));
	const float batHours = std::max(smoothstep(18.0f, 19.0f, hour) * (1.0f - smoothstep(22.0f, 23.5f, hour)), 0.6f * smoothstep(4.0f, 5.0f, hour) * (1.0f - smoothstep(6.0f, 7.0f, hour)));
	const float batActivity = forced(LeafKind::Bat) ? 1.0f : precipitation ? 0.0f : batHours * (0.4f + 0.6f * season) * (1.0f - smoothstep(0.6f, 0.85f, windStrength));
	const float birdActivity = precipitation ? 0.0f : smoothstep(5.0f, 6.5f, hour) * (1.0f - smoothstep(19.5f, 21.0f, hour)) * (0.6f + 0.4f * dusk) * (0.5f + 0.5f * season) * (1.0f - smoothstep(0.8f, 1.0f, windStrength));

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};

	const auto& rotate = camera->world.rotate;
	const float cameraYaw = std::atan2(rotate.entry[1][0], rotate.entry[0][0]);
	const float farDistance = std::max(settings.AmbientDistance, 200.0f);
	const float pollenFar = std::min(farDistance, kPollenFar);
	const float gnatFar = std::min(farDistance, kGnatFar);
	const float butterflyFar = std::min(farDistance, kButterflyFar);
	const float dragonflyFar = std::min(farDistance, kDragonflyFar);
	auto probe = [&](LeafKind a_kind) {
		const bool pollenProbe = a_kind == LeafKind::Pollen;
		float probeNear = pollenProbe ? std::min(kPollenNear, pollenFar * 0.5f) : std::min(kGnatNear, gnatFar * 0.5f);
		float probeFar = pollenProbe ? pollenFar : gnatFar;
		if (a_kind == LeafKind::Butterfly) {
			probeNear = std::min(kButterflyNear, butterflyFar * 0.5f);
			probeFar = butterflyFar;
		} else if (a_kind == LeafKind::Dragonfly) {
			probeNear = std::min(kDragonflyNear, dragonflyFar * 0.5f);
			probeFar = dragonflyFar;
		}
		const float angle = random() < 0.75f ? cameraYaw + (random() * 2.0f - 1.0f) * 1.2f : random() * 6.2831853f;
		const float distance = probeNear + (probeFar - probeNear) * std::sqrt(random());
		RE::NiPoint3 point{ a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, a_cameraPosition.z };

		float landZ = 0.0f;
		auto cell = tes->GetLandHeight(point, landZ) && std::isfinite(landZ) ? tes->GetCell(RE::NiPoint3{ point.x, point.y, landZ }) : nullptr;
		if (!cell || !cell->IsExteriorCell())
			return;
		point.z = landZ;
		float waterZ = kNoWater;
		float waterHeight = 0.0f;
		if (cell->GetWaterHeight(point, waterHeight) && std::isfinite(waterHeight) && waterHeight > landZ - 400.0f)
			waterZ = waterHeight;

		uint32_t count = 0;
		float hover = 0.0f;
		if (a_kind == LeafKind::Pollen) {
			if (waterZ > landZ + 20.0f)
				return;
			const LeafCover cover = leafOverride == static_cast<uint32_t>(LeafKind::Pollen) ? LeafCover{ 0.0f, 0.0f, 0.0f, 1.0f } : GetLeafCover(cell, point, nullptr);
			count = std::min(kMaxPollenCluster, static_cast<uint32_t>(std::lround(10.0f * cover.grass * (0.5f + random()))));
			hover = kPollenHover;
		} else if (a_kind == LeafKind::Butterfly) {
			if (waterZ > landZ + 20.0f)
				return;
			const LeafCover cover = leafOverride == static_cast<uint32_t>(LeafKind::Butterfly) ? LeafCover{ 0.0f, 0.0f, 0.0f, 1.0f } : GetLeafCover(cell, point, nullptr);
			if (random() > cover.grass)
				return;
			count = 1 + static_cast<uint32_t>(random() * random() * 3.0f);
			hover = 25.0f + 60.0f * random();
		} else if (a_kind == LeafKind::Dragonfly) {
			float wet = 0.0f;
			if (leafOverride == static_cast<uint32_t>(LeafKind::Dragonfly) || (waterZ > landZ - 40.0f && waterZ < landZ + 250.0f))
				wet = 1.0f;
			else if (ClassifyMaterial(tes->GetLandMaterialType(point)) == Surface::Mud)
				wet = 0.4f;
			if (random() >= wet)
				return;
			count = 1 + static_cast<uint32_t>(random() * 2.0f);
			hover = 20.0f + 45.0f * random();
		} else {
			float wet = 0.3f;
			if (leafOverride == static_cast<uint32_t>(LeafKind::Gnat))
				wet = 1.0f;
			else if (waterZ > landZ - 40.0f && waterZ < landZ + 150.0f)
				wet = 1.0f;
			else if (waterZ > landZ + 150.0f)
				wet = 0.0f;
			else if (ClassifyMaterial(tes->GetLandMaterialType(point)) == Surface::Mud)
				wet = 0.8f;
			if (random() > wet)
				return;
			count = 26 + static_cast<uint32_t>(random() * 14.0f);
			hover = 30.0f + 70.0f * random();
		}
		if (count == 0)
			return;

		eventSeed = eventSeed * 1664525u + 1013904223u;
		SpawnEvent lifeEvent{};
		lifeEvent.Position = { point.x, point.y, point.z };
		lifeEvent.Surface = static_cast<uint>(ClassifyMaterial(tes->GetLandMaterialType(point)));
		lifeEvent.Forward = { 1.0f, 0.0f };
		lifeEvent.Strength = windStrength;
		lifeEvent.Scale = 1.0f;
		lifeEvent.Seed = eventSeed;
		lifeEvent.SlotCount = 0;
		lifeEvent.Clearance = hover;
		lifeEvent.LeafSlot = ReserveLeafSlots(count);
		lifeEvent.LeafCount = count;
		lifeEvent.LeafKind = static_cast<uint32_t>(a_kind);
		lifeEvent.WaterZ = waterZ;
		lifeEvent.LeafEventFlags = kLeafEventAmbient;
		float2 slope{ 0.0f, 0.0f };
		if (GetLandSlope(tes, point, slope)) {
			lifeEvent.LandSlope = slope;
			lifeEvent.LeafEventFlags |= kLeafEventLandSlope;
		}
		frameEvents.push_back(lifeEvent);
		lastLeafTime = simulationTime;
		(a_kind == LeafKind::Pollen ? debug.pollenThisSecond : (a_kind == LeafKind::Gnat ? debug.gnatsThisSecond : debug.wingedThisSecond)) += count;
	};

	pollenBudget = pollenActivity > 0.0f ? std::min(pollenBudget + kPollenProbesPerSecond * settings.PollenIntensity * pollenActivity * (pollenFar / kPollenFar) * a_deltaTime, 4.0f) : 0.0f;
	gnatBudget = gnatActivity > 0.0f ? std::min(gnatBudget + kGnatProbesPerSecond * settings.InsectIntensity * gnatActivity * (gnatFar / kGnatFar) * a_deltaTime, 2.0f) : 0.0f;
	for (uint32_t emitted = 0; pollenBudget >= 1.0f && emitted < 2 && frameEvents.size() < kMaxEventsPerFrame; ++emitted) {
		pollenBudget -= 1.0f;
		probe(LeafKind::Pollen);
	}
	if (gnatBudget >= 1.0f && frameEvents.size() < kMaxEventsPerFrame) {
		gnatBudget -= 1.0f;
		probe(LeafKind::Gnat);
	}
	butterflyBudget = butterflyActivity > 0.0f ? std::min(butterflyBudget + kButterflyProbesPerSecond * settings.ButterflyIntensity * butterflyActivity * (butterflyFar / kButterflyFar) * a_deltaTime, 2.0f) : 0.0f;
	if (butterflyBudget >= 1.0f && frameEvents.size() < kMaxEventsPerFrame) {
		butterflyBudget -= 1.0f;
		probe(LeafKind::Butterfly);
	}
	dragonflyBudget = dragonflyActivity > 0.0f ? std::min(dragonflyBudget + kDragonflyProbesPerSecond * settings.DragonflyIntensity * dragonflyActivity * (dragonflyFar / kDragonflyFar) * a_deltaTime, 2.0f) : 0.0f;
	if (dragonflyBudget >= 1.0f && frameEvents.size() < kMaxEventsPerFrame) {
		dragonflyBudget -= 1.0f;
		probe(LeafKind::Dragonfly);
	}
	BuildMothEvents(a_cameraPosition, a_deltaTime, settings.MothIntensity > 0.0f ? mothActivity : 0.0f, windStrength);
	BuildBirdEvents(a_cameraPosition, a_deltaTime, settings.BirdIntensity > 0.0f ? birdActivity : 0.0f, cameraYaw);
	BuildBatEvents(a_cameraPosition, a_deltaTime, settings.BatIntensity > 0.0f || forced(LeafKind::Bat) ? batActivity : 0.0f, cameraYaw);
}

void ParticleSim::BuildMoteEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto camera = RE::Main::WorldRootCamera();
	auto calendar = RE::Calendar::GetSingleton();
	auto player = globals::game::player;
	if (settings.DustMoteIntensity <= 0.0f || !camera || !calendar || !player || !Util::IsInterior() || !globals::features::interiorSun.IsActiveInteriorSun()) {
		moteBudget = 0.0f;
		return;
	}
	if (a_deltaTime <= 0.0f)
		return;

	const float hour = calendar->GetHour();
	const float edge0 = std::clamp((hour - 5.5f) / 2.0f, 0.0f, 1.0f);
	const float edge1 = std::clamp((hour - 18.0f) / 2.0f, 0.0f, 1.0f);
	const float day = edge0 * edge0 * (3.0f - 2.0f * edge0) * (1.0f - edge1 * edge1 * (3.0f - 2.0f * edge1));
	moteBudget = day > 0.0f ? std::min(moteBudget + kMoteProbesPerSecond * settings.DustMoteIntensity * day * a_deltaTime, 3.0f) : 0.0f;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	const auto& rotate = camera->world.rotate;
	const float cameraYaw = std::atan2(rotate.entry[1][0], rotate.entry[0][0]);
	const float floorZ = player->GetPositionZ();

	for (uint32_t emitted = 0; moteBudget >= 1.0f && emitted < 2 && frameEvents.size() < kMaxEventsPerFrame; ++emitted) {
		moteBudget -= 1.0f;
		const float angle = random() < 0.8f ? cameraYaw + (random() * 2.0f - 1.0f) * 1.0f : random() * 6.2831853f;
		const float distance = kMoteNear + (kMoteFar - kMoteNear) * std::sqrt(random());

		eventSeed = eventSeed * 1664525u + 1013904223u;
		SpawnEvent moteEvent{};
		moteEvent.Position = { a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, floorZ };
		moteEvent.Surface = static_cast<uint>(Surface::Hard);
		moteEvent.Forward = { 1.0f, 0.0f };
		moteEvent.Scale = 1.0f;
		moteEvent.Seed = eventSeed;
		moteEvent.Clearance = kMoteHover;
		moteEvent.LeafSlot = ReserveLeafSlots(kMoteCluster);
		moteEvent.LeafCount = kMoteCluster;
		moteEvent.LeafKind = static_cast<uint32_t>(LeafKind::Mote);
		moteEvent.WaterZ = kNoWater;
		moteEvent.LandSlope = { 0.0f, 0.0f };
		moteEvent.LeafEventFlags = kLeafEventAmbient | kLeafEventLandSlope;
		frameEvents.push_back(moteEvent);
		lastLeafTime = simulationTime;
	}
}

namespace
{
	/** How readily bats come out around the player's current location: dungeons, ruins and lairs most, towns less, open country least. */
	float BatLocationFactor(const RE::BGSLocation* a_location)
	{
		static constexpr std::array<std::string_view, 9> kRoosts{ "LocTypeDungeon", "LocTypeDraugrCrypt", "LocTypeVampireLair", "LocTypeFalmerHive", "LocTypeDwarvenAutomatons",
			"LocTypeMine", "LocTypeAnimalDen", "LocTypeCastle", "LocTypeNordicRuin" };
		static constexpr std::array<std::string_view, 3> kSettled{ "LocTypeCity", "LocTypeTown", "LocTypeSettlement" };
		if (!a_location)
			return 0.5f;
		auto has = [a_location](std::string_view a_keyword) { return a_location->HasKeywordString(a_keyword); };
		if (std::any_of(kRoosts.begin(), kRoosts.end(), has))
			return 1.0f;
		if (std::any_of(kSettled.begin(), kSettled.end(), has))
			return 0.6f;
		return 0.5f;
	}
}

void ParticleSim::BuildBatEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime, float a_activity, float a_cameraYaw)
{
	auto tes = globals::game::tes;
	auto player = globals::game::player;
	if (a_activity <= 0.0f || !tes || !player) {
		batBudget = 0.0f;
		return;
	}
	const auto* location = player->GetCurrentLocation();
	if (location != batLocation) {
		batLocation = location;
		batLocationFactor = BatLocationFactor(location);
	}
	const bool testing = leafOverride == static_cast<uint32_t>(LeafKind::Bat);
	batBudget = std::min(batBudget + kBatFlocksPerSecond * (testing ? kBirdTestRate : settings.BatIntensity * batLocationFactor) * a_activity * a_deltaTime, 1.0f);
	if (batBudget < 1.0f || frameEvents.size() >= kMaxEventsPerFrame)
		return;
	batBudget -= 1.0f;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	const float angle = random() < 0.75f ? a_cameraYaw + (random() * 2.0f - 1.0f) * 0.9f : random() * 6.2831853f;
	const float distance = 400.0f + 1000.0f * random();
	RE::NiPoint3 point{ a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, a_cameraPosition.z };
	float landZ = a_cameraPosition.z;
	if (!tes->GetLandHeight(point, landZ) || !std::isfinite(landZ))
		landZ = a_cameraPosition.z;
	point.z = std::max(landZ, a_cameraPosition.z - 200.0f) + 200.0f + 350.0f * random();
	const uint32_t count = 3 + static_cast<uint32_t>(random() * 6.0f);

	eventSeed = eventSeed * 1664525u + 1013904223u;
	SpawnEvent batEvent{};
	batEvent.Position = { point.x, point.y, point.z };
	batEvent.Surface = static_cast<uint>(Surface::Hard);
	batEvent.Forward = { 1.0f, 0.0f };
	batEvent.Strength = 1.0f;
	batEvent.Scale = 1.0f;
	batEvent.Seed = eventSeed;
	batEvent.LeafSlot = ReserveLeafSlots(count);
	batEvent.LeafCount = count;
	batEvent.LeafKind = static_cast<uint32_t>(LeafKind::Bat);
	batEvent.WaterZ = kNoWater;
	batEvent.LandSlope = { 0.0f, 0.0f };
	batEvent.LeafEventFlags = kLeafEventAmbient | kLeafEventLandSlope;
	frameEvents.push_back(batEvent);
	lastLeafTime = simulationTime;
	debug.batFlocks++;
}

void ParticleSim::SetFireSmokeHidden(RE::NiAVObject* a_object, bool a_hidden)
{
	if (!a_object)
		return;
	if (auto* geometry = a_object->AsGeometry()) {
		// Smoke = an effect particle system blended over the scene; flames and sparks blend additively or premultiplied.
		if (!geometry->AsParticlesGeom())
			return;
		const auto& data = geometry->GetGeometryRuntimeData();
		auto* property = data.shaderProperty.get();
		auto* alpha = data.alphaProperty.get();
		if (!property || !alpha || property->GetRTTI() != globals::rtti::BSEffectShaderPropertyRTTI.get() || property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kPremultAlpha))
			return;
		if (alpha->GetAlphaBlending() && alpha->GetDestBlendMode() == RE::NiAlphaProperty::AlphaFunction::kInvSrcAlpha && geometry->GetAppCulled() != a_hidden)
			geometry->SetAppCulled(a_hidden);
		return;
	}
	if (auto* node = a_object->AsNode()) {
		for (auto& child : node->GetChildren())
			SetFireSmokeHidden(child.get(), a_hidden);
	}
}

void ParticleSim::UnhideAllFireSmoke()
{
	for (const auto id : smokeHiddenRefs) {
		auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(id);
		if (auto* root = ref ? ref->Get3D() : nullptr)
			SetFireSmokeHidden(root, false);
	}
	smokeHiddenRefs.clear();
}

float ParticleSim::GetEmberFireRadius(RE::TESBoundObject* a_base)
{
	if (!emberFireModelsLoaded || !Util::IsPlacedFireCandidate(a_base))
		return 0.0f;
	auto known = emberFireBases.find(a_base->GetFormID());
	if (known == emberFireBases.end()) {
		const auto* model = a_base->As<RE::TESModel>();
		const auto listed = model && model->GetModel() ? emberFireModels.find(SnowCover::GetFireModelKey(model->GetModel())) : emberFireModels.end();
		known = emberFireBases.emplace(a_base->GetFormID(), listed != emberFireModels.end() ? listed->second : 0.0f).first;
	}
	return known->second;
}

void ParticleSim::ScanEmberFires(const RE::NiPoint3& a_cameraPosition)
{
	emberSources.clear();
	smokeSources.clear();
	auto* tes = globals::game::tes;
	auto* player = globals::game::player;
	if (!tes || !player)
		return;
	if (!emberFireModelsLoaded) {
		SnowCover::ReadFireModels(emberFireModels);
		emberFireModelsLoaded = true;
	}
	if (emberFireModels.empty())
		return;

	const bool wantEmbers = settings.EmberIntensity > 0.0f;
	auto merge = [](std::vector<RE::NiPoint4>& a_sources, const RE::NiPoint4& a_source) {
		auto merged = std::find_if(a_sources.begin(), a_sources.end(), [&](const RE::NiPoint4& a_other) {
			const float dx = a_other.x - a_source.x, dy = a_other.y - a_source.y;
			return dx * dx + dy * dy < kEmberMergeDistance * kEmberMergeDistance;
		});
		if (merged == a_sources.end())
			a_sources.push_back(a_source);
		else if (a_source.z < merged->z)
			*merged = a_source;
	};
	struct Candidate
	{
		float distance;
		RE::NiPoint4 source;
		RE::NiPoint4 smoke;
		RE::NiAVObject* root;
		RE::FormID id;
	};
	std::vector<Candidate> candidates;
	std::unordered_set<RE::FormID> smoked;
	std::vector<RE::NiBound> flames;
	tes->ForEachReferenceInRange(player, smokeActive ? std::max(kEmberReach, kSmokeReach) : kEmberReach, [&](RE::TESObjectREFR* a_ref) {
		if (candidates.size() >= 256)
			return RE::BSContainer::ForEachResult::kStop;
		if (!a_ref || a_ref->IsDisabled() || a_ref->IsDeleted())
			return RE::BSContainer::ForEachResult::kContinue;
		const float modelRadius = GetEmberFireRadius(a_ref->GetBaseObject());
		auto* root = modelRadius > 0.0f ? a_ref->Get3D() : nullptr;
		if (!root)
			return RE::BSContainer::ForEachResult::kContinue;

		flames.clear();
		CollectFlameBounds(root, flames);
		const auto origin = a_ref->GetPosition();
		std::erase_if(flames, [&](const RE::NiBound& a_flame) { return a_flame.center.GetDistance(origin) > 512.0f; });
		if (flames.empty())
			return RE::BSContainer::ForEachResult::kContinue;
		RE::NiPoint3 lo{ std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
		RE::NiPoint3 hi{ -lo.x, -lo.y, -lo.z };
		for (const auto& flame : flames) {
			lo = { std::min(lo.x, flame.center.x - flame.radius), std::min(lo.y, flame.center.y - flame.radius), std::min(lo.z, flame.center.z - flame.radius * 0.5f) };
			hi = { std::max(hi.x, flame.center.x + flame.radius), std::max(hi.y, flame.center.y + flame.radius), std::max(hi.z, flame.center.z) };
		}
		const RE::NiPoint3 position{ (lo.x + hi.x) * 0.5f, (lo.y + hi.y) * 0.5f, std::max(lo.z, origin.z) };
		const RE::NiPoint4 source{ position.x, position.y, position.z, std::clamp(0.25f * std::max(hi.x - lo.x, hi.y - lo.y), 6.0f, 120.0f) };
		// Drifting sparks and glow cards inflate the live bounds, so smoke centres on the tightest flame shapes and is no wider than the listed model.
		float centerX = 0.0f, centerY = 0.0f, totalWeight = 0.0f;
		for (const auto& flame : flames) {
			const float weight = 1.0f / (flame.radius * flame.radius);
			centerX += flame.center.x * weight;
			centerY += flame.center.y * weight;
			totalWeight += weight;
		}
		const RE::NiPoint4 smoke{ centerX / totalWeight, centerY / totalWeight, position.z, std::min(source.w, std::max(0.5f * modelRadius * a_ref->GetScale(), 6.0f)) };
		candidates.push_back({ position.GetDistance(a_cameraPosition), source, smoke, root, a_ref->GetFormID() });
		return RE::BSContainer::ForEachResult::kContinue;
	});

	std::sort(candidates.begin(), candidates.end(), [](const Candidate& a_left, const Candidate& a_right) { return a_left.distance < a_right.distance; });
	for (const auto& candidate : candidates) {
		if (wantEmbers && candidate.distance <= kEmberReach && emberSources.size() < kMaxEmberSources)
			merge(emberSources, candidate.source);
	}

	// Fires already showing our smoke keep it until clearly out of reach or outranked, so none flips back and forth with vanilla smoke at the limits.
	smokeAcceptDistance = kSmokeAcquireReach;
	if (smokeActive) {
		std::vector<std::pair<float, const Candidate*>> smokeOrder;
		for (const auto& candidate : candidates) {
			const bool held = smokeHiddenRefs.contains(candidate.id);
			if (candidate.distance <= (held ? kSmokeReach : kSmokeAcquireReach))
				smokeOrder.emplace_back(candidate.distance * (held ? kSmokeHoldBias : 1.0f), &candidate);
		}
		std::sort(smokeOrder.begin(), smokeOrder.end(), [](const auto& a_left, const auto& a_right) { return a_left.first < a_right.first; });
		for (const auto& [priority, candidate] : smokeOrder) {
			if (smokeSources.size() >= kMaxSmokeSources) {
				smokeAcceptDistance = priority;
				break;
			}
			merge(smokeSources, candidate->smoke);
			SetFireSmokeHidden(candidate->root, true);
			smokeHiddenRefs.insert(candidate->id);
			smoked.insert(candidate->id);
		}
	}

	for (auto it = smokeHiddenRefs.begin(); it != smokeHiddenRefs.end();) {
		if (smoked.contains(*it)) {
			++it;
			continue;
		}
		auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(*it);
		if (auto* root = ref ? ref->Get3D() : nullptr)
			SetFireSmokeHidden(root, false);
		it = smokeHiddenRefs.erase(it);
	}
}

void ParticleSim::BuildEmberEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	if (settings.EmberIntensity <= 0.0f && !smokeActive) {
		emberSources.clear();
		smokeSources.clear();
		emberBudget = 0.0f;
		emberScanTimer = kEmberScanInterval;
		debug.emberSources = 0;
		return;
	}

	emberScanTimer += a_deltaTime;
	if (emberScanTimer >= kEmberScanInterval) {
		emberScanTimer = 0.0f;
		ScanEmberFires(a_cameraPosition);
	}
	debug.emberSources = static_cast<uint32_t>(emberSources.size());
	if (settings.EmberIntensity <= 0.0f || emberSources.empty() || a_deltaTime <= 0.0f) {
		emberBudget = 0.0f;
		return;
	}

	auto sky = globals::game::sky;
	const bool raining = sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy) && !Util::IsInterior();
	emberBudget = std::min(emberBudget + kEmberSourcesPerSecond * settings.EmberIntensity * (raining ? 0.5f : 1.0f) * std::min(static_cast<float>(emberSources.size()), 6.0f) * a_deltaTime, 3.0f);

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	for (uint32_t emitted = 0; emberBudget >= 1.0f && emitted < 3 && frameEvents.size() < kMaxEventsPerFrame; ++emitted) {
		emberBudget -= 1.0f;
		const auto& source = emberSources[std::min(static_cast<size_t>(random() * static_cast<float>(emberSources.size())), emberSources.size() - 1)];
		const bool crackle = random() < kEmberCrackleChance;
		const uint32_t count = crackle ? 5 + static_cast<uint32_t>(random() * 5.0f) : 1 + static_cast<uint32_t>(random() * random() * 4.0f);

		eventSeed = eventSeed * 1664525u + 1013904223u;
		SpawnEvent emberEvent{};
		emberEvent.Position = { source.x, source.y, source.z };
		emberEvent.Surface = static_cast<uint>(Surface::Hard);
		emberEvent.Forward = { 1.0f, 0.0f };
		emberEvent.Strength = crackle ? 0.8f : 0.2f;
		emberEvent.Scale = 1.0f;
		emberEvent.Seed = eventSeed;
		emberEvent.Clearance = source.w;
		emberEvent.LeafSlot = ReserveLeafSlots(count);
		emberEvent.LeafCount = count;
		emberEvent.LeafKind = static_cast<uint32_t>(LeafKind::Ember);
		emberEvent.WaterZ = kNoWater;
		emberEvent.LandSlope = { 0.0f, 0.0f };
		emberEvent.LeafEventFlags = kLeafEventAmbient | kLeafEventLandSlope;
		frameEvents.push_back(emberEvent);
		lastLeafTime = simulationTime;
	}
}

void ParticleSim::ScanClouds()
{
	auto* tes = globals::game::tes;
	auto* player = globals::game::player;
	if (!tes || !player)
		return;
	const RE::TESWorldSpace* world = player->GetWorldspace();
	if (!world || world != cloudWorld)
		return;

	const auto track = [this](RE::TESObjectREFR* a_ref) {
		TrackCloudRef(a_ref);
		return RE::BSContainer::ForEachResult::kContinue;
	};
	tes->ForEachReferenceInRange(player, kCloudScanReach, track);
	// Mountain clouds are persistent full-LOD refs: far ones keep their 3D but sit in the persistent cell (a city world shows its parent's), outside the grid scan.
	if (cloudFullScanPending) {
		for (const auto* scanned = world; scanned; scanned = scanned->parentWorld) {
			if (scanned->persistentCell)
				scanned->persistentCell->ForEachReference(track);
		}
		cloudFullScanPending = false;
	}
	SetCloudStaticsHidden(true);
}

bool ParticleSim::TrackCloudRef(RE::TESObjectREFR* a_ref)
{
	auto* base = a_ref ? a_ref->GetBaseObject() : nullptr;
	if (!base || !(base->Is(RE::FormType::Static) || base->Is(RE::FormType::MovableStatic)))
		return true;
	auto known = cloudBases.find(base->GetFormID());
	if (known == cloudBases.end()) {
		const auto* model = base->As<RE::TESModel>();
		known = cloudBases.emplace(base->GetFormID(), model ? ClassifyCloudModel(model->GetModel()) : -1).first;
	}
	if (known->second < 0)
		return true;

	const RE::FormID id = a_ref->GetFormID();
	if (a_ref->IsDisabled() || a_ref->IsDeleted()) {
		if (cloudAnchors.erase(id))
			cloudSpritesDirty = true;
		return true;
	}
	auto* root = a_ref->Get3D();
	if (!root)
		return false;
	if (!cloudAnchors.contains(id)) {
		const auto position = a_ref->GetPosition();
		const RE::NiTransform* placed = root->world.translate.GetDistance(position) <= 1.0f ? &root->world : (root->local.translate.GetDistance(position) <= 1.0f ? &root->local : nullptr);
		if (!placed)
			return false;
		CloudAnchor anchor;
		anchor.position = placed->translate;
		anchor.rotate = placed->rotate;
		anchor.scale = placed->scale;
		anchor.model = static_cast<uint32_t>(known->second);
		cloudAnchors.emplace(id, anchor);
		cloudSpritesDirty = true;
	}
	if (!root->GetAppCulled())
		root->SetAppCulled(true);
	return true;
}

void ParticleSim::QueueLoadedRef(RE::FormID a_formID, bool a_cloud)
{
	if (!loaded || !settings.Enabled)
		return;
	std::scoped_lock lock(loadedRefMutex);
	if (a_cloud) {
		if (loadedCloudRefs.size() < kMaxLoadedCloudRefs)
			loadedCloudRefs.push_back(a_formID);
	} else if (loadedRefs.size() < kMaxLoadedRefs)
		loadedRefs.push_back(a_formID);
}

void ParticleSim::HideLoadedRefs(const RE::NiPoint3& a_cameraPosition, bool a_clouds)
{
	{
		std::scoped_lock lock(loadedRefMutex);
		for (const auto id : loadedCloudRefs)
			settlingRefs.emplace_back(id, 0u);
		loadedCloudRefs.clear();
		for (const auto id : loadedRefs) {
			if (settlingRefs.size() < kMaxLoadedRefs)
				settlingRefs.emplace_back(id, 0u);
		}
		loadedRefs.clear();
	}
	std::vector<RE::NiBound> flames;
	std::erase_if(settlingRefs, [&](std::pair<RE::FormID, uint32_t>& a_entry) {
		auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(a_entry.first);
		if (!ref || ++a_entry.second > kMaxSettlingFrames)
			return true;
		if (a_clouds && !TrackCloudRef(ref))
			return false;
		if (!smokeActive || ref->IsDisabled() || ref->IsDeleted() || GetEmberFireRadius(ref->GetBaseObject()) <= 0.0f)
			return true;
		auto* root = ref->Get3D();
		if (!root)
			return false;
		if (smokeHiddenRefs.contains(a_entry.first)) {
			SetFireSmokeHidden(root, true);
			return true;
		}
		const auto origin = ref->GetPosition();
		if (origin.GetDistance(a_cameraPosition) > std::min(kSmokeAcquireReach, smokeAcceptDistance))
			return true;
		flames.clear();
		CollectFlameBounds(root, flames);
		if (std::none_of(flames.begin(), flames.end(), [&](const RE::NiBound& a_flame) { return a_flame.center.GetDistance(origin) <= 512.0f; }))
			return false;
		SetFireSmokeHidden(root, true);
		smokeHiddenRefs.insert(a_entry.first);
		return true;
	});
}

void ParticleSim::SetCloudStaticsHidden(bool a_hidden)
{
	for (const auto& entry : cloudAnchors) {
		auto* ref = RE::TESForm::LookupByID<RE::TESObjectREFR>(entry.first);
		if (auto* root = ref ? ref->Get3D() : nullptr; root && root->GetAppCulled() != a_hidden)
			root->SetAppCulled(a_hidden);
	}
	cloudStaticsHidden = a_hidden;
}

void ParticleSim::BuildCloudSprites()
{
	cloudSprites.clear();
	cloudSpritesDirty = false;
	for (const auto& [id, anchor] : cloudAnchors) {
		const uint32_t index = std::min(anchor.model & 0xFFu, static_cast<uint32_t>(kCloudModels.size() - 1));
		const auto& model = kCloudModels[index];
		const bool distant = model.band < 0;
		uint32_t seed = id * 2654435761u;
		auto random = [&seed]() {
			seed = seed * 1664525u + 1013904223u;
			return static_cast<float>((seed >> 8) & 0xFFFFu) / 65535.0f;
		};

		const float scale = std::max(anchor.scale, 0.01f);
		const float halfHeight = model.height * scale * (distant ? 0.7f : 0.92f);
		const float halfWidth = halfHeight * 1.15f;
		const float length = model.length * scale;
		const uint32_t count = std::clamp(static_cast<uint32_t>(std::ceil(2.0f * length / (halfWidth * 1.2f))), 1u, 12u);
		const float spacing = 2.0f * length / static_cast<float>(count);
		const RE::NiPoint3 along = model.longAxis == 0 ? RE::NiPoint3{ 1.0f, 0.0f, 0.0f } : RE::NiPoint3{ 0.0f, 1.0f, 0.0f };
		const RE::NiPoint3 across = model.longAxis == 0 ? RE::NiPoint3{ 0.0f, 1.0f, 0.0f } : RE::NiPoint3{ 1.0f, 0.0f, 0.0f };
		const RE::NiPoint3 centre = RE::NiPoint3{ model.center[0], model.center[1], model.center[2] } * scale;
		const RE::NiPoint3 worldAlong = anchor.rotate * along;
		const float alongYaw = std::atan2(worldAlong.y, worldAlong.x);
		const uint32_t opacityStep = (anchor.model >> kCloudOpacityShift) & 0x3u;
		const float opacity = opacityStep == 2 ? 0.25f : (opacityStep == 1 ? 0.5f : 1.0f);

		for (uint32_t i = 0; i < count; ++i) {
			const float position = -length + spacing * (static_cast<float>(i) + 0.5f) + (random() - 0.5f) * spacing * 0.3f;
			const RE::NiPoint3 local = centre + along * position + across * ((random() - 0.5f) * model.thickness * scale * 0.8f) + RE::NiPoint3{ 0.0f, 0.0f, (random() - 0.5f) * halfHeight * 0.15f };
			const RE::NiPoint3 world = anchor.position + anchor.rotate * local;
			const auto& band = kCloudBands[model.band >= 0 ? static_cast<size_t>(model.band) : std::min(static_cast<size_t>(random() * 6.0f), kCloudBands.size() - 1)];

			CloudSprite sprite{};
			sprite.Position = { world.x, world.y, world.z };
			sprite.HalfWidth = halfWidth * (0.85f + 0.25f * random());
			sprite.HalfHeight = halfHeight * (0.9f + 0.15f * random());
			sprite.BandTop = band[0];
			sprite.BandHeight = band[1];
			sprite.UWidth = sprite.HalfWidth / sprite.HalfHeight * band[1] * cloudSheetAspect;
			sprite.UStart = random();
			sprite.Opacity = opacity;
			sprite.Seed = random();
			sprite.Softness = halfHeight * 0.3f;
			const float yaw = alongYaw + (random() - 0.5f) * 0.7f;
			sprite.Along = { std::cos(yaw), std::sin(yaw) };
			sprite.HalfDepth = sprite.HalfWidth * (0.6f + 0.25f * random());
			sprite.Shade = 1.0f;
			cloudSprites.push_back(sprite);
		}
	}
}

namespace
{
	/** Walled cities are small worldspaces whose location, or one above it (Dragonsreach's porch), is a city or town. */
	bool IsCityWorld(const RE::TESWorldSpace* a_world)
	{
		if (!a_world || !a_world->flags.any(RE::TESWorldSpace::Flag::kSmallWorld))
			return false;
		const RE::BGSLocation* location = a_world->location;
		for (int depth = 0; location && depth < 8; ++depth, location = location->parentLoc) {
			if (location->HasKeywordString("LocTypeCity") || location->HasKeywordString("LocTypeTown"))
				return true;
		}
		return false;
	}
}

void ParticleSim::UpdateRiverMist(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};

	auto tes = globals::game::tes;
	auto sky = globals::game::sky;
	auto calendar = RE::Calendar::GetSingleton();
	const auto* player = globals::game::player;
	const auto* world = player ? player->GetWorldspace() : nullptr;
	if (world != mistWorld || !tes) {
		mistPatches.clear();
		mistWorld = world;
		mistCity = IsCityWorld(world);
	}
	if (!tes)
		return;

	float morning = 0.0f;
	const float wind = sky ? std::clamp(sky->windSpeed, 0.0f, 1.0f) : 0.0f;
	if (settings.RiverMist > 0.0f && tes && sky && calendar && world && !mistCity && IsWildlifeWorld()) {
		const float hour = calendar->GetHour();
		morning = smoothstep(4.0f, 5.5f, hour) * (1.0f - smoothstep(8.0f, 10.0f, hour));
		morning *= 1.0f - 0.7f * smoothstep(0.3f, 0.8f, wind);
		if (sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy))
			morning *= 0.5f;
	}
	mistMorning += (morning - mistMorning) * std::min(a_deltaTime * 0.2f, 1.0f);
	if (mistMorning < 0.01f && morning <= 0.0f) {
		mistMorning = 0.0f;
		mistPatches.clear();
		return;
	}

	const float reachSq = kMistReach * kMistReach * 1.3f;
	std::erase_if(mistPatches, [&](MistPatch& a_patch) {
		a_patch.age += a_deltaTime;
		auto& sprite = a_patch.sprite;
		sprite.Position.x += a_patch.velocity.x * a_deltaTime;
		sprite.Position.y += a_patch.velocity.y * a_deltaTime;
		const float dx = sprite.Position.x - a_cameraPosition.x, dy = sprite.Position.y - a_cameraPosition.y, dz = sprite.Position.z - a_cameraPosition.z;
		if (a_patch.age >= a_patch.lifetime || dx * dx + dy * dy + dz * dz > reachSq)
			return true;
		a_patch.checkTimer -= a_deltaTime;
		if (a_patch.checkTimer <= 0.0f) {
			a_patch.checkTimer = 1.0f;
			float landZ = 0.0f;
			a_patch.onWater = tes->GetLandHeight(RE::NiPoint3{ sprite.Position.x, sprite.Position.y, a_patch.waterZ }, landZ) && std::isfinite(landZ) && landZ < a_patch.waterZ - 5.0f;
		}
		a_patch.presence += ((a_patch.onWater ? 1.0f : 0.0f) - a_patch.presence) * std::min(a_deltaTime * 0.5f, 1.0f);
		if (!a_patch.onWater && a_patch.presence < 0.01f)
			return true;
		const float life = a_patch.age / a_patch.lifetime;
		sprite.Opacity = a_patch.opacity * a_patch.presence * smoothstep(0.0f, 0.2f, life) * (1.0f - smoothstep(0.6f, 1.0f, life)) * mistMorning * settings.RiverMist;
		return false;
	});

	const uint32_t target = morning > 0.05f && mistTile ? static_cast<uint32_t>(static_cast<float>(kMaxMistPatches) * std::min(settings.RiverMist, 1.0f)) : 0u;
	const auto& mistWind = Wind::Get().direction;
	auto& snowCover = globals::features::snowCover;
	for (uint32_t probe = 0; probe < kMistProbesPerFrame && mistPatches.size() < target; ++probe) {
		const float angle = random() * 6.2831853f;
		const float distance = std::sqrt(kMistNear * kMistNear + (kMistReach * kMistReach - kMistNear * kMistNear) * random());
		RE::NiPoint3 point{ a_cameraPosition.x + std::cos(angle) * distance, a_cameraPosition.y + std::sin(angle) * distance, a_cameraPosition.z };
		float landZ = 0.0f;
		auto cell = tes->GetLandHeight(point, landZ) && std::isfinite(landZ) ? tes->GetCell(RE::NiPoint3{ point.x, point.y, landZ }) : nullptr;
		if (!cell || !cell->IsExteriorCell())
			continue;
		point.z = landZ;
		float waterHeight = 0.0f;
		if (!cell->GetWaterHeight(point, waterHeight) || !std::isfinite(waterHeight) || waterHeight < landZ + 15.0f)
			continue;
		if (snowCover.loaded && snowCover.ice.GetIceHeight(point.x, point.y, waterHeight))
			continue;
		const float rise = waterHeight - a_cameraPosition.z;
		if (distance * distance + rise * rise > kMistReach * kMistReach)
			continue;

		MistPatch patch;
		auto& sprite = patch.sprite;
		sprite.Kind = 1;
		sprite.HalfHeight = 60.0f + 60.0f * random();
		sprite.HalfWidth = 900.0f + 1100.0f * random();
		sprite.Position = { point.x, point.y, waterHeight };
		sprite.Seed = random();
		const float speed = (4.0f + 10.0f * wind) * (0.7f + 0.6f * random());
		patch.velocity = RE::NiPoint3{ mistWind.x, mistWind.y, 0.0f } * speed;
		patch.lifetime = 40.0f + 50.0f * random();
		patch.opacity = 0.6f + 0.4f * random();
		patch.waterZ = waterHeight;
		patch.checkTimer = random();
		mistPatches.push_back(patch);
	}
}

float ParticleSim::FindSmokeCeiling(const RE::NiPoint3& a_from, float a_skipBelow)
{
	auto tes = globals::game::tes;
	if (!tes)
		return std::numeric_limits<float>::max();
	const float scale = RE::bhkWorld::GetWorldScale();
	const float top = a_from.z + kSmokeCeilingReach;
	float from = a_from.z;
	for (uint32_t cast = 0; cast < 3; ++cast) {
		RE::bhkPickData pick{};
		pick.rayInput.from = RE::hkVector4(a_from.x * scale, a_from.y * scale, from * scale, 0.0f);
		pick.rayInput.to = RE::hkVector4(a_from.x * scale, a_from.y * scale, top * scale, 0.0f);
		pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kLOS);
		tes->Pick(pick);
		if (!pick.rayOutput.HasHit())
			return std::numeric_limits<float>::max();
		const float hit = from + (top - from) * std::clamp(pick.rayOutput.hitFraction, 0.0f, 1.0f);
		if (hit - a_from.z >= a_skipBelow)
			return hit;
		from = hit + 5.0f;
		if (from >= top)
			break;
	}
	return std::numeric_limits<float>::max();
}

void ParticleSim::UpdateSmoke(const RE::NiPoint3& a_cameraPosition, float a_deltaTime)
{
	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};

	auto sky = globals::game::sky;
	const auto& ambientWind = Wind::Get();
	const float wind = sky ? ambientWind.speed : 0.0f;
	const RE::NiPoint3 windDirection{ ambientWind.direction.x, ambientWind.direction.y, 0.0f };
	const bool raining = sky && sky->currentWeather && sky->currentWeather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy);

	const float reachSq = kSmokeReach * kSmokeReach * 1.5f;
	std::erase_if(smokePuffs, [&](SmokePuff& a_puff) {
		auto& sprite = a_puff.sprite;
		const bool roofed = a_puff.ceilingZ < std::numeric_limits<float>::max();
		a_puff.age += a_deltaTime;
		const float dx = sprite.Position.x - a_cameraPosition.x, dy = sprite.Position.y - a_cameraPosition.y, dz = sprite.Position.z - a_cameraPosition.z;
		if (a_puff.age >= a_puff.lifetime || a_puff.roofFade <= 0.0f || dx * dx + dy * dy + dz * dz > reachSq)
			return true;
		if (roofed) {
			a_puff.ceilingTimer -= a_deltaTime;
			if (a_puff.ceilingTimer <= 0.0f) {
				a_puff.ceilingTimer = kSmokeCeilingRecheck;
				auto ceilingAbove = [&](float a_z) {
					return FindSmokeCeiling(RE::NiPoint3{ sprite.Position.x, sprite.Position.y, a_z }, std::max(a_puff.baseZ + kSmokeCastRise + kSmokeHoodGap - a_z, 0.0f));
				};
				a_puff.ceilingZ = ceilingAbove(sprite.Position.z);
				// Nothing overhead means the puff passed the roof's edge, or drifted through a slope that is now just below it.
				if (a_puff.ceilingZ == std::numeric_limits<float>::max())
					a_puff.ceilingZ = ceilingAbove(sprite.Position.z - kSmokeRoofProbe);
			}
		}
		// Each new hit moves the roof the puff sees gradually, so a beam or a sloping roof never changes the smoke within one frame. Beyond 1.5 radii the roof has no effect yet, so a much lower one starts from there.
		if (a_puff.ceilingZ < sprite.RoofZ)
			sprite.RoofZ = std::min(sprite.RoofZ, std::max(a_puff.ceilingZ, sprite.Position.z + a_puff.radius * 1.5f));
		sprite.RoofZ += std::clamp(std::min(a_puff.ceilingZ, kSmokeOpenSky) - sprite.RoofZ, -kSmokeRoofShift * a_deltaTime, kSmokeRoofShift * a_deltaTime);
		const float room = std::max(sprite.RoofZ - sprite.Position.z, 0.0f);
		const float contact = 1.0f - smoothstep(0.1f, 1.3f, room / a_puff.radius);
		// Smoke that reached the roof stays thin, so it cannot thicken again past the roof's edge.
		a_puff.roofFade = std::max(std::min(a_puff.roofFade, 1.0f - contact), a_puff.roofFade - (room > 0.0f ? kSmokeRoofFadePerSecond : kSmokeThroughRoofFadePerSecond) * a_deltaTime);
		const float height = sprite.Position.z - a_puff.baseZ;
		const RE::NiPoint3 carried = windDirection * ((20.0f + 160.0f * wind) * smoothstep(-50.0f, 500.0f, height));
		RE::NiPoint3 target = carried;
		if (contact > 0.0f) {
			float ox = sprite.Position.x - a_puff.originX, oy = sprite.Position.y - a_puff.originY;
			const float outward = std::sqrt(ox * ox + oy * oy);
			if (outward > 1.0f) {
				ox /= outward;
				oy /= outward;
			} else {
				ox = sprite.Along.x;
				oy = sprite.Along.y;
			}
			target.x += ox * 35.0f * contact;
			target.y += oy * 35.0f * contact;
		}
		const float blend = std::min(a_deltaTime * std::lerp(0.6f, 1.5f, contact), 1.0f);
		a_puff.velocity.x += (target.x - a_puff.velocity.x) * blend;
		a_puff.velocity.y += (target.y - a_puff.velocity.y) * blend;
		// The rise slows with the room left, so the puff eases towards the roof and is never moved down.
		a_puff.velocity.z = std::min(std::max(a_puff.velocity.z * (1.0f - std::min(a_deltaTime * 0.15f, 1.0f)), 10.0f), room * 1.2f);
		sprite.Position.x += a_puff.velocity.x * a_deltaTime;
		sprite.Position.y += a_puff.velocity.y * a_deltaTime;
		sprite.Position.z += a_puff.velocity.z * a_deltaTime;
		// A plume widens in proportion to the distance it rises; wind mostly carries it along.
		const float carriedSpeed = std::hypot(a_puff.velocity.x, a_puff.velocity.y);
		const float travelled = (a_puff.velocity.z + carriedSpeed * std::lerp(kSmokeDriftSpread, 1.0f, contact)) * a_deltaTime;
		const float roomRadius = std::clamp((sprite.RoofZ - a_puff.baseZ) * 0.8f, 15.0f, kSmokeMaxRadius);
		if (a_puff.radius < roomRadius)
			a_puff.radius = std::min(a_puff.radius + a_puff.entrainment * travelled, roomRadius);
		const float radius = a_puff.radius;
		sprite.HalfWidth = radius;
		sprite.HalfHeight = radius;
		sprite.HalfDepth = radius;
		sprite.Softness = radius * 0.4f;
		const float life = a_puff.age / a_puff.lifetime;
		// Overlap along the column grows with the radius, so anything slower than 1/radius would thicken the smoke as it rises; 5/3 is the plume dilution law.
		const float thinning = std::pow(a_puff.startRadius / std::max(radius, a_puff.startRadius), 5.0f / 3.0f);
		// An optical depth: the pixel shader turns it into coverage. The offset lets a puff thin out completely before it stops being drawn.
		sprite.Opacity = std::max(a_puff.opacity * thinning * smoothstep(0.0f, 1.0f, a_puff.age) * (1.0f - smoothstep(0.4f, 1.0f, life)) * a_puff.roofFade * settings.FireSmoke - kSmokeVanishDepth, 0.0f);
		return false;
	});

	if (smokeSources.empty() || a_deltaTime <= 0.0f) {
		smokeBudget = 0.0f;
		return;
	}
	auto sizeOf = [](const RE::NiPoint4& a_source) { return std::clamp(a_source.w / 30.0f, 0.2f, 1.5f); };
	smokeBudget = std::min(smokeBudget + kSmokePuffsPerSecond * static_cast<float>(smokeSources.size()) * (raining ? 1.4f : 1.0f) * a_deltaTime, 8.0f);
	while (smokeBudget >= 1.0f && smokePuffs.size() < kMaxSmokePuffs) {
		smokeBudget -= 1.0f;
		// Fires take turns, so each column gets evenly spaced puffs.
		const auto& source = smokeSources[smokeNextSource++ % smokeSources.size()];
		const float size = sizeOf(source);
		SmokePuff puff;
		auto& sprite = puff.sprite;
		puff.radius = std::clamp(source.w * 0.8f, 6.0f, 96.0f);
		puff.startRadius = puff.radius;
		puff.entrainment = 0.16f + 0.08f * random();
		puff.lifetime = (6.0f + 9.0f * std::min(size, 1.0f)) * (0.8f + 0.4f * random());
		puff.opacity = (1.3f + 0.6f * random()) * std::min(0.5f + size, 1.0f);
		puff.baseZ = source.z;
		puff.velocity = { (random() - 0.5f) * 12.0f, (random() - 0.5f) * 12.0f, (40.0f + 30.0f * random()) * (0.6f + 0.4f * size) };
		sprite.Position = { source.x + (random() - 0.5f) * source.w * 0.6f, source.y + (random() - 0.5f) * source.w * 0.6f, source.z + source.w * 2.0f + 10.0f };
		sprite.Kind = 2;
		puff.originX = source.x;
		puff.originY = source.y;
		puff.ceilingZ = FindSmokeCeiling(RE::NiPoint3{ sprite.Position.x, sprite.Position.y, source.z + kSmokeCastRise }, kSmokeHoodGap);
		puff.ceilingTimer = kSmokeCeilingRecheck * random();
		sprite.RoofZ = std::min(puff.ceilingZ, kSmokeOpenSky);
		if (puff.ceilingZ < std::numeric_limits<float>::max())
			sprite.Position.z = std::min(sprite.Position.z, std::max(puff.ceilingZ - puff.radius * 0.85f, source.z));
		sprite.HalfWidth = sprite.HalfHeight = sprite.HalfDepth = puff.radius;
		sprite.Seed = random();
		sprite.Softness = puff.radius * 0.4f;
		sprite.Shade = 0.42f + 0.14f * random();
		const float yaw = random() * 6.2831853f;
		sprite.Along = { std::cos(yaw), std::sin(yaw) };
		smokePuffs.push_back(puff);
	}
}

uint32_t ParticleSim::UploadSmokeOccluders(ID3D11DeviceContext* a_context)
{
	smokeOccluders.clear();
	if (!smokeOccluderBuffer)
		return 0;
	for (const auto& puff : smokePuffs) {
		if (puff.sprite.Opacity > kSmokeMinOpacity)
			smokeOccluders.push_back({ puff.sprite.Position, puff.sprite.HalfHeight, puff.sprite.Opacity, puff.sprite.RoofZ });
	}
	const uint32_t count = static_cast<uint32_t>(smokeOccluders.size());
	if (count == 0)
		return 0;
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(a_context->Map(smokeOccluderBuffer->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return 0;
	memcpy_s(mapped.pData, sizeof(SmokeOccluder) * kMaxSmokePuffs, smokeOccluders.data(), sizeof(SmokeOccluder) * count);
	a_context->Unmap(smokeOccluderBuffer->resource.get(), 0);
	return count;
}

void ParticleSim::RenderClouds(const RE::NiPoint3& a_cameraPosition)
{
	const bool mountains = settings.MountainClouds && settings.CloudOpacity > 0.0f;
	if (mountains && cloudSpritesDirty)
		BuildCloudSprites();
	if (!cloudBuffer || ((!mountains || cloudSprites.empty()) && mistPatches.empty() && smokePuffs.empty()))
		return;

	const float reach = settings.CloudDistance;
	cloudOrder.clear();
	auto distanceTo = [&a_cameraPosition](const CloudSprite& a_sprite) {
		const float dx = a_sprite.Position.x - a_cameraPosition.x, dy = a_sprite.Position.y - a_cameraPosition.y, dz = a_sprite.Position.z - a_cameraPosition.z;
		return dx * dx + dy * dy + dz * dz;
	};
	for (uint32_t i = 0; mountains && i < static_cast<uint32_t>(cloudSprites.size()); ++i) {
		const float distanceSq = distanceTo(cloudSprites[i]);
		const float limit = reach + cloudSprites[i].HalfWidth;
		if (distanceSq < limit * limit)
			cloudOrder.emplace_back(distanceSq, i);
	}
	const auto* waterSystem = RE::TESWaterSystem::GetSingleton();
	const bool underwater = waterSystem && waterSystem->playerUnderwater;
	for (uint32_t i = 0; !underwater && i < static_cast<uint32_t>(mistPatches.size()); ++i) {
		const float distanceSq = distanceTo(mistPatches[i].sprite);
		if (mistPatches[i].sprite.Opacity > 0.002f && distanceSq < kMistReach * kMistReach)
			cloudOrder.emplace_back(distanceSq, i | kMistIndexFlag);
	}
	for (uint32_t i = 0; i < static_cast<uint32_t>(smokePuffs.size()); ++i) {
		const float distanceSq = distanceTo(smokePuffs[i].sprite);
		if (smokePuffs[i].sprite.Opacity > kSmokeMinOpacity && distanceSq < kSmokeReach * kSmokeReach)
			cloudOrder.emplace_back(distanceSq, i | kSmokeIndexFlag);
	}
	if (cloudOrder.empty())
		return;
	std::sort(cloudOrder.begin(), cloudOrder.end(), [](const auto& a_left, const auto& a_right) { return a_left.first > a_right.first; });
	if (cloudOrder.size() > kMaxCloudSprites)
		cloudOrder.erase(cloudOrder.begin(), cloudOrder.end() - kMaxCloudSprites);

	cloudUpload.clear();
	uint32_t smokeRows = 0;
	for (const auto& [distanceSq, i] : cloudOrder) {
		const bool mist = (i & kMistIndexFlag) != 0;
		const bool smoke = (i & kSmokeIndexFlag) != 0;
		auto sprite = mist ? mistPatches[i & ~kMistIndexFlag].sprite : (smoke ? smokePuffs[i & ~kSmokeIndexFlag].sprite : cloudSprites[i]);
		const float spriteReach = mist ? kMistReach : (smoke ? kSmokeReach : reach);
		const float edge = std::clamp((std::sqrt(distanceSq) - spriteReach * 0.75f) / (spriteReach * 0.25f), 0.0f, 1.0f);
		sprite.Opacity *= (mist || smoke ? 1.0f : settings.CloudOpacity) * (1.0f - edge * edge * (3.0f - 2.0f * edge));
		if (sprite.Opacity <= (smoke ? kSmokeMinOpacity : 0.002f))
			continue;
		if (smoke)
			sprite.LightRow = smokeRows++;
		cloudUpload.push_back(sprite);
	}
	const uint32_t count = static_cast<uint32_t>(cloudUpload.size());
	debug.cloudSprites = count;
	if (count == 0)
		return;

	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer)
		return;
	auto& runtimeData = renderer->GetRuntimeData();
	auto mainTarget = runtimeData.renderTargets[globals::deferred->forwardRenderTargets[0]];
	auto shadowMask = runtimeData.renderTargets[RE::RENDER_TARGET::kSHADOW_MASK];
	auto sceneDepth = Util::GetCurrentSceneDepthSRV(false);
	if (!mainTarget.RTV || !sceneDepth)
		return;

	PipelineBackup backup;
	backup.Save(context);
	auto profiler = globals::profiler;
	profiler->BeginPass("ParticleSim::Clouds");

	D3D11_MAPPED_SUBRESOURCE mapped{};
	DX::ThrowIfFailed(context->Map(cloudBuffer->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
	memcpy_s(mapped.pData, sizeof(CloudSprite) * kMaxCloudSprites, cloudUpload.data(), sizeof(CloudSprite) * count);
	context->Unmap(cloudBuffer->resource.get(), 0);

	D3D11_TEXTURE2D_DESC textureDesc{};
	REX::W32::AsReal(mainTarget.texture)->GetDesc(&textureDesc);
	const float2 resolution = Util::ConvertToDynamic(float2{ static_cast<float>(textureDesc.Width), static_cast<float>(textureDesc.Height) });
	auto frameData = BuildFrameData(0.0f, 0);
	frameData.RenderHeight = resolution.y;
	frameConstants->Update(frameData);

	const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, resolution.x, resolution.y, 0.0f, 1.0f };
	context->RSSetViewports(1, &viewport);
	context->OMSetDepthStencilState(depthStencilState.get(), 0);
	context->RSSetState(rasterizerState.get());
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

	ID3D11Buffer* frameBuffer = frameConstants->CB();
	ID3D11Buffer* perFrame = *globals::game::perFrame.get();
	ID3D11Buffer* sharedBuffers[2] = { globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	ID3D11ShaderResourceView* spriteSRV = cloudBuffer->srv.get();
	context->VSSetConstantBuffers(0, 1, &frameBuffer);
	context->VSSetConstantBuffers(12, 1, &perFrame);
	context->VSSetShaderResources(0, 1, &spriteSRV);
	context->VSSetShader(cloudVS.get(), nullptr, 0);

	ID3D11ShaderResourceView* pixelResources[kPSResourceSlots] = { sceneDepth, REX::W32::AsReal(shadowMask.SRV), cloudSheet.get(), mistTile.get(), nullptr, globals::state->GetBlueNoiseSRV() };
	ID3D11SamplerState* pixelSamplers[kPSSamplerSlots] = { linearSampler.get(), cloudSampler.get(), mistSampler.get() };
	context->PSSetConstantBuffers(0, 1, &frameBuffer);
	context->PSSetConstantBuffers(5, 2, sharedBuffers);
	context->PSSetConstantBuffers(12, 1, &perFrame);
	context->PSSetShaderResources(0, kPSResourceSlots, pixelResources);
	context->PSSetSamplers(0, kPSSamplerSlots, pixelSamplers);
	context->PSSetShader(cloudPS.get(), nullptr, 0);

	if (smokeRows > 0) {
		frameData.FrameFlags |= kFrameFlagSmokeLightPass;
		frameConstants->Update(frameData);
		const D3D11_VIEWPORT lightViewport{ 0.0f, 0.0f, static_cast<float>(kSmokeLightTexels), static_cast<float>(kMaxSmokePuffs), 0.0f, 1.0f };
		context->RSSetViewports(1, &lightViewport);
		ID3D11RenderTargetView* lightTarget = smokeLight->rtv.get();
		context->OMSetRenderTargets(1, &lightTarget, nullptr);
		context->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
		context->PSSetShader(smokeLightPS.get(), nullptr, 0);
		context->DrawInstanced(4, count * 3, 0, 0);
		context->PSSetShader(cloudPS.get(), nullptr, 0);

		frameData.FrameFlags &= ~kFrameFlagSmokeLightPass;
		frameConstants->Update(frameData);
		context->RSSetViewports(1, &viewport);
		context->OMSetRenderTargets(0, nullptr, nullptr);
		ID3D11ShaderResourceView* lightView = smokeLight->srv.get();
		context->VSSetShaderResources(1, 1, &lightView);
	}

	if (wboitFrame) {
		frameData.FrameFlags |= kFrameFlagFrontPass;
		frameConstants->Update(frameData);
		ID3D11RenderTargetView* frontTarget = wboitFront->rtv.get();
		context->OMSetRenderTargets(1, &frontTarget, nullptr);
		context->OMSetBlendState(frontBlendState.get(), nullptr, 0xFFFFFFFF);
		context->DrawInstanced(4, count * 3, 0, 0);

		frameData.FrameFlags &= ~kFrameFlagFrontPass;
		frameConstants->Update(frameData);
		ID3D11ShaderResourceView* frontView = wboitFront->srv.get();
		BindParticleTargets(context, REX::W32::AsReal(mainTarget.RTV));
		context->PSSetShaderResources(4, 1, &frontView);
	} else {
		BindParticleTargets(context, REX::W32::AsReal(mainTarget.RTV));
	}

	context->DrawInstanced(4, count * 3, 0, 0);

	profiler->EndPass();
	backup.Restore(context);
}

void ParticleSim::BuildBirdEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime, float a_activity, float a_cameraYaw)
{
	auto tes = globals::game::tes;
	const bool testing = leafOverride == static_cast<uint32_t>(LeafKind::Bird);
	const float activity = testing ? 1.0f : a_activity;
	if (activity <= 0.0f || !tes) {
		birdBudget = 0.0f;
		return;
	}
	birdBudget = std::min(birdBudget + kBirdFlocksPerSecond * (testing ? kBirdTestRate : settings.BirdIntensity) * activity * a_deltaTime, 1.0f);
	if (birdBudget < 1.0f || frameEvents.size() >= kMaxEventsPerFrame)
		return;
	birdBudget -= 1.0f;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	const bool circling = random() < 0.4f;
	const float angle = random() < 0.7f ? a_cameraYaw + (random() * 2.0f - 1.0f) : random() * 6.2831853f;
	const float distance = circling ? 1800.0f + 2400.0f * random() : 3500.0f + 2500.0f * random();
	const RE::NiPoint3 toward{ std::cos(angle), std::sin(angle), 0.0f };
	RE::NiPoint3 point = a_cameraPosition + toward * distance;
	float landZ = a_cameraPosition.z;
	if (!tes->GetLandHeight(point, landZ) || !std::isfinite(landZ))
		landZ = a_cameraPosition.z;
	point.z = std::max(landZ, a_cameraPosition.z) + 900.0f + 1500.0f * random();

	float heading = random() * 6.2831853f;
	if (!circling) {
		const float side = random() < 0.5f ? -1.0f : 1.0f;
		const float lateral = (1500.0f + 2500.0f * random()) * side;
		const RE::NiPoint3 pass{ a_cameraPosition.x - toward.y * lateral, a_cameraPosition.y + toward.x * lateral, 0.0f };
		heading = std::atan2(pass.y - point.y, pass.x - point.x);
	}
	const uint32_t count = circling ? 4 + static_cast<uint32_t>(random() * 8.0f) : 7 + static_cast<uint32_t>(random() * 16.0f);

	eventSeed = eventSeed * 1664525u + 1013904223u;
	SpawnEvent birdEvent{};
	birdEvent.Position = { point.x, point.y, point.z };
	birdEvent.Surface = static_cast<uint>(Surface::Hard);
	birdEvent.Forward = { std::cos(heading), std::sin(heading) };
	birdEvent.Strength = 1.0f;
	birdEvent.Scale = 1.0f;
	birdEvent.Seed = eventSeed;
	birdEvent.SlotCount = 0;
	birdEvent.Clearance = circling ? 1.0f : 0.0f;
	birdEvent.LeafSlot = ReserveLeafSlots(count);
	birdEvent.LeafCount = count;
	birdEvent.LeafKind = static_cast<uint32_t>(LeafKind::Bird);
	birdEvent.WaterZ = kNoWater;
	birdEvent.LandSlope = { 0.0f, 0.0f };
	birdEvent.LeafEventFlags = kLeafEventAmbient | kLeafEventLandSlope;
	frameEvents.push_back(birdEvent);
	lastLeafTime = simulationTime;
	debug.birdFlocks++;
}

void ParticleSim::BuildMothEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime, float a_activity, float a_windStrength)
{
	debug.mothLights = 0;
	auto* shadowSceneNode = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
	if (a_activity <= 0.0f || !shadowSceneNode) {
		mothBudget = 0.0f;
		mothLightTracks.clear();
		return;
	}

	mothLights.clear();
	const float reach = std::min(std::max(settings.AmbientDistance, 200.0f), kMothFar);
	auto consider = [&](RE::BSLight* a_light) {
		auto* niLight = a_light ? a_light->light.get() : nullptr;
		if (!niLight || niLight->GetFlags().any(RE::NiAVObject::Flag::kHidden))
			return;
		const auto& runtime = niLight->GetLightRuntimeData();
		const float radius = runtime.radius.x;
		const float brightness = (runtime.diffuse.red + runtime.diffuse.green + runtime.diffuse.blue) * runtime.fade;
		if (radius < kMothMinRadius || radius > kMothMaxRadius || brightness < 0.3f)
			return;
		const auto& position = niLight->world.translate;
		if (position.GetDistance(a_cameraPosition) > reach)
			return;
		// Only lights that stay put attract moths: not a torch or lantern someone carries, nor a light a script moves around.
		const auto* owner = niLight->GetUserData();
		if (owner && owner->IsActor())
			return;
		auto& track = mothLightTracks.try_emplace(niLight, MothLightTrack{ position, simulationTime, simulationTime }).first->second;
		if (track.anchor.GetDistance(position) > kMothLightDrift) {
			track.anchor = position;
			track.since = simulationTime;
		}
		track.seen = simulationTime;
		if (simulationTime - track.since < kMothLightSettle || mothLights.size() >= kMaxMothLights)
			return;
		mothLights.push_back(position);
	};
	auto& runtimeData = shadowSceneNode->GetRuntimeData();
	for (auto& entry : runtimeData.activeLights)
		consider(entry.get());
	for (auto& entry : runtimeData.activeShadowLights)
		consider(entry.get());
	std::erase_if(mothLightTracks, [this](const auto& a_entry) { return simulationTime - a_entry.second.seen > kMothLightForget; });
	debug.mothLights = static_cast<uint32_t>(mothLights.size());
	if (mothLights.empty()) {
		mothBudget = 0.0f;
		return;
	}

	mothBudget = std::min(mothBudget + kMothProbesPerSecond * settings.MothIntensity * a_activity * std::min(static_cast<float>(mothLights.size()) / 4.0f, 1.0f) * a_deltaTime, 2.0f);
	if (mothBudget < 1.0f || frameEvents.size() >= kMaxEventsPerFrame)
		return;
	mothBudget -= 1.0f;

	auto random = [this]() {
		eventSeed = eventSeed * 1664525u + 1013904223u;
		return static_cast<float>((eventSeed >> 8) & 0xFFFFu) / 65535.0f;
	};
	const auto& light = mothLights[std::min(static_cast<size_t>(random() * static_cast<float>(mothLights.size())), mothLights.size() - 1)];
	const uint32_t count = random() < 0.35f ? 2u : 1u;

	eventSeed = eventSeed * 1664525u + 1013904223u;
	SpawnEvent mothEvent{};
	mothEvent.Position = { light.x, light.y, light.z };
	mothEvent.Surface = static_cast<uint>(Surface::Hard);
	mothEvent.Forward = { 1.0f, 0.0f };
	mothEvent.Strength = a_windStrength;
	mothEvent.Scale = 1.0f;
	mothEvent.Seed = eventSeed;
	mothEvent.SlotCount = 0;
	mothEvent.Clearance = 0.0f;
	mothEvent.LeafSlot = ReserveLeafSlots(count);
	mothEvent.LeafCount = count;
	mothEvent.LeafKind = static_cast<uint32_t>(LeafKind::Moth);
	mothEvent.WaterZ = kNoWater;
	mothEvent.LandSlope = { 0.0f, 0.0f };
	mothEvent.LeafEventFlags = kLeafEventAmbient | kLeafEventLandSlope;
	frameEvents.push_back(mothEvent);
	lastLeafTime = simulationTime;
	debug.wingedThisSecond += count;
}

void ParticleSim::BuildEvents(const RE::NiPoint3& a_cameraPosition)
{
	frameEvents.clear();

	std::vector<PendingFootstep> pending;
	{
		std::scoped_lock lock(pendingMutex);
		pending.swap(pendingFootsteps);
	}

	if (testBurstQueued) {
		testBurstQueued = false;
		if (auto player = globals::game::player) {
			const auto handle = player->GetHandle();
			pending.push_back({ handle, kTagLeft });
			pending.push_back({ handle, kTagRight | kTagLand });
		}
	}

	for (const auto& footstep : pending) {
		if (frameEvents.size() >= kMaxEventsPerFrame)
			break;
		SpawnEvent footstepEvent{};
		if (BuildEvent(footstep, a_cameraPosition, footstepEvent))
			frameEvents.push_back(footstepEvent);
	}

	debug.eventsThisSecond += static_cast<uint32_t>(frameEvents.size());
}

ParticleSim::FrameData ParticleSim::BuildFrameData(float a_deltaTime, uint32_t a_eventCount) const
{
	FrameData data{};
	if (wboitFrame)
		data.FrameFlags |= kFrameFlagWBOIT;

	auto& wetnessEffects = globals::features::wetnessEffects;
	if (settings.UseWetnessEffects && wetnessEffects.loaded && wetnessEffects.settings.EnableWetnessEffects)
		data.FrameFlags |= kFrameFlagWetness;

	auto& snowCover = globals::features::snowCover;
	if (settings.UseSnowCover && snowCover.loaded && snowCover.wsettings.EnableSnowCover && snowCover.views[6])
		data.FrameFlags |= kFrameFlagSnowCover;

	if (Util::IsInterior())
		data.FrameFlags |= kFrameFlagInterior;

	if (auto smState = globals::game::smState) {
		if (auto sceneNode = smState->shadowSceneNode[0]) {
			if (auto& fog = sceneNode->GetRuntimeData().fogProperty) {
				const float range = fog->farDistance - fog->nearDistance;
				if (range > 1.0f && std::isfinite(range)) {
					data.FogParams = { fog->nearDistance / range, 1.0f / range, std::max(fog->power, 0.0f), std::clamp(fog->clamp, 0.0f, 1.0f) };
					data.FogNearColor = ToFloat4(fog->nearColor);
					data.FogFarColor = ToFloat4(fog->farColor);
					auto sky = globals::game::sky;
					const bool colorsMissing = data.FogNearColor.x + data.FogNearColor.y + data.FogNearColor.z + data.FogFarColor.x + data.FogFarColor.y + data.FogFarColor.z <= 0.0f;
					if (colorsMissing && sky) {
						data.FogNearColor = ToFloat4(sky->skyColor[RE::TESWeather::ColorTypes::kFogNear]);
						data.FogFarColor = ToFloat4(sky->skyColor[RE::TESWeather::ColorTypes::kFogFar]);
					}
					data.FrameFlags |= kFrameFlagFog;
				}
			}
		}
	}

	data.DeltaTime = a_deltaTime;
	data.Gravity = kGravity;
	data.EventCount = a_eventCount;
	data.MaxParticles = kMaxParticles;
	data.DustIntensity = settings.DustIntensity;
	data.SnowIntensity = settings.SnowIntensity;
	data.SplashIntensity = settings.SplashIntensity;
	data.WadeIntensity = settings.WadeIntensity;
	data.SizeScale = settings.ParticleSize;
	data.LifetimeScale = settings.Lifetime;
	data.Opacity = settings.Opacity;
	data.SoftDistance = kSoftDistance;
	data.Time = simulationTime;

	data.LeafBase = kMaxParticles;
	data.LeafMax = kMaxLeaves;
	data.LeafGroundTime = settings.LeafGroundTime;
	data.LeafSizeScale = settings.LeafSize;
	if (settings.LeavesInWind) {
		const float windStrength = globals::game::sky ? std::clamp(globals::game::sky->windSpeed, 0.0f, 1.0f) : 0.0f;
		const float gust = std::max(0.3f, 0.8f + 0.3f * std::sin(simulationTime * 0.63f) + 0.15f * std::sin(simulationTime * 1.7f + 2.1f));
		data.LeafWind = (100.0f + 300.0f * windStrength) * gust / 60.0f;
	}
	data.LeafFlags = (settings.LeavesReact ? kLeafFlagReact : 0u) | (highlightDebris ? kLeafFlagHighlight : 0u);
	data.MoverCount = static_cast<uint>(std::min<size_t>(movers.size(), kMaxMovers));
	for (uint i = 0; i < data.MoverCount; ++i) {
		const auto& mover = movers[i];
		data.Movers[i * 2] = { mover.position.x, mover.position.y, mover.position.z, mover.radius };
		data.Movers[i * 2 + 1] = { mover.velocity.x, mover.velocity.y, mover.velocity.z, mover.height };
	}
	data.FireflyParams = { settings.FireflyBrightness, settings.EmberBrightness, 0.0f, 0.0f };

	if (settings.ForceIntensity > 0.0f && !forces.empty()) {
		std::array<const ForceField*, kMaxForceSources> nearest{};
		uint32_t candidates = 0;
		for (const auto& field : forces) {
			if (candidates < kMaxForceSources)
				nearest[candidates++] = &field;
		}
		std::sort(nearest.begin(), nearest.begin() + candidates, [this](const ForceField* a_left, const ForceField* a_right) {
			return lastCameraPosition.GetSquaredDistance(a_left->position) < lastCameraPosition.GetSquaredDistance(a_right->position);
		});
		const uint32_t count = std::min(candidates, kMaxForces);
		for (uint32_t i = 0; i < count; ++i) {
			const auto& field = *nearest[i];
			const float remaining = 1.0f - std::clamp(field.age / std::max(field.lifetime, 1e-3f), 0.0f, 1.0f);
			data.Forces[i * 2] = { field.position.x, field.position.y, field.position.z, field.radius };
			data.Forces[i * 2 + 1] = { field.direction.x, field.direction.y, field.direction.z, field.strength * settings.ForceIntensity * remaining * remaining };
		}
		data.ForceParams.x = static_cast<float>(count);
	}

	if (globals::game::sky && !(data.FrameFlags & kFrameFlagInterior)) {
		const auto& ambientWind = Wind::Get();
		data.Wind = { ambientWind.direction.x * ambientWind.speed * 60.0f, ambientWind.direction.y * ambientWind.speed * 60.0f };
	}

	return data;
}

void ParticleSim::Render(RE::BSShaderAccumulator* a_accumulator)
{
	if (!loaded || !a_accumulator)
		return;

	if (!settings.Enabled) {
		{
			std::scoped_lock hitLock(hitMutex);
			pendingHits.clear();
		}
		forces.clear();
		std::scoped_lock lock(pendingMutex);
		pendingFootsteps.clear();
		// Frozen particles would otherwise reappear at their old positions when the feature is switched back on.
		clearRequested = true;
		StopWaterDye();
		hasLastCamera = false;
		if (cloudStaticsHidden)
			SetCloudStaticsHidden(false);
		smokeActive = false;
		smokePuffs.clear();
		if (!smokeHiddenRefs.empty())
			UnhideAllFireSmoke();
		settlingRefs.clear();
		{
			std::scoped_lock loadedLock(loadedRefMutex);
			loadedRefs.clear();
			loadedCloudRefs.clear();
		}
		wboitAccumulation.reset();
		wboitRevealage.reset();
		wboitFront.reset();
		return;
	}

	auto state = globals::state;
	if (!state || !state->inWorld || !globals::shaderCache->IsEnabled())
		return;
	if (state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections))
		return;

	auto smState = globals::game::smState;
	if (a_accumulator->GetRuntimeFlags().firstPerson || !smState || a_accumulator->GetRuntimeData().activeShadowSceneNode != smState->shadowSceneNode[0])
		return;

	if (lastRenderedFrame == state->frameCount)
		return;
	lastRenderedFrame = state->frameCount;

	if (!particleBuffer || !eventBuffer || !frameConstants)
		return;

	UpdateShaders();
	wboitFrame = PrepareWBOIT();
	wboitDrawn = false;
	if (wboitFrame) {
		const FLOAT noFront[4] = { kNoFrontDepth, kNoFrontDepth, kNoFrontDepth, kNoFrontDepth };
		globals::d3d::context->ClearRenderTargetView(wboitFront->rtv.get(), noFront);
	}

	const bool paused = globals::game::ui && globals::game::ui->GameIsPaused();
	const float deltaTime = paused ? 0.0f : std::clamp(RE::GetSecondsSinceLastFrame(), 0.0f, kMaxDeltaTime);
	simulationTime += deltaTime;
	diagnosticTimer += deltaTime;

	debug.secondTimer += deltaTime;
	if (debug.secondTimer >= 1.0f) {
		debug.eventsLastSecond = debug.eventsThisSecond;
		debug.eventsThisSecond = 0;
		debug.wadesLastSecond = debug.wadesThisSecond;
		debug.wadesThisSecond = 0;
		debug.leavesLastSecond = debug.leavesThisSecond;
		debug.leavesThisSecond = 0;
		debug.ambientLastSecond = debug.ambientThisSecond;
		debug.ambientThisSecond = 0;
		debug.ambientProbesLastSecond = debug.ambientProbesThisSecond;
		debug.ambientProbesThisSecond = 0;
		debug.ambientMissesLastSecond = debug.ambientMissesThisSecond;
		debug.ambientMissesThisSecond = 0;
		debug.ambientBareLastSecond = debug.ambientBareThisSecond;
		debug.ambientBareThisSecond = 0;
		debug.firefliesLastSecond = debug.firefliesThisSecond;
		debug.firefliesThisSecond = 0;
		debug.hitsLastSecond = debug.hitsThisSecond;
		debug.hitsThisSecond = 0;
		debug.exactHitsLastSecond = debug.exactHitsThisSecond;
		debug.exactHitsThisSecond = 0;
		debug.woundsInWaterLastSecond = debug.woundsInWaterThisSecond;
		debug.woundsInWaterThisSecond = 0;
		debug.pollenLastSecond = debug.pollenThisSecond;
		debug.pollenThisSecond = 0;
		debug.gnatsLastSecond = debug.gnatsThisSecond;
		debug.gnatsThisSecond = 0;
		debug.wingedLastSecond = debug.wingedThisSecond;
		debug.wingedThisSecond = 0;
		debug.driftLastSecond = debug.driftThisSecond;
		debug.driftThisSecond = 0;
		debug.secondTimer = 0.0f;
	}

	const RE::NiPoint3 cameraPosition = Util::GetEyePosition();
	bool clear = clearRequested;
	if (hasLastCamera && cameraPosition.GetDistance(lastCameraPosition) > kTeleportDistance)
		clear = true;
	lastCameraPosition = cameraPosition;
	hasLastCamera = true;

	debug.cloudSprites = 0;
	const bool cloudShaders = cloudSheet && (settings.MountainClouds || settings.RiverMist > 0.0f || settings.FireSmoke > 0.0f) && cloudVS && cloudPS;
	const bool cloudsWanted = cloudShaders && settings.MountainClouds;
	smokeActive = cloudShaders && smokeLightPS && mistTile && settings.FireSmoke > 0.0f && !Util::IsInterior();
	if (clear || !cloudShaders || Util::IsInterior())
		mistPatches.clear();
	if (clear || !smokeActive)
		smokePuffs.clear();
	if (!smokeActive && !smokeHiddenRefs.empty())
		UnhideAllFireSmoke();
	if (const auto* world = globals::game::player ? globals::game::player->GetWorldspace() : nullptr; world && world != cloudWorld) {
		cloudAnchors.clear();
		cloudWorld = world;
		cloudSpritesDirty = true;
		cloudFullScanPending = true;
	}
	HideLoadedRefs(cameraPosition, cloudsWanted && !Util::IsInterior());
	if (cloudShaders && !Util::IsInterior()) {
		if (cloudsWanted) {
			cloudScanTimer += RE::GetSecondsSinceLastFrame();
			if (cloudScanTimer >= kCloudScanInterval || cloudFullScanPending) {
				cloudScanTimer = 0.0f;
				ScanClouds();
			}
		}
		UpdateRiverMist(cameraPosition, deltaTime);
		if (smokeActive)
			UpdateSmoke(cameraPosition, deltaTime);
		if (!globals::game::ui || !globals::game::ui->IsMenuOpen(RE::MapMenu::MENU_NAME))
			RenderClouds(cameraPosition);
	}
	if (!cloudsWanted && cloudStaticsHidden) {
		SetCloudStaticsHidden(false);
		cloudFullScanPending = true;
	}
	debug.cloudAnchors = static_cast<uint32_t>(cloudAnchors.size());
	debug.mistPatches = static_cast<uint32_t>(mistPatches.size());
	debug.smokePuffs = static_cast<uint32_t>(smokePuffs.size());

	GatherNearbyActors(cameraPosition);
	BuildEvents(cameraPosition);
	BuildHitEvents(cameraPosition, deltaTime);
	BuildDeathLeaks(cameraPosition, deltaTime);
	BuildWadeEvents(cameraPosition, deltaTime);
	BuildBreathEvents(cameraPosition, deltaTime);
	BuildDriftEvents(cameraPosition, deltaTime);
	BuildAmbientEvents(cameraPosition, deltaTime);
	BuildFireflyEvents(cameraPosition, deltaTime);
	BuildLifeEvents(cameraPosition, deltaTime);
	BuildMoteEvents(cameraPosition, deltaTime);
	BuildEmberEvents(cameraPosition, deltaTime);
	UpdateForces(deltaTime);
	if (!frameEvents.empty())
		lastSpawnTime = simulationTime;

	const bool leavesAlive = (simulationTime - lastLeafTime) < std::max((kLeafFlightTime + settings.LeafGroundTime) * 2.5f, kBirdFlightTime) + 0.5f;
	if (leavesAlive)
		BuildMovers(cameraPosition);
	else
		movers.clear();

	const bool active = !frameEvents.empty() || leavesAlive || simulationTime < dyeEndTime || (simulationTime - lastSpawnTime) < kMaxParticleLifetime * std::max(settings.Lifetime, 0.1f) + 0.5f;
	if (active || clear)
		Dispatch(deltaTime, clear);
	if (wboitDrawn)
		CompositeWBOIT();
	nearbyActors.clear();
}

bool ParticleSim::PrepareWBOIT()
{
	if (!settings.OrderIndependentBlending) {
		wboitAccumulation.reset();
		wboitRevealage.reset();
		wboitFront.reset();
		return false;
	}
	if (wboitCreateFailed || !wboitBlendState || !compositeBlendState || !frontBlendState)
		return false;
	if (!compositeVS || !compositePS)
		return false;

	auto renderer = globals::game::renderer;
	if (!renderer)
		return false;
	auto mainTarget = renderer->GetRuntimeData().renderTargets[globals::deferred->forwardRenderTargets[0]];
	if (!mainTarget.texture)
		return false;
	D3D11_TEXTURE2D_DESC mainDesc{};
	REX::W32::AsReal(mainTarget.texture)->GetDesc(&mainDesc);
	if (wboitAccumulation && wboitRevealage && wboitFront && wboitAccumulation->desc.Width == mainDesc.Width && wboitAccumulation->desc.Height == mainDesc.Height)
		return true;

	wboitAccumulation.reset();
	wboitRevealage.reset();
	wboitFront.reset();
	try {
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = mainDesc.Width;
		desc.Height = mainDesc.Height;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		D3D11_RENDER_TARGET_VIEW_DESC rtvDesc{};
		rtvDesc.Format = desc.Format;
		rtvDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;

		wboitAccumulation = eastl::make_unique<Texture2D>(desc, "ParticleSim::Accumulation");
		wboitAccumulation->CreateSRV(srvDesc);
		wboitAccumulation->CreateRTV(rtvDesc);
		wboitRevealage = eastl::make_unique<Texture2D>(desc, "ParticleSim::Revealage");
		wboitRevealage->CreateSRV(srvDesc);
		wboitRevealage->CreateRTV(rtvDesc);

		desc.Format = DXGI_FORMAT_R32_FLOAT;
		srvDesc.Format = desc.Format;
		rtvDesc.Format = desc.Format;
		wboitFront = eastl::make_unique<Texture2D>(desc, "ParticleSim::FrontDepth");
		wboitFront->CreateSRV(srvDesc);
		wboitFront->CreateRTV(rtvDesc);
	} catch (...) {
		logger::warn("[ParticleSim] Could not create the order-independent blending targets; clouds and particles fall back to sorted blending");
		wboitAccumulation.reset();
		wboitRevealage.reset();
		wboitFront.reset();
		wboitCreateFailed = true;
		return false;
	}
	return true;
}

void ParticleSim::BindParticleTargets(ID3D11DeviceContext* a_context, ID3D11RenderTargetView* a_mainTarget)
{
	if (wboitFrame) {
		ID3D11RenderTargetView* targets[2] = { wboitAccumulation->rtv.get(), wboitRevealage->rtv.get() };
		if (!wboitDrawn) {
			const FLOAT accumulationClear[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
			const FLOAT revealageClear[4] = { 0.0f, 0.0f, 0.0f, 1.0f };
			a_context->ClearRenderTargetView(targets[0], accumulationClear);
			a_context->ClearRenderTargetView(targets[1], revealageClear);
			wboitDrawn = true;
		}
		a_context->OMSetRenderTargets(2, targets, nullptr);
		a_context->OMSetBlendState(wboitBlendState.get(), nullptr, 0xFFFFFFFF);
		return;
	}
	a_context->OMSetRenderTargets(1, &a_mainTarget, nullptr);
	a_context->OMSetBlendState(blendState.get(), nullptr, 0xFFFFFFFF);
}

void ParticleSim::CompositeWBOIT()
{
	wboitDrawn = false;
	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer || !wboitAccumulation || !wboitRevealage)
		return;
	auto mainTarget = renderer->GetRuntimeData().renderTargets[globals::deferred->forwardRenderTargets[0]];
	if (!mainTarget.RTV || !mainTarget.texture)
		return;

	PipelineBackup backup;
	backup.Save(context);
	auto profiler = globals::profiler;
	profiler->BeginPass("ParticleSim::Composite");

	D3D11_TEXTURE2D_DESC textureDesc{};
	REX::W32::AsReal(mainTarget.texture)->GetDesc(&textureDesc);
	const float2 resolution = Util::ConvertToDynamic(float2{ static_cast<float>(textureDesc.Width), static_cast<float>(textureDesc.Height) });
	const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, resolution.x, resolution.y, 0.0f, 1.0f };
	context->RSSetViewports(1, &viewport);

	ID3D11RenderTargetView* renderTarget = REX::W32::AsReal(mainTarget.RTV);
	context->OMSetRenderTargets(1, &renderTarget, nullptr);
	context->OMSetBlendState(compositeBlendState.get(), nullptr, 0xFFFFFFFF);
	context->OMSetDepthStencilState(depthStencilState.get(), 0);
	context->RSSetState(rasterizerState.get());
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	context->VSSetShader(compositeVS.get(), nullptr, 0);
	context->PSSetShader(compositePS.get(), nullptr, 0);
	ID3D11ShaderResourceView* views[2] = { wboitAccumulation->srv.get(), wboitRevealage->srv.get() };
	context->PSSetShaderResources(0, 2, views);

	context->Draw(3, 0);

	ID3D11ShaderResourceView* nullViews[2] = {};
	context->PSSetShaderResources(0, 2, nullViews);
	profiler->EndPass();
	backup.Restore(context);
}

void ParticleSim::Dispatch(float a_deltaTime, bool a_clear)
{
	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer)
		return;

	if (!spawnCS || !simulateCS || !particleVS || !particlePS)
		return;

	auto& runtimeData = renderer->GetRuntimeData();
	auto mainTarget = runtimeData.renderTargets[globals::deferred->forwardRenderTargets[0]];
	auto albedo = runtimeData.renderTargets[ALBEDO];
	auto normalRoughness = runtimeData.renderTargets[NORMALROUGHNESS];
	auto shadowMask = runtimeData.renderTargets[RE::RENDER_TARGET::kSHADOW_MASK];
	auto sceneDepth = Util::GetCurrentSceneDepthSRV(false);
	if (!mainTarget.RTV || !sceneDepth)
		return;

	auto& snowCover = globals::features::snowCover;
	auto& skylighting = globals::features::skylighting;
	const uint32_t eventCount = static_cast<uint32_t>(frameEvents.size());

	PipelineBackup backup;
	backup.Save(context);

	auto profiler = globals::profiler;
	profiler->BeginPass("ParticleSim");

	if (a_clear) {
		const UINT zeros[4] = {};
		context->ClearUnorderedAccessViewUint(particleBuffer->uav.get(), zeros);
		clearRequested = false;
	}

	auto& snowDeformation = globals::features::snowDeformation;
	const auto surface = snowDeformation.loaded ? snowDeformation.GetSurfaceView() : SnowDeformation::SurfaceView{};

	D3D11_TEXTURE2D_DESC textureDesc{};
	REX::W32::AsReal(mainTarget.texture)->GetDesc(&textureDesc);
	const float2 resolution = Util::ConvertToDynamic(float2{ static_cast<float>(textureDesc.Width), static_cast<float>(textureDesc.Height) });

	if (a_clear) {
		dyeEndTime = -1000.0f;
		StopWaterDye();
	}
	const bool dye = PrepareWaterDye();
	auto frameData = BuildFrameData(a_deltaTime, eventCount);
	frameData.RenderHeight = resolution.y;
	if (surface.blanket) {
		frameData.FrameFlags |= kFrameFlagBlanket;
		frameData.BlanketCell[0] = surface.blanketMinX;
		frameData.BlanketCell[1] = surface.blanketMinY;
	}
	if (surface.field) {
		frameData.FrameFlags |= kFrameFlagField;
		frameData.FieldTile[0] = surface.fieldTileX;
		frameData.FieldTile[1] = surface.fieldTileY;
	}
	frameData.SurfaceParams = { SnowDeformation::kBlanketCell, SnowDeformation::kCellSize, static_cast<float>(SnowDeformation::kTileTexels), static_cast<float>(SnowDeformation::kWindowTiles) };
	frameData.SurfaceMasks[0] = static_cast<uint32_t>(SnowDeformation::kBlanketTexels - 1);
	frameData.SurfaceMasks[1] = SnowDeformation::kTexels - 1;
	frameData.WadeCounts = { kWadePowder, kWadeClods };
	frameData.FireflyParams.z = static_cast<float>(UploadSmokeOccluders(context));
	frameConstants->Update(frameData);

	if (eventCount > 0) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		DX::ThrowIfFailed(context->Map(eventBuffer->resource.get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped));
		memcpy_s(mapped.pData, sizeof(SpawnEvent) * kMaxEventsPerFrame, frameEvents.data(), sizeof(SpawnEvent) * eventCount);
		context->Unmap(eventBuffer->resource.get(), 0);
	}

	context->OMSetRenderTargets(0, nullptr, nullptr);

	ID3D11Buffer* frameBuffer = frameConstants->CB();
	ID3D11Buffer* perFrame = *globals::game::perFrame.get();
	ID3D11Buffer* sharedBuffers[2] = { globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	ID3D11SamplerState* sampler = linearSampler.get();
	ID3D11UnorderedAccessView* particleUAV = particleBuffer->uav.get();

	context->CSSetConstantBuffers(0, 1, &frameBuffer);
	context->CSSetConstantBuffers(5, 2, sharedBuffers);
	context->CSSetConstantBuffers(12, 1, &perFrame);
	context->CSSetSamplers(0, 1, &sampler);
	context->CSSetUnorderedAccessViews(0, 1, &particleUAV, nullptr);

	if (eventCount > 0) {
		ID3D11ShaderResourceView* resources[kCSResourceSlots] = {
			sceneDepth,
			REX::W32::AsReal(albedo.SRV),
			REX::W32::AsReal(normalRoughness.SRV),
			snowCover.loaded ? snowCover.views[6].get() : nullptr,
			eventBuffer->srv.get(),
			skylighting.loaded && skylighting.texProbeArray ? skylighting.texProbeArray->srv.get() : nullptr,
			surface.blanket,
			surface.field
		};
		context->CSSetShaderResources(0, kCSResourceSlots, resources);
		context->CSSetShader(spawnCS.get(), nullptr, 0);
		context->Dispatch(eventCount, 1, 1);

		ID3D11ShaderResourceView* nullResources[kCSResourceSlots] = {};
		context->CSSetShaderResources(0, kCSResourceSlots, nullResources);
	}

	ID3D11ShaderResourceView* zenithOcclusion = skylighting.loaded && skylighting.texZenithOcclusion ? skylighting.texZenithOcclusion->srv.get() : nullptr;
	context->CSSetShaderResources(1, 1, &zenithOcclusion);
	context->CSSetShader(simulateCS.get(), nullptr, 0);
	context->Dispatch(kMaxBuffered / 64, 1, 1);
	ID3D11ShaderResourceView* nullSimulateResource = nullptr;
	context->CSSetShaderResources(1, 1, &nullSimulateResource);

	ID3D11UnorderedAccessView* nullUAV = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	if (dye && a_deltaTime > 0.0f)
		UpdateWaterDye(a_deltaTime);

	const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, resolution.x, resolution.y, 0.0f, 1.0f };
	context->RSSetViewports(1, &viewport);

	BindParticleTargets(context, REX::W32::AsReal(mainTarget.RTV));
	context->OMSetDepthStencilState(depthStencilState.get(), 0);
	context->RSSetState(rasterizerState.get());
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);

	ID3D11ShaderResourceView* vertexResources[kVSResourceSlots] = { particleBuffer->srv.get(), smokeOccluderBuffer ? smokeOccluderBuffer->srv.get() : nullptr };
	context->VSSetConstantBuffers(0, 1, &frameBuffer);
	context->VSSetConstantBuffers(12, 1, &perFrame);
	context->VSSetShaderResources(0, kVSResourceSlots, vertexResources);
	context->VSSetShader(particleVS.get(), nullptr, 0);

	ID3D11ShaderResourceView* pixelResources[kPSResourceSlots] = { sceneDepth, REX::W32::AsReal(shadowMask.SRV), nullptr, nullptr, wboitFrame ? wboitFront->srv.get() : nullptr };
	ID3D11SamplerState* pixelSamplers[kPSSamplerSlots] = { sampler };
	context->PSSetConstantBuffers(0, 1, &frameBuffer);
	context->PSSetConstantBuffers(5, 2, sharedBuffers);
	context->PSSetConstantBuffers(12, 1, &perFrame);
	context->PSSetShaderResources(0, kPSResourceSlots, pixelResources);
	context->PSSetSamplers(0, kPSSamplerSlots, pixelSamplers);
	context->PSSetShader(particlePS.get(), nullptr, 0);

	context->DrawInstanced(4, kMaxBuffered, 0, 0);

	profiler->EndPass();

	if (wboitFrame) {
		CompositeWBOIT();
		profiler->BeginPass("ParticleSim::Solid");
		frameData.FrameFlags = (frameData.FrameFlags & ~kFrameFlagWBOIT) | kFrameFlagSolidPass;
		frameConstants->Update(frameData);
		ID3D11RenderTargetView* renderTarget = REX::W32::AsReal(mainTarget.RTV);
		context->OMSetRenderTargets(1, &renderTarget, nullptr);
		context->OMSetBlendState(blendState.get(), nullptr, 0xFFFFFFFF);
		context->DrawInstanced(4, kMaxBuffered, 0, 0);
		profiler->EndPass();
	}

	backup.Restore(context);
	debug.renderedFrames++;
}

void ParticleSim::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enabled"), &settings.Enabled);
	ImGui::Checkbox(T(TKEY("include_npcs"), "Include NPCs and Creatures"), &settings.IncludeNPCs);

	ImGui::SliderFloat(T(TKEY("max_distance"), "Max Distance"), &settings.MaxDistance, 512.0f, 8192.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("%s", T(TKEY("max_distance_tooltip"), "Footsteps, breath and hits further than this from the camera (in game units) spawn nothing."));

	ImGui::Spacing();
	if (!ImGui::BeginTabBar("##ParticleSimTabs"))  // i18n-ignore: tab bar id
		return;

	if (ImGui::BeginTabItem(T(TKEY("tab_footsteps"), "Footsteps"))) {
		ImGui::SliderFloat(T(TKEY("dust_intensity"), "Dust and Dirt"), &settings.DustIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("snow_intensity"), "Snow"), &settings.SnowIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("splash_intensity"), "Splashes"), &settings.SplashIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::BeginDisabled(!globals::features::snowDeformation.loaded);
		ImGui::SliderFloat(T(TKEY("wade_intensity"), "Snow Wading"), &settings.WadeIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::EndDisabled();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("wade_intensity_tooltip"), "Snow poofs from legs ploughing through the Snow Deformation blanket. 0 turns them off."));
		ImGui::BeginDisabled(!globals::features::snowCover.loaded);
		ImGui::Checkbox(T(TKEY("use_snow_cover"), "Snow Cover Kicks Up Snow"), &settings.UseSnowCover);
		ImGui::EndDisabled();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("use_snow_cover_tooltip"), "Ground covered by Snow Cover snow behaves like snow, not just vanilla snow textures."));
		ImGui::BeginDisabled(!globals::features::wetnessEffects.loaded);
		ImGui::Checkbox(T(TKEY("use_wetness_effects"), "Rain Puddles Splash"), &settings.UseWetnessEffects);
		ImGui::EndDisabled();
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("use_wetness_effects_tooltip"), "Splashes follow Wetness Effects puddles and rain wetness. Wet ground also stops dust."));
		ImGui::EndTabItem();
	}

	if (ImGui::BeginTabItem(T(TKEY("tab_foliage"), "Foliage"))) {
		ImGui::SliderFloat(T(TKEY("leaf_intensity"), "Leaf Amount"), &settings.LeafIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("leaf_intensity_tooltip"), "Leaves kicked up per step on leafy forest floors: autumn leaves on Riften's forest textures, pine needles on pine forest floors, green leaves on other leafy ground. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("leaf_size"), "Leaf Size"), &settings.LeafSize, 0.5f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("leaf_ground_time"), "Time on the Ground"), &settings.LeafGroundTime, 2.0f, 30.0f, "%.0f s", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("leaf_ground_time_tooltip"), "How long a landed leaf stays before it fades. Leaves on water drift and sink sooner."));
		ImGui::Checkbox(T(TKEY("leaves_react"), "Stirred by Movement"), &settings.LeavesReact);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("leaves_react_tooltip"), "Landed leaves are kicked up again by anyone moving through them, and flying leaves are dragged along in their wake."));
		ImGui::Checkbox(T(TKEY("leaves_in_wind"), "Carried by Wind"), &settings.LeavesInWind);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("leaves_in_wind_tooltip"), "Flying leaves drift with the weather's wind, and strong gusts lift landed leaves off the ground."));
		ImGui::SliderFloat(T(TKEY("falling_leaf_intensity"), "Falling Leaves"), &settings.FallingLeafIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("falling_leaf_intensity_tooltip"), "Needles and leaves drifting down from the trees in pine and autumn forests, more in wind. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("seed_puff_intensity"), "Seed Puffs"), &settings.SeedPuffIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("seed_puff_intensity_tooltip"), "Seed puffs floating on the breeze over grassland, more in wind. Rain and snow stop them. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("pollen_intensity"), "Pollen"), &settings.PollenIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("pollen_intensity_tooltip"), "Pollen drifting over grass and meadows on dry days from spring to autumn, catching the light when the sun is behind it. 0 turns it off."));
		ImGui::SliderFloat(T(TKEY("ambient_distance"), "Ambient Distance"), &settings.AmbientDistance, 200.0f, 3000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("ambient_distance_tooltip"), "How far from the camera (in game units) falling leaves, seed puffs and fireflies appear. More are spawned the further it reaches, so the density stays about the same."));
		ImGui::EndTabItem();
	}

	if (ImGui::BeginTabItem(T(TKEY("tab_wildlife"), "Wildlife"))) {
		ImGui::SliderFloat(T(TKEY("firefly_intensity"), "Firefly Amount"), &settings.FireflyIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("firefly_intensity_tooltip"), "Fireflies drifting and blinking over grass and forest floors from dusk to dawn. Rain, snow, snowy ground and strong wind keep them away. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("firefly_brightness"), "Firefly Brightness"), &settings.FireflyBrightness, 0.1f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::Checkbox(T(TKEY("fireflies_warm_months"), "Warm Months Only"), &settings.FirefliesWarmMonthsOnly);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("fireflies_warm_months_tooltip"), "Fireflies only from Rain's Hand to Hearthfire, fewer in the months either side, none in winter."));
		ImGui::SliderFloat(T(TKEY("insect_intensity"), "Gnat Swarms"), &settings.InsectIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("insect_intensity_tooltip"), "Small swarms of gnats hovering over water, shores and mud in the warm months, most of all around dawn and dusk. Rain, snow and wind keep them away. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("butterfly_intensity"), "Butterflies"), &settings.ButterflyIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("butterfly_intensity_tooltip"), "Butterflies fluttering low over grass and meadows on calm, dry days from spring to autumn. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("dragonfly_intensity"), "Dragonflies"), &settings.DragonflyIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("dragonfly_intensity_tooltip"), "Dragonflies hovering and darting over ponds, rivers and marsh on warm days. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("moth_intensity"), "Moths at Lights"), &settings.MothIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("moth_intensity_tooltip"), "A few small moths circling lanterns, wall torches and campfires outdoors at night, fewer in the cold months. Lights that someone carries don't draw them. Rain, snow and wind keep them away. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("bird_intensity"), "Bird Flocks"), &settings.BirdIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("bird_intensity_tooltip"), "Distant flocks crossing the sky in formation or circling high up, from dawn to dusk and most of all around sunrise and sunset. Rain, snow and gales keep them down. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("bat_intensity"), "Bats at Dusk"), &settings.BatIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("bat_intensity_tooltip"), "Small groups of bats flitting in erratic loops after sunset and before dawn, most of all near caves, ruins and lairs, fewer near towns. Few in winter; rain and wind keep them away. 0 turns them off."));
		ImGui::EndTabItem();
	}

	if (ImGui::BeginTabItem(T(TKEY("tab_weather"), "Weather"))) {
		ImGui::SliderFloat(T(TKEY("breath_intensity"), "Cold Breath"), &settings.BreathIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("breath_intensity_tooltip"), "Visible breath outdoors in snowy weather, on snow and above the Snow Cover snow line. Undead, daedra, automatons and vampires don't breathe. 0 turns it off."));
		ImGui::SliderFloat(T(TKEY("snow_drift_intensity"), "Blowing Snow"), &settings.SnowDriftIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("snow_drift_intensity_tooltip"), "Faint wisps of snow carried low by the wind over snowy ground, across frozen lakes from their banks, and over any ground while it snows. Calm weather has none. 0 turns it off."));
		ImGui::SliderFloat(T(TKEY("dust_mote_intensity"), "Dust Motes"), &settings.DustMoteIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("dust_mote_intensity_tooltip"), "Dust hanging in the air indoors by day, seen only where shafts of sunlight from Interior Sun catch it. 0 turns it off."));
		ImGui::Checkbox(T(TKEY("mountain_clouds"), "Soft Mountain Clouds"), &settings.MountainClouds);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("mountain_clouds_tooltip"), "Replaces the flat cloud cards placed around mountain peaks with soft, lit, slowly drifting cloud sprites that blend into the terrain and fade when you walk into them. They stay visible once seen, even after their cells unload. Needs the vanilla cloud sheet texture: mods that blank it to hide the cards turn this off."));
		ImGui::SliderFloat(T(TKEY("cloud_opacity"), "Cloud Opacity"), &settings.CloudOpacity, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("cloud_distance"), "Cloud Distance"), &settings.CloudDistance, 10000.0f, 250000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("cloud_distance_tooltip"), "How far from the camera (in game units) mountain clouds are drawn. They fade out over the last quarter."));
		ImGui::SliderFloat(T(TKEY("river_mist"), "Morning River Mist"), &settings.RiverMist, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("river_mist_tooltip"), "A thin band of mist lying on rivers and lakes around you from dawn until mid-morning, thinner in rain and blown away by strong wind. Not on frozen water or inside walled cities. 0 turns it off."));
		ImGui::EndTabItem();
	}

	if (ImGui::BeginTabItem(T(TKEY("tab_fire"), "Fire"))) {
		ImGui::SliderFloat(T(TKEY("ember_intensity"), "Fire Embers"), &settings.EmberIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("ember_intensity_tooltip"), "Glowing embers rising from the flames of campfires, braziers and forges, with the odd crackle throwing out a shower of fast sparks. They cool from yellow to deep red as they climb and drift with the wind. Only fires on the Snow Cover fire list send them up, not magical or coloured flames. Fewer in rain. 0 turns them off."));
		ImGui::SliderFloat(T(TKEY("ember_brightness"), "Ember Brightness"), &settings.EmberBrightness, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("fire_brightness"), "Flame Brightness"), &settings.FireBrightness, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("fire_brightness_tooltip"), "Scales the flames of placed campfires, braziers, torches and forges: the fires on the Snow Cover fire list. Spells, magical and coloured flames are left alone."));
		ImGui::SliderFloat(T(TKEY("fire_saturation"), "Flame Saturation"), &settings.FireSaturation, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::ColorEdit3(T(TKEY("fire_tint"), "Flame Tint"), &settings.FireTint.x);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("fire_tint_tooltip"), "Multiplies the colour of placed flames and embers. White leaves them as authored."));
		ImGui::SliderFloat(T(TKEY("fire_smoke"), "Fire Smoke"), &settings.FireSmoke, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("fire_smoke_tooltip"), "Outdoors, replaces the smoke of placed fires with a lit column of smoke that rises, spreads and drifts with the wind, thicker in rain. Uses the cloud sheet, like the mountain clouds. 0 turns it off and brings back the fires' own smoke."));
		ImGui::EndTabItem();
	}

	if (ImGui::BeginTabItem(T(TKEY("tab_combat"), "Combat"))) {
		ImGui::Checkbox(T(TKEY("blood_in_water"), "Blood Dyes Water"), &settings.BloodInWater);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("blood_in_water_tooltip"), "A wound struck on someone standing in water, and a body that dies in it, colours the water. The colour spreads, drifts with the current where the water flows, and fades within a minute or two. Spiders and chaurus bleed green."));
		ImGui::Checkbox(T(TKEY("undead_bleed"), "Undead Bleed"), &settings.UndeadBleed);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("undead_bleed_tooltip"), "Draugr and other undead creatures bleed when struck. Skeletons, ghosts and dwarven machines never do; vampires always do."));
		ImGui::SliderFloat(T(TKEY("force_intensity"), "Blast Waves"), &settings.ForceIntensity, 0.0f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("force_intensity_tooltip"), "Power attacks and shield bashes push the leaves, dust and insects around them, and blow landed leaves off the ground. 0 turns it off."));
		ImGui::EndTabItem();
	}

	if (ImGui::BeginTabItem(T(TKEY("tab_appearance"), "Appearance"))) {
		ImGui::SliderFloat(T(TKEY("particle_size"), "Particle Size"), &settings.ParticleSize, 0.25f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("lifetime"), "Lifetime"), &settings.Lifetime, 0.25f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("opacity"), "Opacity"), &settings.Opacity, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::Checkbox(T(TKEY("order_independent_blending"), "Order-Independent Blending"), &settings.OrderIndependentBlending);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", T(TKEY("order_independent_blending_tooltip"), "Blends clouds, mist, smoke and particles without sorting them, so dense fog no longer flickers as you move through it and dust mixes into fog by depth. Uses two screen-sized buffers. Off sorts clouds back to front instead."));
		ImGui::EndTabItem();
	}

	ImGui::EndTabBar();
}

void ParticleSim::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	int surfaceOverride = static_cast<int>(settings.SurfaceOverride);
	if (ImGui::Combo(T(TKEY("surface_override"), "Surface Override"), &surfaceOverride, kSurfaceNames.data(), static_cast<int>(kSurfaceNames.size())))
		settings.SurfaceOverride = static_cast<uint>(surfaceOverride);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("%s", T(TKEY("surface_override_tooltip"), "Forces every footstep to use one surface type, for testing."));

	const char* leafOverrideNames[] = { T(TKEY("leaf_override_auto"), "Auto"), T(TKEY("leaf_override_autumn"), "Autumn Leaves"), T(TKEY("leaf_override_green"), "Green Leaves and Needles"), T(TKEY("leaf_override_grass"), "Seed Puffs"), T(TKEY("leaf_override_firefly"), "Fireflies"), T(TKEY("leaf_override_pollen"), "Pollen"), T(TKEY("leaf_override_gnat"), "Gnats"), T(TKEY("leaf_override_butterfly"), "Butterflies"), T(TKEY("leaf_override_moth"), "Moths"), T(TKEY("leaf_override_dragonfly"), "Dragonflies"), T(TKEY("leaf_override_bird"), "Bird Flocks"), T(TKEY("leaf_override_bat"), "Bats") };
	constexpr LeafKind leafOverrideKinds[] = { LeafKind::None, LeafKind::Autumn, LeafKind::Green, LeafKind::Grass, LeafKind::Firefly, LeafKind::Pollen, LeafKind::Gnat, LeafKind::Butterfly, LeafKind::Moth, LeafKind::Dragonfly, LeafKind::Bird, LeafKind::Bat };
	static_assert(std::size(leafOverrideNames) == std::size(leafOverrideKinds));
	int leafOverrideIndex = 0;
	for (int i = 0; i < static_cast<int>(std::size(leafOverrideKinds)); i++) {
		if (static_cast<uint32_t>(leafOverrideKinds[i]) == leafOverride)
			leafOverrideIndex = i;
	}
	if (ImGui::Combo(T(TKEY("leaf_override"), "Leaf Override"), &leafOverrideIndex, leafOverrideNames, static_cast<int>(std::size(leafOverrideNames))))
		leafOverride = static_cast<uint32_t>(leafOverrideKinds[std::clamp(leafOverrideIndex, 0, static_cast<int>(std::size(leafOverrideKinds)) - 1)]);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("%s", T(TKEY("leaf_override_tooltip"), "Makes footsteps on land, falling leaves, seed puffs and fireflies use one kind, whatever the ground texture. Seed Puffs and Fireflies only affect the ambient effects. Not saved."));

	ImGui::Checkbox(T(TKEY("highlight_debris"), "Highlight Leaves and Debris"), &highlightDebris);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("%s", T(TKEY("highlight_debris_tooltip"), "Draws every leaf, needle and piece of chaff four times larger in bright magenta, through walls and terrain, to check they spawn and where they go. Not saved."));

	if (Util::Button(T(TKEY("test_burst"), "Spawn Test Footsteps")))
		testBurstQueued = true;

	ImGui::Text("%s: %u", T(TKEY("footsteps_per_second"), "Footsteps per second"), debug.eventsLastSecond);
	ImGui::Text("%s: %u", T(TKEY("wades_per_second"), "Snow poofs per second"), debug.wadesLastSecond);
	ImGui::Text("%s: %u", T(TKEY("leaves_per_second"), "Leaves per second"), debug.leavesLastSecond);
	ImGui::Text("%s: %u", T(TKEY("ambient_per_second"), "Falling leaves and seed puffs per second"), debug.ambientLastSecond);
	ImGui::Text(T(TKEY("firefly_status"), "Fireflies per second: %u (night %.2f, season %.2f)"), debug.firefliesLastSecond, debug.fireflyNight, debug.fireflySeason);
	ImGui::Text(T(TKEY("ambient_probes"), "Debris probes per second: %u (no land or under water %u, bare ground or no wind %u)"), debug.ambientProbesLastSecond, debug.ambientMissesLastSecond, debug.ambientBareLastSecond);
	ImGui::Text(T(TKEY("ambient_wind"), "Weather wind speed: %.2f"), debug.ambientWind);
	ImGui::Text(T(TKEY("ambient_cover"), "Last probe cover: autumn %.2f, green %.2f, grass %.2f"), debug.lastAmbientCover.autumn, debug.lastAmbientCover.green, debug.lastAmbientCover.grass);
	ImGui::Text("%s: %s", T(TKEY("ambient_texture"), "Last probe texture"), debug.lastAmbientTexture.empty() ? "-" : debug.lastAmbientTexture.c_str());
	ImGui::Text("%s: %s (%s)", T(TKEY("player_surface"), "Player surface"), kSurfaceNames[static_cast<size_t>(debug.lastPlayerSurface) + 1], debug.lastPlayerMaterial.empty() ? "-" : debug.lastPlayerMaterial.c_str());
	ImGui::Text(T(TKEY("player_leaves"), "Player leaf cover: autumn %.2f, green %.2f (needles %.2f), grass %.2f"), debug.lastPlayerLeaves.autumn, debug.lastPlayerLeaves.green, debug.lastPlayerLeaves.needles, debug.lastPlayerLeaves.grass);
	ImGui::Text("%s: %s", T(TKEY("player_texture"), "Player ground texture"), debug.lastPlayerTexture.empty() ? "-" : debug.lastPlayerTexture.c_str());
	ImGui::Text("%s: %u", T(TKEY("movers"), "Actors stirring leaves"), static_cast<uint32_t>(movers.size()));
	ImGui::Text("%s: %s", T(TKEY("last_hit"), "Last hit"), debug.lastHit.empty() ? "-" : debug.lastHit.c_str());
	ImGui::Text(T(TKEY("hit_status"), "Hits per second: %u, active blast waves: %u"), debug.hitsLastSecond, debug.activeForces);
	ImGui::Text(T(TKEY("water_blood_status"), "Wounds dyeing water per second: %u, water dye active: %s"), debug.woundsInWaterLastSecond, dyeActive ? T(TKEY("water_dye_on"), "yes") : T(TKEY("water_dye_off"), "no"));
	ImGui::Text(T(TKEY("precision_status"), "Precision contact points: %s, exact hits per second: %u"), precisionFound ? T(TKEY("precision_active"), "in use") : T(TKEY("precision_missing"), "not found"), debug.exactHitsLastSecond);
	ImGui::Text(T(TKEY("life_status"), "Pollen per second: %u, gnats per second: %u (daylight %.2f)"), debug.pollenLastSecond, debug.gnatsLastSecond, debug.daylight);
	ImGui::Text(T(TKEY("winged_status"), "Butterflies, moths and dragonflies per second: %u, lights moths can circle: %u"), debug.wingedLastSecond, debug.mothLights);
	ImGui::Text(T(TKEY("bird_status"), "Bird flocks sent out this session: %u"), debug.birdFlocks);
	ImGui::Text(T(TKEY("bat_status"), "Bat groups this session: %u"), debug.batFlocks);
	ImGui::Text(T(TKEY("ember_status"), "Fires sending up embers: %u"), debug.emberSources);
	ImGui::Text(T(TKEY("cloud_status"), "Mountain clouds: %u recorded, %u sprites drawn, sheet %s"), debug.cloudAnchors, debug.cloudSprites, cloudSheet ? T(TKEY("cloud_sheet_loaded"), "loaded") : T(TKEY("cloud_sheet_missing"), "missing or blank"));
	ImGui::Text(T(TKEY("mist_status"), "River mist: %u patches, morning strength %.2f"), debug.mistPatches, mistMorning);
	ImGui::Text(T(TKEY("smoke_status"), "Fire smoke: %u puffs from %u fires, %u fires' own smoke hidden, %u fire bases graded"), debug.smokePuffs, static_cast<uint32_t>(smokeSources.size()), static_cast<uint32_t>(smokeHiddenRefs.size()), fireBasesReady.load(std::memory_order_acquire) ? static_cast<uint32_t>(fireBaseIds.size()) : 0u);
	ImGui::Text(T(TKEY("drift_status"), "Blowing snow per second: %u (wind %.2f)"), debug.driftLastSecond, debug.driftWind);
	ImGui::Text("%s: %llu", T(TKEY("rendered_frames"), "Rendered frames"), debug.renderedFrames);
}

void ParticleSim::LoadSettings(json& o_json)
{
	settings = o_json;
	const Settings defaults{};
	auto sanitize = [](float& a_value, float a_default, float a_min, float a_max) {
		a_value = std::clamp(std::isfinite(a_value) ? a_value : a_default, a_min, a_max);
	};
	sanitize(settings.MaxDistance, defaults.MaxDistance, 512.0f, 8192.0f);
	sanitize(settings.DustIntensity, defaults.DustIntensity, 0.0f, 3.0f);
	sanitize(settings.SnowIntensity, defaults.SnowIntensity, 0.0f, 3.0f);
	sanitize(settings.SplashIntensity, defaults.SplashIntensity, 0.0f, 3.0f);
	sanitize(settings.WadeIntensity, defaults.WadeIntensity, 0.0f, 3.0f);
	sanitize(settings.BreathIntensity, defaults.BreathIntensity, 0.0f, 3.0f);
	sanitize(settings.SnowDriftIntensity, defaults.SnowDriftIntensity, 0.0f, 3.0f);
	sanitize(settings.LeafIntensity, defaults.LeafIntensity, 0.0f, 3.0f);
	sanitize(settings.LeafSize, defaults.LeafSize, 0.5f, 2.0f);
	sanitize(settings.LeafGroundTime, defaults.LeafGroundTime, 2.0f, 30.0f);
	sanitize(settings.FallingLeafIntensity, defaults.FallingLeafIntensity, 0.0f, 3.0f);
	sanitize(settings.SeedPuffIntensity, defaults.SeedPuffIntensity, 0.0f, 3.0f);
	sanitize(settings.AmbientDistance, defaults.AmbientDistance, 200.0f, 3000.0f);
	sanitize(settings.FireflyIntensity, defaults.FireflyIntensity, 0.0f, 3.0f);
	sanitize(settings.FireflyBrightness, defaults.FireflyBrightness, 0.1f, 4.0f);
	sanitize(settings.ForceIntensity, defaults.ForceIntensity, 0.0f, 3.0f);
	sanitize(settings.PollenIntensity, defaults.PollenIntensity, 0.0f, 3.0f);
	sanitize(settings.DustMoteIntensity, defaults.DustMoteIntensity, 0.0f, 3.0f);
	sanitize(settings.InsectIntensity, defaults.InsectIntensity, 0.0f, 3.0f);
	sanitize(settings.ButterflyIntensity, defaults.ButterflyIntensity, 0.0f, 3.0f);
	sanitize(settings.MothIntensity, defaults.MothIntensity, 0.0f, 3.0f);
	sanitize(settings.DragonflyIntensity, defaults.DragonflyIntensity, 0.0f, 3.0f);
	sanitize(settings.BirdIntensity, defaults.BirdIntensity, 0.0f, 3.0f);
	sanitize(settings.BatIntensity, defaults.BatIntensity, 0.0f, 3.0f);
	sanitize(settings.EmberIntensity, defaults.EmberIntensity, 0.0f, 3.0f);
	sanitize(settings.CloudOpacity, defaults.CloudOpacity, 0.0f, 2.0f);
	sanitize(settings.CloudDistance, defaults.CloudDistance, 10000.0f, 250000.0f);
	sanitize(settings.RiverMist, defaults.RiverMist, 0.0f, 2.0f);
	sanitize(settings.EmberBrightness, defaults.EmberBrightness, 0.0f, 4.0f);
	sanitize(settings.FireBrightness, defaults.FireBrightness, 0.0f, 4.0f);
	sanitize(settings.FireSaturation, defaults.FireSaturation, 0.0f, 2.0f);
	sanitize(settings.FireTint.x, 1.0f, 0.0f, 1.0f);
	sanitize(settings.FireTint.y, 1.0f, 0.0f, 1.0f);
	sanitize(settings.FireTint.z, 1.0f, 0.0f, 1.0f);
	sanitize(settings.FireSmoke, defaults.FireSmoke, 0.0f, 2.0f);
	sanitize(settings.ParticleSize, defaults.ParticleSize, 0.25f, 3.0f);
	sanitize(settings.Lifetime, defaults.Lifetime, 0.25f, 2.0f);
	sanitize(settings.Opacity, defaults.Opacity, 0.0f, 2.0f);
	if (settings.SurfaceOverride > static_cast<uint>(Surface::Count))
		settings.SurfaceOverride = 0;
}

void ParticleSim::SaveSettings(json& o_json)
{
	o_json = settings;
}

void ParticleSim::RestoreDefaultSettings()
{
	settings = {};
	clearRequested = true;
}

#undef I18N_KEY_PREFIX
