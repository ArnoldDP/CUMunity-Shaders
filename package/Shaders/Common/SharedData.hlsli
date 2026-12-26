#ifndef __SHARED_DATA_DEPENDENCY_HLSL__
#define __SHARED_DATA_DEPENDENCY_HLSL__

#ifdef REVERSE_Z
#	define SCENE_DEPTH_FORMAT float
#else
#	define SCENE_DEPTH_FORMAT unorm float
#endif

#include "Common/FrameBuffer.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"

namespace SharedData
{
	static const uint TonemapOwnerVanilla = 0;
	static const uint TonemapOwnerPostProcessing = 1;
	static const uint TonemapOwnerEffects11 = 2;
	static const uint TonemapOwnerPostProcessingFallback = 3;

	cbuffer SharedData : register(b5)
	{
		float4 WaterData[25];
		float4 DirLightDirection;
		float4 DirLightColor;
		float4 SunDirection;
		float4 SunColor;
		float4 MasserDirection;
		float4 MasserColor;
		float4 SecundaDirection;
		float4 SecundaColor;
		float4 CameraData;
		float4 BufferDim;
		float Timer;
		uint FrameCount;
		uint FrameCountAlwaysActive;
		bool InInterior;  // If the current cell is an interior
		bool HasDirectionalShadows;
		bool InMapMenu;           // If the world/local map is open (note that the renderer is still deferred here)
		bool HideSky;             // HideSky flag in WorldSpace, e.g. Blackreach
		float MipBias;            // Offset to mip level for TAA sharpness
		float WaterSystemHeight;  // TES::GetWaterHeight in camera-relative Z; -FLT_MAX when no water body found
		uint PostWaterComposite;
		uint ResetHistory;
		uint TonemapOwner;
		float4 AmbientSHR;
		float4 AmbientSHG;
		float4 AmbientSHB;
		float4 HDRData;
		float PreExposure;
		float RcpPreExposure;
		float PreviousPreExposure;
		float PreExposureHistoryRatio;
		float3 WorldEyePosition;  // Eye of the main world view
		bool FirstPersonView;     // The first-person pass is drawing
	};

	struct GrassLightingSettings
	{
		float Glossiness;
		float SpecularStrength;
		float SubsurfaceScatteringAmount;
		bool OverrideComplexGrassSettings;

		float BasicGrassBrightness;
		float ComplexGrassThreshold;
		// Only read by the GRASS_OPTIMIZATIONS permutation, for grass drawn with an LOD mesh.
		float MidLODBrightness;
		float FarLODBrightness;
		float PBRWrappedLightingAmount;
		float SubsurfaceBalance;
		float CanopyOcclusion;
		float ClumpShading;
	};

	struct CPMSettings
	{
		bool EnableComplexMaterial;
		bool EnableParallax;
		bool EnableTerrainParallax;
		bool EnableHeightBlending;
		bool EnableShadows;
		bool EnableParallaxWarpingFix;
		uint2 pad0;
	};

	struct CubemapCreatorSettings
	{
		uint Enabled;
		uint EnabledSSR;
		uint2 pad0;

		float4 CubemapColor;
	};

	struct TerraOccSettings
	{
		bool EnableTerrainShadow;
		float3 Scale;
		float2 ZRange;
		float2 Offset;
		float ZBlur;
		float3 pad0;
	};

	struct LightLimitFixSettings
	{
		uint EnableLightsVisualisation;
		uint LightsVisualisationMode;
		float2 pad0;
		uint4 ClusterSize;
		uint EnableContactShadows;
		uint ContactShadowMaxSteps;
		float ContactShadowMaxDistance;
		float ContactShadowLength;
		float ContactShadowDepthThickness;
		float ContactShadowStrength;
		uint EnableLocalShadows;
		uint LocalShadowSamples;
		float LocalShadowFilterRadius;
		float LocalShadowTexelSize;
		uint ContactShadowSubSamples;
		uint pad1;
	};

	struct WetnessEffectsSettings
	{
		row_major float4x4 OcclusionViewProj;

		float Time;
		float Raining;
		float Wetness;
		float PuddleWetness;

		bool EnableWetnessEffects;
		float MaxRainWetness;
		float MaxPuddleWetness;
		float MaxShoreWetness;

		uint ShoreRange;
		float PuddleRadius;
		float PuddleMaxAngle;
		float PuddleMinWetness;

