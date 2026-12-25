#pragma once

#include <nlohmann/json.hpp>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/// Applies presets made for Community Shaders as they render there, from CommunityShadersCompat.json.
namespace CommunityShadersCompat
{
	/// Build a preset pack was made with.
	enum class Host : std::uint8_t
	{
		BottledShaders,
		CommunityShaders
	};

	/// Manifest key naming the build that exported a pack.
	inline constexpr const char* kHostKey = "host";
	inline constexpr const char* kBottledShadersHost = "BottledShaders";
	inline constexpr const char* kCommunityShadersHost = "CommunityShaders";

	/** @brief The host a manifest names, if it names a known one. */
	std::optional<Host> ReadHost(const nlohmann::json& manifest);

	/**
	 * @brief The build a preset pack was made for: its manifest's host, else Bottled Shaders when an Effects 11 pack or
	 *        any of its files sets a Bottled Shaders-only feature or setting, else Community Shaders when it sets
	 *        any feature.
	 */
	Host ResolvePackHost(const std::string& packId);

	/** @brief Whether the feature exists only in Bottled Shaders. */
	bool IsBottledShadersOnlyFeature(std::string_view featureShortName);

	/** @brief Whether a feature document carries settings Community Shaders does not have, so Bottled Shaders wrote it. */
	bool HasBottledShadersOnlySettings(std::string_view featureShortName, const nlohmann::json& values);

	/** @brief Values for the Bottled Shaders-only settings of a feature that make it render like Community Shaders; null when there are none. */
	const nlohmann::json* GetParityValues(std::string_view featureShortName);

	/** @brief The feature here that takes over a Community Shaders-only feature's settings ("ScreenSpaceGI" -> "RadianceCascades"). */
	std::optional<std::string_view> GetTranslationTarget(std::string_view communityShadersFeature);

	/** @brief The feature that carries a feature name's settings here: its translation target, else the name itself. */
	std::string ResolveFeatureName(std::string_view featureShortName);

	/** @brief Converts a Community Shaders-only feature's settings into settings of its GetTranslationTarget feature. */
	nlohmann::json TranslateFeature(std::string_view communityShadersFeature, const nlohmann::json& values);

	/** @brief The Community Shaders-only feature that carries a feature's settings there ("RadianceCascades" -> "ScreenSpaceGI"). */
	std::optional<std::string_view> GetCommunityShadersCounterpart(std::string_view featureShortName);

	/** @brief Converts a feature's settings into settings of its GetCommunityShadersCounterpart feature; empty when none carry over. */
	nlohmann::json TranslateForCommunityShaders(std::string_view featureShortName, const nlohmann::json& values);

	/** @brief JSON pointers of the settings Community Shaders does not have that are set away from the value that looks like it there. */
	std::vector<std::string> ListSettingsCommunityShadersCannotMatch(std::string_view featureShortName, const nlohmann::json& values);
}
