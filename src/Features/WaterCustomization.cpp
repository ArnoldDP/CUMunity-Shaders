#include "WaterCustomization.h"

#include "Features/PhysicalWater.h"
#include "Features/RadianceCascades.h"
#include "I18n/I18n.h"
#include "Utils/DebugSection.h"
#include "Utils/MathUtils.h"
#include "Utils/UI.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	WaterCustomization::Settings,
	Brightness,
	ReflectionAmount,
	RefractionAmount,
	SunSpecularMultiplier,
	WaveAmplitude,
	FresnelMin,
	FresnelMax,
	Muddiness,
	CausticsStrength,
	CausticsTiling,
	CausticsSpeed,
	CausticsDispersion,
	ParallaxStrength,
	ParallaxQuality,
	TracedReflections,
	ProbeLitFallback)

namespace
{
	/** Whether Physical Water draws the caustics, in place of Water Effects' texture. */
	bool PhysicalCaustics()
	{
		const auto& physicalWater = globals::features::physicalWater;
		return physicalWater.loaded && physicalWater.settings.Caustics;
	}
}

void WaterCustomization::Sanitize(Settings& a_settings)
{
	const Settings defaults{};
	a_settings.Brightness = Util::ClampFinite(a_settings.Brightness, defaults.Brightness, 0.0f, kBrightnessMax);
	a_settings.ReflectionAmount = Util::ClampFinite(a_settings.ReflectionAmount, defaults.ReflectionAmount, 0.0f, kAmountMax);
	a_settings.RefractionAmount = Util::ClampFinite(a_settings.RefractionAmount, defaults.RefractionAmount, 0.0f, kAmountMax);
	a_settings.SunSpecularMultiplier = Util::ClampFinite(a_settings.SunSpecularMultiplier, defaults.SunSpecularMultiplier, 0.0f, kSunSpecularMax);
	a_settings.WaveAmplitude = Util::ClampFinite(a_settings.WaveAmplitude, defaults.WaveAmplitude, 0.0f, kAmountMax);
	a_settings.FresnelMin = Util::ClampFinite(a_settings.FresnelMin, defaults.FresnelMin, 0.0f, 1.0f);
	a_settings.FresnelMax = Util::ClampFinite(a_settings.FresnelMax, defaults.FresnelMax, 0.0f, 1.0f);
	a_settings.FresnelMin = std::min(a_settings.FresnelMin, a_settings.FresnelMax);
	a_settings.Muddiness = Util::ClampFinite(a_settings.Muddiness, defaults.Muddiness, 0.0f, kAmountMax);
	a_settings.CausticsStrength = Util::ClampFinite(a_settings.CausticsStrength, defaults.CausticsStrength, 0.0f, kAmountMax);
	a_settings.CausticsTiling = Util::ClampFinite(a_settings.CausticsTiling, defaults.CausticsTiling, kCausticsTilingMin, kCausticsTilingMax);
	a_settings.CausticsSpeed = Util::ClampFinite(a_settings.CausticsSpeed, defaults.CausticsSpeed, 0.0f, kCausticsSpeedMax);
	a_settings.CausticsDispersion = Util::ClampFinite(a_settings.CausticsDispersion, defaults.CausticsDispersion, 0.0f, kAmountMax);
	a_settings.ParallaxStrength = Util::ClampFinite(a_settings.ParallaxStrength, defaults.ParallaxStrength, 0.0f, kAmountMax);
	a_settings.ParallaxQuality = std::clamp(a_settings.ParallaxQuality, kParallaxQualityMin, kParallaxQualityMax);
}

#define I18N_KEY_PREFIX "feature.water_customization."

