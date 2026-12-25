#include "CommunityShadersCompat.h"

#include "Feature.h"
#include "Presets/UnifiedPresetCatalog.h"
#include "Utils/FileSystem.h"
#include "Utils/SettingsCatalog.h"

#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <unordered_set>
#include <vector>

using json = nlohmann::json;

namespace CommunityShadersCompat
{
	namespace
	{
		constexpr size_t kMaxTableSize = 256 * 1024;
		constexpr size_t kMaxPackFileSize = 1024 * 1024;
		constexpr size_t kMaxPackFilesScanned = 4000;

		struct Table
		{
			std::unordered_set<std::string> bottledShadersOnlyFeatures;
			std::unordered_map<std::string, json> parity;
			/// The "parity" section alone: values for settings Community Shaders does not have.
			std::unordered_map<std::string, json> bottledShadersOnlyParity;
			/// Per feature, the top-level keys and slash paths ("LUT/settings/LutBlend") only this build has.
			std::unordered_map<std::string, std::vector<std::string>> bottledShadersOnlyPaths;
		};

		void AddPaths(Table& table, const std::string& feature, const json& paths)
		{
			if (!paths.is_array())
				return;
			for (const auto& path : paths) {
				if (path.is_string() && !path.get_ref<const std::string&>().empty())
					table.bottledShadersOnlyPaths[feature].push_back(path.get<std::string>());
			}
		}

		Table Load()
		{
			Table table;
			const auto path = Util::PathHelpers::GetCommunityShaderPath() / "CommunityShadersCompat.json";
			const auto document = Util::FileHelpers::ReadJsonObject(path, "Community Shaders compatibility table", kMaxTableSize);
			if (!document) {
				logger::warn("[CommunityShadersCompat] {} is missing or invalid; Community Shaders presets apply without parity values", Util::PathHelpers::ToUtf8(path));
				return table;
			}
			if (const auto features = document->find("bottledShadersOnlyFeatures"); features != document->end() && features->is_array()) {
				for (const auto& feature : *features) {
					if (feature.is_string())
						table.bottledShadersOnlyFeatures.insert(feature.get<std::string>());
				}
			}
			if (const auto parity = document->find("parity"); parity != document->end() && parity->is_object()) {
				for (const auto& [feature, values] : parity->items()) {
					if (!values.is_object())
						continue;
					table.parity[feature] = values;
					table.bottledShadersOnlyParity[feature] = values;
					for (const auto& [key, value] : values.items())
						table.bottledShadersOnlyPaths[feature].push_back(key);
				}
			}
			if (const auto defaults = document->find("csDefaults"); defaults != document->end() && defaults->is_object()) {
				for (const auto& [feature, values] : defaults->items()) {
					if (values.is_object())
						Util::Settings::MergeSettings(table.parity[feature], values);
				}
			}
			if (const auto exempt = document->find("exempt"); exempt != document->end() && exempt->is_object()) {
				for (const auto& [feature, paths] : exempt->items())
					AddPaths(table, feature, paths);
			}
			return table;
		}

		const Table& GetTable()
		{
			static const Table table = Load();
			return table;
		}

		bool HasPath(const json& values, std::string_view path)
		{
			const json* node = &values;
			size_t start = 0;
			while (start <= path.size()) {
				const size_t end = std::min(path.find('/', start), path.size());
				if (!node->is_object())
					return false;
				const auto found = node->find(std::string(path.substr(start, end - start)));
				if (found == node->end())
					return false;
				node = &*found;
				start = end + 1;
			}
			return true;
		}

		float ReadFloat(const json& values, const char* key, float fallback)
		{
			const auto found = values.find(key);
			if (found == values.end() || !found->is_number())
				return fallback;
			const float value = found->get<float>();
			return std::isfinite(value) ? value : fallback;
		}

		bool ReadBool(const json& values, const char* key, bool fallback)
		{
			const auto found = values.find(key);
			if (found == values.end())
				return fallback;
			if (found->is_boolean())
				return found->get<bool>();
			if (found->is_number())
				return found->get<double>() != 0.0;
			return fallback;
		}

		/// Screen Space GI's look settings on Radiance Cascades: GI on/off and strength, AO strength, and AO radius relative to each default.
		json TranslateScreenSpaceGI(const json& values)
		{
			constexpr float kGIDefaultAORadius = 256.0f;
			constexpr float kCascadesDefaultAORadius = 150.0f;
			json result = json::object();
			if (values.contains("Enabled"))
				result["Enabled"] = ReadBool(values, "Enabled", true);
			if (values.contains("EnableGI") || values.contains("GIStrength"))
				result["Strength"] = ReadBool(values, "EnableGI", true) ? std::clamp(ReadFloat(values, "GIStrength", 1.0f), 0.0f, 10.0f) : 0.0f;
			if (values.contains("AOPower"))
				result["AOPower"] = std::clamp(ReadFloat(values, "AOPower", 1.0f), 0.0f, 6.0f);
			if (values.contains("AORadius"))
				result["AORadius"] = std::clamp(ReadFloat(values, "AORadius", kGIDefaultAORadius) * (kCascadesDefaultAORadius / kGIDefaultAORadius), 16.0f, 1000.0f);
			return result;
		}