		float MinRainWetness;
		float SkinWetness;
		float WeatherTransitionSpeed;
		bool EnableRaindropFx;

		bool EnableSplashes;
		bool EnableRipples;
		uint EnableVanillaRipples;
		float RaindropFxRange;

		float RaindropGridSizeRcp;
		float RaindropIntervalRcp;
		float RaindropChance;
		float SplashesLifetime;

		float SplashesStrength;
		float SplashesMinRadius;
		float SplashesMaxRadius;
		float RippleStrength;

		float RippleRadius;
		float RippleBreadth;
		float RippleLifetimeRcp;
		float TopDownVisibility;

		float WallRainDensity;
		float WallRainDropSize;
		float WallRainSpeed;
		float WallRainLayering;

		float WallRainNormalStrength;
		float WallRainWetness;
		float WallRainDarkening;
		bool EnableWallRain;

		float WallRainTrailLength;
		float3 WallRainPad;

		float4 LoadedArea;  // xy: world centre of the loaded cells, z: half their side
	};

	struct SkylightingSettings
	{
		row_major float4x4 OcclusionViewProj;
		row_major float4x4 ZenithViewProj;
		float4 OcclusionSHBasis4Pi;  // SH basis of the occlusion direction, times 4 pi (Monte Carlo weight)

		float4 PosOffset;   // xyz: cell origin in camera model space
		uint4 ArrayOrigin;  // xyz: array origin
		int4 ValidMargin;

		float3 ZenithOffset;  // eye movement since the zenith capture
		uint ZenithValid;

		float MinDiffuseVisibility;
		float MinSpecularVisibility;
		uint AccumulateOcclusion;  // 0 on zenith frames, whose capture is not a sky visibility sample
		uint pad0;
	};

	struct CloudShadowsSettings
	{
		float Opacity;
		float Scattering;
		float2 pad0;
	};

	struct LODBlendingSettings
	{
		float LODTerrainBrightness;
		float LODObjectBrightness;
		float LODObjectSnowBrightness;
		bool DisableTerrainVertexColors;
		float LODTerrainGamma;
		float LODObjectGamma;
		float LODObjectSnowGamma;
		float pad0;
	};

	struct HairSpecularSettings
	{
		uint Enabled;
		float HairGlossiness;
		float SpecularMult;
		float DiffuseMult;
		uint EnableTangentShift;
		float PrimaryTangentShift;
		float SecondaryTangentShift;
		float HairSaturation;
		float SpecularIndirectMult;
		float DiffuseIndirectMult;
		float BaseColorMult;
		float Transmission;
		uint EnableSelfShadow;
		float SelfShadowStrength;
		float SelfShadowExponent;
		float SelfShadowScale;
		uint HairMode;  // 0: Kajiya-Kay, 1: Marschner
		uint3 pad;
	};

	/** @brief Terrain Variation feature settings. */
	struct TerrainVariationSettings
	{
		uint enableMeshSupport;  ///< 1 = apply variation to landscape-textured meshes.
		uint3 pad;
	};

	struct IBLSettings
	{
		uint EnableIBL;
		uint PreserveFogLuminance;
		uint UseStaticIBL;
		float DALCAmount;
		float EnvIBLScale;
		float SkyIBLScale;
		float EnvIBLSaturation;
		float SkyIBLSaturation;
		float FogAmount;
		uint DALCMode;       // 0: Luminance Ratio, 1: Color Ratio, 2: DALC + Sky, 3: DALC + Sky (Directional)
		uint ENBSkyFalloff;  // Effects 11 owns IBL: darken sky irradiance from below
		float SkySpecularIBLScale;
		uint EnableReflectionFallback;
		float ReflectionFallbackDistance;
		float pad0;
		float pad1;
	};

	struct ExtendedTranslucencySettings
	{
		uint MaterialModel;  // [0,1,2,3] The MaterialModel
		float Reduction;     // [0, 1.0] The factor to reduce the transparency to matain the average transparency [0,1]
		float Softness;      // [0, 2.0] The soft remap upper limit [0,2]
		float Strength;      // [0, 1.0] The inverse blend weight of the effect
	};

