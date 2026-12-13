#include "PhysicalFire.h"

#include "Features/LightLimitFix/Common.h"
#include "Features/LinearLighting.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Utils/DebugSection.h"
#include "Utils/Form.h"
#include "Utils/Format.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

#define I18N_KEY_PREFIX "feature.physical_fire."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	PhysicalFire::Settings,
	Enabled)

namespace
{
	constexpr auto InverseSquareFlag = static_cast<RE::TES_LIGHT_FLAGS>(LLFCommon::TES_LIGHT_FLAGS_EXT::kInverseSquare);
	constexpr auto LinearFlag = static_cast<RE::TES_LIGHT_FLAGS>(LLFCommon::TES_LIGHT_FLAGS_EXT::kLinear);
	constexpr const char* ProfilesKey = "Profiles";

	// Light Limit Fix's distance scale: inverse-square lights attenuate by 0.8 / (d² + 0.4 size²) in metres.
	constexpr float AttenuationScale = 0.8f;
	constexpr float UnitsPerMetre = 70.0f;
	constexpr float NearbyRange = 40.0f;  // m
	constexpr std::size_t MaxNearbyLights = 16;

	/** @brief A spotlight's record FOV is its cone angle, so Physical Fire leaves it alone. */
	bool IsSpotlight(std::uint32_t a_flags)
	{
		return (a_flags & (static_cast<std::uint32_t>(RE::TES_LIGHT_FLAGS::kSpotlight) | static_cast<std::uint32_t>(RE::TES_LIGHT_FLAGS::kSpotShadow))) != 0;
	}

	/** @brief Illuminance from an inverse-square light at a distance, as the shader computes it before its fade zone. */
	float Illuminance(float a_candela, float a_distance, float a_size, float a_multiplier)
	{
		return a_candela * a_multiplier / (a_distance * a_distance + 0.5f * AttenuationScale * a_size * a_size);
	}

	/** @brief Luminance of a working-space colour: Rec.709 weights, or AP1 weights under ACEScg. */
	float WorkingLuminance(const RE::NiColor& a_color)
	{
		if (globals::features::linearLighting.IsACEScgActive())
			return a_color.red * 0.2722287168f + a_color.green * 0.6740817658f + a_color.blue * 0.0536895174f;
		return a_color.red * 0.2126f + a_color.green * 0.7152f + a_color.blue * 0.0722f;
	}

	/**
	 * @brief The strongest point source a vanilla-falloff light ever matches, E·d² at its peak.
	 *        Its falloff is (1 - (d/r)²)^γ with γ the game gamma; d²(1 - d²/r²)^γ peaks at d² = r² / (1 + γ).
	 */
	float EquivalentFactor(float a_gamma)
	{
		const float x = 1.0f / (1.0f + a_gamma);
		return x * std::pow(1.0f - x, a_gamma);
	}

	ImVec4 WarningColor()
	{
		return Menu::GetSingleton()->GetTheme().StatusPalette.Warning;
	}

	ImVec4 MutedColor()
	{
		return Menu::GetSingleton()->GetTheme().StatusPalette.Disable;
	}

	/** @brief The override saved for a profile, matching its name case-insensitively. */
	json::const_iterator FindOverride(const json& a_overrides, std::string_view a_name)
	{
		for (auto it = a_overrides.begin(); it != a_overrides.end(); ++it) {
			if (Util::IEquals(it.key(), a_name))
				return it;
		}
		return a_overrides.end();
	}
}

json PhysicalFire::GetProfileOverrides() const
{
	const std::scoped_lock lock(dataMutex);
	return profileOverrides;
}

void PhysicalFire::SaveSettings(json& o_json)
{
	o_json = settings;
	o_json[ProfilesKey] = GetProfileOverrides();
}

