#include "SoftBody.h"

#include "Globals.h"
#include "ShaderCache.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"
#include "Utils/VersionedRelocation.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	SoftBody::Settings,
	Enabled,
	MaxBodies,
	Range,
	Contact,
	OwnHands,
	Bulge,
	Release,
	Breasts,
	BreastTravel,
	BreastStiffness,
	BreastDamping,
	Sway,
	JiggleShape,
	FitToBody,
	Strength)

#define I18N_KEY_PREFIX "feature.soft_body."

struct SoftBody::Hooks
{
	template <RE::BSShader::Type Type>
	struct SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags)
		{
			func(a_shader, a_pass, a_renderFlags);
			if (a_pass)
				globals::features::softBody.bodies.BeginDraw(a_pass->geometry, Type != RE::BSShader::Type::Effect);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <RE::BSShader::Type>
	struct RestoreGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags)
		{
			globals::features::softBody.bodies.EndDraw();
			func(a_shader, a_pass, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/// The last call in the main update before the frame is drawn. FSMP hooks the same call and writes its bones
	/// after it, so this one is installed later and runs once those are in place.
	struct Main_Update_BeforeRender
	{
		static void thunk(void* a_this)
		{
			func(a_this);
			globals::features::softBody.Update();
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <RE::BSShader::Type Type>
	static void Install(REL::VariantID a_vtable)
	{
		stl::write_vfunc<0x6, SetupGeometry<Type>>(a_vtable);
		stl::write_vfunc<0x7, RestoreGeometry<Type>>(a_vtable);
	}
};

void SoftBody::Clamp()
{
	const auto clamp = [](float& a_value, float a_low, float a_high, float a_default) {
		a_value = std::isfinite(a_value) ? std::clamp(a_value, a_low, a_high) : a_default;
	};
	const Settings defaults;
	settings.MaxBodies = std::clamp(settings.MaxBodies, 1, 8);
	clamp(settings.Range, 300.0f, 5000.0f, defaults.Range);
	clamp(settings.Bulge, 0.0f, 1.0f, defaults.Bulge);
	clamp(settings.Release, 0.02f, 1.0f, defaults.Release);
	clamp(settings.BreastTravel, 0.0f, 2.0f, defaults.BreastTravel);
	clamp(settings.BreastStiffness, 0.5f, 2.0f, defaults.BreastStiffness);
	clamp(settings.BreastDamping, 0.25f, 3.0f, defaults.BreastDamping);
	clamp(settings.Sway, 0.0f, 1.0f, defaults.Sway);
	clamp(settings.JiggleShape, 0.0f, 2.0f, defaults.JiggleShape);
	clamp(settings.FitToBody, 0.0f, 1.0f, defaults.FitToBody);
	clamp(settings.Strength, 0.0f, 2.0f, defaults.Strength);
}

void SoftBody::RestoreDefaultSettings()
{
	settings = {};
}

void SoftBody::LoadSettings(json& o_json)
{
	settings = o_json;
	Clamp();
}

void SoftBody::SaveSettings(json& o_json)
{
	o_json = settings;
}

void SoftBody::DataLoaded()
{
	if (REL::Module::IsVR())
		return;
	const std::uintptr_t site = REL::RelocationID(35565, 36564).address() + Util::VersionedRelocation::Select(0x56D, 0x9DC, 0x9EE);
	constexpr std::size_t kTrampolineBytes = 14;
	if (!Util::VersionedRelocation::GetCallTarget(site)) {
		logger::warn("[Soft Body] The main update is not laid out as expected on this game version. The feature stays off.");
		return;
	}
	if (SKSE::GetTrampoline().free_size() < kTrampolineBytes) {
		logger::warn("[Soft Body] No trampoline space left for the update hook. The feature stays off.");
		return;
	}
	stl::write_thunk_call<Hooks::Main_Update_BeforeRender>(site);
	Hooks::Install<RE::BSShader::Type::Lighting>(RE::VTABLE_BSLightingShader[0]);
	Hooks::Install<RE::BSShader::Type::Utility>(RE::VTABLE_BSUtilityShader[0]);
	Hooks::Install<RE::BSShader::Type::Effect>(RE::VTABLE_BSEffectShader[0]);
	hooked = true;
	logger::info("[Soft Body] Installed hooks");
}

void SoftBody::GameReset()
{
	bodies.Release();
}

void SoftBody::Update()
{
	SkinCage::Options options;
	options.enabled = settings.Enabled && globals::shaderCache->IsEnabled();
	options.contact = settings.Contact;
	options.ownHands = settings.OwnHands;
	options.breasts = settings.Breasts;
	options.maxBodies = settings.MaxBodies;
	options.range = settings.Range;
	options.volume = settings.Bulge;
	options.releaseTime = settings.Release;
	options.breastTravel = settings.BreastTravel;
	options.breastStiffness = settings.BreastStiffness;
	options.breastDamping = settings.BreastDamping;
	options.sway = settings.Sway;
	options.shape = settings.JiggleShape;
	options.fit = settings.FitToBody;
	options.strength = settings.Strength;
	// The frame timer runs on in menus that hold the world still
	auto* ui = globals::game::ui;
	const auto* main = RE::Main::GetSingleton();
	const bool still = (ui && ui->GameIsPaused()) || (main && main->GetRuntimeData().freezeTime);
	bodies.Update(options, still ? 0.0f : RE::GetSecondsSinceLastFrame());
}

void SoftBody::DrawSettings()
{
	if (!hooked) {
		Util::Text::WrappedSecondary("%s", T(TKEY("not_hooked"), "This game version is not supported, so the feature stays off. The log says why."));
		return;
	}

	ImGui::Checkbox(T(TKEY("enabled"), "Soft Body"), &settings.Enabled);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("enabled_tooltip"), "Nude bodies near the camera get skin that dents where it is pressed and swings with movement. Each body shape is prepared in the background in well under a second."));

	auto disabled = Util::DisableGuard(!settings.Enabled);
	ImGui::SliderInt(T(TKEY("max_bodies"), "Bodies at Once"), &settings.MaxBodies, 1, 8, "%d", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("max_bodies_tooltip"), "The player first, then whoever is nearest the camera. A body costs CPU time mostly while something touches it."));
	ImGui::SliderFloat(T(TKEY("range"), "Range"), &settings.Range, 300.0f, 5000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("range_tooltip"), "Game units from the camera within which bodies are soft."));

	ImGui::SeparatorText(T(TKEY("contact_header"), "Contact"));
	ImGui::Checkbox(T(TKEY("contact"), "Pressing Dents the Skin"), &settings.Contact);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("contact_tooltip"), "Fingers, palms and the limbs of other actors press into the skin. Body openings are left to the physics mod that drives them."));
	{
		auto contactOnly = Util::DisableGuard(!settings.Contact);
		ImGui::Checkbox(T(TKEY("own_hands"), "Own Hands"), &settings.OwnHands);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("own_hands_tooltip"), "An actor's own hands also press their skin. Turn it off if hands resting on the hips leave marks."));
		ImGui::SliderFloat(T(TKEY("bulge"), "Bulge"), &settings.Bulge, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("bulge_tooltip"), "How much of the volume pressed in comes back out around the dent. 0 only dents."));
		ImGui::SliderFloat(T(TKEY("release"), "Release Time"), &settings.Release, 0.02f, 1.0f, "%.2f s", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("release_tooltip"), "How long the skin takes to come back once nothing presses it."));
	}

	ImGui::SeparatorText(T(TKEY("motion_header"), "Movement"));
	ImGui::SliderFloat(T(TKEY("strength"), "Jiggle Strength"), &settings.Strength, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("strength_tooltip"), "How far everything swings, on every body."));
	ImGui::SliderFloat(T(TKEY("fit"), "Fit to Body"), &settings.FitToBody, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("fit_tooltip"), "Sets the movement from each body's own size and shape, body morphs included. Small breasts slide along the chest, large ones swing. 0 moves every body alike."));
	ImGui::Checkbox(T(TKEY("breasts"), "Swing Breasts"), &settings.Breasts);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("breasts_tooltip"), "Moves the breast bones in place of CBPC or SMP while a body is soft, and gives them back afterwards. Turn it off to keep the physics you have."));
	{
		auto breastsOnly = Util::DisableGuard(!settings.Breasts);
		ImGui::SliderFloat(T(TKEY("breast_travel"), "Breast Travel"), &settings.BreastTravel, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("breast_travel_tooltip"), "How far they can swing from the pose."));
		ImGui::SliderFloat(T(TKEY("breast_stiffness"), "Breast Stiffness"), &settings.BreastStiffness, 0.5f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("breast_stiffness_tooltip"), "Higher swings faster and less far."));
		ImGui::SliderFloat(T(TKEY("breast_damping"), "Breast Damping"), &settings.BreastDamping, 0.25f, 3.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("breast_damping_tooltip"), "Higher settles sooner."));
	}
	ImGui::SliderFloat(T(TKEY("sway"), "Butt, Belly and Thigh Sway"), &settings.Sway, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("sway_tooltip"), "How far they swing as a whole. 0 turns it off."));
	ImGui::SliderFloat(T(TKEY("jiggle_shape"), "Jiggle Deformation"), &settings.JiggleShape, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("jiggle_shape_tooltip"), "How much the swinging skin stretches, flattens and trails behind. 0 moves each area without changing its shape. Above 1 the outer skin trails further."));
}