	struct LinearLightingSettings
	{
		uint isMainOrLoadingMenu;
		float diffuseGamma;
		float directionalLightMult;
		float pointLightMult;
		float ambientMult;
		float glowmapMult;
		float effectLightingMult;
		float membraneEffectMult;
		float bloodEffectMult;
		float projectedEffectMult;
		float deferredEffectMult;
		float otherEffectMult;
		float particleEffectMult;
		float lightSpriteEffectMult;
		float fireEffectMult;
		float fireEffectCurve;
		float diffuseCurve;
		float diffuseWhiteReflectance;
		float waterGamma;
		float pad;
	};

	struct ENBSettings
	{
		uint Enable;
		float ColorPow;
		float LightSpriteIntensity;
		float FireIntensity;

		float FireCurve;
		float PBRColorPow;
		float2 pad0;

		float CloudsCurve;
		float CloudsDesaturation;
		float CloudsEdgeIntensity;
		float CloudsEdgeMoonMultiplier;

		uint UseProceduralGradientWeights;
		float ProceduralGradientWeightCurve;
		float LightSpriteCurve;
		uint EnableParticle;

		float ParticleIntensity;
		float ParticleLightingInfluence;
		float ParticleAmbientInfluence;
		float ParticlePointLightingInfluence;

		uint EnableVolumetricRays;
		float VolumetricRaysIntensity;
		float VolumetricRaysDensity;
		float VolumetricRaysSkyColorAmount;

		float VolumetricRaysDesaturation;
		float3 VolumetricRaysColorFilter;

		uint EnableWater;
		float WaterWavesAmplitude;
		float WaterMuddiness;
		float WaterSunLightingMultiplier;

		float WaterSunSpecularMultiplier;
		float WaterFresnelMin;
		float WaterFresnelMax;
		float WaterFresnelMultiplier;

		float WaterReflectionAmount;
		float WaterPad0;
		float WaterPad1;
		float WaterPad2;

		uint EnableCloudsScattering;
		float SkyScatteringIntensity;
		float SkyScatteringShadowAmount;
		float SkyScatteringAmount;

		float3 SkyScatteringColor;
		float SkyScatteringDustDarkening;

		float3 SkyScatteringDustTint;
		float SkyScatteringDustVolume;

		float3 SkyScatteringSunDirection;
		float SkyScatteringSunVisibility;

		float SkyScatteringHorizonRange;
		float SkyScatteringAtmosphereThickness;
		float SkyScatteringAirGlowIntensity;
		float SkyScatteringAirGlowRange;

		float SkyScatteringSunGlowIntensity;
		float SkyScatteringSunGlowRange;
		float SkyScatteringMoonGlowAmount;
		float SkyScatteringMoonGlowRange;

		float SkyScatteringSunIntensity;
		float CloudsLightingSunIntensity;
		float CloudsLightingMoonIntensity;
		uint EnableCloudsLightingFromMoon;

		uint CalculateCloudsEdgeFromScattering;
		float CloudsLightingDesaturation;
		float CloudsLightingForwardScattering;
		float CloudsLightingDensity;

		float3 CloudsColorFilter;
		float CloudsIntensity;

		float CloudsVertexAlphaBoost;
		float CloudsEdgeClamp;
		float CloudsEdgeFadePower;
		float SunBillboardTan;

		float MasserBillboardTan;
		float SecundaBillboardTan;
		float SkyScaleMultiplier;
		float SkyScatteringPad1;

		float3 VolumetricFogColorFilter;
		float VolumetricFogIntensity;

		float VolumetricFogCurve;
		float VolumetricFogOpacity;
		float VolumetricFogShadowAmount;
		uint VolumetricFogEnableLighting;

		float3 VolumetricRaysSkyColor;
		uint VolumetricFogEnableShadows;

		float StarsCurve;
		float StarsIntensity;
		float MoonCurve;
		uint EnableAnimatedStars;

		float StarsAnimationTime;
		float StarsAnimationDensity;
		float StarsAnimationIntensity;
		uint FixBlackCrush;

		uint VolumetricRaysSampleCount;
		uint GameVolumetricRaysDisableDithering;
		float2 GameVolumetricRaysPad0;

		float3 GameVolumetricRaysSunColor;
		float GameVolumetricRaysCustomContribution;

		float3 GameVolumetricRaysCustomColor;
		float GameVolumetricRaysPad1;
	};
	struct TerrainBlendingSettings
	{
		uint Enabled;
		uint3 _padding;
	};

