#include "CandelaConverter.h"

#include "CandelaConverter/Planckian.h"
#include "Features/LightLimitFix/Common.h"
#include "Features/LinearLighting.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "Menu.h"
#include "Profiler.h"
#include "Utils/ColorSpace.h"
#include "Utils/DebugSection.h"
#include "Utils/Form.h"
#include "Utils/Format.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

#include <imgui_stdlib.h>

#define I18N_KEY_PREFIX "feature.candela_converter."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	CandelaConverter::Settings,
	Enabled,
	UseProfiles,
	Brightness,
	Temperature,
	Size,
	Cutoff,
	Blacklist)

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

	// Slider ranges of the global multipliers.
	constexpr float MinBrightness = 0.01f;
	constexpr float MaxBrightness = 100.0f;
	constexpr float MinTemperature = 0.5f;
	constexpr float MaxTemperature = 2.0f;
	constexpr float MinSize = 0.1f;
	constexpr float MaxSize = 10.0f;
	constexpr float MinCutoff = 0.1f;
	constexpr float MaxCutoff = 10.0f;

	// Mirrors LightLimitFix::DefaultCutoff and DefaultShadowCasterCutoff: the cut-off a light gets when its own is
	// exactly 1, which Light Limit Fix reads as "no override".
	constexpr float DefaultCutoff = 0.05f;
	constexpr float DefaultShadowCasterCutoff = 0.022f;

	// Mirrors the size range Light Limit Fix and Light Placer clamp to.
	constexpr float MinLightSize = 0.01f;
	constexpr float MaxLightSize = 50.0f;

	constexpr std::uint32_t InverseSquareBit = static_cast<std::uint32_t>(LightLimitFix::LightFlags::InverseSquare);
	constexpr std::uint32_t LinearBit = static_cast<std::uint32_t>(LightLimitFix::LightFlags::Linear);

	/** @brief A spotlight's record FOV is its cone angle, so Candela Converter leaves it alone. */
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

	/** @brief Light Limit Fix reads a cut-off of exactly 1 as "no override", so a computed one steps off it. */
	float AvoidDefaultCutoff(float a_cutoff)
	{
		return a_cutoff == 1.0f ? std::nextafter(1.0f, 2.0f) : a_cutoff;
	}

	std::string Trim(std::string_view a_text)
	{
		const auto first = a_text.find_first_not_of(" \t");
		if (first == std::string_view::npos)
			return {};
		return std::string(a_text.substr(first, a_text.find_last_not_of(" \t") - first + 1));
	}
}

void CandelaConverter::SaveSettings(json& o_json)
{
	const std::scoped_lock lock(dataMutex);
	o_json = settings;
	o_json[ProfilesKey] = profileOverrides;
}

void CandelaConverter::LoadSettings(json& o_json)
{
	Settings read;
	try {
		read = o_json;
	} catch (const json::exception& e) {
		logger::warn("[Candela Converter] Settings unreadable, using defaults: {}", e.what());
		read = {};
	}
	ClampSettings(read);
	bool blacklistChanged = false;
	{
		const std::scoped_lock lock(dataMutex);
		blacklistChanged = read.Blacklist != settings.Blacklist;
		settings = std::move(read);
		const auto overrides = o_json.find(ProfilesKey);
		profileOverrides = overrides != o_json.end() && overrides->is_object() ? *overrides : json::object();
		RebuildProfiles();
	}
	QueueApply(blacklistChanged);
}

void CandelaConverter::RestoreDefaultSettings()
{
	{
		const std::scoped_lock lock(dataMutex);
		settings = {};
		profileOverrides = json::object();
		RebuildProfiles();
	}
	QueueApply(true);
}

void CandelaConverter::ClampSettings(Settings& a_settings)
{
	const auto clampMultiplier = [](float& a_value, float a_min, float a_max) {
		a_value = std::isfinite(a_value) ? std::clamp(a_value, a_min, a_max) : 1.0f;
	};
	clampMultiplier(a_settings.Brightness, MinBrightness, MaxBrightness);
	clampMultiplier(a_settings.Temperature, MinTemperature, MaxTemperature);
	clampMultiplier(a_settings.Size, MinSize, MaxSize);
	clampMultiplier(a_settings.Cutoff, MinCutoff, MaxCutoff);

	std::vector<std::string> blacklist;
	for (const auto& entry : a_settings.Blacklist) {
		auto trimmed = Trim(entry);
		if (trimmed.empty() || std::ranges::any_of(blacklist, [&](const std::string& a_kept) { return Util::IEquals(a_kept, trimmed); }))
			continue;
		blacklist.push_back(std::move(trimmed));
	}
	a_settings.Blacklist = std::move(blacklist);
}

