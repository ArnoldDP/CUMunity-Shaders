#pragma once

#include <string_view>
#include <vector>

namespace SceneSettingsPolicy
{
	/// Catalog address prefix: feature short name, then setting path segments, then the key.
	/// A bare feature name covers everything the feature exposes.
	using SettingPolicyPath = std::vector<std::string_view>;

	/// Feature whose LUT path and blend settings are resolved as a pair.
	inline constexpr char kLutFeatureShortName[] = "PostProcessing";

	/// Settings that must never be scene-overridden, matched by catalog address prefix.
	inline const std::vector<SettingPolicyPath> kSettingBlacklist = {
		{ "GrassOptimizations" },
		{ "TerrainVariation" },
		{ "ImageBasedLighting", "DisableInWorldMap" },
		{ "ImageBasedLighting", "DisableInLoadingScreen" },
		// Scene presets tune one interior through the Interior* intensities, which multiply these
		{ "InteriorSun", "GlobalDirectionalIntensity" },
		{ "InteriorSun", "GlobalVolumetricIntensity" },
		{ "LinearLighting", "enableACEScg" },
		{ "PhysicalSky", "enableAllExteriorCells" },
		{ "PhysicalSky", "forceEnableAllInteriorCells" },
		{ "PhysicalSky", "fallbackZBottom" },
		{ "PhysicalSky", "planetRadius" },
		{ "PhysicalSky", "atmosphereRadius" },
		{ "PhysicalSky", "halfResApShadow" },
		{ "PhysicalSky", "aerosolType" },
		{ "PhysicalSky", "aerosolLoading" },
		{ "PhysicalSky", "aerosolHumidity" },
		{ "PhysicalSky", "rayMarchRange" },
		{ "PhysicalSky", "shadowVolumeRange" },
		{ "PhysicalSky", "marchStepScale" },
		{ "PhysicalSky", "cloudAmbientSHOnly" },
		{ "PhysicalSky", "cloudHalfResTrace" },
		{ "PhysicalSky", "cloudFastReconstruction" },
		{ "PhysicalSky", "cloudCascadeShadows" },
		{ "PhysicalSky", "cloudNoise" },
		{ "PhysicalSky", "cloudLayer", "cirrus", "uvSize" },
		{ "PhysicalSky", "cloudRelightMix" },
		{ "PhysicalSky", "cloudOriginalMix" },
		{ "PhysicalSky", "silverLiningMix" },
		{ "PhysicalSky", "silverLiningSpread" },
		{ "PhysicalSky", "cloudShadowRemapRange" },
		{ "PhysicalSky", "cloudMap", "type" },
		{ "PhysicalSky", "cloudMap", "localTexelSize" },
		{ "PhysicalSky", "cloudMap", "texture" },
		{ "PhysicalSky", "cloudMap", "procedural", "noise" },
		{ "PhysicalSky", "cloudMap", "procedural", "local" },
		{ "PhysicalSky", "cloudMap", "procedural", "localMaskPath" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "heightFromCoverage" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "localBlendMode" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "primary", "noise" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "secondary", "noise" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "coverageGain", "noise" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "coverageGain", "exponent" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "modeling", "noise" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "modelingGain", "noise" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "modelingGain", "exponent" },
		{ "PhysicalSky", "cloudMap", "procedural", "parameters", "heightVariation", "noise" },
		// Feature switch, never a look
		{ "SkySync", "Enabled" },
		// Debug visualisation, never a look
		{ "ParticleSim", "SurfaceOverride" },
		{ "LightLimitFix", "EnableLightsVisualisation" },
		{ "LightLimitFix", "LightsVisualisationMode" },
		// Panel layout and debug views, never a look
		{ "NeuralRendering", "showAdvanced" },
		{ "NeuralRendering", "debugCategoryView" },
		{ "NeuralRendering", "rawModelOutput" },
		// Size the model raster: every 2-pixel step of a blend reallocates the shared textures.
		{ "NeuralRendering", "resolutionMode" },
		{ "NeuralRendering", "resolutionScale" },
		{ "NeuralRendering", "resolutionScaleX" },
		{ "NeuralRendering", "resolutionScaleY" },
		// Fixed when the model is created: a blend would rebuild it.
		{ "NeuralRendering", "network" },
		{ "LinearLighting", "enableACEScg" },
		{ "LinearLighting", "useWithEffects11" },
		{ "PostProcessing", "Border" },
		// Auto-enabled each frame from its inputs, so a scene value would never be retained.
		{ "PostProcessing", "Composite" },
		{ "PostProcessing", "Depth of Field", "HighlightShape" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "enabled" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "enableTonemap" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "useOpenDrt" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "currentTonemapper" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "tonemapParams" },
		{ "PostProcessing", "Motion Blur", "VelocityScale" },
		{ "Upscaling", "streamlineLogLevel" },
		{ "VolumetricLighting" },
		{ "ViewAtmosphere" },
	};