	struct FireColorSettings
	{
		float ColorPreservation;
		float Brightness;
		float Saturation;
		float pad0;
		float4 Tint;
	};

	struct ViewAtmosphereSettings
	{
		uint enabled;
		uint nearPixelSize;
		uint nearSlices;
		uint middlePixelSize;
		uint middleSlices;
		uint distantPixelSize;
		uint distantSlices;
		uint historyMissSamples;
		float nearRange;
		float localRange;
		float historyWeight;
		float sampleJitter;
		float shadowBias;
		float depthDistribution;
		float lookupJitter;
		float padding;
	};

	struct ExponentialHeightFogSettings
	{
		uint enabled;
		uint useDynamicCubemaps;
		float startDistance;
		float fogHeight;
		float fogHeightFalloff;
		float fogDensity;
		float fogHeight2;
		float fogHeightFalloff2;
		float fogDensity2;
		float directionalInscatteringMultiplier;
		float directionalInscatteringAnisotropy;
		uint useSkyIBL;
		float4 inscatteringTint;
		float cubemapMipLevel;
		float sunlightAttenuationAmount;
		uint respectVanillaFogFade;
		uint disableVanillaFog;
		float4 fogInscatteringColor;
		float originalFogColorAmount;
		uint volumetricFogEnabled;
		float volumetricFogStartDistance;
		float volumetricFogNearFadeInDistance;
		float4 volumetricFogAlbedo;
		float4 volumetricFogEmissive;
		float volumetricDirectionalScatteringIntensity;
		float volumetricSkyLightingIntensity;
		float volumetricFogScatteringDistribution;
		float volumetricFogExtinctionScale;
		float volumetricLocalLightScatteringIntensity;
		float volumetricFogNoiseScale;
		float volumetricFogNoiseThreshold;
		float valleyMistDensity;
		float3 volumetricFogNoiseVelocity;
		float valleyMistThickness;
		uint useVanillaFogSettings;
		float vanillaFogMaxOpacity;
		float vanillaFogDensity;
		float vanillaFogNear;
		float vanillaFogFar;
		float vanillaFogPower;
		float vanillaFogStrength;
		float valleyMistDepth;
		float4 vanillaFogNearColor;
		float4 vanillaFogFarColor;
		float fogLightingInfluence;
		float distanceHazeMaxOpacity;
		float distanceHazeStartDistance;
		float distanceHazeFadeDistance;
		float4 originalFogColorOverride;
		float interiorFogStrength;
		float interiorFogBrightness;
		float2 valleyMistHeightRange;
		float4 interiorFogTint;
	};

	struct TruePBRSettings
	{
		float VertexAOStrength;
		uint EnableMicroShadows;
		float MicroShadowStrength;
		uint EnableMultiScatter;
		uint EnableHorizonOcclusion;
		uint3 pad;
	};

	struct SkinData
	{
		float4 skinParams;
		float4 skinParams2;
		float4 skinDetailParams;
		float4 sssParams;
		float4 fuzzParams;
		float4 physicalParams;
		float4 wetParams;
		float4 shadowParams;
		float4 eyeParams;  // Eyes only, from the common settings. x: eyelid shadow strength; y: how far shading uses the smooth eyeball normal
	};

	struct VanillaFresnelSettings
	{
		uint Enable;
		uint EnableGGX;
		uint EnableDynamicCubemapsConversion;
		float RoughnessMultiplier;
		float SpecularRoughnessBlend;
		float BaseF0Multiplier;
		float MinF0;
		float CubemapToF0Multiplier;
		float ComplexMaterialF0Multiplier;
		float3 pad;
	};

	struct SnowCoverSettings
	{
		float Month;
		float TimeSnowing;
		float SnowingDensity;
		float SeasonalAltitude;

		uint EnableExpensiveFoliage;
		float SnowHeightOffset;
		uint2 pad;

		float RooftopSnow;
		float RooftopHeight;
		float RooftopExposure;
		uint pad1;

		uint EnableSnowCover;
		uint AffectGrassTint;
		uint AffectTreeTint;
		float FoliageHeightOffset;

		float UVScale;
		float peakMainAngle;
		float peakAltAngle;
		float minAngle;

		float maxAngle;
		float mainSpec;
		float altSpec;
		float mapZscale;

		float2 mapScale;
		float2 mapOffset;

		float4 Glint;
		float4 MainTint;
		float4 AltTint;

