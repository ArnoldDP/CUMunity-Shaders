#include "LightPlacer.h"

#include "Utils/FileSystem.h"
#include "Utils/Format.h"

namespace
{
	float ReadFloat(const nlohmann::json& a_object, std::string_view a_key)
	{
		const auto it = a_object.find(a_key);
		return it != a_object.end() && it->is_number() ? it->get<float>() : -1.0f;
	}
}

std::string FireLightPlacer::Key(std::string_view a_config, std::string_view a_light)
{
	// Light Placer names its lights after the config path with ".json" cut off.
	constexpr std::string_view extension = ".json";
	if (a_config.size() >= extension.size() && Util::IEquals(a_config.substr(a_config.size() - extension.size()), extension))
		a_config.remove_suffix(extension.size());
	std::string key = Util::ToLower(std::format("{}|{}", a_config, a_light));
	std::ranges::replace(key, '/', '\\');
	return key;
}

const FireLightPlacer::ConfigLight* FireLightPlacer::Configs::Find(std::string_view a_config, std::string_view a_light, std::string_view a_model) const
{
	const auto it = lights.find(Key(a_config, a_light));
	if (it == lights.end() || it->second.empty())
		return nullptr;
	if (!a_model.empty()) {
		for (const auto& light : it->second) {
			if (std::ranges::find(light.models, a_model) != light.models.end())
				return &light;
		}
	}
	return &it->second.front();
}

FireLightPlacer::Configs FireLightPlacer::Load()
{
	Configs configs;
	const std::filesystem::path root(ConfigPath);
	std::error_code error;
	if (!std::filesystem::is_directory(root, error))
		return configs;

	for (auto it = std::filesystem::recursive_directory_iterator(root, error); !error && it != std::filesystem::recursive_directory_iterator{}; it.increment(error)) {
		std::error_code fileError;
		if (!it->is_regular_file(fileError) || Util::ToLower(Util::PathHelpers::ToUtf8(it->path().extension())) != ".json")
			continue;

		// Lexical, as Light Placer keys its configs: resolving the path through Mod Organizer's virtual file
		// system would make it relative to the folder of whichever mod provides the file.
		const std::string config = Util::PathHelpers::ToUtf8(it->path().lexically_relative(root));

		nlohmann::json document;
		try {
			std::ifstream stream(it->path());
			document = nlohmann::json::parse(stream, nullptr, true, true);
		} catch (const std::exception& e) {
			configs.errors.push_back(std::format("{}: {}", config, e.what()));
			continue;
		}
		if (!document.is_array())
			continue;
		++configs.files;

		for (const auto& entry : document) {
			if (!entry.is_object())
				continue;
			const auto lights = entry.find("lights");
			if (lights == entry.end() || !lights->is_array())
				continue;
			std::vector<std::string> models;
			if (const auto paths = entry.find("models"); paths != entry.end() && paths->is_array()) {
				for (const auto& path : *paths) {
					if (path.is_string())
						models.push_back(FireProfiles::NormalizeModelPath(path.get<std::string>()));
				}
			}
			for (const auto& light : *lights) {
				const auto data = light.is_object() ? light.find("data") : light.end();
				if (!light.is_object() || data == light.end() || !data->is_object())
					continue;
				const auto name = data->find("light");
				if (name == data->end() || !name->is_string())
					continue;
				configs.lights[Key(config, name->get_ref<const std::string&>())].push_back({ name->get<std::string>(), models, ReadFloat(*data, "fade"), ReadFloat(*data, "size"), std::nullopt });
			}
		}
	}
	if (error)
		configs.errors.push_back(std::format("{}: {}", ConfigPath, error.message()));

	logger::info("[Candela Converter] Read {} Light Placer configs", configs.files);
	return configs;
}

std::optional<std::pair<std::string_view, std::string_view>> FireLightPlacer::ParseLightName(std::string_view a_name)
{
	// "LP_Light[<config>|<light>]#<n>" or "LP_Light[<config>|<light>](<id>)#<n>"; the light value may hold '|' itself.
	if (!a_name.starts_with(LightNamePrefix))
		return std::nullopt;
	a_name.remove_prefix(LightNamePrefix.size());
	const auto bar = a_name.find('|');
	const auto close = a_name.rfind(']');
	if (bar == std::string_view::npos || close == std::string_view::npos || close < bar)
		return std::nullopt;
	return std::pair{ a_name.substr(0, bar), a_name.substr(bar + 1, close - bar - 1) };
}