CandelaConverter::Multipliers CandelaConverter::GetMultipliers(const Settings& a_settings)
{
	return { a_settings.Brightness, a_settings.Temperature, a_settings.Size, a_settings.Cutoff };
}

void CandelaConverter::AddToBlacklist(const std::string& a_entry)
{
	{
		const std::scoped_lock lock(dataMutex);
		settings.Blacklist.push_back(a_entry);
		ClampSettings(settings);
	}
	QueueApply(true);
}

void CandelaConverter::DataLoaded()
{
	Reload();
	dataLoaded = true;
	ApplyRecords();
}

void CandelaConverter::RebuildProfiles()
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
	placerValuesDirty = true;
}

void CandelaConverter::Reload()
{
	auto newLibrary = FireProfiles::Load();
	auto newPlacer = FireLightPlacer::Load();

	const std::scoped_lock lock(dataMutex);
	RestoreRecords();
	library = std::move(newLibrary);
	RebuildProfiles();

	unresolvedLights.clear();
	matcher.Build(library.rules, profiles, unresolvedLights);
	blacklistUnresolved.clear();
	blacklist.Build(settings.Blacklist, blacklistUnresolved);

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
			if (!blacklist.Empty()) {
				const auto* model = light->As<RE::TESModel>();
				if (blacklist.Contains(light->GetFormID(), editorId, model ? FireProfiles::NormalizeModelPath(model->GetModel()) : std::string()))
					continue;
			}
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
	logger::info("[Candela Converter] Matched {} light records", matches.size());
	for (const auto& light : unresolvedLights)
		logger::warn("[Candela Converter] No record for {}", light);
	for (const auto& light : blacklistUnresolved)
		logger::warn("[Candela Converter] No record for blacklist entry {}", light);

	// Lights in the scene resolve again against the new configs, rules and blacklist on their next frame.
	placer = std::move(newPlacer);
	++sceneGeneration;
	rulePlacerCounts.assign(library.rules.size(), 0);
	placerFireLights = 0;
	std::unordered_set<std::string_view> fireFiles;
	for (auto& [key, lights] : placer.lights) {
		for (auto& light : lights) {
			std::string editorId;
			const RE::FormID form = light.light.empty() ? 0 : ResolvePlacerLight(light.light, editorId);
			light.assignment = matcher.Classify(form, editorId, &light.models);
			if (!light.assignment || light.assignment->exclude)
				continue;
			const bool blacklisted = !blacklist.Empty() &&
			                         (blacklist.Contains(form, editorId, {}) ||
										 std::ranges::any_of(light.models, [&](const std::string& a_model) { return blacklist.Contains(0, {}, a_model); }));
			if (blacklisted) {
				light.assignment.reset();
				continue;
			}
			++rulePlacerCounts[light.assignment->rule];
			++placerFireLights;
			fireFiles.insert(std::string_view(key).substr(0, key.find('|')));
		}
	}
	placerFireFiles = fireFiles.size();
	logger::info("[Candela Converter] {} Light Placer fire lights in {} of {} configs", placerFireLights, placerFireFiles, placer.files);
}

RE::FormID CandelaConverter::ResolvePlacerLight(std::string_view a_light, std::string& a_editorId) const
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

std::vector<FireProfiles::LightValues> CandelaConverter::DeriveAll() const
{
	std::vector<FireProfiles::LightValues> values;
	values.reserve(profiles.size());
	for (const auto& profile : profiles)
		values.push_back(FireProfiles::Derive(profile));
	return values;
}

float CandelaConverter::PlacerBaseFade(const SceneLight& a_light)
{
	// Light Placer reads the record each time it writes, so this follows Candela Converter's record changes.
	if (a_light.config->fade > 0.0f)
		return a_light.config->fade;
	return a_light.record ? a_light.record->fade : 0.0f;
}

float CandelaConverter::PlacerBaseSize(const SceneLight& a_light)
{
	// Mirrors Light Placer's LightData::GetSize.
	float size = a_light.config->size > 0.0f ? a_light.config->size : (a_light.record ? a_light.record->data.fov : 0.0f);
	if (size >= 50.0f)
		size = 1.414f;
	return std::clamp(size, MinLightSize, MaxLightSize);
}

std::string CandelaConverter::FindOwnerModel(RE::NiAVObject* a_light)
{
	for (RE::NiAVObject* object = a_light; object; object = object->parent) {
		if (auto* ref = object->GetUserData()) {
			auto* base = ref->GetBaseObject();
			auto* model = base ? base->As<RE::TESModel>() : nullptr;
			return model ? FireProfiles::NormalizeModelPath(model->GetModel()) : std::string();
		}
	}
	return {};
}