		float BlendSmoothness;
		float WeatherFadeStart;
		float WeatherFadeEnd;
		float ObjectFadeStart;

		float ObjectFadeEnd;
		float ObjectFadeAmount;
		uint2 pad2;

		uint FireMeltCount;
		float FireMeltStrength;
		float FireMeltRadiusScale;
		uint pad3;
		float4 FireMeltSpheres[8];
		int2 LandscapeGridOrigin;
		uint LandscapeGridWidth;
		uint LandscapeMaterialMode;
	};

	struct VolumetricLightingSettings
	{
		float GodRayGain;
		float GodRayExponent;
		float2 pad0;
	};

	struct ExtendedHorizonSettings
	{
		float farWaterDistance;
		float3 pad;
	};

	struct HairBacklightingSettings
	{
		uint Enable;
		float Strength;
		float ScatterWidth;
		float EdgeFalloff;
		float InteriorGlow;
		float Absorption;
		float DarkBoost;
		float DarkThreshold;
		float HeadOcclusion;
		uint3 pad;
	};

	struct PhysSkyData
	{
		// DYNAMIC
		float2 texDim;
		float2 rcpTexDim;  //
		float2 frameDim;
		float2 rcpFrameDim;  //

		float zCameraPlanet;
		float3 sunDir;  //
		float3 sunlightColor;
		float trMix;  //
		float3 masserDir;
		float apLumMix;  //
		float3 masserColor;
		float apTrMix;  //
		float3 secundaDir;
		float sunDiskCos;  //
		float3 secundaColor;

		// GENERAL
		uint enabled;  //
		uint directionalLightEnabled;
		float vanillaMix;

		// WORLD
		float zBottom;
		float rPlanet;  //
		float rAtmosphere;
		float3 groundAlbedo;  //

		// ATMOSPHERE
		float2 cloudShadowRemapRange;

		float aerosolFalloff;
		float aerosolPhaseG;  //
		float3 aerosolScatter;
		uint halfResApShadow;  //
		float3 aerosolAbsorption;

		float rayleighFalloff;
		float3 rayleighScatter;  //

		float ozoneAltitude;  //
		float ozoneThickness;
		float3 ozoneAbsorption;  //

		// CLOUDS (VANILLA)
		uint enableVanillaClouds;
		float cloudRelightMix;
		float cloudOriginalMix;
		float silverLiningMix;  //
		float silverLiningSpread;

		// VOLUMETRIC CLOUDS
		uint enableVolumetricClouds;
		float shadowVolumeRange;
		float lowestCloudAltitude;  //
		float highestCloudAltitude;
		float3 volCloudScatter;  //
		uint volCloudUseSun;
		float3 volCloudAbsorption;  //
		float volCloudLowBottom;
		float volCloudLowThickness;

		// SETTINGS
		uint lightSkyStatics;
		float skyStaticsBrightness;  //
		float4 lightningPositionRadius;
		float4 lightningEndPosition;
		float4 lightningColorIntensity;
		float4 lightningControl;
		float4 lightningPhotometry;
		float4 lightningPlacement;
		float4 lightningChannelEmitter;
		float4 lightningPreparationPositionRadius;
		float4 lightningPreparationControl;  // base mode, history valid, active mask lane, preparing
		float4 diskAngularRadius;            // Sun, Masser, Secunda, directional light
		float3 dirLightBodyDir;
		uint dirLightDiskIndex;
		float4 dirLightDisc;
		float4 diskBillboardScale;
		float4 moonDiscRadiance[2];  // Masser, Secunda; w = 0: rgb is radiance per texture colour, 1: rgb is mean * solid angle / light Y for the glare tint, -1: vanilla
		float4 dirLightDiskSinCos;   // xy = sin/cos(diskAngularRadius.w)
	};