void WaterCustomization::DrawSettings()
{
	ImGui::SeparatorText(T(TKEY("surface"), "Surface"));
	ImGui::SliderFloat(T(TKEY("brightness"), "Brightness"), &settings.Brightness, 0.0f, kBrightnessMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("brightness_tooltip"), "Scales the final water surface brightness."));
	ImGui::SliderFloat(T(TKEY("reflection_amount"), "Reflection Amount"), &settings.ReflectionAmount, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("reflection_amount_tooltip"), "Scales environment, cubemap and screen-space reflections on water."));
	ImGui::Checkbox(T(TKEY("traced_reflections"), "Traced Reflections"), &settings.TracedReflections);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("traced_reflections_tooltip"), "Traces each reflection through the depth buffer and reflects what is on screen, where the game's own water reflections are missing or blurred. Costs some GPU time on screens full of water."));
	ImGui::Checkbox(T(TKEY("probe_lit_fallback"), "Probe-Lit Cubemap Fallback"), &settings.ProbeLitFallback);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("probe_lit_fallback_tooltip"), "Where screen-space reflections run out (screen edges, behind objects in the water), corrects the cubemap's brightness and tint with Radiance Cascades' world probes. Needs Radiance Cascades and Dynamic Cubemaps."));
	{
		// Physical Water bends the view by Snell's law
		const bool physicalRefraction = globals::features::physicalWater.loaded;
		Util::DisableGuard disable(physicalRefraction);
		ImGui::SliderFloat(T(TKEY("refraction_amount"), "Refraction Amount"), &settings.RefractionAmount, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("refraction_amount_tooltip"), "Scales the distortion applied to the scene viewed through water."));
			if (physicalRefraction)
				ImGui::Text("%s", T(TKEY("refraction_physical_water_tooltip"), "Physical Water bends the view as real water does, so it ignores this."));
		}
	}
	ImGui::SliderFloat(T(TKEY("sun_specular_multiplier"), "Sun Specular Multiplier"), &settings.SunSpecularMultiplier, 0.0f, kSunSpecularMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("sun_specular_multiplier_tooltip"), "Scales the direct sun highlight reflected by the water surface."));
	ImGui::SliderFloat(T(TKEY("wave_amplitude"), "Wave Amplitude"), &settings.WaveAmplitude, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("wave_amplitude_tooltip"), "Scales water surface normals, including flowmap and rain ripple detail."));
	{
		// Physical Water reflects as water does, from its refractive index
		const bool physicalFresnel = globals::features::physicalWater.loaded;
		Util::DisableGuard disable(physicalFresnel);
		ImGui::SliderFloat(T(TKEY("fresnel_min"), "Fresnel Min"), &settings.FresnelMin, 0.0f, settings.FresnelMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("fresnel_min_tooltip"), "Minimum reflection response when viewing the water surface head-on."));
			if (physicalFresnel)
				ImGui::Text("%s", T(TKEY("fresnel_physical_water_tooltip"), "Physical Water reflects as real water does, so it ignores this."));
		}
		ImGui::SliderFloat(T(TKEY("fresnel_max"), "Fresnel Max"), &settings.FresnelMax, settings.FresnelMin, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("fresnel_max_tooltip"), "Maximum reflection response at grazing view angles."));
			if (physicalFresnel)
				ImGui::Text("%s", T(TKEY("fresnel_physical_water_tooltip"), "Physical Water reflects as real water does, so it ignores this."));
		}
	}
	ImGui::SliderFloat(T(TKEY("muddiness"), "Muddiness"), &settings.Muddiness, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("muddiness_tooltip"), "Scales the water tint mixed over the refracted scene. Lower values make water clearer."));

	ImGui::SeparatorText(T(TKEY("caustics"), "Caustics"));
	{
		// Physical Water's caustics replace the texture's; the tiling and speed also pace Water Effects' underwater shafts
		const bool physicalCaustics = PhysicalCaustics();
		{
			Util::DisableGuard disable(physicalCaustics);
			ImGui::SliderFloat(T(TKEY("caustics_strength"), "Caustics Strength"), &settings.CausticsStrength, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s", T(TKEY("caustics_strength_tooltip"), "Scales the underwater light pattern contrast. Zero disables caustics."));
				if (physicalCaustics)
					ImGui::Text("%s", T(TKEY("caustics_physical_water_tooltip"), "Physical Water draws caustics from its own waves, so this pattern is off while its Caustics are on."));
			}
		}
		ImGui::SliderFloat(T(TKEY("caustics_tiling"), "Caustics Tiling"), &settings.CausticsTiling, kCausticsTilingMin, kCausticsTilingMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("caustics_tiling_tooltip"), "Scales how often the caustics pattern repeats. Higher values create smaller patterns."));
		ImGui::SliderFloat(T(TKEY("caustics_speed"), "Caustics Speed"), &settings.CausticsSpeed, 0.0f, kCausticsSpeedMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("caustics_speed_tooltip"), "Scales caustics animation speed. Zero freezes the pattern."));
		Util::DisableGuard disable(physicalCaustics);
		ImGui::SliderFloat(T(TKEY("caustics_dispersion"), "Caustics Color Dispersion"), &settings.CausticsDispersion, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("caustics_dispersion_tooltip"), "Scales the separation of colors in caustics. Zero removes color separation."));
			if (physicalCaustics)
				ImGui::Text("%s", T(TKEY("caustics_physical_water_tooltip"), "Physical Water draws caustics from its own waves, so this pattern is off while its Caustics are on."));
		}
	}

	ImGui::SeparatorText(T(TKEY("parallax"), "Parallax"));
	{
		// Water.hlsl leaves the noise parallax out of every water shader Physical Water draws
		const bool physicalParallax = globals::features::physicalWater.loaded;
		Util::DisableGuard disable(physicalParallax);
		ImGui::SliderFloat(T(TKEY("parallax_strength"), "Parallax Strength"), &settings.ParallaxStrength, 0.0f, kAmountMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("parallax_strength_tooltip"), "Scales the apparent depth of water waves, including flowmaps. Zero disables water parallax."));
			if (physicalParallax)
				ImGui::Text("%s", T(TKEY("parallax_physical_water_tooltip"), "Physical Water raises its waves by displacement instead of parallax, so it ignores this."));
		}
		ImGui::SliderInt(T(TKEY("parallax_quality"), "Parallax Quality"), &settings.ParallaxQuality, kParallaxQualityMin, kParallaxQualityMax, "%d", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("parallax_quality_tooltip"), "Water parallax sampling quality, including flowmaps. 16 matches the default. Higher values reduce stepping and cost more GPU time."));
			if (physicalParallax)
				ImGui::Text("%s", T(TKEY("parallax_physical_water_tooltip"), "Physical Water raises its waves by displacement instead of parallax, so it ignores this."));
		}
	}

	Sanitize(settings);
}