void CandelaConverter::ResolveSceneLight(SceneLight& a_entry, RE::BSLight& a_bsLight)
{
	a_entry.generation = sceneGeneration;
	a_entry.kind = SceneLightKind::Ignored;
	a_entry.config = nullptr;
	a_entry.fadeOffset = 0.0f;
	a_entry.applied = false;
	a_entry.shadow = a_bsLight.IsShadowLight();

	auto* niLight = a_entry.light.get();
	const auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(niLight);
	a_entry.record = runtimeData->lighFormId ? RE::TESForm::LookupByID<RE::TESObjectLIGH>(runtimeData->lighFormId) : nullptr;
	// A negative light darkens its surroundings: neither a flame nor a light to brighten.
	const auto& diffuse = runtimeData->diffuse;
	if ((a_entry.record && a_entry.record->data.flags.any(RE::TES_LIGHT_FLAGS::kNegative)) || runtimeData->fade < 0.0f || diffuse.red < 0.0f || diffuse.green < 0.0f || diffuse.blue < 0.0f)
		return;

	// The mesh picks between Light Placer entries that place the same light on different models.
	const std::string model = FindOwnerModel(niLight);
	if (!blacklist.Empty()) {
		const std::string editorId = a_entry.record ? Util::ToLower(Util::GetFormEditorID(a_entry.record)) : std::string();
		if (blacklist.Contains(a_entry.record ? a_entry.record->GetFormID() : 0, editorId, model)) {
			a_entry.kind = SceneLightKind::Blacklisted;
			return;
		}
	}

	if (recordsApplied) {
		if (const auto parsed = FireLightPlacer::ParseLightName(niLight->name.c_str())) {
			const auto* config = placer.Find(parsed->first, parsed->second, model);
			if (config && config->assignment && !config->assignment->exclude && config->assignment->profile < placerValues.size()) {
				a_entry.config = config;
				a_entry.kind = SceneLightKind::Placer;
				return;
			}
		} else if (a_entry.record && matchByForm.contains(a_entry.record->GetFormID())) {
			ResolveRecordLight(a_entry, a_entry.record);
			a_entry.kind = SceneLightKind::RecordFire;
			return;
		}
	}

	if (a_bsLight.pointLight && runtimeData->flags.any(LightLimitFix::LightFlags::InverseSquare))
		a_entry.kind = SceneLightKind::Global;
}

bool CandelaConverter::CaptureSource(SceneLight& a_entry)
{
	const auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(a_entry.light.get());
	if (!a_entry.applied) {
		a_entry.sourceCutoff = runtimeData->cutoffOverride;
		a_entry.sourceSize = runtimeData->size;
		a_entry.sourceDiffuse = runtimeData->diffuse;
		a_entry.sourceFlags = runtimeData->flags.underlying() & (InverseSquareBit | LinearBit);
		a_entry.applied = true;
		return true;
	}
	// A value that isn't the one Candela Converter wrote is a new write from the source: Light Placer's emittance or
	// colour keyframes, or Light Limit Fix's light editor.
	if (runtimeData->diffuse != a_entry.diffuse)
		a_entry.sourceDiffuse = runtimeData->diffuse;
	if (runtimeData->cutoffOverride != a_entry.cutoff)
		a_entry.sourceCutoff = runtimeData->cutoffOverride;
	if (runtimeData->size != a_entry.size)
		a_entry.sourceSize = runtimeData->size;
	return false;
}

void CandelaConverter::WriteLight(SceneLight& a_entry, const RE::NiColor& a_diffuse, float a_cutoff, float a_size)
{
	auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(a_entry.light.get());
	runtimeData->diffuse = a_diffuse;
	runtimeData->cutoffOverride = a_cutoff;
	runtimeData->size = a_size;
	a_entry.diffuse = runtimeData->diffuse;
	a_entry.cutoff = runtimeData->cutoffOverride;
	a_entry.size = runtimeData->size;
}