	inline const std::vector<SettingPolicyPath> kLocationFeatureWhitelist = {
		{ "ExponentialHeightFog" },
		{ "ExtendedHorizon" },
		{ "ImageBasedLighting" },
		{ "NeuralRendering" },
		{ "InteriorSun", "DetectOpenings" },
		{ "InteriorSun", "TraceOpeningRims" },
		{ "InteriorSun", "MinimumOpeningWidth" },
		{ "InteriorSun", "MaximumOpeningWidth" },
		{ "InteriorSun", "MinimumDepthDrop" },
		{ "InteriorSun", "MinimumRimCoverage" },
		{ "InteriorSun", "InteriorDirectionalIntensity" },
		{ "InteriorSun", "InteriorVolumetricIntensity" },
		{ "InteriorSun", "OverrideEffects11Volumetrics" },
		{ "InteriorSun", "Effects11VolumetricIntensity" },
		{ "InteriorSun", "Effects11VolumetricRangeFactor" },
		{ "InteriorSun", "Effects11VolumetricDesaturation" },
		{ "InteriorSun", "Effects11VolumetricColorFilter" },
		{ "InteriorSun", "Effects11VolumetricDisableDithering" },
		{ "LinearLighting" },
		{ "PhysicalSky" },
		// The water's colour and clarity belong to the place; its waves and quality stay global
		{ "PhysicalWater", "Turbidity" },
		{ "PhysicalWater", "WaterTint" },
		{ "PostProcessing" },
		{ "RadianceCascades" },
		{ "ScreenSpaceShadows" },
		// Sky north everywhere; the rest of Sky Sync is in kInteriorFeatureWhitelist.
		{ "SkySync", "OverrideSkyNorth" },
		{ "SkySync", "SkyNorthAngle" },
		{ "SnowCover" },
		{ "SubsurfaceScattering" },
	};

	/// Interior and location scenes may set these, but a location's value applies only while the player is indoors.
	inline const std::vector<SettingPolicyPath> kInteriorFeatureWhitelist = {
		// Indoors the sun path only steers Interior Sun; outdoors a per-location path would jump the sun.
		{ "SkySync" },
	};

	inline const std::vector<SettingPolicyPath> kTimeOfDayFeatureWhitelist = {
		{ "CloudShadows" },
		{ "ExponentialHeightFog" },
		{ "GrassLighting" },
		{ "ImageBasedLighting" },
		{ "NeuralRendering" },
		{ "PhysicalSky" },
		{ "PostProcessing" },
		{ "ProceduralNightSky" },
		{ "ProceduralSun" },
		// Rain visibility wants more by day than at night, and rain rate and gusts differ by weather
		{ "RealRain" },
		{ "RadianceCascades" },
		{ "ScreenSpaceShadows" },
		{ "Skylighting" },
		{ "SnowCover" },
		{ "SubsurfaceScattering" },
		{ "WetnessEffects" },
	};
}
