#pragma once

#include <algorithm>
#include <cstdint>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace DetailMapRules
{
	// Hashed 3-byte runs between wildcards and separators: a path must hold every run of a pattern to match it.
	inline std::uint64_t LiteralMask(std::string_view a_text)
	{
		std::uint64_t bits = 0;
		std::uint32_t window = 0;
		unsigned run = 0;
		for (unsigned char ch : a_text) {
			if (ch == '*' || ch == '?' || ch == '\\') {
				run = 0;
				continue;
			}
			window = ((window << 8) | ch) & 0xFFFFFFu;
			if (++run >= 3)
				bits |= std::uint64_t{ 1 } << ((window * 0x9E3779B1u) >> 26);
		}
		return bits;
	}

	inline bool WildcardMatch(std::string_view a_text, std::string_view a_pattern)
	{
		while (!a_pattern.empty()) {
			if (a_pattern.starts_with("**")) {
				a_pattern.remove_prefix(2);
				if (a_pattern.empty())
					return true;
				if (a_pattern.front() == '\\' && WildcardMatch(a_text, a_pattern.substr(1)))
					return true;
				for (size_t index = 0; index <= a_text.size(); ++index)
					if (WildcardMatch(a_text.substr(index), a_pattern))
						return true;
				return false;
			}
			if (a_pattern.front() == '*') {
				a_pattern.remove_prefix(1);
				for (size_t index = 0; index <= a_text.size(); ++index) {
					if (WildcardMatch(a_text.substr(index), a_pattern))
						return true;
					if (index < a_text.size() && a_text[index] == '\\')
						break;
				}
				return false;
			}
			if (a_text.empty() || (a_pattern.front() == '?' ? a_text.front() == '\\' : a_pattern.front() != a_text.front()))
				return false;
			a_pattern.remove_prefix(1);
			a_text.remove_prefix(1);
		}
		return a_text.empty();
	}

	/** @brief A lowercased rule pattern and the literal runs any match must contain. */
	struct Pattern
	{
		explicit Pattern(std::string a_text) :
			pattern(std::move(a_text)), required(LiteralMask(pattern)) {}

		std::string pattern;
		std::uint64_t required;
	};

	/** @brief A normalized texture path and the literal runs it contains. */
	struct Path
	{
		explicit Path(std::string a_text) :
			path(std::move(a_text)), present(LiteralMask(path)) {}

		/** @brief True if any pattern matches; patterns missing a required run skip the wildcard matcher. */
		bool MatchesAny(const std::vector<Pattern>& a_patterns) const
		{
			return std::ranges::any_of(a_patterns, [&](const Pattern& a_rule) {
				return (present & a_rule.required) == a_rule.required && WildcardMatch(path, a_rule.pattern);
			});
		}

		std::string path;
		std::uint64_t present;
	};
}