void CandelaConverter::ApplyPlacedLight(SceneLight& a_entry, bool a_linearLighting)
{
	const auto& assignment = *a_entry.config->assignment;
	const auto& value = placerValues[assignment.profile];
	if (CaptureSource(a_entry))
		a_entry.scale = a_entry.sourceSize / PlacerBaseSize(a_entry);

	// Light Placer's fade is its base fade times the reference scale, its global fade multiplier and the animation.
	// The gain turns that base into the profile's fade. Light Limit Fix shades with the working colour times the fade
	// and sizes the light from the fade over the cut-off, so a gain on the working colour and the inverse gain on the
	// cut-off give the light and the radius the fade times the gain would.
	const float baseFade = PlacerBaseFade(a_entry);
	const float gain = baseFade > 0.0f ? std::max(value.fade * assignment.flames / baseFade, 1e-6f) : 1.0f;
	RE::NiColor color(value.color[0] / 255.0f, value.color[1] / 255.0f, value.color[2] / 255.0f);
	for (float* channel : { &color.red, &color.green, &color.blue }) {
		// Mirrors LinearLighting::LightColorToWorking, which decodes the colour from sRGB; its gamut change is linear.
		*channel = a_linearLighting ? Util::ColorSpace::LinearToSRGB(gain * Util::ColorSpace::SRGBToLinear(*channel)) : gain * *channel;
	}
	WriteLight(a_entry, color, AvoidDefaultCutoff(value.cutoff / gain), value.size * a_entry.scale);

	auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(a_entry.light.get());
	runtimeData->flags.set(LightLimitFix::LightFlags::InverseSquare);
	runtimeData->flags.reset(LightLimitFix::LightFlags::Linear);
}

void CandelaConverter::ApplyGlobalLight(SceneLight& a_entry, const Multipliers& a_multipliers)
{
	CaptureSource(a_entry);

	// Linear Lighting decodes the colour from sRGB unless the light carries the Linear flag (see
	// LinearLighting::LightColorToWorking); the temperature shift and the gain work on the decoded colour.
	const bool linear = (a_entry.sourceFlags & LinearBit) != 0;
	RE::NiColor color = a_entry.sourceDiffuse;
	if (!linear) {
		for (float* channel : { &color.red, &color.green, &color.blue })
			*channel = Util::ColorSpace::SRGBToLinear(*channel);
	}
	color = Planckian::ShiftTemperature(color, a_multipliers.temperature);
	for (float* channel : { &color.red, &color.green, &color.blue }) {
		*channel *= a_multipliers.brightness;
		if (!linear)
			*channel = Util::ColorSpace::LinearToSRGB(*channel);
	}

	// As with a profile's gain, the brightness also divides the cut-off, so the light reaches as far as its fade
	// times the brightness would carry it.
	const float sourceCutoff = a_entry.sourceCutoff == 1.0f ? (a_entry.shadow ? DefaultShadowCasterCutoff : DefaultCutoff) : a_entry.sourceCutoff;
	const float cutoff = AvoidDefaultCutoff(sourceCutoff * a_multipliers.cutoff / a_multipliers.brightness);
	const float size = std::clamp(a_entry.sourceSize * a_multipliers.size, MinLightSize, MaxLightSize);
	WriteLight(a_entry, color, cutoff, size);
}

void CandelaConverter::ResolveRecordLight(SceneLight& a_entry, RE::TESObjectLIGH* a_record)
{
	a_entry.config = nullptr;
	a_entry.record = a_record;
	a_entry.fadeOffset = 0.0f;
	a_entry.applied = false;

	auto* niLight = a_entry.light.get();
	RE::TESObjectREFR* ref = nullptr;
	for (RE::NiAVObject* object = niLight; object && !ref; object = object->parent)
		ref = object->GetUserData();
	// Only the light's own placement carries an offset meant for it.
	if (!ref || ref->GetBaseObject() != a_record)
		return;
	if (const auto* lightData = ref->extraList.GetByType<RE::ExtraLightData>())
		a_entry.fadeOffset = lightData->data.fade;
}

void CandelaConverter::ApplyOffsetLight(SceneLight& a_entry)
{
	auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(a_entry.light.get());
	// The record holds the profile's fade, and the engine builds the placement's fade from it plus the offset,
	// times its flicker. The engine writes it from the game thread, so this runs right before Light Limit Fix reads it.
	const float target = a_entry.record->fade;
	const float baseFade = target + a_entry.fadeOffset;

	if (!a_entry.applied) {
		a_entry.sourceFade = runtimeData->fade;
		a_entry.baseFade = baseFade;
		a_entry.applied = true;
	} else {
		if (a_entry.baseFade != 0.0f && baseFade != 0.0f)
			a_entry.sourceFade *= baseFade / a_entry.baseFade;
		a_entry.baseFade = baseFade;
		if (runtimeData->fade != a_entry.fade)
			a_entry.sourceFade = runtimeData->fade;
	}

	runtimeData->fade = a_entry.baseFade != 0.0f ? a_entry.sourceFade * (target / a_entry.baseFade) : target;
	a_entry.fade = runtimeData->fade;
}