	struct RealRainSettings
	{
		uint Enable;
		float MotionStretch;
		float MotionTransparency;
		float FallPhase;
		float4 TextureBounds;
		float2 TextureRadiusScale;
		float RainVisibility;
		float ShellVisibility;
		float4 DropVelocity;
		float RainRate;
		float ShellDensity;
		float Storminess;
		float CurtainChance;      // Share of gust squares whose sheet is a curtain
		float4 Gust;              // xy: air drift with the wind, m; z: gust time, s; w: gust strength
		float4 Wind;              // xy: direction the wind blows towards; z: speed, m/s; w: gust at the camera
		float4 GustPush;          // xy: drop push so far, game units; zw: its velocity, game units/s
		float4 WindSwing;         // xy: mean wind direction; z: storm swing amplitude, radians; w: unused
		float4 CameraVelocity;    // xy: eased horizontal camera velocity, game units per real second; zw: unused
		float4 MotionHistory;     // x: real s since the newest history sample; y: samples per real s; z: samples filled; w: unused
		float4 SkyUpper;          // rgb: weather's upper sky colour, scene space; w: 1 when set (exteriors)
		float4 SkyHorizon;        // rgb: weather's horizon colour, scene space; w: unused
		float4 CloudColor;        // rgb: vanilla cloud layers' mean colour, scene space; w: their cover, 0-1
		uint LightCount;          // Lights in LightPosition and LightColor
		float CurtainStrength;    // Times the weather's rain a curtain's core holds
		float ShellOverlap;       // Streaks a near shell pixel tests per drop size; the far shell tests one fewer
		float RainContrast;       // Contrast between the ground and sky a near drop shows; 1 is physical
		float4 ShellClasses[3];   // Rain shells' drop size classes: x: fall speed scale; y: cross-section, m^2/m^3; z: drops per m^3; w: diameter span
		float4 ShellRain;         // x: drop size distribution slope, 1/mm; y: all shell classes' cross-section, m^2/m^3; zw: unused
		float4 LightPosition[8];  // xyz: world position, game units; w: falloff softening, game units^2
		float4 LightColor[8];     // rgb: colour, scene space; w: fade
	};

	struct ProceduralNightSkySettings
	{
		uint enabled;
		float starIntensity;
		float starTwinkle;
		float radianceLimit;

		float3 auroraLowColor;
		float auroraIntensity;

		float3 auroraHighColor;
		float auroraTime;

		float auroraLighting;
		float galaxyIntensity;
		float galaxyDust;
		uint galaxyProcedural;

		float3 shootingStarHead;
		float shootingStarIntensity;

		float3 shootingStarTail;
		float shootingStarWidth;

		uint galaxyStyle;
		float3 galaxyPad;
	};

	struct NightEyeSettings
	{
		float4 Eye;
		float4 Actor;
		float4 Enemy;
		float4 Ally;
		float4 Neutral;
	};

	struct WaterCustomizationSettings
	{
		float Brightness;
		float ReflectionAmount;
		float RefractionAmount;
		float SunSpecularMultiplier;
		float WaveAmplitude;
		float FresnelMin;
		float FresnelMax;
		float Muddiness;
		float CausticsStrength;
		float CausticsTiling;
		float CausticsSpeed;
		float CausticsDispersion;
		float ParallaxStrength;
		uint ParallaxQuality;
		uint TracedReflections;
		uint ProbeLitFallback;
	};

	struct EyeShadingSettings
	{
		float CorneaRoughness;
		float CorneaReflectance;
		float IrisDepth;
		float ScleraOcclusion;
	};

	struct IceCoverSettings
	{
		uint LakeCount;
		float Hours;
		float RefreezeHours;
		float Opacity;

		int2 Origin;
		int2 LandOrigin;

		uint LandSize;
		uint FarIce;
		float SeaHeight;
		float IceAltitude;

		uint4 ValidBlocks[2];

		float4 LakeBounds[16];
		float4 LakeHeights[4];
		float4 LakeShelves[4];
		float4 LakeLevels[4];
	};

	struct WaterEffectsSettings
	{
		uint Underwater;
		float Clarity;
		float ColorShift;
		float DepthDarkening;
		float ShaftIntensity;
		float ShaftLength;
		uint ShaftSteps;
		float SurfaceHeight;
		float4 EyePosition;
		row_major float4x4 ViewProjInverse;
	};

	struct RadianceCascadesSettings
	{
		uint ReplaceAmbient;
		float AmbientKept;
		float Cover;  // the ambient is replaced over saturate(Cover - distance * Fade) of a pixel
		float Fade;
		uint3 FarDims;  // far layer cells per axis, zero while it is not there for forward passes to read (RadianceCascades/ForwardProbes.hlsli)
		float FarSky;   // share of the sky the far layer already holds
	};