void PhysicalFire::LoadSettings(json& o_json)
{
	settings = o_json;
	{
		const std::scoped_lock lock(dataMutex);
		const auto overrides = o_json.find(ProfilesKey);
		profileOverrides = overrides != o_json.end() && overrides->is_object() ? *overrides : json::object();
		RebuildProfiles();
	}
	QueueApply(false);
}

void PhysicalFire::RestoreDefaultSettings()
{
	settings = {};
	{
		const std::scoped_lock lock(dataMutex);
		profileOverrides = json::object();
		RebuildProfiles();
	}
	QueueApply(false);
}

void PhysicalFire::DataLoaded()
{
	Reload();
	dataLoaded = true;
	ApplyRecords();
}

void PhysicalFire::RebuildProfiles()
{
	profiles = library.profiles;
	for (auto& profile : profiles) {
		const auto override = FindOverride(profileOverrides, profile.name);
		if (override != profileOverrides.end() && override->is_object()) {
			const auto name = profile.name;
			profile = FireProfiles::ReadProfile(*override, profile, library.fuels);
			profile.name = name;
		}
	}
	selectedProfile = std::min(selectedProfile, profiles.empty() ? 0 : profiles.size() - 1);
	placerStatusDirty = true;
}

void PhysicalFire::Reload()
{
	auto newLibrary = FireProfiles::Load();

	const std::scoped_lock lock(dataMutex);
	RestoreRecords();
	library = std::move(newLibrary);
	RebuildProfiles();

	unresolvedLights.clear();
	matcher.Build(library.rules, profiles, unresolvedLights);

	matches.clear();
	matchByForm.clear();
	lightsByEditorId.clear();
	ruleMatchCounts.assign(library.rules.size(), 0);
	if (auto* dataHandler = RE::TESDataHandler::GetSingleton()) {
		for (auto* light : dataHandler->GetFormArray<RE::TESObjectLIGH>()) {
			if (!light)
				continue;
			const std::string editorId = Util::ToLower(Util::GetFormEditorID(light));
			if (!editorId.empty())
				lightsByEditorId.emplace(editorId, light->GetFormID());
			const auto assignment = matcher.Classify(light->GetFormID(), editorId, nullptr);
			if (!assignment || assignment->exclude)
				continue;
			// A negative light darkens its surroundings; it isn't a flame.
			if (light->fade < 0.0f || light->data.flags.any(RE::TES_LIGHT_FLAGS::kNegative))
				continue;
			Match match;
			match.light = light;
			match.profile = assignment->profile;
			match.rule = assignment->rule;
			match.flames = assignment->flames;
			match.original = { light->data.color, light->fade, light->data.flags.underlying(), light->data.fov, light->data.fallofExponent };
			matchByForm.emplace(light->GetFormID(), matches.size());
			matches.push_back(match);
			++ruleMatchCounts[assignment->rule];
		}
	}
	logger::info("[Physical Fire] Matched {} light records", matches.size());
	for (const auto& light : unresolvedLights)
		logger::warn("[Physical Fire] No record for {}", light);

	placer = FireLightPlacer::Load([this](std::string_view a_light, const std::vector<std::string>& a_models, double& a_baseFade) {
		std::string editorId;
		const RE::FormID form = a_light.empty() ? 0 : ResolvePlacerLight(a_light, editorId);
		if (const auto match = matchByForm.find(form); match != matchByForm.end())
			a_baseFade = matches[match->second].original.fade;
		else if (const auto* record = form ? RE::TESForm::LookupByID<RE::TESObjectLIGH>(form) : nullptr)
			a_baseFade = record->fade;
		return matcher.Classify(form, editorId, &a_models);
	});
	rulePlacerCounts.assign(library.rules.size(), 0);
	for (const auto& config : placer.files) {
		for (const auto& light : config.lights)
			++rulePlacerCounts[light.assignment.rule];
	}
	placerStatusDirty = true;
	placerMessage.clear();
}

