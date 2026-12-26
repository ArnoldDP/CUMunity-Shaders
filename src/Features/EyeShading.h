#pragma once

#include "FeatureCategories.h"

struct EyeShading : Feature
{
	virtual inline std::string GetName() override { return "Eye Shading"; }
	virtual std::string GetDisplayName() override { return T("feature.eye_shading.name", "Eye Shading"); }
	virtual inline std::string GetShortName() override { return "EyeShading"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kMaterials; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.eye_shading.description", "Shades human, elf and orc eyes as a glossy cornea over a recessed iris. Beast race and creature eyes keep the game's shading."),
			{ T("feature.eye_shading.key_feature_1", "Sharp cornea highlights from the sun and lights"),
				T("feature.eye_shading.key_feature_2", "Iris parallax that shifts with the viewing angle"),
				T("feature.eye_shading.key_feature_3", "Lid occlusion darkens the sclera away from the iris"),
				T("feature.eye_shading.key_feature_4", "Only eye draws use the extra shader code") } };
	}

	static constexpr float kCorneaRoughnessMin = 0.02f;
	static constexpr float kCorneaRoughnessMax = 0.5f;
	static constexpr float kCorneaReflectanceMax = 4.0f;
	static constexpr float kIrisDepthMax = 0.08f;

	struct Settings
	{
		bool Enabled = true;
		float CorneaRoughness = 0.06f;
		float CorneaReflectance = 1.0f;
		float IrisDepth = 0.02f;
		float ScleraOcclusion = 0.25f;
	} settings;

	struct PerFrame
	{
		float CorneaRoughness;
		float CorneaReflectance;
		float IrisDepth;
		float ScleraOcclusion;
	};
	STATIC_ASSERT_ALIGNAS_16(PerFrame);

	virtual void DrawSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	PerFrame GetCommonBufferData() const;
	bool IsEligible(uint32_t a_descriptor) const;
	bool ShouldPrecompile(uint32_t a_descriptor) const;
	static bool IsEyePass(uint32_t a_descriptor, const RE::BSRenderPass* a_pass);
	static void Sanitize(Settings& a_settings);
};