	struct PhysicalWaterSettings
	{
		float4 ShallowWindow;    // Physical Water's flow simulation: xy = its window's south-west corner, game units; z = 1 / its size; w = 1 while it takes over rapids meshes
		float ShallowLevelBase;  // metres; the water levels in its cover are relative to it
		float FlowClock;         // Physical Water's seconds, looping after 1024 (PhysicalWater::kLoopPeriod)
		float2 Pad0;
	};

	struct ProceduralSunSettings
	{
		uint enabled;
		float sunDiskCos;
		float diskIntensity;
		float edgeSoftness;

		uint haloEnabled;
		float sunHaloCos;
		float haloIntensity;
		float haloFalloff;

		float cloudOcclusionStrength;
		float sunQuadModelRadius;
		float2 pad0;
	};

	struct SoftBodySettings
	{
		float PressureBlanch;  // 0 .. 1: how pale fully pressed skin turns
		uint DebugView;        // 0 off, 1 pressure, 2 stretch, 3 curve weight
		float2 pad;
	};

	struct SnowBlanketSettings
	{
		float4 Fade;  // Blanket centre in world units, then the player fade's scale and offset; zero while off
	};

	struct AtmosphericOpticsSettings
	{
		float4 Crystals;  // x: ring, y: plates, z: columns, w: parhelic band, each 0..1
		float4 Look;      // x: washout, y: plate wobble, z: strength (0 = off), w: sun halo brightness
		float Time;
		uint Enabled;
		float2 MoonLight;  // x: Masser, y: Secunda, phase and fade
		float4 Moons;      // x: droplet size in micrometres, y: corona strength, z: pillar brightness, w: moon halo brightness
	};

	cbuffer FeatureData : register(b6)
	{
		GrassLightingSettings grassLightingSettings;
		CPMSettings extendedMaterialSettings;
		CubemapCreatorSettings cubemapCreatorSettings;
		TerraOccSettings terraOccSettings;
		LightLimitFixSettings lightLimitFixSettings;
		WetnessEffectsSettings wetnessEffectsSettings;
		SkylightingSettings skylightingSettings;
		CloudShadowsSettings cloudShadowsSettings;
		LODBlendingSettings lodBlendingSettings;
		HairSpecularSettings hairSpecularSettings;
		TerrainVariationSettings terrainVariationSettings;
		IBLSettings iblSettings;
		ExtendedTranslucencySettings extendedTranslucencySettings;
		LinearLightingSettings linearLightingSettings;
		ENBSettings enbSettings;
		TerrainBlendingSettings terrainBlendingSettings;
		ExponentialHeightFogSettings exponentialHeightFogSettings;
		TruePBRSettings truePBRSettings;
		SkinData skinData;
		VanillaFresnelSettings vanillaFresnelSettings;
		SnowCoverSettings snowCoverSettings;
		VolumetricLightingSettings volumetricLightingSettings;
		ExtendedHorizonSettings extendedHorizonSettings;
		HairBacklightingSettings hairBacklightingSettings;
		RealRainSettings realRainSettings;
		NightEyeSettings nightEyeSettings;
		ProceduralNightSkySettings proceduralNightSkySettings;
		FireColorSettings fireColorSettings;
		PhysSkyData physSkyData;
		ViewAtmosphereSettings viewAtmosphereSettings;
		WaterCustomizationSettings waterCustomizationSettings;
		EyeShadingSettings eyeShadingSettings;
		IceCoverSettings iceCoverSettings;
		WaterEffectsSettings waterEffectsSettings;
		RadianceCascadesSettings radianceCascadesSettings;
		PhysicalWaterSettings physicalWaterSettings;
		SoftBodySettings softBodySettings;
		ProceduralSunSettings proceduralSunSettings;
		AtmosphericOpticsSettings atmosphericOpticsSettings;
		SnowBlanketSettings snowBlanketSettings;
	};

	Texture2D<float4> DepthTexture : register(t17);

