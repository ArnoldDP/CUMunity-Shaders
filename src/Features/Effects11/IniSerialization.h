#pragma once

#include <format>
#include <map>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace Effects11Util::Ini
{
	/** @brief Formats a float with the shortest round-trippable representation. */
	inline std::string FormatFloat(float value)
	{
		return std::format("{}", value);
	}

	/** @brief Formats a span of floats as a comma-separated INI value. */
	inline std::string FormatFloatList(std::span<const float> values)
	{
		std::string result;
		for (size_t i = 0; i < values.size(); ++i) {
			if (i > 0)
				result += ", ";
			result += FormatFloat(values[i]);
		}
		return result;
	}

	/** @brief Finds the values GetPrivateProfileString finds, but opens the file once per section instead of once per key. */
	class SectionReader
	{
	public:
		explicit SectionReader(std::string a_path) :
			path(std::move(a_path)) {}

		/** @return The value without its quotes, empty when the file leaves it empty, or null when the key is missing. */
		const std::string* Find(const std::string& a_section, std::string_view a_key)
		{
			const auto [section, added] = sections.try_emplace(a_section);
			if (added)
				ReadSection(a_section, section->second);
			const auto value = section->second.find(std::string(Trim(a_key)));
			return value != section->second.end() ? &value->second : nullptr;
		}

	private:
		struct LessNoCase
		{
			bool operator()(const std::string& a, const std::string& b) const { return _stricmp(a.c_str(), b.c_str()) < 0; }
		};
		using Values = std::map<std::string, std::string, LessNoCase>;

		static std::string_view Trim(std::string_view a_text)
		{
			const auto first = a_text.find_first_not_of(" \t");
			return first == std::string_view::npos ? std::string_view{} : a_text.substr(first, a_text.find_last_not_of(" \t") - first + 1);
		}

		void ReadSection(const std::string& a_section, Values& a_values) const
		{
			std::vector<char> buffer(32768);
			while (GetPrivateProfileSectionA(a_section.c_str(), buffer.data(), static_cast<DWORD>(buffer.size()), path.c_str()) == buffer.size() - 2)
				buffer.assign(buffer.size() * 2, '\0');

			for (std::string_view line = buffer.data(); !line.empty(); line = line.data() + line.size() + 1) {
				const auto split = line.find('=');
				if (split == std::string_view::npos)
					continue;
				auto value = Trim(line.substr(split + 1));
				if (value.size() >= 2 && value.front() == value.back() && (value.front() == '"' || value.front() == '\''))
					value = value.substr(1, value.size() - 2);
				a_values.try_emplace(std::string(Trim(line.substr(0, split))), value);
			}
		}

		std::string path;
		std::map<std::string, Values> sections;
	};
}
