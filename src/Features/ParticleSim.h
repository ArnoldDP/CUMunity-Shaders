#pragma once

#include "Buffer.h"
#include "Utils/AsyncShaderSet.h"

#pragma warning(push)
#pragma warning(disable: 4324)

struct ParticleSim : Feature
{
	virtual inline std::string GetName() override { return "Particle Simulation"; }
	virtual std::string GetDisplayName() override { return T("feature.particle_sim.name", "Particle Simulation"); }
	virtual inline std::string GetShortName() override { return "ParticleSim"; }
	virtual inline std::string_view GetShaderDefineName() override { return "PARTICLE_SIM"; }
	bool HasShaderDefine(RE::BSShader::Type a_type) override { return a_type == RE::BSShader::Type::Water; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLandscapeAndTextures; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.particle_sim.description", "GPU particles for the world: dust, snow and splashes from footsteps, cold breath, leaves, seed puffs and fireflies, plus blood that colours water."),
			{ T("feature.particle_sim.key_feature_1", "Dust and dirt clods on dirt, gravel, sand and ash"),
				T("feature.particle_sim.key_feature_2", "Snow powder and clumps on snowy ground, including Snow Cover snow"),
				T("feature.particle_sim.key_feature_3", "Water splashes in rain puddles from Wetness Effects"),
				T("feature.particle_sim.key_feature_4", "GPU simulated, tinted by the ground and lit by the scene"),
				T("feature.particle_sim.key_feature_5", "Snow poofs from legs ploughing through the Snow Deformation blanket"),
				T("feature.particle_sim.key_feature_6", "Visible breath for the living in snowy weather and above the snow line"),
				T("feature.particle_sim.key_feature_7", "Fallen leaves kicked up in leafy forests; they flutter down, settle on slopes and water, and are stirred again by anyone walking through them or by strong wind"),
				T("feature.particle_sim.key_feature_8", "Needles and leaves drifting down from the trees in forests, and seed puffs floating over grassland"),
				T("feature.particle_sim.key_feature_9", "Fireflies blinking over grass and forest floors on calm, dry nights"),
				T("feature.particle_sim.key_feature_12", "Wounds and bodies in water colour it with blood that spreads and drifts with the current"),
				T("feature.particle_sim.key_feature_13", "Power attacks and shield bashes push the leaves and dust around them"),
				T("feature.particle_sim.key_feature_14", "Pollen drifting in the sunlight over meadows and gnat swarms over water and marsh on warm, calm days"),
				T("feature.particle_sim.key_feature_15", "Dust motes hanging in the shafts of sunlight that Interior Sun lets through windows"),
				T("feature.particle_sim.key_feature_16", "Bats flitting at dusk around caves, ruins and towns, and embers rising from fires on the wind"),
				T("feature.particle_sim.key_feature_17", "Soft, lit, drifting clouds in place of the flat cloud cards around mountain peaks"),
				T("feature.particle_sim.key_feature_18", "Thin morning mist rising off rivers and lakes"),
				T("feature.particle_sim.key_feature_19", "Lit smoke columns drifting from outdoor fires, and colour and brightness controls for their flames") } };
	}

	enum class LeafKind : uint32_t
	{
		None,
		Autumn,
		Green,
		Grass,
		Firefly,
		Pollen,
		Gnat,
		Butterfly,
		Moth,
		Dragonfly,
		Bird,
		Mote,
		Bat,
		Ember,
		Count
	};

	struct LeafCover
	{
		float autumn = 0.0f;
		float green = 0.0f;
		float needles = 0.0f;
		float grass = 0.0f;
		float snow = 0.0f;
	};

	enum class Surface : uint32_t
	{
		Hard,
		Dirt,
		Gravel,
		Sand,
		Grass,
		Mud,
		Snow,
		Ice,
		Ash,
		Water,
		Count
	};

	struct Settings
	{
		bool Enabled = true;
		bool IncludeNPCs = true;
		bool UseWetnessEffects = true;
		bool UseSnowCover = true;
		float MaxDistance = 3500.0f;
		float DustIntensity = 0.6f;
		float SnowIntensity = 0.6f;
		float SplashIntensity = 0.6f;
		float WadeIntensity = 0.8f;
		float BreathIntensity = 0.6f;
		float SnowDriftIntensity = 0.5f;
		float LeafIntensity = 0.6f;
		float LeafSize = 1.0f;
		float LeafGroundTime = 10.0f;
		bool LeavesReact = true;
		bool LeavesInWind = true;
		float FallingLeafIntensity = 0.5f;
		float SeedPuffIntensity = 0.4f;
		float AmbientDistance = 900.0f;
		float FireflyIntensity = 0.5f;
		float FireflyBrightness = 1.0f;
		bool FirefliesWarmMonthsOnly = false;
		float ForceIntensity = 1.0f;
		float PollenIntensity = 0.4f;
		float DustMoteIntensity = 0.6f;
		float InsectIntensity = 0.5f;
		float ButterflyIntensity = 0.5f;
		float MothIntensity = 0.5f;
		float DragonflyIntensity = 0.5f;
		float BirdIntensity = 0.5f;
		float BatIntensity = 0.5f;
		float EmberIntensity = 0.6f;
		float EmberBrightness = 1.0f;
		float FireBrightness = 1.0f;
		float FireSaturation = 1.0f;
		float3 FireTint = { 1.0f, 1.0f, 1.0f };
		float FireSmoke = 0.8f;
		bool BloodInWater = true;
		bool UndeadBleed = false;
		bool MountainClouds = true;
		float CloudOpacity = 1.0f;
		float CloudDistance = 80000.0f;
		float RiverMist = 0.6f;
		bool OrderIndependentBlending = true;
		float ParticleSize = 1.0f;
		float Lifetime = 1.0f;
		float Opacity = 1.0f;
		uint SurfaceOverride = 0;
	};

	struct alignas(16) Particle
	{
		float3 Position;
		float Age;
		float3 Velocity;
		float Lifetime;
		float3 Color;
		float Size;
		uint Type;
		float GroundZ;
		float Growth;
		float Opacity;
		float4 Extra;
	};
	static_assert(sizeof(Particle) == 80);

	struct alignas(16) SpawnEvent
	{
		float3 Position;
		uint FirstSlot;
		float3 Velocity;
		uint Surface;
		float2 Forward;
		float Strength;
		float Scale;
		uint Seed;
		uint Flags;
		uint SlotCount;
		float Clearance;
		uint LeafSlot;
		uint LeafCount;
		uint LeafKind;
		float WaterZ;
		float2 LandSlope;
		uint LeafEventFlags;
		float LeafPad;
	};
	static_assert(sizeof(SpawnEvent) == 96);

	struct alignas(16) CloudSprite
	{
		float3 Position;
		float HalfWidth;
		float HalfHeight;
		float BandTop;
		float BandHeight;
		float UStart;
		float UWidth;
		float Opacity;
		float Seed;
		float Softness;
		float2 Along;
		float HalfDepth;
		float Shade;
		uint32_t Kind = 0;  // 0 cloud sheet crossed planes, 1 river mist sheets, 2 camera-facing billboard
		uint32_t LightRow = 0;  // row of this smoke puff in smokeLight
		float RoofZ = 1.0e6f;   // roof a smoke puff thins out under, far above it when open
		float Pad = 0.0f;
	};
	static_assert(sizeof(CloudSprite) == 80);

	struct alignas(16) SmokeOccluder
	{
		float3 Position;
		float Radius;
		float Opacity;
		float RoofZ;
		float Pad[2] = {};
	};
	static_assert(sizeof(SmokeOccluder) == 32);

	static constexpr uint32_t kMaxMovers = 16;
	static constexpr uint32_t kMaxForces = 8;

	struct alignas(16) FrameData
	{
		float4 FogNearColor;
		float4 FogFarColor;
		float4 FogParams;
		float DeltaTime;
		float Gravity;
		uint EventCount;
		uint MaxParticles;
		float DustIntensity;
		float SnowIntensity;
		float SplashIntensity;
		float SizeScale;
		float LifetimeScale;
		float Opacity;
		float SoftDistance;
		uint FrameFlags;
		float2 Wind;
		float Time;
		float WadeIntensity;
		int32_t BlanketCell[2];
		int32_t FieldTile[2];
		float4 SurfaceParams;
		uint32_t SurfaceMasks[2];
		float2 WadeCounts;
		uint MoverCount;
		uint LeafBase;
		uint LeafMax;
		float LeafGroundTime;
		float LeafSizeScale;
		float LeafWind;
		float RenderHeight;
		uint LeafFlags;
		float4 Movers[kMaxMovers * 2];
		float4 FireflyParams;
		float4 Forces[kMaxForces * 2];
		float4 ForceParams;
	};
	static_assert(sizeof(FrameData) == 992);

	struct alignas(16) DyeFrameData
	{
		float2 Centre;
		float2 PreviousCentre;
		float Extent;
		float TexelSize;
		float FlowStep;
		float Diffusion;
		float Decay;
		uint BlobCount;
		float2 FlowOffset;
		float2 FlowSize;
		float2 Padding;
		float4 Blobs[8];
	};
	static_assert(sizeof(DyeFrameData) == 192);

	Settings settings;

	virtual void SetupResources() override;
	virtual void ClearShaderCache() override;
	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;
	/** @brief True when a placed fire with this base object gets the fire colour grade in the effect shader. */
	bool IsGradedFire(RE::FormID a_base) const;
	/** @brief Writes the fire colour grade for the effect and ember shaders; neutral while the feature is off. */
	void GetFireGrade(float& o_brightness, float& o_saturation, float4& o_tint) const;
	/** @brief Requests a particle clear: the GPU buffer is only aged by the simulate pass, so particles from the session being left would otherwise replay after a load. */
	virtual void GameReset() override
	{
		clearRequested = true;
		hasLastCamera = false;
		movers.clear();
		lastLeafTime = -1000.0f;
		nearbyActors.clear();
		forces.clear();
		batLocation = nullptr;
		batLocationFactor = 0.5f;
		wildlifeWorld = nullptr;
		wildlifeAllowed = true;
		cloudAnchors.clear();
		cloudSprites.clear();
		cloudWorld = nullptr;
		cloudScanTimer = 1.0f;
		cloudStaticsHidden = false;
		mistPatches.clear();
		mistWorld = nullptr;
		mistCity = false;
		mistMorning = 0.0f;
		smokePuffs.clear();
		smokeSources.clear();
		smokeHiddenRefs.clear();
		settlingRefs.clear();
		{
			std::scoped_lock lock(hitMutex);
			pendingHits.clear();
		}
		deferredHits.clear();
		pendingDeaths.clear();
		waitingDeaths.clear();
		recentExactHits.clear();
	}
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	void QueueFootstep(RE::ActorHandle a_actor, const RE::BSFixedString& a_tag);
	/** @brief Queues a melee hit for blast waves and blood in water. Called on the game thread from the impact manager's combat impact sink; the hit data is copied. */
	void QueueCombatImpact(const RE::HitData& a_hit);

	/** @brief Queues a melee hit Precision resolved with real collision: the contact point, the separating normal and the striking point's velocity.
	 *  Called from Precision's post-hit callback, possibly off the main thread. */
	void QueuePrecisionHit(const RE::NiPoint3& a_position, const RE::NiPoint3& a_normal, const RE::NiPoint3& a_velocity, const RE::HitData& a_hit);
	/** @brief Queues an actor that has just died, so its blood colours the water if it lies in it. Called on the game thread from the death event. */
	void QueueDeath(RE::ActorHandle a_actor);
	/** @brief Queues a ref whose 3D was just assigned; called from the SetLoaded3D detour, safe from any thread.
	 *  @param a_cloud The base is a mountain cloud static; these bypass the queue cap so a cell burst cannot drop them. */
	void QueueLoadedRef(RE::FormID a_formID, bool a_cloud);
	/** @brief Logs an effect mesh the engine spawns shortly after a player weapon hit, so an unexplained hit effect can be traced to its model. Called from the temporary particle effect spawner on any thread.
	 *  @param a_modelName The mesh path the engine is about to load.
	 *  @param a_position Where the effect is placed, in world space. */
	void NoteEffectSpawn(const char* a_modelName, const RE::NiPoint3& a_position);
	/** @brief Gives the water shader the blood dye field for the draw being set up. Called on the render thread from the water shader's geometry setup. */
	void BindWaterDye();
	void Render(RE::BSShaderAccumulator* a_accumulator);