void CandelaConverter::RestoreSceneLight(SceneLight& a_entry)
{
	if (!a_entry.applied)
		return;
	a_entry.applied = false;
	auto* runtimeData = LLFCommon::RuntimeLightDataExt::Get(a_entry.light.get());
	switch (a_entry.kind) {
	case SceneLightKind::RecordFire:
		{
			// Only its fade was changed.
			const float baseFade = a_entry.record->fade + a_entry.fadeOffset;
			if (runtimeData->fade == a_entry.fade)
				runtimeData->fade = a_entry.baseFade != 0.0f ? a_entry.sourceFade * (baseFade / a_entry.baseFade) : a_entry.sourceFade;
			return;
		}
	case SceneLightKind::Placer:
	case SceneLightKind::Global:
		if (runtimeData->diffuse == a_entry.diffuse)
			runtimeData->diffuse = a_entry.sourceDiffuse;
		if (runtimeData->cutoffOverride == a_entry.cutoff)
			runtimeData->cutoffOverride = a_entry.sourceCutoff;
		if (runtimeData->size == a_entry.size)
			runtimeData->size = a_entry.sourceSize;
		// Only a profile changes the flags.
		if (a_entry.kind == SceneLightKind::Placer) {
			runtimeData->flags.reset(LightLimitFix::LightFlags::InverseSquare, LightLimitFix::LightFlags::Linear);
			runtimeData->flags.set(static_cast<LightLimitFix::LightFlags>(a_entry.sourceFlags));
		}
		return;
	default:
		return;
	}
}

void CandelaConverter::Prepass()
{
	auto* shadowSceneNode = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
	if (!shadowSceneNode || !dataLoaded)
		return;

	globals::profiler->BeginPass("CandelaConverter::SceneLights");
	UpdateSceneLights(*shadowSceneNode);
	globals::profiler->EndPass();
}

void CandelaConverter::UpdateSceneLights(RE::ShadowSceneNode& a_shadowSceneNode)
{
	const std::scoped_lock lock(dataMutex);
	reach = {};
	placedFires = 0;
	offsetFires = 0;
	globalLights = 0;

	const bool linearLighting = globals::features::linearLighting.IsLinearLightingActive();
	const Multipliers multipliers = GetMultipliers(settings);
	const bool globalActive = settings.Enabled && linearLighting && !multipliers.IsIdentity();
	if (!recordsApplied && !globalActive) {
		for (auto& [light, entry] : sceneLights)
			RestoreSceneLight(entry);
		sceneLights.clear();
		return;
	}

	// Profiles turning on or off changes which lights they set.
	if (resolvedWithProfiles != recordsApplied) {
		resolvedWithProfiles = recordsApplied;
		++sceneGeneration;
	}
	if (placerValuesDirty) {
		placerValues = DeriveAll();
		placerValuesDirty = false;
	}

	const auto visit = [&](const RE::NiPointer<RE::BSLight>& a_light) {
		auto* niLight = a_light ? a_light->light.get() : nullptr;
		if (!niLight)
			return;
		auto it = sceneLights.find(niLight);
		if (it == sceneLights.end())
			it = sceneLights.emplace(niLight, SceneLight{ .light = RE::NiPointer<RE::NiLight>(niLight) }).first;
		auto& entry = it->second;
		if (entry.generation != sceneGeneration) {
			RestoreSceneLight(entry);
			ResolveSceneLight(entry, *a_light);
		}

		bool adjusted = true;
		switch (entry.kind) {
		case SceneLightKind::Placer:
			ApplyPlacedLight(entry, linearLighting);
			++placedFires;
			++reach.profiled;
			break;
		case SceneLightKind::RecordFire:
			if (entry.fadeOffset != 0.0f) {
				ApplyOffsetLight(entry);
				++offsetFires;
			}
			++reach.profiled;
			break;
		case SceneLightKind::Global:
			if (globalActive) {
				ApplyGlobalLight(entry, multipliers);
				++globalLights;
			} else {
				RestoreSceneLight(entry);
				adjusted = false;
			}
			break;
		default:
			adjusted = false;
			break;
		}
		if (adjusted) {
			// Light Limit Fix wrote this radius last frame; it is what every pixel and shadow map in reach pays for.
			const float radius = LLFCommon::RuntimeLightDataExt::Get(niLight)->radius;
			++reach.lights;
			reach.shadowLights += entry.shadow ? 1 : 0;
			reach.radiusSum += radius;
			reach.radiusMax = std::max(reach.radiusMax, radius);
		}
	};
	for (const auto& light : a_shadowSceneNode.GetRuntimeData().activeLights)
		visit(light);
	for (const auto& light : a_shadowSceneNode.GetRuntimeData().activeShadowLights)
		visit(light);

	// An entry holding the only reference left belongs to a light its source has let go.
	if ((++sceneFrame & 0xFF) == 0)
		std::erase_if(sceneLights, [](const auto& a_entry) { return a_entry.second.light->GetRefCount() == 1; });
}

