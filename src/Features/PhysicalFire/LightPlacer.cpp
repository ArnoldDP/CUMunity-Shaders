#include "LightPlacer.h"

#include "I18n/I18n.h"
#include "Utils/FileSystem.h"
#include "Utils/Format.h"

#define I18N_KEY_PREFIX "feature.physical_fire."

namespace
{
	using ordered_json = nlohmann::ordered_json;

	std::string ReadText(const std::filesystem::path& a_path)
	{
		std::ifstream stream(a_path, std::ios::binary);
		return { std::istreambuf_iterator<char>(stream), std::istreambuf_iterator<char>() };
	}

	/** @brief Drops a UTF-8 byte order mark, carriage returns and trailing whitespace. */
	std::string Normalize(std::string a_text)
	{
		if (a_text.starts_with("\xEF\xBB\xBF"))
			a_text.erase(0, 3);
		std::erase(a_text, '\r');
		while (!a_text.empty() && std::isspace(static_cast<unsigned char>(a_text.back())))
			a_text.pop_back();
		return a_text;
	}

	/** @brief Six significant digits, so written values read back to the same number. */
	double Round(double a_value)
	{
		if (!std::isfinite(a_value) || a_value == 0.0)
			return 0.0;
		return std::stod(std::format("{:.6g}", a_value));
	}

	/** @brief Light Placer flags with InverseSquare set and Linear cleared, keeping the rest in order. */
	std::string ConvertFlags(std::string_view a_flags)
	{
		std::vector<std::string> flags;
		bool inverseSquare = false;
		for (const auto part : std::views::split(a_flags, '|')) {
			std::string flag(part.begin(), part.end());
			std::erase_if(flag, [](char a_char) { return std::isspace(static_cast<unsigned char>(a_char)); });
			if (flag.empty() || Util::IEquals(flag, "Linear"))
				continue;
			inverseSquare |= Util::IEquals(flag, "InverseSquare");
			flags.push_back(std::move(flag));
		}
		if (!inverseSquare)
			flags.emplace_back("InverseSquare");
		std::string result;
		for (const auto& flag : flags) {
			if (!result.empty())
				result += '|';
			result += flag;
		}
		return result;
	}

	std::filesystem::path OutputFile(const FireLightPlacer::Config& a_config)
	{
		return std::filesystem::path(FireLightPlacer::OutputPath) / "LightPlacer" / a_config.relative;
	}
}

FireLightPlacer::Configs FireLightPlacer::Load(const Classifier& a_classify)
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
		++configs.scanned;

		Config config;
		// Lexical, because resolving the path through Mod Organizer's virtual file system would make it
		// relative to the folder of whichever mod provides the file rather than to Data\LightPlacer.
		config.relative = it->path().lexically_relative(root);
		if (config.relative.empty() || *config.relative.begin() == "..")
			config.relative = it->path().filename();
		const auto text = ReadText(it->path());
		try {
			config.document = ordered_json::parse(text, nullptr, true, true);
		} catch (const std::exception& e) {
			configs.errors.push_back(std::format("{}: {}", Util::PathHelpers::ToUtf8(config.relative), e.what()));
			continue;
		}
		if (!config.document.is_array())
			continue;

		for (std::size_t e = 0; e < config.document.size(); ++e) {
			const auto& entry = config.document[e];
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

			for (std::size_t l = 0; l < lights->size(); ++l) {
				const auto& light = (*lights)[l];
				const auto data = light.is_object() ? light.find("data") : light.end();
				if (!light.is_object() || data == light.end() || !data->is_object())
					continue;
				const auto name = data->find("light");
				double baseFade = 1.0;
				const auto assignment = a_classify(name != data->end() && name->is_string() ? name->get_ref<const std::string&>() : std::string_view(), models, baseFade);
				if (!assignment || assignment->exclude)
					continue;
				const auto fade = data->find("fade");
				if ((fade != data->end() && fade->is_number() ? fade->get<double>() : baseFade) < 0.0)
					continue;  // a negative light darkens its surroundings; it isn't a flame
				config.lights.push_back({ e, l, *assignment, baseFade });
			}
		}

		if (!config.lights.empty()) {
			config.text = Normalize(text);
			configs.files.push_back(std::move(config));
		}
	}
	if (error)
		configs.errors.push_back(std::format("{}: {}", ConfigPath, error.message()));

	std::ranges::sort(configs.files, {}, &Config::relative);
	logger::info("[Physical Fire] {} of {} Light Placer configs hold fire lights", configs.files.size(), configs.scanned);
	return configs;
}