RE::FormID PhysicalFire::ResolvePlacerLight(std::string_view a_light, std::string& a_editorId) const
{
	RE::FormID form = 0;
	if (const auto bar = a_light.find('|'); bar != std::string_view::npos) {
		auto id = a_light.substr(bar + 1);
		if (id.starts_with("0x") || id.starts_with("0X"))
			id.remove_prefix(2);
		RE::FormID localId = 0;
		const auto parsed = std::from_chars(id.data(), id.data() + id.size(), localId, 16);
		auto* dataHandler = RE::TESDataHandler::GetSingleton();
		if (parsed.ec == std::errc() && dataHandler)
			form = dataHandler->LookupFormID(localId & 0xFFFFFF, a_light.substr(0, bar));
	} else if (a_light.find('~') != std::string_view::npos) {
		form = Util::SpidToFormId(std::string(a_light));
	} else {
		a_editorId = Util::ToLower(std::string(a_light));
		const auto found = lightsByEditorId.find(a_editorId);
		return found != lightsByEditorId.end() ? found->second : 0;
	}
	if (const auto* record = form ? RE::TESForm::LookupByID(form) : nullptr)
		a_editorId = Util::ToLower(Util::GetFormEditorID(record));
	return form;
}

std::vector<FireProfiles::LightValues> PhysicalFire::DeriveAll() const
{
	std::vector<FireProfiles::LightValues> values;
	values.reserve(profiles.size());
	for (const auto& profile : profiles)
		values.push_back(FireProfiles::Derive(profile));
	return values;
}

void PhysicalFire::RestoreRecords()
{
	if (!recordsApplied)
		return;
	for (const auto& match : matches) {
		auto* light = match.light;
		light->data.color = match.original.color;
		light->fade = match.original.fade;
		light->data.flags = static_cast<RE::TES_LIGHT_FLAGS>(match.original.flags);
		light->data.fov = match.original.fov;
		light->data.fallofExponent = match.original.cutoff;
	}
	recordsApplied = false;
}

void PhysicalFire::ApplyRecords()
{
	const std::scoped_lock lock(dataMutex);
	if (!settings.Enabled || !globals::features::linearLighting.IsLinearLightingActive()) {
		RestoreRecords();
		return;
	}

	const auto values = DeriveAll();
	for (const auto& match : matches) {
		const auto& value = values[match.profile];
		auto* light = match.light;
		light->data.color.red = value.color[0];
		light->data.color.green = value.color[1];
		light->data.color.blue = value.color[2];
		light->fade = value.fade * match.flames;
		light->data.flags = static_cast<RE::TES_LIGHT_FLAGS>(match.original.flags);
		light->data.flags.set(InverseSquareFlag);
		light->data.flags.reset(LinearFlag);
		if (!IsSpotlight(match.original.flags))
			light->data.fov = value.size;
		light->data.fallofExponent = value.cutoff;
	}
	recordsApplied = true;
}

void PhysicalFire::QueueApply(bool a_reload)
{
	if (a_reload)
		reloadQueued = true;
	if (!dataLoaded || applyQueued.exchange(true))
		return;
	auto* tasks = SKSE::GetTaskInterface();
	if (!tasks) {
		applyQueued = false;
		return;
	}
	tasks->AddTask([this] {
		applyQueued = false;
		if (reloadQueued.exchange(false))
			Reload();
		ApplyRecords();
	});
}

void PhysicalFire::DrawSettings()
{
	if (ImGui::Checkbox(T(TKEY("enabled"), "Enabled"), &settings.Enabled))
		QueueApply(false);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("enabled_tooltip"), "Writes real-world brightness, colour and flame size into the light records of matched fires. Turning it off restores their original values."));
	}

	const auto& linearLighting = globals::features::linearLighting;
	if (!linearLighting.IsLinearLightingActive()) {
		ImGui::TextColored(WarningColor(), "%s", T(TKEY("linear_lighting_off"), "Linear Lighting is off, so fires keep their original values. Their physical values only mean candela under Linear Lighting."));
	} else {
		ImGui::Text(T(TKEY("point_light_mult"), "Point Light Mult: %.2f. At 1.0 fires emit their real candela."), linearLighting.settings.pointLightMult);
	}

	DrawProfileEditor();
	DrawLightPlacerSection();

	ImGui::Spacing();
	if (Util::Button(T(TKEY("reload"), "Reload Profiles and Rules")))
		QueueApply(true);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("reload_tooltip"), "Rereads Data\\Shaders\\PhysicalFire\\Profiles\\*.json, Data\\Shaders\\PhysicalFire\\Rules\\*.json and the Light Placer configs, and matches lights again."));
	}
}

