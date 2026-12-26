#include "VanillaFresnel.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	VanillaFresnel::Settings,
	Enable,
	EnableGGX,
	EnableDynamicCubemapsConversion,
	RoughnessMultiplier,
	SpecularRoughnessBlend,
	BaseF0Multiplier,
	MinF0,
	CubemapToF0Multiplier,
	ComplexMaterialF0Multiplier)

void VanillaFresnel::RestoreDefaultSettings()
{
	settings = {};
}

void VanillaFresnel::LoadSettings(json& o_json)
{
	settings = o_json;

	const Settings defaults{};
	const auto sanitize = [](float& a_value, float a_min, float a_max, float a_default) {
		a_value = std::isfinite(a_value) ? std::clamp(a_value, a_min, a_max) : a_default;
	};
	sanitize(settings.RoughnessMultiplier, 0.0f, 10.0f, defaults.RoughnessMultiplier);
	sanitize(settings.SpecularRoughnessBlend, 0.0f, 1.0f, defaults.SpecularRoughnessBlend);
	sanitize(settings.BaseF0Multiplier, 0.0f, 10.0f, defaults.BaseF0Multiplier);
	sanitize(settings.MinF0, 0.0f, 0.04f, defaults.MinF0);
	sanitize(settings.CubemapToF0Multiplier, 0.0f, 10.0f, defaults.CubemapToF0Multiplier);
	sanitize(settings.ComplexMaterialF0Multiplier, 0.0f, 10.0f, defaults.ComplexMaterialF0Multiplier);

	settings.Enable = settings.Enable != 0;
	settings.EnableGGX = settings.EnableGGX != 0;
	settings.EnableDynamicCubemapsConversion = settings.EnableGGX && settings.EnableDynamicCubemapsConversion != 0;
}

void VanillaFresnel::SaveSettings(json& o_json)
{
	o_json = settings;
}

#define I18N_KEY_PREFIX "feature.vanilla_fresnel."

void VanillaFresnel::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enable"), "Enable Vanilla Fresnel"), reinterpret_cast<bool*>(&settings.Enable));
	ImGui::Checkbox(T(TKEY("enable_ggx"), "Enable Phong to GGX"), reinterpret_cast<bool*>(&settings.EnableGGX));
	if (!settings.EnableGGX) {
		settings.EnableDynamicCubemapsConversion = false;
	}
	ImGui::BeginDisabled(!settings.EnableGGX);
	ImGui::Checkbox(T(TKEY("enable_dynamic_cubemaps_conversion"), "Enable Auto Cubemaps Conversion"), reinterpret_cast<bool*>(&settings.EnableDynamicCubemapsConversion));
	ImGui::EndDisabled();

	ImGui::SliderFloat(T(TKEY("roughness_multiplier"), "Roughness Multiplier"), &settings.RoughnessMultiplier, 0.0f, 10.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("specular_roughness_blend"), "Specular Roughness Blend"), &settings.SpecularRoughnessBlend, 0.0f, 1.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("base_f0_multiplier"), "Base F0 Multiplier"), &settings.BaseF0Multiplier, 0.0f, 10.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("min_f0"), "Min F0"), &settings.MinF0, 0.0f, 0.04f, "%.3f");
	ImGui::SliderFloat(T(TKEY("cubemap_to_f0_multiplier"), "Cubemap to F0 Multiplier"), &settings.CubemapToF0Multiplier, 0.0f, 10.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("complex_material_f0_multiplier"), "Complex Material Env F0 Multiplier"), &settings.ComplexMaterialF0Multiplier, 0.0f, 10.0f, "%.2f");
}

#undef I18N_KEY_PREFIX
