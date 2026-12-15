#pragma once

#include "Buffer.h"
#include "FeatureCategories.h"

/** @brief User controls for water reflections, refraction, tint, waves, caustics and parallax. */
struct WaterCustomization : Feature
{
	virtual inline std::string GetName() override { return "Water Customization"; }
	virtual std::string GetDisplayName() override { return T("feature.water_customization.name", "Water Customization"); }
	virtual inline std::string GetShortName() override { return "WaterCustomization"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kWater; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.water_customization.description", "Fine-tunes how water looks without editing plugins or presets."),
			{ T("feature.water_customization.key_feature_1", "Brightness, reflection, refraction, sun highlight and wave strength"),
				T("feature.water_customization.key_feature_2", "Fresnel range and water tint over the refracted scene"),
				T("feature.water_customization.key_feature_3", "Caustics strength, tiling, speed and colour dispersion"),
				T("feature.water_customization.key_feature_4", "Water parallax strength and quality"),
				T("feature.water_customization.key_feature_5", "Traced screen-space reflections of the scene") } };
	}

	static constexpr float kBrightnessMax = 2.0f;
	static constexpr float kAmountMax = 2.0f;
	static constexpr float kSunSpecularMax = 5.0f;
	static constexpr float kCausticsTilingMin = 0.25f;
	static constexpr float kCausticsTilingMax = 4.0f;
	static constexpr float kCausticsSpeedMax = 3.0f;
	static constexpr int kParallaxQualityMin = 4;
	static constexpr int kParallaxQualityMax = 64;

	/** @brief User settings; every default reproduces the unmodified water. */
	struct Settings
	{
		float Brightness = 1.0f;
		float ReflectionAmount = 1.0f;
		float RefractionAmount = 1.0f;
		float SunSpecularMultiplier = 1.0f;
		float WaveAmplitude = 1.0f;
		float FresnelMin = 0.0f;
		float FresnelMax = 1.0f;
		float Muddiness = 1.0f;
		float CausticsStrength = 1.0f;
		float CausticsTiling = 1.0f;
		float CausticsSpeed = 1.0f;
		float CausticsDispersion = 1.0f;
		float ParallaxStrength = 1.0f;
		int ParallaxQuality = 16;
		bool TracedReflections = true;
	} settings;

	/** @brief Feature buffer data, matching WaterCustomizationSettings in SharedData.hlsli. */
	struct PerFrame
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
		float pad0;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);

	virtual void DrawSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Returns the shader data; neutral defaults when the feature is not loaded. */
	PerFrame GetCommonBufferData() const;

	/** @brief Clamps every setting to its slider range, replacing non-finite values with defaults. */
	static void Sanitize(Settings& a_settings);
};
