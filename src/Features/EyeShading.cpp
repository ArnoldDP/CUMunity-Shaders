#include "EyeShading.h"

#include "Globals.h"
#include "I18n/I18n.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/MathUtils.h"
#include "Utils/UI.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	EyeShading::Settings,
	Enabled,
	CorneaRoughness,
	CorneaReflectance,
	IrisDepth,
	ScleraOcclusion)

namespace
{
	using Flags = SIE::ShaderCache::LightingShaderFlags;
	using Techniques = SIE::ShaderCache::LightingShaderTechniques;

	constexpr uint32_t kExcludedFlags = static_cast<uint32_t>(Flags::EyeShading) | static_cast<uint32_t>(Flags::WorldMap) |
	                                    static_cast<uint32_t>(Flags::TruePbr) | static_cast<uint32_t>(Flags::FurShells) |
	                                    static_cast<uint32_t>(Flags::FurShellsDepth);

	// The iris and lid maths follow the human eye texture; beast races and creatures lay theirs out differently.
	bool HasHumanEyes(const RE::BSGeometry& a_geometry)
	{
		const auto* reference = a_geometry.GetUserData();
		const auto* actor = reference ? reference->As<RE::Actor>() : nullptr;
		const auto* race = actor ? actor->GetRace() : nullptr;
		return race && race->data.flags.any(RE::RACE_DATA::Flag::kFaceGenHead) && !race->HasKeywordString("IsBeastRace");
	}
}

void EyeShading::Sanitize(Settings& a_settings)
{
	const Settings defaults{};
	a_settings.CorneaRoughness = Util::ClampFinite(a_settings.CorneaRoughness, defaults.CorneaRoughness, kCorneaRoughnessMin, kCorneaRoughnessMax);
	a_settings.CorneaReflectance = Util::ClampFinite(a_settings.CorneaReflectance, defaults.CorneaReflectance, 0.0f, kCorneaReflectanceMax);
	a_settings.IrisDepth = Util::ClampFinite(a_settings.IrisDepth, defaults.IrisDepth, 0.0f, kIrisDepthMax);
	a_settings.ScleraOcclusion = Util::ClampFinite(a_settings.ScleraOcclusion, defaults.ScleraOcclusion, 0.0f, 1.0f);
}

#define I18N_KEY_PREFIX "feature.eye_shading."

void EyeShading::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enabled"), &settings.Enabled);

	Util::DisableGuard disable(!settings.Enabled);

	ImGui::SeparatorText(T(TKEY("cornea"), "Cornea"));
	ImGui::SliderFloat(T(TKEY("cornea_roughness"), "Cornea Roughness"), &settings.CorneaRoughness, kCorneaRoughnessMin, kCorneaRoughnessMax, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("cornea_roughness_tooltip"), "Lower values give smaller, sharper highlights."));
	ImGui::SliderFloat(T(TKEY("cornea_reflectance"), "Cornea Reflectance"), &settings.CorneaReflectance, 0.0f, kCorneaReflectanceMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("cornea_reflectance_tooltip"), "Scales the brightness of the highlights. 1.0 matches a real cornea."));

	ImGui::SeparatorText(T(TKEY("iris"), "Iris"));
	ImGui::SliderFloat(T(TKEY("iris_depth"), "Iris Depth"), &settings.IrisDepth, 0.0f, kIrisDepthMax, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("iris_depth_tooltip"), "How far the iris sits behind the cornea, in texture space. Zero disables the parallax."));

	ImGui::SeparatorText(T(TKEY("sclera"), "Sclera"));
	ImGui::SliderFloat(T(TKEY("sclera_occlusion"), "Lid Occlusion"), &settings.ScleraOcclusion, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("sclera_occlusion_tooltip"), "Darkens the white of the eye away from the iris, where the lids shade it."));

	Sanitize(settings);
}

#undef I18N_KEY_PREFIX

void EyeShading::LoadSettings(json& o_json)
{
	settings = o_json;
	Sanitize(settings);
}

void EyeShading::SaveSettings(json& o_json)
{
	o_json = settings;
}

void EyeShading::RestoreDefaultSettings()
{
	settings = {};
}

EyeShading::PerFrame EyeShading::GetCommonBufferData() const
{
	return PerFrame{
		.CorneaRoughness = settings.CorneaRoughness,
		.CorneaReflectance = settings.CorneaReflectance,
		.IrisDepth = settings.IrisDepth,
		.ScleraOcclusion = settings.ScleraOcclusion,
	};
}

bool EyeShading::IsEligible(uint32_t a_descriptor) const
{
	if (!loaded || !settings.Enabled || (a_descriptor & kExcludedFlags) != 0)
		return false;
	const auto technique = SIE::ShaderCache::GetLightingTechnique(a_descriptor);
	return technique == Techniques::Envmap || technique == Techniques::Eye;
}

bool EyeShading::ShouldPrecompile(uint32_t a_descriptor) const
{
	return IsEligible(a_descriptor) && SIE::ShaderCache::GetLightingTechnique(a_descriptor) == Techniques::Eye;
}

bool EyeShading::IsEyePass(uint32_t a_descriptor, const RE::BSRenderPass* a_pass)
{
	const bool eye = SIE::ShaderCache::GetLightingTechnique(a_descriptor) == Techniques::Eye ||
	                 (globals::state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsEye)) != 0;
	return eye && a_pass && a_pass->geometry && HasHumanEyes(*a_pass->geometry);
}
