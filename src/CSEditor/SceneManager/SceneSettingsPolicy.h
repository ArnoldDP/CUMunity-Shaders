#pragma once

#include <string_view>
#include <vector>

namespace SceneSettingsPolicy
{
	/// Catalog address prefix: feature short name, then setting path segments, then the key.
	/// A bare feature name covers everything the feature exposes.
	using SettingPolicyPath = std::vector<std::string_view>;

	/// Settings that must never be scene-overridden, matched by catalog address prefix.
	inline const std::vector<SettingPolicyPath> kSettingBlacklist = {
		{ "GrassOptimizations" },
		{ "TerrainVariation" },
		{ "ImageBasedLighting", "DisableInWorldMap" },
		{ "ImageBasedLighting", "DisableInLoadingScreen" },
		{ "InteriorSun", "GlobalDirectionalIntensity" },
		{ "InteriorSun", "GlobalVolumetricIntensity" },
		// Rewrites light records; a per-scene value would only reach lights built after it
		{ "CandelaConverter" },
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
		// Debug visualisation, never a look
		{ "LightLimitFix", "EnableLightsVisualisation" },
		{ "LightLimitFix", "LightsVisualisationMode" },
		{ "LinearLighting", "enableACEScg" },
		{ "LinearLighting", "useWithEffects11" },
		{ "PostProcessing", "Border" },
		// Auto-enabled each frame from its inputs, so a scene value would never be retained.
		{ "PostProcessing", "Composite" },
		{ "PostProcessing", "Depth of Field", "HighlightShape" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "enabled" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "enableTonemap" },
		{ "PostProcessing", "Color Grading and Tone Mapping", "displayTransform" },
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
		// Sky north only: the rest of Sky Sync (sun path, moon light, shadow fades) stays global.
		{ "SkySync", "OverrideSkyNorth" },
		{ "SkySync", "SkyNorthAngle" },
		{ "SnowCover" },
		{ "SubsurfaceScattering" },
	};

	inline const std::vector<SettingPolicyPath> kTimeOfDayFeatureWhitelist = {
		{ "CloudShadows" },
		{ "ExponentialHeightFog" },
		{ "GrassLighting" },
		{ "ImageBasedLighting" },
		{ "PhysicalSky" },
		{ "PostProcessing" },
		{ "RadianceCascades" },
		{ "ScreenSpaceShadows" },
		{ "Skylighting" },
		{ "SnowCover" },
		{ "SubsurfaceScattering" },
		{ "WetnessEffects" },
	};
}
