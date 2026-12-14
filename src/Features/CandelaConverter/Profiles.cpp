#include "Profiles.h"

#include "I18n/I18n.h"
#include "Planckian.h"
#include "Utils/ColorSpace.h"
#include "Utils/FileSystem.h"
#include "Utils/Format.h"

#define I18N_KEY_PREFIX "feature.candela_converter."

namespace
{
	constexpr float MinBrightness = 1.0f;
	constexpr float MaxBrightness = 100000.0f;
	constexpr float MinTemperature = 1000.0f;
	constexpr float MaxTemperature = 4000.0f;
	constexpr float MinDimension = 0.1f;
	constexpr float MaxDimension = 2000.0f;
	constexpr float MinTrim = -6.0f;
	constexpr float MaxTrim = 6.0f;
	constexpr float MinCutoffLux = 0.0001f;
	constexpr float MaxCutoffLux = 100.0f;
	constexpr float MaxFlames = 1000.0f;

	// Light Limit Fix clamps the record cut-off to 0.01..1 and reads exactly 1 as "use the default".
	constexpr float MinRecordCutoff = 0.01f;
	constexpr float MaxRecordCutoff = 0.999f;
	// Light Limit Fix clamps the sphere-light size to 0.01..50 m.
	constexpr float MinSize = 0.01f;
	// Light Limit Fix's distance scale (Scale in LightLimitFix.h): the shader attenuates by 0.8 / (d² + 0.4 size²) in metres.
	constexpr float AttenuationScale = 0.8f;

	float ReadNumber(const json& a_object, std::string_view a_key, float a_default)
	{
		const auto it = a_object.find(a_key);
		if (it == a_object.end() || !it->is_number())
			return a_default;
		const float value = it->get<float>();
		return std::isfinite(value) ? value : a_default;
	}

	std::string ReadString(const json& a_object, std::string_view a_key, std::string_view a_default = {})
	{
		const auto it = a_object.find(a_key);
		return it != a_object.end() && it->is_string() ? it->get<std::string>() : std::string(a_default);
	}

	void ReadStrings(const json& a_object, std::string_view a_key, std::vector<std::string>& a_out)
	{
		const auto it = a_object.find(a_key);
		if (it == a_object.end() || !it->is_array())
			return;
		for (const auto& value : *it) {
			if (value.is_string() && !value.get<std::string>().empty())
				a_out.push_back(value.get<std::string>());
		}
	}

	bool IsPluginLoaded(const std::string& a_name)
	{
		auto* dataHandler = RE::TESDataHandler::GetSingleton();
		return dataHandler && (dataHandler->LookupLoadedModByName(a_name) || dataHandler->LookupLoadedLightModByName(a_name));
	}

	std::optional<FireProfiles::Emitter> ReadEmitter(const json& a_object)
	{
		const auto value = Util::ToLower(ReadString(a_object, "emitter"));
		if (value == "flame")
			return FireProfiles::Emitter::Flame;
		if (value == "solid" || value == "glowing solid")
			return FireProfiles::Emitter::GlowingSolid;
		return std::nullopt;
	}

	std::vector<std::filesystem::path> ListJsonFiles(std::string_view a_folder)
	{
		std::vector<std::filesystem::path> files;
		std::error_code error;
		std::filesystem::directory_iterator it(std::filesystem::path(a_folder), error);
		for (const auto end = std::filesystem::directory_iterator{}; !error && it != end; it.increment(error)) {
			std::error_code fileError;
			if (it->is_regular_file(fileError) && Util::ToLower(Util::PathHelpers::ToUtf8(it->path().extension())) == ".json")
				files.push_back(it->path());
		}
		std::ranges::sort(files);
		return files;
	}

	/** @brief Parses a file into a JSON object, or reports why it could not. */
	std::optional<json> ReadObject(const std::filesystem::path& a_path, std::vector<std::string>& a_errors)
	{
		const auto fileName = Util::PathHelpers::ToUtf8(a_path.filename());
		try {
			std::ifstream stream(a_path);
			auto data = json::parse(stream, nullptr, true, true);
			if (data.is_object())
				return data;
			a_errors.push_back(std::format("{}: {}", fileName, T(TKEY("error_not_object"), "expected a JSON object")));
		} catch (const std::exception& e) {
			a_errors.push_back(std::format("{}: {}", fileName, e.what()));
		}
		return std::nullopt;
	}