void PhysicalFire::DrawProfileEditor()
{
	const std::scoped_lock lock(dataMutex);
	ImGui::Text(T(TKEY("matched_records"), "Fire light records matched: %zu"), matches.size());
	const std::size_t problems = library.errors.size() + unresolvedLights.size() + placer.errors.size();
	if (problems > 0)
		ImGui::TextColored(WarningColor(), T(TKEY("file_problems"), "%zu problems in the profile, rule and Light Placer files; the Debug section lists them."), problems);

	if (profiles.empty()) {
		ImGui::TextWrapped("%s", T(TKEY("no_profiles"), "No profiles loaded. Profiles go in Data\\Shaders\\PhysicalFire\\Profiles."));
		return;
	}

	ImGui::SeparatorText(T(TKEY("profile_editor"), "Profile Editor"));
	selectedProfile = std::min(selectedProfile, profiles.size() - 1);
	if (ImGui::BeginCombo(T(TKEY("profile"), "Profile"), profiles[selectedProfile].name.c_str())) {
		for (std::size_t i = 0; i < profiles.size(); ++i) {
			ImGui::PushID(profiles[i].name.c_str());
			if (ImGui::Selectable(profiles[i].name.c_str(), i == selectedProfile))
				selectedProfile = i;
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}

	auto edited = profiles[selectedProfile];
	bool changed = false;

	const char* fuelPreview = edited.fuel.empty() ? T(TKEY("fuel_custom"), "Custom") : edited.fuel.c_str();
	if (ImGui::BeginCombo(T(TKEY("fuel"), "Fuel"), fuelPreview)) {
		for (const auto& fuel : library.fuels) {
			ImGui::PushID(fuel.name.c_str());
			if (ImGui::Selectable(fuel.name.c_str(), Util::IEquals(fuel.name, edited.fuel))) {
				FireProfiles::ApplyFuel(edited, fuel);
				changed = true;
			}
			ImGui::PopID();
		}
		ImGui::EndCombo();
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("fuel_tooltip"), "Sets the emitter, brightness and temperature from a preset. Editing any of them makes the profile custom."));
	}

	bool emitterChanged = false;
	const char* emitterNames[] = { T(TKEY("emitter_flame"), "Flame"), T(TKEY("emitter_solid"), "Glowing solid") };
	int emitter = static_cast<int>(edited.emitter);
	if (ImGui::Combo(T(TKEY("emitter"), "Emitter"), &emitter, emitterNames, IM_ARRAYSIZE(emitterNames))) {
		edited.emitter = static_cast<FireProfiles::Emitter>(std::clamp(emitter, 0, 1));
		emitterChanged = true;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("emitter_tooltip"), "A flame's brightness is entered, because thin soot is mostly see-through. A glowing solid such as coals is 0.9 times a blackbody at its temperature."));
	}

	if (edited.emitter == FireProfiles::Emitter::Flame) {
		emitterChanged |= ImGui::SliderFloat(T(TKEY("brightness"), "Brightness (cd/m²)"), &edited.brightness, 1.0f, 100000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(T(TKEY("brightness_tooltip"), "Average luminance over the flame's outline. A candle flame is about 7,000 cd/m²; wood fires, burning cooler, about 1,000."));
		}
	}
	emitterChanged |= ImGui::SliderFloat(T(TKEY("temperature"), "Temperature (K)"), &edited.temperature, 1000.0f, 4000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("temperature_tooltip"), "Sets the colour, from the Planckian locus. For a glowing solid it also sets the brightness, which rises steeply: coals at 1,300 K are about 650 cd/m², at 1,500 K about 7,800."));
	}
	if (emitterChanged) {
		edited.fuel.clear();
		edited.estimate = true;
		changed = true;
	}

	changed |= ImGui::SliderFloat(T(TKEY("width"), "Flame Width (cm)"), &edited.width, 0.1f, 2000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	changed |= ImGui::SliderFloat(T(TKEY("height"), "Flame Height (cm)"), &edited.height, 0.1f, 2000.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("size_tooltip"), "The flame as seen from the side, measured on the model. Its outline is treated as an ellipse."));
	}
	changed |= ImGui::SliderFloat(T(TKEY("let_through"), "Let Through (%)"), &edited.letThrough, 0.0f, 100.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("let_through_tooltip"), "The share of the light an enclosure lets out: lantern glass and frames, hearth walls, brazier bowls."));
	}
	changed |= ImGui::SliderFloat(T(TKEY("trim"), "Trim (EV)"), &edited.trim, -6.0f, 6.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("trim_tooltip"), "An artistic offset from physical, in stops. The readout below includes it."));
	}
	changed |= ImGui::SliderFloat(T(TKEY("cutoff"), "Cut-off (lux)"), &edited.cutoff, 0.0001f, 100.0f, "%.4f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("cutoff_tooltip"), "Illuminance at Point Light Mult 1.0 where the light ends. Lower reaches further and costs more."));
	}

	const std::string name = profiles[selectedProfile].name;
	if (changed) {
		FireProfiles::ClampProfile(edited);
		const auto existing = FindOverride(profileOverrides, name);
		const std::string key = existing != profileOverrides.end() ? existing.key() : name;
		profileOverrides[key] = FireProfiles::WriteProfile(edited);
		profiles[selectedProfile] = edited;
		placerStatusDirty = true;
		QueueApply(false);
	}

	if (const auto override = FindOverride(profileOverrides, name); override != profileOverrides.end()) {
		if (Util::Button(T(TKEY("reset_profile"), "Reset to File Values"))) {
			const std::string key = override.key();
			profileOverrides.erase(key);
			RebuildProfiles();
			QueueApply(false);
		}
	}

	const auto values = FireProfiles::Derive(profiles[selectedProfile]);
	const float multiplier = globals::features::linearLighting.settings.pointLightMult;

	ImGui::SeparatorText(T(TKEY("result"), "Result"));
	const ImVec4 swatch(values.color[0] / 255.0f, values.color[1] / 255.0f, values.color[2] / 255.0f, 1.0f);
	ImGui::ColorButton("##swatch", swatch, ImGuiColorEditFlags_NoTooltip | ImGuiColorEditFlags_NoBorder, ImVec2(ImGui::GetFrameHeight() * 2.0f, ImGui::GetFrameHeight()));  // i18n-ignore: widget id
	ImGui::SameLine();
	ImGui::Text(T(TKEY("record_color"), "Record colour %u, %u, %u"), values.color[0], values.color[1], values.color[2]);
	ImGui::Text(T(TKEY("candela"), "Luminous intensity: %.1f cd, about %.1f candles"), values.candela, values.candela);
	ImGui::Text(T(TKEY("luminance"), "Emitting surface: %.0f cd/m²"), values.luminance);
	ImGui::Text(T(TKEY("illuminance"), "Illuminance at 1 m: %.2f lux, at 3 m: %.3f lux (Point Light Mult 1.0)"),
		Illuminance(values.candela, 1.0f, values.size, 1.0f), Illuminance(values.candela, 3.0f, values.size, 1.0f));
	ImGui::Text(T(TKEY("illuminance_current"), "At the current Point Light Mult: %.1f lux at 1 m, %.2f lux at 3 m"),
		Illuminance(values.candela, 1.0f, values.size, multiplier), Illuminance(values.candela, 3.0f, values.size, multiplier));
	ImGui::Text(T(TKEY("size"), "Sphere-light size: %.1f cm. The light ends at %.1f m."), values.size * 100.0f, values.radius);
	if (values.cutoffClamped)
		ImGui::TextColored(WarningColor(), "%s", T(TKEY("cutoff_clamped"), "Light Limit Fix can't cut off at this level for this colour, so the cut-off is clamped."));
	if (profiles[selectedProfile].estimate)
		ImGui::TextColored(MutedColor(), "%s", T(TKEY("estimate"), "Estimate: this brightness is not measured."));
	ImGui::TextColored(MutedColor(), "%s", T(TKEY("cell_reload_note"), "Lights already in the scene keep their old values until their cell reloads."));
}