	// Get a int3 to be used as texture sample coord. [0,1] in uv space
	int3 ConvertUVToSampleCoord(float2 uv)
	{
		uv = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv);
		return int3(uv * BufferDim.xy, 0);
	}

	// Get a raw depth from the depth buffer. [0,1] in uv space
	float GetDepth(float2 uv)
	{
		return DepthTexture.Load(ConvertUVToSampleCoord(uv)).x;
	}

	float GetScreenDepth(float depth)
	{
#ifdef REVERSE_Z
#	if defined(PSHADER) || defined(VSHADER)
		if (!FrameBuffer::IsReverseProjection())
			return (CameraData.w / (-depth * CameraData.z + CameraData.x));
#	endif
		return (CameraData.w / (depth * CameraData.z + CameraData.y));
#else
		return (CameraData.w / (-depth * CameraData.z + CameraData.x));
#endif
	}

	float4 GetScreenDepths(float4 depths)
	{
#ifdef REVERSE_Z
#	if defined(PSHADER) || defined(VSHADER)
		if (!FrameBuffer::IsReverseProjection())
			return (CameraData.w / (-depths * CameraData.z + CameraData.x));
#	endif
		return (CameraData.w / (depths * CameraData.z + CameraData.y));
#else
		return (CameraData.w / (-depths * CameraData.z + CameraData.x));
#endif
	}

	float GetScreenDepth(float2 uv)
	{
		float depth = GetDepth(uv);
		return GetScreenDepth(depth);
	}

	// Share of the game's ambient Radiance Cascades leaves at a camera-relative position; whole again past the reach of an interior's voxel layer.
	float GetAmbientKept(float3 positionMS)
	{
		return lerp(1.0, radianceCascadesSettings.AmbientKept, saturate(radianceCascadesSettings.Cover - length(positionMS) * radianceCascadesSettings.Fade));
	}

	static const float WaterBlendWidth = 0.25;
	static const float WaterBlendRange = 128.0;

	float4 GetWaterTile(int2 cellInt)
	{
		float4 waterData = float4(1.0, 1.0, 1.0, -2147483648);
		[flatten] if (all(cellInt >= 0) && all(cellInt < 5))
			waterData = WaterData[cellInt.x + cellInt.y * 5];
		return waterData;
	}

	float4 BlendWaterData(int2 cellInt, float2 cellFrac, float z)
	{
		const int2 side = int2(cellFrac.x < 0.5 ? -1 : 1, cellFrac.y < 0.5 ? -1 : 1);
		const float2 edge = 0.5 - 0.5 * smoothstep(0.0, WaterBlendWidth, min(cellFrac, 1.0 - cellFrac));
		const float4 weights = float4((1.0 - edge.x) * (1.0 - edge.y), edge.x * (1.0 - edge.y), (1.0 - edge.x) * edge.y, edge.x * edge.y);

		const float4 own = GetWaterTile(cellInt);
		const float4 acrossX = GetWaterTile(cellInt + int2(side.x, 0));
		const float4 acrossY = GetWaterTile(cellInt + int2(0, side.y));
		const float4 acrossXY = GetWaterTile(cellInt + side);

		const float4 above = clamp(z - float4(own.w, acrossX.w, acrossY.w, acrossXY.w), -WaterBlendRange, WaterBlendRange);
		const float ownAbove = z - own.w;
		const float blendedAbove = dot(weights, above) + saturate(2.0 * weights.x - 1.0) * (ownAbove - above.x);
		const float3 color = own.xyz * weights.x + acrossX.xyz * weights.y + acrossY.xyz * weights.z + acrossXY.xyz * weights.w;
		return float4(color, z - blendedAbove);
	}

	/** @brief Offset from camera-relative to absolute positions. The first-person pass rebases CameraPosAdjust near the world origin. */
	float3 GetWorldEyePosition()
	{
		return FirstPersonView ? WorldEyePosition : FrameBuffer::CameraPosAdjust.xyz;
	}

	// Returns water data for the tile containing worldPosition (camera-relative XY).
	float4 GetWaterData(float3 worldPosition)
	{
		// floor keeps negative coordinates and cell borders exact
		const float2 eyePosition = GetWorldEyePosition().xy;
		float2 cellPosition = (worldPosition.xy + eyePosition) / 4096.0;
		float2 cellFloor = floor(cellPosition);
		float2 cellFrac = cellPosition - cellFloor;
		int2 cellInt = (int2)(cellFloor - floor(eyePosition / 4096.0)) + 2;  // 5x5 cell grid

		return BlendWaterData(cellInt, cellFrac, worldPosition.z);
	}

	float3 GetAmbient(float3 normal)
	{
		return SphericalHarmonics::Unproject(AmbientSHR, AmbientSHG, AmbientSHB, normal);
	}
}
#endif  // __SHARED_DATA_DEPENDENCY_HLSL__