void SoftBody::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;
	const auto stats = bodies.GetStats();
	ImGui::Text(T(TKEY("debug_bodies"), "Bodies: %u, being prepared: %u"), stats.bodies, stats.building);
	ImGui::Text(T(TKEY("debug_dressed"), "Passed over because they are dressed: %u"), stats.dressed);
	ImGui::Text(T(TKEY("debug_nodes"), "Nodes solved: %u of %u, in contact: %u"), stats.solved, stats.nodes, stats.contacts);
	ImGui::Text(T(TKEY("debug_colliders"), "Limbs in reach: %u"), stats.colliders);
	ImGui::Text(T(TKEY("debug_draws"), "Draws moved last frame: %u"), stats.draws);
	if (stats.nodes && stats.breast.width > 0.0f)
		ImGui::Text(T(TKEY("debug_size"), "First body: %.0f cc each side, stands out %.1f cm, %.0f%% swing, %.1f Hz, travel %.1f cm"), stats.breast.volume * SkinCage::kUnitsToCc, stats.breast.projection * 1.43f, stats.breastFeel.turn * 100.0f, stats.breastFeel.swing.hertz, stats.breastFeel.swing.travel * 1.43f);
	ImGui::Text(T(TKEY("debug_time"), "CPU time: %.3f ms a frame"), stats.milliseconds);
}

#undef I18N_KEY_PREFIX