void CandelaConverter::RestoreRecords()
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

void CandelaConverter::ApplyRecords()
{
	const std::scoped_lock lock(dataMutex);
	if (!settings.Enabled || !settings.UseProfiles || !globals::features::linearLighting.IsLinearLightingActive()) {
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

void CandelaConverter::QueueApply(bool a_reload)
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

void CandelaConverter::DrawSettings()
{
	if (ImGui::Checkbox(T(TKEY("enabled"), "Enabled"), &settings.Enabled))
		QueueApply(false);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("enabled_tooltip"), "Applies the multipliers to every inverse-square light and the profiles to matched fires. Turning it off gives every light its own values back."));
	}

	const auto& linearLighting = globals::features::linearLighting;
	if (!linearLighting.IsLinearLightingActive()) {
		ImGui::TextColored(WarningColor(), "%s", T(TKEY("linear_lighting_off"), "Linear Lighting is off, so every light keeps its own values. Candela only means something under Linear Lighting."));
	} else {
		ImGui::Text(T(TKEY("point_light_mult"), "Point Light Mult: %.2f. At 1.0 profiled fires emit their real candela."), linearLighting.settings.pointLightMult);
	}

	DrawGlobalSection();

	ImGui::SeparatorText(T(TKEY("profiles"), "Fire Profiles"));
	if (ImGui::Checkbox(T(TKEY("use_profiles"), "Use Fire Profiles"), &settings.UseProfiles))
		QueueApply(false);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("use_profiles_tooltip"), "Fires a rules file matches take their profile's real-world values and ignore the multipliers. Turned off, they take the multipliers like every other light. Record fires already in the scene change when their cell reloads, and ISL Helper only converts records at game start."));
	}
	{
		Util::DisableGuard disabled(!settings.UseProfiles);
		DrawProfileEditor();
		DrawLightPlacerSection();
	}

	DrawBlacklistSection();

	ImGui::Spacing();
	if (Util::Button(T(TKEY("reload"), "Reload Profiles and Rules")))
		QueueApply(true);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("reload_tooltip"), "Rereads Data\\Shaders\\CandelaConverter\\Profiles\\*.json, Data\\Shaders\\CandelaConverter\\Rules\\*.json and the Light Placer configs, and matches lights again."));
	}
}

void CandelaConverter::DrawGlobalSection()
{
	ImGui::SeparatorText(T(TKEY("global"), "All Lights"));
	ImGui::TextWrapped("%s", T(TKEY("global_note"), "Every inverse-square light takes these, whether ISL Helper, Light Placer or another mod made it inverse-square. Fires a profile sets keep their profile."));

	ImGui::SliderFloat(T(TKEY("global_brightness"), "Brightness (×)"), &settings.Brightness, MinBrightness, MaxBrightness, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("global_brightness_tooltip"), "Multiplies each light's candela. Its reach grows with it, and its flicker keeps its shape."));
	}
	ImGui::SliderFloat(T(TKEY("global_temperature"), "Colour Temperature (×)"), &settings.Temperature, MinTemperature, MaxTemperature, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("global_temperature_tooltip"), "Multiplies each light's colour temperature, estimated from its colour: below 1 is warmer, above 1 cooler. Brightness stays the same, and tinted lights such as magic keep their tint."));
	}
	ImGui::SliderFloat(T(TKEY("global_size"), "Size (×)"), &settings.Size, MinSize, MaxSize, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("global_size_tooltip"), "Multiplies each light's sphere-light size. Larger lights are softer up close and spread their highlights wider."));
	}
	ImGui::SliderFloat(T(TKEY("global_cutoff"), "Cut-off (×)"), &settings.Cutoff, MinCutoff, MaxCutoff, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted(T(TKEY("global_cutoff_tooltip"), "Multiplies the light level where each light ends. Below 1 lights reach further and cost more; above 1 they end sooner."));
	}

	if (!GetMultipliers(settings).IsIdentity()) {
		if (Util::Button(T(TKEY("global_reset"), "Reset Multipliers"))) {
			settings.Brightness = 1.0f;
			settings.Temperature = 1.0f;
			settings.Size = 1.0f;
			settings.Cutoff = 1.0f;
		}
	}

	std::size_t adjusted = 0;
	{
		const std::scoped_lock lock(dataMutex);
		adjusted = globalLights;
	}
	ImGui::Text(T(TKEY("global_in_scene"), "Lights the multipliers adjusted last frame: %zu"), adjusted);
}