void PhysicalFire::DrawLightPlacerSection()
{
	const std::scoped_lock lock(dataMutex);
	ImGui::SeparatorText(T(TKEY("light_placer"), "Light Placer"));
	ImGui::TextWrapped("%s", T(TKEY("light_placer_note"), "Light Placer lights set their own colour and brightness, so record changes can't reach them. Converting writes copies of their configs with physical values for the fire lights."));

	const auto values = DeriveAll();
	if (placerStatusDirty && ImGui::GetTime() - placerCheckTime > 0.5) {
		placerStatus = FireLightPlacer::Check(placer, values);
		placerStatusDirty = false;
		placerCheckTime = ImGui::GetTime();
	}

	const auto& theme = Menu::GetSingleton()->GetTheme();
	ImGui::Text(T(TKEY("light_placer_found"), "Fire lights: %zu, in %zu of %zu config files"), placerStatus.lights, placer.files.size(), placer.scanned);
	if (placer.files.empty())
		return;
	if (placerStatus.outdated > 0)
		ImGui::TextColored(WarningColor(), T(TKEY("light_placer_outdated"), "%zu files need converting."), placerStatus.outdated);
	if (placerStatus.notInstalled > 0)
		ImGui::TextColored(WarningColor(), T(TKEY("light_placer_not_installed"), "%zu converted files aren't installed yet."), placerStatus.notInstalled);
	if (placerStatus.current == placer.files.size())
		ImGui::TextColored(theme.StatusPalette.SuccessColor, "%s", T(TKEY("light_placer_current"), "Every converted file is installed and matches the current profiles."));

	if (Util::Button(T(TKEY("light_placer_convert"), "Convert Light Placer Configs"))) {
		std::vector<std::string> errors;
		const auto written = FireLightPlacer::Write(placer, values, errors);
		placerMessage = I18n::GetSingleton()->Format(TKEY("light_placer_written"), { { "count", std::to_string(written) }, { "path", std::string(FireLightPlacer::OutputPath) } },
			"Output holds {count} converted files: {path}");
		for (const auto& error : errors)
			placerMessage += "\n" + error;
		placerStatusDirty = true;
		placerCheckTime = -1.0;
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("light_placer_convert_tooltip"), "Writes converted copies to Data\\SKSE\\Plugins\\CommunityShaders\\PhysicalFire\\Output, laid out like a mod. Converting again is always safe: converted values don't depend on the file's old ones."));
	}
	if (!placerMessage.empty())
		ImGui::TextWrapped("%s", placerMessage.c_str());
	if (placerStatus.current < placer.files.size())
		ImGui::TextColored(MutedColor(), "%s", T(TKEY("light_placer_install"), "Copy the contents of Output into a new mod and place it after every mod with Light Placer configs, including generated output. It then replaces the originals at the same paths."));
	ImGui::TextColored(MutedColor(), "%s", T(TKEY("light_placer_persist"), "Converted configs stay physical while installed, whatever this feature's settings; disable that mod to go back. They also hide later changes to their sources: after updating or regenerating a Light Placer mod, disable the converted mod, restart and convert again."));
}