	template <class Item>
	Item* FindByName(std::vector<Item>& a_items, std::string_view a_name)
	{
		const auto it = std::ranges::find_if(a_items, [&](const Item& a_item) { return Util::IEquals(a_item.name, a_name); });
		return it != a_items.end() ? &*it : nullptr;
	}
}

const FireProfiles::Fuel* FireProfiles::Library::FindFuel(std::string_view a_name) const
{
	const auto it = std::ranges::find_if(fuels, [&](const Fuel& a_fuel) { return Util::IEquals(a_fuel.name, a_name); });
	return it != fuels.end() ? &*it : nullptr;
}

const FireProfiles::Profile* FireProfiles::Library::FindProfile(std::string_view a_name) const
{
	const auto it = std::ranges::find_if(profiles, [&](const Profile& a_profile) { return Util::IEquals(a_profile.name, a_name); });
	return it != profiles.end() ? &*it : nullptr;
}

void FireProfiles::ApplyFuel(Profile& a_profile, const Fuel& a_fuel)
{
	a_profile.fuel = a_fuel.name;
	a_profile.emitter = a_fuel.emitter;
	a_profile.brightness = a_fuel.brightness;
	a_profile.temperature = a_fuel.temperature;
	a_profile.estimate = a_fuel.estimate;
}

void FireProfiles::ClampProfile(Profile& a_profile)
{
	const Profile defaults;
	const auto clamp = [](float a_value, float a_fallback, float a_min, float a_max) {
		return std::clamp(std::isfinite(a_value) ? a_value : a_fallback, a_min, a_max);
	};
	a_profile.brightness = clamp(a_profile.brightness, defaults.brightness, MinBrightness, MaxBrightness);
	a_profile.temperature = clamp(a_profile.temperature, defaults.temperature, MinTemperature, MaxTemperature);
	a_profile.width = clamp(a_profile.width, defaults.width, MinDimension, MaxDimension);
	a_profile.height = clamp(a_profile.height, defaults.height, MinDimension, MaxDimension);
	a_profile.letThrough = clamp(a_profile.letThrough, defaults.letThrough, 0.0f, 100.0f);
	a_profile.trim = clamp(a_profile.trim, defaults.trim, MinTrim, MaxTrim);
	a_profile.cutoff = clamp(a_profile.cutoff, defaults.cutoff, MinCutoffLux, MaxCutoffLux);
}

FireProfiles::Profile FireProfiles::ReadProfile(const json& a_object, const Profile& a_base, const std::vector<Fuel>& a_fuels)
{
	Profile profile = a_base;
	if (const auto fuelName = ReadString(a_object, "fuel"); !fuelName.empty()) {
		const auto fuel = std::ranges::find_if(a_fuels, [&](const Fuel& a_fuel) { return Util::IEquals(a_fuel.name, fuelName); });
		if (fuel != a_fuels.end())
			ApplyFuel(profile, *fuel);
		else
			profile.fuel.clear();
	}

	const auto emitter = ReadEmitter(a_object).value_or(profile.emitter);
	const float brightness = ReadNumber(a_object, "brightness", profile.brightness);
	const float temperature = ReadNumber(a_object, "temperature", profile.temperature);
	if (emitter != profile.emitter || brightness != profile.brightness || temperature != profile.temperature) {
		profile.fuel.clear();
		profile.emitter = emitter;
		profile.brightness = brightness;
		profile.temperature = temperature;
	}
	if (profile.fuel.empty()) {
		const auto estimate = a_object.find("estimate");
		profile.estimate = estimate == a_object.end() || !estimate->is_boolean() || estimate->get<bool>();
	}

	profile.width = ReadNumber(a_object, "width", profile.width);
	profile.height = ReadNumber(a_object, "height", profile.height);
	profile.letThrough = ReadNumber(a_object, "letThrough", profile.letThrough);
	profile.trim = ReadNumber(a_object, "trim", profile.trim);
	profile.cutoff = ReadNumber(a_object, "cutoff", profile.cutoff);
	ClampProfile(profile);
	return profile;
}