void CandelaConverter::DrawBlacklistSection()
{
	ImGui::SeparatorText(T(TKEY("blacklist"), "Blacklist"));
	ImGui::TextWrapped("%s", T(TKEY("blacklist_note"), "Lights here keep their mod's own values: no profile and no multipliers. Enter an editor ID (* and ? match anything), a form ID such as 0x12345~Skyrim.esm, or a mesh path ending in .nif. The Debug section's list of nearby lights can add them for you."));

	std::vector<std::string> entries;
	std::vector<std::string> unresolved;
	{
		const std::scoped_lock lock(dataMutex);
		entries = settings.Blacklist;
		unresolved = blacklistUnresolved;
	}

	std::optional<std::string> removed;
	if (entries.empty())
		ImGui::TextColored(MutedColor(), "%s", T(TKEY("blacklist_empty"), "No lights are blacklisted."));
	for (const auto& entry : entries) {
		ImGui::PushID(entry.c_str());
		if (Util::Button(T(TKEY("blacklist_remove"), "Remove")))
			removed = entry;
		ImGui::SameLine();
		ImGui::TextUnformatted(entry.c_str());
		if (std::ranges::any_of(unresolved, [&](const std::string& a_missing) { return Util::IEquals(a_missing, entry); })) {
			ImGui::SameLine();
			ImGui::TextColored(WarningColor(), "%s", T(TKEY("blacklist_no_record"), "(no loaded record)"));
		}
		ImGui::PopID();
	}

	bool add = ImGui::InputTextWithHint("##BlacklistEntry", T(TKEY("blacklist_hint"), "Editor ID, form ID or mesh"), &blacklistInput, ImGuiInputTextFlags_EnterReturnsTrue);
	ImGui::SameLine();
	const bool blank = Trim(blacklistInput).empty();
	{
		Util::DisableGuard disabled(blank);
		add |= Util::Button(T(TKEY("blacklist_add"), "Add"));
	}
	if (add && !blank) {
		AddToBlacklist(blacklistInput);
		blacklistInput.clear();
	}

	if (removed) {
		{
			const std::scoped_lock lock(dataMutex);
			std::erase_if(settings.Blacklist, [&](const std::string& a_entry) { return a_entry == *removed; });
		}
		QueueApply(true);
	}
}

void CandelaConverter::DrawProfileEditor()
{
	const std::scoped_lock lock(dataMutex);
	ImGui::Text(T(TKEY("matched_records"), "Fire light records matched: %zu"), recordsApplied ? matches.size() : 0);
	const std::size_t problems = library.errors.size() + unresolvedLights.size() + placer.errors.size();
	if (problems > 0)
		ImGui::TextColored(WarningColor(), T(TKEY("file_problems"), "%zu problems in the profile, rule and Light Placer files; the Debug section lists them."), problems);

	if (profiles.empty()) {
		ImGui::TextWrapped("%s", T(TKEY("no_profiles"), "No profiles loaded. Profiles go in Data\\Shaders\\CandelaConverter\\Profiles."));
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
		placerValuesDirty = true;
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
	ImGui::TextColored(MutedColor(), "%s", T(TKEY("cell_reload_note"), "Record lights already in the scene keep their old values until their cell reloads; Light Placer lights change at once."));
}

void CandelaConverter::DrawLightPlacerSection()
{
	const std::scoped_lock lock(dataMutex);
	ImGui::SeparatorText(T(TKEY("light_placer"), "Light Placer"));
	if (placer.files == 0) {
		ImGui::TextColored(MutedColor(), "%s", T(TKEY("light_placer_none"), "No Light Placer configs found."));
		return;
	}
	ImGui::Text(T(TKEY("light_placer_found"), "Fire lights: %zu, in %zu of %zu config files"), placerFireLights, placerFireFiles, placer.files);
	ImGui::Text(T(TKEY("light_placer_in_scene"), "Light Placer fires in the scene: %zu"), placedFires);
	ImGui::TextColored(MutedColor(), "%s", T(TKEY("light_placer_note"), "Light Placer builds its lights from its own configs, so Candela Converter adjusts them in memory each frame. Profile changes reach them at once, their flicker keeps its shape, and their configs are never edited."));
}

void CandelaConverter::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	// Blacklisting from the light list takes dataMutex itself, so it waits until the lock is released.
	std::string toBlacklist;
	{
		const std::scoped_lock lock(dataMutex);
		DrawDebugContents(toBlacklist);
	}
	if (!toBlacklist.empty())
		AddToBlacklist(toBlacklist);
}