#undef I18N_KEY_PREFIX

void WaterCustomization::LoadSettings(json& o_json)
{
	settings = o_json;
	Sanitize(settings);
}

void WaterCustomization::SaveSettings(json& o_json)
{
	o_json = settings;
}

void WaterCustomization::RestoreDefaultSettings()
{
	settings = {};
}

WaterCustomization::PerFrame WaterCustomization::GetCommonBufferData() const
{
	const Settings& s = loaded ? settings : Settings{};
	return PerFrame{
		.Brightness = s.Brightness,
		.ReflectionAmount = s.ReflectionAmount,
		.RefractionAmount = s.RefractionAmount,
		.SunSpecularMultiplier = s.SunSpecularMultiplier,
		.WaveAmplitude = s.WaveAmplitude,
		.FresnelMin = s.FresnelMin,
		.FresnelMax = s.FresnelMax,
		.Muddiness = s.Muddiness,
		.CausticsStrength = PhysicalCaustics() ? 0.0f : s.CausticsStrength,
		.CausticsTiling = s.CausticsTiling,
		.CausticsSpeed = s.CausticsSpeed,
		.CausticsDispersion = s.CausticsDispersion,
		.ParallaxStrength = s.ParallaxStrength,
		.ParallaxQuality = static_cast<uint>(s.ParallaxQuality),
		.TracedReflections = loaded && s.TracedReflections ? 1u : 0u,
		.ProbeLitFallback = loaded && s.ProbeLitFallback ? (showProbeCorrection ? kProbeLitDebugView : 1u) : 0u,
	};
}

void WaterCustomization::PostPostLoad()
{
	stl::write_vfunc<0x2, Hooks::BSWaterShader_SetupTechnique>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x3, Hooks::BSWaterShader_RestoreTechnique>(RE::VTABLE_BSWaterShader[0]);
}

void WaterCustomization::BindForwardProbes()
{
	auto& rc = globals::features::radianceCascades;
	if (!loaded || !settings.ProbeLitFallback || !rc.loaded)
		return;
	const auto& sources = rc.GetProbeSources();
	if (!sources.interiorInfo && !sources.farLayer)
		return;
	auto context = globals::d3d::context;
	context->PSGetShaderResources(kForwardProbeSlot, kForwardProbeCount, savedProbeSlots);
	ID3D11ShaderResourceView* views[kForwardProbeCount] = {
		sources.interiorFaces[0], sources.interiorFaces[1], sources.interiorFaces[2],
		sources.interiorFaces[3], sources.interiorFaces[4], sources.interiorFaces[5], sources.interiorInfo, sources.farLayer
	};
	context->PSSetShaderResources(kForwardProbeSlot, kForwardProbeCount, views);
	probesBound = true;
}

void WaterCustomization::RestoreForwardProbes()
{
	if (!probesBound)
		return;
	globals::d3d::context->PSSetShaderResources(kForwardProbeSlot, kForwardProbeCount, savedProbeSlots);
	for (auto*& view : savedProbeSlots) {
		if (view)
			view->Release();
		view = nullptr;
	}
	probesBound = false;
}

bool WaterCustomization::Hooks::BSWaterShader_SetupTechnique::thunk(RE::BSShader* This, uint32_t Technique)
{
	const bool ok = func(This, Technique);
	if (ok)
		globals::features::waterCustomization.BindForwardProbes();
	return ok;
}

void WaterCustomization::Hooks::BSWaterShader_RestoreTechnique::thunk(RE::BSShader* This, uint32_t Technique)
{
	globals::features::waterCustomization.RestoreForwardProbes();
	func(This, Technique);
}

void WaterCustomization::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;
	ImGui::Checkbox(T("feature.water_customization.show_probe_correction", "Show Probe Correction"), &showProbeCorrection);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T("feature.water_customization.show_probe_correction_tooltip", "Draws the probe-lit fallback's scale on the cubemap share of water reflections: grey is unchanged, darker or brighter is the correction, red means no probes were bound (RC off, or its world probes off), magenta means probes were bound but none cover this water."));
}