		bool SameValue(const json& a, const json& b)
		{
			const auto asNumber = [](const json& value, double& out) {
				if (value.is_boolean())
					out = value.get<bool>() ? 1.0 : 0.0;
				else if (value.is_number())
					out = value.get<double>();
				else
					return false;
				return true;
			};
			double x = 0.0;
			double y = 0.0;
			if (asNumber(a, x) && asNumber(b, y))
				return std::abs(x - y) <= 1e-4 * std::max(1.0, std::abs(y));
			if (a.is_array() && b.is_array()) {
				if (a.size() != b.size())
					return false;
				for (size_t index = 0; index < a.size(); ++index) {
					if (!SameValue(a[index], b[index]))
						return false;
				}
				return true;
			}
			return a == b;
		}

		/// Radiance Cascades' look settings in Screen Space GI's terms; the inverse of TranslateScreenSpaceGI.
		json TranslateRadianceCascades(const json& values)
		{
			constexpr float kGIDefaultAORadius = 256.0f;
			constexpr float kCascadesDefaultAORadius = 150.0f;
			json result = json::object();
			if (values.contains("Enabled"))
				result["Enabled"] = ReadBool(values, "Enabled", true);
			if (values.contains("Strength")) {
				const float strength = ReadFloat(values, "Strength", 1.0f);
				result["EnableGI"] = strength > 0.0f;
				result["GIStrength"] = std::clamp(strength, 0.0f, 6.0f);
			}
			if (values.contains("AOPower"))
				result["AOPower"] = std::clamp(ReadFloat(values, "AOPower", 1.0f), 0.0f, 6.0f);
			if (values.contains("AORadius"))
				result["AORadius"] = std::clamp(ReadFloat(values, "AORadius", kCascadesDefaultAORadius) * (kGIDefaultAORadius / kCascadesDefaultAORadius), 10.0f, 1024.0f);
			return result;
		}

		/// The Procedural Night Sky aurora in Procedural Aurora's terms; the inverse of TranslateProceduralAurora.
		json TranslateNightSkyAurora(const json& values)
		{
			constexpr float kAuroraDefaultBrightness = 0.75f;
			constexpr float kAuroraDefaultSpeed = 0.6f;
			json result = json::object();
			if (values.contains("auroraIntensity")) {
				const float intensity = ReadFloat(values, "auroraIntensity", 1.0f);
				result["Enabled"] = ReadBool(values, "enabled", true) && intensity > 0.0f;
				result["Brightness"] = std::clamp(intensity * kAuroraDefaultBrightness, 0.0f, 3.0f);
			}
			if (values.contains("auroraSpeed"))
				result["Speed"] = std::clamp(ReadFloat(values, "auroraSpeed", 1.0f) * kAuroraDefaultSpeed, 0.0f, 4.0f);
			return result;
		}

		/// Procedural Aurora's brightness and speed on the Procedural Night Sky aurora, relative to each feature's default.
		json TranslateProceduralAurora(const json& values)
		{
			constexpr float kAuroraDefaultBrightness = 0.75f;
			constexpr float kAuroraDefaultSpeed = 0.6f;
			json result = json::object();
			const bool enabled = ReadBool(values, "Enabled", true);
			if (values.contains("Enabled") || values.contains("Brightness"))
				result["auroraIntensity"] = enabled ? std::clamp(ReadFloat(values, "Brightness", kAuroraDefaultBrightness) / kAuroraDefaultBrightness, 0.0f, 4.0f) : 0.0f;
			if (values.contains("Speed"))
				result["auroraSpeed"] = std::clamp(ReadFloat(values, "Speed", kAuroraDefaultSpeed) / kAuroraDefaultSpeed, 0.0f, 4.0f);
			return result;
		}
	}

	std::optional<Host> ReadHost(const json& manifest)
	{
		const auto found = manifest.find(kHostKey);
		if (found == manifest.end() || !found->is_string())
			return std::nullopt;
		const auto& host = found->get_ref<const std::string&>();
		if (_stricmp(host.c_str(), kBottledShadersHost) == 0)
			return Host::BottledShaders;
		if (_stricmp(host.c_str(), kCommunityShadersHost) == 0)
			return Host::CommunityShaders;
		return std::nullopt;
	}

