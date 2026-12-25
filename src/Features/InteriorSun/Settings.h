#pragma once

struct InteriorSunSettings
{
	bool ForceDoubleSidedRendering = true;
	float InteriorShadowDistance = 5000;
	float WindowGlowMultiplier = 1.0f;
	bool DetectOpenings = false;
	bool TraceOpeningRims = false;
	bool StabilizeShadows = true;
	float MinimumOpeningWidth = 16.0f;
	float MaximumOpeningWidth = 0.0f;
	float MinimumDepthDrop = 64.0f;
	int MinimumRimCoverage = 60;
	float GlobalDirectionalIntensity = 1.0f;
	float InteriorDirectionalIntensity = 1.0f;
	float GlobalVolumetricIntensity = 1.0f;
	float InteriorVolumetricIntensity = 1.0f;
	bool OverrideEffects11Volumetrics = false;
	float Effects11VolumetricIntensity = 1.0f;
	float Effects11VolumetricRangeFactor = 1.0f;
	float Effects11VolumetricDesaturation = 0.0f;
	float3 Effects11VolumetricColorFilter = { 1.0f, 1.0f, 1.0f };
	bool Effects11VolumetricDisableDithering = false;

	/** @brief Effective directional multiplier for the current cell. */
	float GetDirectionalIntensity(bool active) const { return active ? GlobalDirectionalIntensity * InteriorDirectionalIntensity : 1.0f; }
	/** @brief Effective scattering multiplier for the current cell. */
	float GetVolumetricIntensity(bool active) const { return active ? GlobalVolumetricIntensity * InteriorVolumetricIntensity : 1.0f; }
};