std::string FireLightPlacer::Convert(const Config& a_config, std::span<const FireProfiles::LightValues> a_values)
{
	auto document = a_config.document;
	for (const auto& light : a_config.lights) {
		if (light.assignment.profile >= a_values.size())
			continue;
		const auto& values = a_values[light.assignment.profile];
		auto& data = document[light.entry]["lights"][light.light]["data"];

		const auto fade = data.find("fade");
		const double oldFade = fade != data.end() && fade->is_number() ? fade->get<double>() : light.baseFade;
		const double newFade = Round(static_cast<double>(values.fade) * light.assignment.flames);

		data["color"] = ordered_json::array({ static_cast<int>(values.color[0]), static_cast<int>(values.color[1]), static_cast<int>(values.color[2]) });
		data["fade"] = newFade;
		data["size"] = Round(values.size);
		data["cutoff"] = Round(values.cutoff);
		const auto flags = data.find("flags");
		data["flags"] = ConvertFlags(flags != data.end() && flags->is_string() ? flags->get_ref<const std::string&>() : std::string_view());

		// Fade keys are absolute fades around the base fade; scaling them keeps the flicker's shape.
		const auto controller = data.find("fadeController");
		if (controller != data.end() && controller->is_object() && oldFade > 0.0 && newFade != oldFade) {
			const double ratio = newFade / oldFade;
			if (const auto keys = controller->find("keys"); keys != controller->end() && keys->is_array()) {
				for (auto& key : *keys) {
					if (key.is_object() && key.contains("value") && key["value"].is_number())
						key["value"] = Round(key["value"].get<double>() * ratio);
				}
			}
		}
	}
	return document.dump(4) + "\n";
}

FireLightPlacer::Status FireLightPlacer::Check(const Configs& a_configs, std::span<const FireProfiles::LightValues> a_values)
{
	Status status;
	for (const auto& config : a_configs.files) {
		status.lights += config.lights.size();
		const auto converted = Normalize(Convert(config, a_values));
		if (converted == config.text) {
			++status.current;
			continue;
		}
		std::error_code error;
		const auto output = OutputFile(config);
		if (std::filesystem::is_regular_file(output, error) && Normalize(ReadText(output)) == converted)
			++status.notInstalled;
		else
			++status.outdated;
	}
	return status;
}

std::size_t FireLightPlacer::Write(const Configs& a_configs, std::span<const FireProfiles::LightValues> a_values, std::vector<std::string>& a_errors)
{
	std::size_t written = 0;
	for (const auto& config : a_configs.files) {
		const auto output = OutputFile(config);
		const auto text = Convert(config, a_values);
		std::error_code error;
		if (std::filesystem::is_regular_file(output, error) && ReadText(output) == text) {
			++written;
			continue;
		}
		std::filesystem::create_directories(output.parent_path(), error);
		std::ofstream stream(output, std::ios::binary | std::ios::trunc);
		stream << text;
		if (stream.good())
			++written;
		else
			a_errors.push_back(std::format("{}: {}", Util::PathHelpers::ToUtf8(output), T(TKEY("error_write_failed"), "could not write the file")));
	}
	logger::info("[Physical Fire] Wrote {} converted Light Placer configs to {}", written, OutputPath);
	return written;
}