json FireProfiles::WriteProfile(const Profile& a_profile)
{
	json object = {
		{ "emitter", a_profile.emitter == Emitter::Flame ? "flame" : "solid" },
		{ "brightness", a_profile.brightness },
		{ "temperature", a_profile.temperature },
		{ "width", a_profile.width },
		{ "height", a_profile.height },
		{ "letThrough", a_profile.letThrough },
		{ "trim", a_profile.trim },
		{ "cutoff", a_profile.cutoff },
		{ "estimate", a_profile.estimate },
	};
	if (!a_profile.fuel.empty())
		object["fuel"] = a_profile.fuel;
	return object;
}

FireProfiles::Library FireProfiles::Load()
{
	Library library;

	for (const auto& path : ListJsonFiles(ProfilesPath)) {
		const auto data = ReadObject(path, library.errors);
		if (!data)
			continue;
		const auto fileName = Util::PathHelpers::ToUtf8(path.filename());

		if (const auto fuels = data->find("fuels"); fuels != data->end() && fuels->is_array()) {
			for (const auto& item : *fuels) {
				const auto name = item.is_object() ? ReadString(item, "name") : std::string();
				if (name.empty()) {
					library.errors.push_back(std::format("{}: {}", fileName, T(TKEY("error_fuel_unnamed"), "skipped a fuel without a name")));
					continue;
				}
				Fuel fuel;
				if (const auto* existing = FindByName(library.fuels, name))
					fuel = *existing;
				fuel.name = name;
				fuel.emitter = ReadEmitter(item).value_or(fuel.emitter);
				fuel.brightness = std::clamp(ReadNumber(item, "brightness", fuel.brightness), MinBrightness, MaxBrightness);
				fuel.temperature = std::clamp(ReadNumber(item, "temperature", fuel.temperature), MinTemperature, MaxTemperature);
				const auto estimate = item.find("estimate");
				fuel.estimate = estimate == item.end() || !estimate->is_boolean() || estimate->get<bool>();
				if (auto* existing = FindByName(library.fuels, name))
					*existing = std::move(fuel);
				else
					library.fuels.push_back(std::move(fuel));
			}
		}

		if (const auto profiles = data->find("profiles"); profiles != data->end() && profiles->is_array()) {
			for (const auto& item : *profiles) {
				const auto name = item.is_object() ? ReadString(item, "name") : std::string();
				if (name.empty()) {
					library.errors.push_back(std::format("{}: {}", fileName, T(TKEY("error_profile_unnamed"), "skipped a profile without a name")));
					continue;
				}
				const auto fuelName = ReadString(item, "fuel");
				if (!fuelName.empty() && !library.FindFuel(fuelName))
					library.errors.push_back(std::format("{}: {} \"{}\"", fileName, T(TKEY("error_unknown_fuel"), "profile names an unknown fuel"), fuelName));
				auto* existing = FindByName(library.profiles, name);
				auto profile = ReadProfile(item, existing ? *existing : Profile{}, library.fuels);
				profile.name = name;
				if (existing)
					*existing = std::move(profile);
				else
					library.profiles.push_back(std::move(profile));
			}
		}
	}

	for (const auto& path : ListJsonFiles(RulesPath)) {
		const auto data = ReadObject(path, library.errors);
		if (!data)
			continue;
		const auto fileName = Util::PathHelpers::ToUtf8(path.filename());
		const auto rules = data->find("rules");
		if (rules == data->end() || !rules->is_array())
			continue;

		std::vector<std::string> required;
		ReadStrings(*data, "requires", required);
		if (!required.empty() && std::ranges::none_of(required, IsPluginLoaded)) {
			library.skipped.push_back(fileName);
			continue;
		}

		for (std::size_t index = 0; index < rules->size(); ++index) {
			const auto& item = (*rules)[index];
			if (!item.is_object())
				continue;
			Rule rule;
			rule.file = fileName;
			rule.index = index;
			rule.profile = ReadString(item, "profile");
			rule.flames = std::clamp(ReadNumber(item, "flames", 1.0f), 0.0f, MaxFlames);
			const auto exclude = item.find("exclude");
			rule.exclude = exclude != item.end() && exclude->is_boolean() && exclude->get<bool>();
			ReadStrings(item, "lights", rule.lights);
			ReadStrings(item, "models", rule.models);
			if ((rule.lights.empty() && rule.models.empty()) || (!rule.exclude && !library.FindProfile(rule.profile))) {
				library.errors.push_back(std::format("{}: {} {} \"{}\"", fileName, T(TKEY("error_rule_skipped"), "skipped a rule without lights or models, or with an unknown profile, at index"), index, rule.profile));
				continue;
			}
			library.rules.push_back(std::move(rule));
		}
	}

	logger::info("[Candela Converter] Loaded {} fuels, {} profiles and {} rules", library.fuels.size(), library.profiles.size(), library.rules.size());
	for (const auto& file : library.skipped)
		logger::info("[Candela Converter] Skipped {}: none of the plugins it requires is loaded", file);
	for (const auto& error : library.errors)
		logger::warn("[Candela Converter] {}", error);
	return library;
}