private:
	struct PendingFootstep
	{
		RE::ActorHandle actor;
		uint32_t tagFlags;
	};

	struct WadeTravel
	{
		float distance = 0.0f;
		float speed = 0.0f;
		uint32_t frame = 0;
	};

	struct ActorBreath
	{
		float timer = 0.0f;
		float exhale = 0.0f;
		float emit = 0.0f;
		uint32_t frame = 0;
		bool breathes = false;
	};

	struct PendingHit
	{
		RE::NiPoint3 position;
		RE::NiPoint3 direction;
		RE::ActorHandle aggressor;
		RE::ActorHandle target;
		RE::ObjectRefHandle source;
		uint32_t flags = 0;
		bool exact = false;
		bool deferred = false;
	};

	struct ForceField
	{
		RE::NiPoint3 position;
		RE::NiPoint3 direction;
		float radius = 0.0f;
		float strength = 0.0f;
		float age = 0.0f;
		float lifetime = 0.0f;
		uint32_t key = 0;
	};

	struct DebugInfo
	{
		uint32_t eventsThisSecond = 0;
		uint32_t eventsLastSecond = 0;
		uint32_t wadesThisSecond = 0;
		uint32_t wadesLastSecond = 0;
		float secondTimer = 0.0f;
		uint64_t renderedFrames = 0;
		uint32_t leavesThisSecond = 0;
		uint32_t leavesLastSecond = 0;
		uint32_t ambientThisSecond = 0;
		uint32_t ambientLastSecond = 0;
		uint32_t ambientProbesThisSecond = 0;
		uint32_t ambientProbesLastSecond = 0;
		uint32_t ambientMissesThisSecond = 0;
		uint32_t ambientMissesLastSecond = 0;
		uint32_t ambientBareThisSecond = 0;
		uint32_t ambientBareLastSecond = 0;
		uint32_t firefliesThisSecond = 0;
		uint32_t firefliesLastSecond = 0;
		uint32_t hitsThisSecond = 0;
		uint32_t hitsLastSecond = 0;
		uint32_t exactHitsThisSecond = 0;
		uint32_t exactHitsLastSecond = 0;
		uint32_t woundsInWaterThisSecond = 0;
		uint32_t woundsInWaterLastSecond = 0;
		uint32_t pollenThisSecond = 0;
		uint32_t pollenLastSecond = 0;
		uint32_t gnatsThisSecond = 0;
		uint32_t gnatsLastSecond = 0;
		uint32_t wingedThisSecond = 0;
		uint32_t wingedLastSecond = 0;
		uint32_t mothLights = 0;
		uint32_t birdFlocks = 0;
		uint32_t batFlocks = 0;
		uint32_t emberSources = 0;
		uint32_t cloudAnchors = 0;
		uint32_t cloudSprites = 0;
		uint32_t mistPatches = 0;
		uint32_t smokePuffs = 0;
		uint32_t driftThisSecond = 0;
		uint32_t driftLastSecond = 0;
		float driftWind = 0.0f;
		uint32_t activeForces = 0;
		float daylight = 0.0f;
		std::string lastHit;
		float fireflyNight = 0.0f;
		float fireflySeason = 0.0f;
		float ambientWind = 0.0f;
		LeafCover lastAmbientCover;
		std::string lastAmbientTexture;
		std::string lastPlayerMaterial;
		Surface lastPlayerSurface = Surface::Hard;
		LeafCover lastPlayerLeaves;
		std::string lastPlayerTexture;
	};

	struct Mover
	{
		RE::NiPoint3 position;
		RE::NiPoint3 velocity;
		float radius;
		float height;
	};

	void BuildEvents(const RE::NiPoint3& a_cameraPosition);
	bool BuildEvent(const PendingFootstep& a_pending, const RE::NiPoint3& a_cameraPosition, SpawnEvent& a_event);
	void BuildWadeEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	void BuildBreathEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	void UpdateActorBreath(RE::Actor* a_actor, const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	void BuildMovers(const RE::NiPoint3& a_cameraPosition);
	void BuildAmbientEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	/**
	 * @brief Queues wind-blown snow drifting low over snowy land ahead of the camera.
	 * @param a_cameraPosition World eye position.
	 * @param a_deltaTime Simulation step in seconds.
	 */
	void BuildDriftEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	void BuildFireflyEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	float GetFireflyActivity();
	void GatherNearbyActors(const RE::NiPoint3& a_cameraPosition);
	void BuildHitEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	void BuildLifeEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	/** @brief Queues dust motes around the camera indoors while Interior Sun lets daylight in. */
	void BuildMoteEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	void AddForce(const RE::NiPoint3& a_position, const RE::NiPoint3& a_direction, float a_radius, float a_strength, float a_lifetime, uint32_t a_key = 0);
	void UpdateForces(float a_deltaTime);
	LeafCover GetLeafCover(RE::TESObjectCELL* a_cell, const RE::NiPoint3& a_position, std::string* o_dominant);
	const LeafCover& ClassifyLeafTexture(RE::TESLandTexture* a_texture);
	uint32_t ReserveSlots(uint32_t a_count);
	uint32_t ReserveLeafSlots(uint32_t a_count);
	FrameData BuildFrameData(float a_deltaTime, uint32_t a_eventCount) const;
	void Dispatch(float a_deltaTime, bool a_clear);

	void UpdateShaders();
	std::vector<std::pair<const char*, const char*>> GetFeatureDefines() const;

	std::mutex pendingMutex;
	std::vector<PendingFootstep> pendingFootsteps;
	std::mutex hitMutex;
	std::vector<PendingHit> pendingHits;
	void NoteWeaponHit(const RE::HitData& a_hit);
	std::mutex effectProbeMutex;
	std::chrono::steady_clock::time_point lastWeaponHitTime{};
	RE::NiPoint3 lastWeaponHitPosition{};
	bool weaponHitSeen = false;
	struct RecentEffect
	{
		std::string model;
		std::chrono::steady_clock::time_point time{};
		RE::NiPoint3 position{};
	};
	std::array<RecentEffect, 8> recentEffects;
	uint32_t recentEffectIndex = 0;
	std::unordered_map<std::string, uint32_t> effectSpawnCounts;
	std::unordered_set<uint32_t> reportedWeapons;
	float diagnosticTimer = 0.0f;
	std::vector<PendingHit> processingHits;
	std::vector<PendingHit> deferredHits;
	struct PendingDeath
	{
		RE::ActorHandle actor;
		float readyTime = -1.0f;
	};
	std::vector<PendingDeath> pendingDeaths;
	std::vector<PendingDeath> waitingDeaths;
	void BuildDeathLeaks(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	std::vector<std::pair<uint64_t, uint32_t>> recentExactHits;
	bool precisionFound = false;
	std::vector<ForceField> forces;
	float pollenBudget = 0.0f;
	float moteBudget = 0.0f;
	float driftBudget = 0.0f;
	float gnatBudget = 0.0f;
	float butterflyBudget = 0.0f;
	float mothBudget = 0.0f;
	float dragonflyBudget = 0.0f;
	std::vector<RE::NiPoint3> mothLights;
	struct MothLightTrack
	{
		RE::NiPoint3 anchor;
		float since = 0.0f;
		float seen = 0.0f;
	};
	std::unordered_map<const RE::NiLight*, MothLightTrack> mothLightTracks;
	void BuildMothEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime, float a_activity, float a_windStrength);
	float birdBudget = 0.0f;
	void BuildBirdEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime, float a_activity, float a_cameraYaw);
	float batBudget = 0.0f;
	const RE::BGSLocation* batLocation = nullptr;
	float batLocationFactor = 0.5f;
	/** @brief Sends out a few bats looping erratically at dusk, most of all around dungeons, ruins and towns. */
	void BuildBatEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime, float a_activity, float a_cameraYaw);
	const RE::TESWorldSpace* wildlifeWorld = nullptr;
	bool wildlifeAllowed = true;
	/** @brief False in skyless and otherworldly worldspaces (Apocrypha, Soul Cairn, Oblivion realms, Sovngarde), where no birds, bats or insects belong. */
	bool IsWildlifeWorld();
	float emberBudget = 0.0f;
	std::vector<RE::NiPoint4> emberSources;
	float emberScanTimer = 0.5f;
	bool emberFireModelsLoaded = false;
	std::unordered_map<std::string, float> emberFireModels;
	std::unordered_map<RE::FormID, float> emberFireBases;
	std::unordered_set<RE::FormID> fireBaseIds;
	std::atomic<bool> fireBasesReady = false;
	/** @brief Records every base object whose model is on the Snow Cover fire list, read-only afterwards so the render hook can look it up. */
	void BuildFireBases();
	struct SmokePuff
	{
		CloudSprite sprite{};
		RE::NiPoint3 velocity;
		float baseZ = 0.0f;
		float age = 0.0f;
		float lifetime = 1.0f;
		float radius = 20.0f;
		float startRadius = 20.0f;
		float entrainment = 0.2f;
		float opacity = 1.0f;
		float ceilingZ = std::numeric_limits<float>::max();
		float ceilingTimer = 0.0f;
		float roofFade = 1.0f;
		float originX = 0.0f;
		float originY = 0.0f;
	};
	std::vector<SmokePuff> smokePuffs;
	std::vector<SmokeOccluder> smokeOccluders;
	eastl::unique_ptr<Buffer> smokeOccluderBuffer;
	/** @brief Uploads the visible smoke puffs for the particle vertex shader, which dims fireflies and embers behind them; returns how many. */
	uint32_t UploadSmokeOccluders(ID3D11DeviceContext* a_context);
	/** @brief Height of the first collision straight above a_from within kSmokeCeilingReach, skipping hits closer than a_skipBelow (a forge hood or chimney mouth); FLT_MAX when open. */
	static float FindSmokeCeiling(const RE::NiPoint3& a_from, float a_skipBelow);
	std::vector<RE::NiPoint4> smokeSources;
	std::unordered_set<RE::FormID> smokeHiddenRefs;
	float smokeAcceptDistance = std::numeric_limits<float>::max();
	/** @brief Listed model radius of a placed fire on the Snow Cover fire list, 0 when a_base is not one. */
	float GetEmberFireRadius(RE::TESBoundObject* a_base);
	float smokeBudget = 0.0f;
	size_t smokeNextSource = 0;
	bool smokeActive = false;
	/** @brief Rises, spreads and drifts smoke puffs from the fires ScanEmberFires found outdoors. */
	void UpdateSmoke(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	/** @brief Shows or hides a fire's own smoke (its alpha-blended BSEffect particle systems), which the smoke puffs replace. */
	static void SetFireSmokeHidden(RE::NiAVObject* a_object, bool a_hidden);
	void UnhideAllFireSmoke();
	/** @brief Finds enabled placed refs near the player whose model is on the Snow Cover fire list; each source sits at the bottom of its additive flame shapes, not below the ref origin, w = flame spread. */
	void ScanEmberFires(const RE::NiPoint3& a_cameraPosition);
	/** @brief Sends embers up from the fires ScanEmberFires found. */
	void BuildEmberEvents(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	struct CloudAnchor
	{
		RE::NiPoint3 position;
		RE::NiMatrix3 rotate;
		float scale = 1.0f;
		uint32_t model = 0;
		float opacity = 1.0f;
	};
	std::unordered_map<RE::FormID, CloudAnchor> cloudAnchors;
	std::unordered_map<RE::FormID, int32_t> cloudBases;
	std::vector<CloudSprite> cloudSprites;
	std::vector<std::pair<float, uint32_t>> cloudOrder;
	std::vector<CloudSprite> cloudUpload;
	const RE::TESWorldSpace* cloudWorld = nullptr;
	float cloudScanTimer = 1.0f;
	bool cloudSpritesDirty = false;
	bool cloudFullScanPending = true;
	bool cloudStaticsHidden = false;
	bool cloudSheetTried = false;
	float cloudSheetAspect = 8.0f;
	winrt::com_ptr<ID3D11ShaderResourceView> cloudSheet;
	eastl::unique_ptr<Buffer> cloudBuffer;
	eastl::unique_ptr<Texture2D> smokeLight;
	winrt::com_ptr<ID3D11SamplerState> cloudSampler;
	winrt::com_ptr<ID3D11ShaderResourceView> mistTile;
	winrt::com_ptr<ID3D11SamplerState> mistSampler;
	winrt::com_ptr<ID3D11VertexShader> cloudVS;
	winrt::com_ptr<ID3D11PixelShader> cloudPS;
	winrt::com_ptr<ID3D11PixelShader> smokeLightPS;
	/** @brief Records a_ref if it is a mountain cloud static and hides its card; false while its 3D is missing or not yet placed, so the caller can retry. */
	bool TrackCloudRef(RE::TESObjectREFR* a_ref);
	std::mutex loadedRefMutex;
	std::vector<RE::FormID> loadedRefs;
	std::vector<RE::FormID> loadedCloudRefs;
	std::vector<std::pair<RE::FormID, uint32_t>> settlingRefs;
	/** @brief Hides the cloud cards and fire smoke of refs whose 3D just loaded, before the periodic scans reach them. */
	void HideLoadedRefs(const RE::NiPoint3& a_cameraPosition, bool a_clouds);
	eastl::unique_ptr<Texture2D> wboitAccumulation;
	eastl::unique_ptr<Texture2D> wboitRevealage;
	eastl::unique_ptr<Texture2D> wboitFront;
	winrt::com_ptr<ID3D11BlendState> wboitBlendState;
	winrt::com_ptr<ID3D11BlendState> frontBlendState;
	winrt::com_ptr<ID3D11BlendState> compositeBlendState;
	winrt::com_ptr<ID3D11VertexShader> compositeVS;
	winrt::com_ptr<ID3D11PixelShader> compositePS;
	bool wboitCreateFailed = false;
	bool wboitFrame = false;
	bool wboitDrawn = false;
	/** @brief Readies the order-independent accumulation targets for this frame; false keeps the sorted premultiplied path. */
	bool PrepareWBOIT();
	/** @brief Binds the accumulation targets (cleared on the frame's first draw) or the main target, with the matching blend state. */
	void BindParticleTargets(ID3D11DeviceContext* a_context, ID3D11RenderTargetView* a_mainTarget);
	/** @brief Resolves the accumulated clouds and particles over the main target. */
	void CompositeWBOIT();
	/** @brief Records the placed mountain cloud statics in loaded cells (kept for the session per worldspace) and hides their cards. */
	void ScanClouds();
	/** @brief Turns each recorded cloud into a row of world-fixed crossed-plane sprites along the card it replaces. */
	void BuildCloudSprites();
	/** @brief Shows or hides the cloud statics of every recorded anchor whose 3D is loaded. */
	void SetCloudStaticsHidden(bool a_hidden);
	/** @brief Draws the cloud sprites into the main target, back to front, or into the order-independent accumulation targets. */
	void RenderClouds(const RE::NiPoint3& a_cameraPosition);
	bool LoadCloudSheet();
	struct MistPatch
	{
		CloudSprite sprite{};
		RE::NiPoint3 velocity;
		float waterZ = 0.0f;
		float age = 0.0f;
		float lifetime = 1.0f;
		float opacity = 1.0f;
		float presence = 1.0f;
		float checkTimer = 1.0f;
		bool onWater = true;
	};
	std::vector<MistPatch> mistPatches;
	const RE::TESWorldSpace* mistWorld = nullptr;
	bool mistCity = false;
	float mistMorning = 0.0f;
	/** @brief Keeps low mist patches drifting on open water around the camera on early mornings. */
	void UpdateRiverMist(const RE::NiPoint3& a_cameraPosition, float a_deltaTime);
	std::vector<std::pair<const char*, const char*>> GetPixelDefines() const;
	std::vector<SpawnEvent> frameEvents;
	std::unordered_map<RE::FormID, WadeTravel> wadeTravel;
	std::unordered_map<RE::FormID, ActorBreath> actorBreath;
	std::vector<RE::NiPointer<RE::Actor>> nearbyActors;
	bool testBurstQueued = false;
	uint32_t leafOverride = 0;
	bool highlightDebris = false;

	eastl::unique_ptr<Buffer> particleBuffer;
	eastl::unique_ptr<Buffer> eventBuffer;
	eastl::unique_ptr<ConstantBuffer> frameConstants;

	winrt::com_ptr<ID3D11SamplerState> linearSampler;
	winrt::com_ptr<ID3D11BlendState> blendState;
	winrt::com_ptr<ID3D11RasterizerState> rasterizerState;
	winrt::com_ptr<ID3D11DepthStencilState> depthStencilState;

	winrt::com_ptr<ID3D11ComputeShader> spawnCS;
	winrt::com_ptr<ID3D11ComputeShader> simulateCS;
	winrt::com_ptr<ID3D11VertexShader> particleVS;
	winrt::com_ptr<ID3D11PixelShader> particlePS;
	Util::AsyncShaderSet shaders;
	bool shadersQueued = false;
	struct DyeLeak
	{
		RE::NiPoint3 position;
		float start = 0.0f;
		float radius = 0.0f;
		float duration = 1.0f;
		float rate = 0.0f;
		bool green = false;
	};
	eastl::unique_ptr<Texture2D> dyeTextures[2];
	eastl::unique_ptr<ConstantBuffer> dyeConstants;
	eastl::unique_ptr<ConstantBuffer> dyeWaterConstants;
	winrt::com_ptr<ID3D11ComputeShader> dyeCS;
	std::vector<DyeLeak> dyeLeaks;
	float2 dyeCentre{};
	float dyeEndTime = -1000.0f;
	uint32_t dyeCurrent = 0;
	bool dyeActive = false;
	bool PrepareWaterDye();
	void UpdateWaterDye(float a_deltaTime);
	void StopWaterDye();

	std::unordered_map<RE::BGSTextureSet*, LeafCover> leafTextureCache;
	std::vector<Mover> movers;

	uint32_t nextSlot = 0;
	uint32_t nextLeafSlot = 0;
	uint32_t eventSeed = 0x1234567u;
	float simulationTime = 0.0f;
	float lastSpawnTime = -1000.0f;
	float lastLeafTime = -1000.0f;
	float ambientBudget = 0.0f;
	float fireflyBudget = 0.0f;
	RE::NiPoint3 lastCameraPosition;
	bool hasLastCamera = false;
	bool clearRequested = true;
	uint32_t lastRenderedFrame = UINT32_MAX;

	DebugInfo debug;
};

#pragma warning(pop)