void CandelaConverter::DrawDebugContents(std::string& o_blacklist)
{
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

	ImGui::SeparatorText(T(TKEY("debug_placer"), "Light Placer"));
	const auto placedWithFire = std::ranges::count_if(sceneLights, [](const auto& a_entry) { return a_entry.second.kind == SceneLightKind::Placer; });
	ImGui::Text(T(TKEY("debug_placer_tracked"), "Light Placer fires seen: %zu, adjusted last frame: %zu"), static_cast<std::size_t>(placedWithFire), placedFires);
	ImGui::Text(T(TKEY("debug_offset_fires"), "Record fires with a placement fade offset dropped last frame: %zu"), offsetFires);

	ImGui::SeparatorText(T(TKEY("debug_reach"), "Reach"));
	ImGui::Text(T(TKEY("debug_reach_lights"), "Lights adjusted last frame: %zu, %zu of them by profiles, %zu casting shadows"), reach.lights, reach.profiled, reach.shadowLights);
	if (reach.lights > 0)
		ImGui::Text(T(TKEY("debug_reach_radius"), "Reach: %.1f m on average, %.1f m at most"), reach.radiusSum / static_cast<float>(reach.lights) / UnitsPerMetre, reach.radiusMax / UnitsPerMetre);
	ImGui::TextWrapped("%s", T(TKEY("debug_reach_note"), "How far Light Limit Fix lets each adjusted light reach. Every pixel within reach shades the light, and a shadow-casting light renders everything within reach into its shadow map. The pass's own cost shows as CandelaConverter::SceneLights in the performance overlay."));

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
		const void* id;  ///< the light, as a stable widget ID
		std::string name;
		std::string identifier;  ///< what the blacklist would take: the editor ID, else the form ID; empty without a record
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
		entry.id = niLight;
		const std::string editorId = record ? Util::GetFormEditorID(record) : std::string();
		entry.identifier = !editorId.empty() ? editorId : (record ? Util::FormIdToSpid(record->GetFormID()) : std::string());
		entry.name = !entry.identifier.empty() ? entry.identifier : std::string(niLight->name.c_str());
		// An entry from before the last reload may point into configs that are gone; it resolves again next frame.
		if (const auto scene = sceneLights.find(niLight); scene != sceneLights.end() && scene->second.generation == sceneGeneration) {
			const auto& light = scene->second;
			switch (light.kind) {
			case SceneLightKind::Placer:
				// A Light Placer light takes its profile from its config, whatever its record's rule says.
				if (light.config->assignment->profile < profiles.size())
					entry.profile = I18n::GetSingleton()->Format(TKEY("debug_placer_profile"), { { "profile", profiles[light.config->assignment->profile].name } }, "{profile} (Light Placer)");
				break;
			case SceneLightKind::RecordFire:
				if (const auto match = matchByForm.find(light.record->GetFormID()); match != matchByForm.end() && matches[match->second].profile < profiles.size())
					entry.profile = profiles[matches[match->second].profile].name;
				break;
			case SceneLightKind::Global:
				entry.profile = T(TKEY("debug_set_by_multipliers"), "Multipliers");
				break;
			case SceneLightKind::Blacklisted:
				entry.profile = T(TKEY("debug_set_by_blacklist"), "Blacklisted");
				entry.identifier.clear();
				break;
			default:
				break;
			}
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

	if (ImGui::BeginTable("##nearby", 6, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
		ImGui::TableSetupColumn(T(TKEY("debug_light"), "Light"));
		ImGui::TableSetupColumn(T(TKEY("debug_set_by"), "Set By"));
		ImGui::TableSetupColumn(T(TKEY("debug_candela"), "Intensity (cd)"));
		ImGui::TableSetupColumn(T(TKEY("debug_distance"), "Distance (m)"));
		ImGui::TableSetupColumn(T(TKEY("debug_lux"), "At Camera (lux)"));
		ImGui::TableSetupColumn("##blacklist");  // i18n-ignore: column id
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
			ImGui::TableNextColumn();
			if (!entry.identifier.empty()) {
				ImGui::PushID(entry.id);
				if (Util::Button(T(TKEY("debug_blacklist_add"), "Blacklist")))
					o_blacklist = entry.identifier;
				ImGui::PopID();
			}
		}
		ImGui::EndTable();
	}
}