	Host ResolvePackHost(const std::string& packId)
	{
		const auto packPaths = Util::PathHelpers::GetUnifiedPackPaths(packId);
		for (const auto& packPath : packPaths) {
			const auto manifest = UnifiedPresetCatalog::ReadPackManifest(packPath);
			if (const auto host = ReadHost(manifest))
				return *host;
			const auto type = manifest.find(UnifiedPresetCatalog::kPresetTypeKey);
			if (type != manifest.end() && type->is_string() &&
				_stricmp(type->get_ref<const std::string&>().c_str(), UnifiedPresetCatalog::GetPresetTypeName(UnifiedPresetCatalog::PresetType::E11)) == 0)
				return Host::BottledShaders;
		}

		size_t scanned = 0;
		bool setsFeatures = false;
		for (const auto& packPath : packPaths) {
			std::error_code ec;
			for (auto it = std::filesystem::recursive_directory_iterator(packPath, std::filesystem::directory_options::skip_permission_denied, ec);
				!ec && it != std::filesystem::recursive_directory_iterator(); it.increment(ec)) {
				if (scanned >= kMaxPackFilesScanned)
					return Host::CommunityShaders;
				const auto& path = it->path();
				if (it.depth() == 0 && it->is_directory(ec) && (_wcsicmp(path.filename().c_str(), L"Forms") == 0 || _wcsicmp(path.filename().c_str(), L"LUT") == 0)) {
					it.disable_recursion_pending();
					continue;
				}
				if (it.depth() == 0 || path.extension() != ".json" || !it->is_regular_file(ec))
					continue;
				++scanned;
				auto feature = Util::PathHelpers::ToUtf8(path.stem());
				if (const auto underscore = feature.find_last_of('_'); underscore != std::string::npos)
					feature.erase(0, underscore + 1);
				if (IsBottledShadersOnlyFeature(feature))
					return Host::BottledShaders;
				setsFeatures |= Feature::IsFeatureKnown(feature) || GetTranslationTarget(feature).has_value();
				if (!GetTable().bottledShadersOnlyPaths.contains(feature))
					continue;
				const auto values = Util::FileHelpers::ReadJsonObject(path, "preset file", kMaxPackFileSize);
				if (values && HasBottledShadersOnlySettings(feature, *values))
					return Host::BottledShaders;
			}
		}
		return setsFeatures ? Host::CommunityShaders : Host::BottledShaders;
	}

	bool IsBottledShadersOnlyFeature(std::string_view featureShortName)
	{
		return GetTable().bottledShadersOnlyFeatures.contains(std::string(featureShortName));
	}

	bool HasBottledShadersOnlySettings(std::string_view featureShortName, const json& values)
	{
		if (IsBottledShadersOnlyFeature(featureShortName))
			return true;
		const auto& paths = GetTable().bottledShadersOnlyPaths;
		const auto found = paths.find(std::string(featureShortName));
		return found != paths.end() &&
		       std::ranges::any_of(found->second, [&](const std::string& path) { return HasPath(values, path); });
	}

	const json* GetParityValues(std::string_view featureShortName)
	{
		const auto& parity = GetTable().parity;
		const auto found = parity.find(std::string(featureShortName));
		return found != parity.end() ? &found->second : nullptr;
	}

	std::optional<std::string_view> GetTranslationTarget(std::string_view communityShadersFeature)
	{
		if (communityShadersFeature == "ScreenSpaceGI")
			return "RadianceCascades";
		if (communityShadersFeature == "ProceduralAurora")
			return "ProceduralNightSky";
		return std::nullopt;
	}

	std::string ResolveFeatureName(std::string_view featureShortName)
	{
		return std::string(GetTranslationTarget(featureShortName).value_or(featureShortName));
	}

	std::optional<std::string_view> GetCommunityShadersCounterpart(std::string_view featureShortName)
	{
		if (featureShortName == "RadianceCascades")
			return "ScreenSpaceGI";
		if (featureShortName == "ProceduralNightSky")
			return "ProceduralAurora";
		return std::nullopt;
	}

	json TranslateForCommunityShaders(std::string_view featureShortName, const json& values)
	{
		if (!values.is_object())
			return json::object();
		if (featureShortName == "RadianceCascades")
			return TranslateRadianceCascades(values);
		if (featureShortName == "ProceduralNightSky")
			return TranslateNightSkyAurora(values);
		return json::object();
	}

	std::vector<std::string> ListSettingsCommunityShadersCannotMatch(std::string_view featureShortName, const json& values)
	{
		std::vector<std::string> pointers;
		const auto& parity = GetTable().bottledShadersOnlyParity;
		const auto found = parity.find(std::string(featureShortName));
		if (found == parity.end() || !values.is_object())
			return pointers;
		for (const auto& [key, parityValue] : found->second.items()) {
			const auto value = values.find(key);
			if (value != values.end() && !SameValue(*value, parityValue))
				pointers.push_back("/" + key);
		}
		return pointers;
	}

	json TranslateFeature(std::string_view communityShadersFeature, const json& values)
	{
		if (!values.is_object())
			return json::object();
		if (communityShadersFeature == "ScreenSpaceGI")
			return TranslateScreenSpaceGI(values);
		if (communityShadersFeature == "ProceduralAurora")
			return TranslateProceduralAurora(values);
		return json::object();
	}
}