FireProfiles::LightValues FireProfiles::Derive(const Profile& a_profile, float a_flames)
{
	LightValues values;
	values.luminance = a_profile.emitter == Emitter::Flame ?
	                       a_profile.brightness :
	                       SolidEmissivity * Planckian::BlackbodyLuminance(a_profile.temperature);

	// The flame seen from the side, as an ellipse of the given width and height.
	const float widthMetres = a_profile.width * 0.01f;
	const float heightMetres = a_profile.height * 0.01f;
	const float area = std::numbers::pi_v<float> * 0.25f * widthMetres * heightMetres;
	const float flames = std::max(std::isfinite(a_flames) ? a_flames : 1.0f, 0.0f);
	values.candela = values.luminance * area * a_profile.letThrough * 0.01f * std::exp2(a_profile.trim) * flames;
	values.size = std::max(std::sqrt(widthMetres * heightMetres) * 0.5f, MinSize);

	// Encode to the record's 8-bit sRGB colour, then decode it the way Linear Lighting will, so the
	// fade is worked out from the colour the shader actually sees.
	const auto linear = Planckian::LinearColor(a_profile.temperature);
	const float channels[3] = { linear.red, linear.green, linear.blue };
	float decoded[3];
	for (int i = 0; i < 3; ++i) {
		const float encoded = std::clamp(Util::ColorSpace::LinearToSRGB(channels[i]), 0.0f, 1.0f);
		values.color[i] = static_cast<std::uint8_t>(std::lround(encoded * 255.0f));
		decoded[i] = Util::ColorSpace::SRGBToLinear(values.color[i] / 255.0f);
	}
	values.linear = { decoded[0], decoded[1], decoded[2] };
	values.colorLuminance = std::max(0.2126f * decoded[0] + 0.7152f * decoded[1] + 0.0722f * decoded[2], 1e-4f);

	values.fade = values.candela / (ShadingScale * values.colorLuminance);

	// Light Limit Fix ends the light where colour-free intensity 4 × fade × attenuation falls to the
	// cut-off; in lux that is cut-off × π × S × Y.
	const float cutoff = a_profile.cutoff / (std::numbers::pi_v<float> * values.colorLuminance);
	values.cutoff = std::clamp(cutoff, MinRecordCutoff, MaxRecordCutoff);
	values.cutoffClamped = cutoff < MinRecordCutoff || cutoff > MaxRecordCutoff;
	const float radiusSquared = AttenuationScale * 4.0f * values.fade / values.cutoff - 0.5f * AttenuationScale * values.size * values.size;
	values.radius = std::sqrt(std::max(radiusSquared, 0.0f));
	return values;
}

bool FireProfiles::MatchesPattern(std::string_view a_pattern, std::string_view a_text)
{
	// Iterative wildcard match with backtracking to the last '*'.
	std::size_t p = 0, t = 0, star = std::string_view::npos, resume = 0;
	const auto lower = [](char a_char) { return static_cast<char>(std::tolower(static_cast<unsigned char>(a_char))); };
	while (t < a_text.size()) {
		if (p < a_pattern.size() && (a_pattern[p] == '?' || lower(a_pattern[p]) == lower(a_text[t]))) {
			++p;
			++t;
		} else if (p < a_pattern.size() && a_pattern[p] == '*') {
			star = p++;
			resume = t;
		} else if (star != std::string_view::npos) {
			p = star + 1;
			t = ++resume;
		} else {
			return false;
		}
	}
	while (p < a_pattern.size() && a_pattern[p] == '*')
		++p;
	return p == a_pattern.size();
}