void PhysicalFire::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	const std::scoped_lock lock(dataMutex);

	ImGui::SeparatorText(T(TKEY("debug_rules"), "Rules"));
	ImGui::TextWrapped("%s", T(TKEY("debug_rules_note"), "Excluded lights count as matched. A rule matching nothing is normal when its records or meshes aren't installed."));
	if (ImGui::BeginTable("##rules", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
		ImGui::TableSetupColumn(T(TKEY("debug_file"), "File"));
		ImGui::TableSetupColumn(T(TKEY("debug_index"), "Index"));
		ImGui::TableSetupColumn(T(TKEY("debug_profile"), "Profile"));
		ImGui::TableSetupColumn(T(TKEY("debug_flames"), "Flames"));
		ImGui::TableSetupColumn(T(TKEY("debug_matched"), "Records"));
		ImGui::TableSetupColumn(T(TKEY("debug_matched_placer"), "Light Placer"));
		ImGui::TableHeadersRow();
		for (std::size_t r = 0; r < library.rules.size(); ++r) {
			const auto& rule = library.rules[r];
			const std::size_t records = r < ruleMatchCounts.size() ? ruleMatchCounts[r] : 0;
			const std::size_t placed = r < rulePlacerCounts.size() ? rulePlacerCounts[r] : 0;
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(rule.file.c_str());
			ImGui::TableNextColumn();
			ImGui::Text("%zu", rule.index);  // i18n-ignore: number
			ImGui::TableNextColumn();
			if (rule.exclude)
				ImGui::TextColored(MutedColor(), "%s", T(TKEY("debug_excluded"), "(excluded)"));
			else
				ImGui::TextUnformatted(rule.profile.c_str());
			ImGui::TableNextColumn();
			ImGui::Text("%g", rule.flames);  // i18n-ignore: number
			ImGui::TableNextColumn();
			ImGui::Text("%zu", records);  // i18n-ignore: number
			ImGui::TableNextColumn();
			ImGui::Text("%zu", placed);  // i18n-ignore: number
		}
		ImGui::EndTable();
	}
	if (!library.skipped.empty()) {
		ImGui::TextColored(MutedColor(), "%s", T(TKEY("debug_skipped"), "Rule files for mods that aren't loaded:"));
		for (const auto& file : library.skipped)
			ImGui::TextColored(MutedColor(), "  %s", file.c_str());  // i18n-ignore: file name
	}

	if (!library.errors.empty() || !unresolvedLights.empty() || !placer.errors.empty()) {
		ImGui::SeparatorText(T(TKEY("debug_problems"), "File Problems"));
		for (const auto& error : library.errors)
			ImGui::TextColored(WarningColor(), "%s", error.c_str());
		for (const auto& light : unresolvedLights)
			ImGui::TextColored(WarningColor(), T(TKEY("debug_unresolved"), "No record for %s"), light.c_str());
		for (const auto& error : placer.errors)
			ImGui::TextColored(WarningColor(), "%s", error.c_str());
	}

	ImGui::SeparatorText(T(TKEY("debug_nearby"), "Lights Near the Camera"));
	ImGui::TextWrapped("%s", T(TKEY("debug_nearby_note"), "Intensity is worked out from each light's live colour and fade at Point Light Mult 1.0. Vanilla-falloff lights have no single candela; their value, marked ~, is the strongest point source they match."));

	auto* shadowSceneNode = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
	if (!shadowSceneNode)
		return;

	const RE::NiPoint3 eyePosition = Util::GetEyePosition();
	const auto& linearLighting = globals::features::linearLighting;
	const float multiplier = linearLighting.settings.pointLightMult;
	// The shader raises the vanilla falloff to the game gamma only under Linear Lighting.
	const float gamma = 1.0f / linearLighting.GetEffects11InputCurve();
	const float equivalentFactor = EquivalentFactor(gamma);

	struct Nearby
	{
		std::string name;
		std::string profile;
		float candela;
		float distance;
		float lux;
		bool inverseSquare;
	};
	std::vector<Nearby> nearby;

	const auto visit = [&](const RE::NiPointer<RE::BSLight>& a_entry) {
		auto* bsLight = a_entry.get();
		auto* niLight = bsLight ? bsLight->light.get() : nullptr;
		if (!niLight || !bsLight->pointLight)
			return;
		const float distance = niLight->world.translate.GetDistance(eyePosition) / UnitsPerMetre;
		if (distance > NearbyRange)
			return;
		const auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(niLight);
		const bool inverseSquare = runtimeData->flags.any(LightLimitFix::LightFlags::InverseSquare);
		const float fade = runtimeData->fade * bsLight->lodDimmer;
		const float colorLuminance = WorkingLuminance(linearLighting.LightColorToWorking(niLight));

		Nearby entry;
		entry.distance = distance;
		entry.inverseSquare = inverseSquare;
		if (inverseSquare) {
			entry.candela = FireProfiles::ShadingScale * fade * colorLuminance;
			entry.lux = Illuminance(entry.candela, distance, runtimeData->size, multiplier);
		} else {
			const float radius = runtimeData->radius / UnitsPerMetre;
			entry.candela = equivalentFactor * std::numbers::pi_v<float> * fade * colorLuminance * radius * radius;
			const float falloff = radius > 0.0f ? std::max(1.0f - (distance / radius) * (distance / radius), 0.0f) : 0.0f;
			entry.lux = std::numbers::pi_v<float> * multiplier * fade * colorLuminance * std::pow(falloff, gamma);
		}

		const auto* record = runtimeData->lighFormId ? RE::TESForm::LookupByID<RE::TESObjectLIGH>(runtimeData->lighFormId) : nullptr;
		entry.name = record ? Util::GetFormEditorID(record) : std::string();
		if (entry.name.empty())
			entry.name = record ? Util::FormIdToSpid(record->GetFormID()) : niLight->name.c_str();
		if (record) {
			if (const auto match = matchByForm.find(record->GetFormID()); match != matchByForm.end() && matches[match->second].profile < profiles.size())
				entry.profile = profiles[matches[match->second].profile].name;
		}
		nearby.push_back(std::move(entry));
	};
	for (const auto& entry : shadowSceneNode->GetRuntimeData().activeLights)
		visit(entry);
	for (const auto& entry : shadowSceneNode->GetRuntimeData().activeShadowLights)
		visit(entry);

	std::ranges::sort(nearby, {}, &Nearby::distance);
	if (nearby.size() > MaxNearbyLights)
		nearby.resize(MaxNearbyLights);

	if (ImGui::BeginTable("##nearby", 5, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
		ImGui::TableSetupColumn(T(TKEY("debug_light"), "Light"));
		ImGui::TableSetupColumn(T(TKEY("debug_profile"), "Profile"));
		ImGui::TableSetupColumn(T(TKEY("debug_candela"), "Intensity (cd)"));
		ImGui::TableSetupColumn(T(TKEY("debug_distance"), "Distance (m)"));
		ImGui::TableSetupColumn(T(TKEY("debug_lux"), "At Camera (lux)"));
		ImGui::TableHeadersRow();
		for (const auto& entry : nearby) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(entry.name.c_str());
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(entry.profile.c_str());
			ImGui::TableNextColumn();
			ImGui::Text(entry.inverseSquare ? "%.2f" : "~%.2f", entry.candela);  // i18n-ignore: number
			ImGui::TableNextColumn();
			ImGui::Text("%.1f", entry.distance);  // i18n-ignore: number
			ImGui::TableNextColumn();
			ImGui::Text("%.3f", entry.lux);  // i18n-ignore: number
		}
		ImGui::EndTable();
	}
}
