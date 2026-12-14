#pragma once

#include "RuleMatcher.h"

/**
 * @brief What Candela Converter needs to know about Light Placer's configs to adjust its lights in memory.
 *
 * Light Placer builds its lights from its own configs, so record edits can't reach them. It names each light
 * "LP_Light[<config>|<light>]#<n>", where <config> is the config's path under Data\LightPlacer without ".json"
 * and <light> is the config's "light" value, and writes the light's flags, cut-off, record, colour, size and fade
 * where Light Limit Fix reads them every frame (LLFCommon::RuntimeLightDataExt). Candela Converter looks up the fade
 * and size each light was built from in its config, and scales what Light Placer writes by the ratio between the
 * profile's values and those. Light Placer animates fade by writing a fresh value from its keyframes or the
 * record's flicker each time, so scaling each new value keeps the animation's shape.
 */
namespace FireLightPlacer
{
	/** @brief Folder Light Placer reads its configs from. */
	inline constexpr std::string_view ConfigPath = "Data\\LightPlacer";
	/** @brief Start of the name Light Placer gives each light it builds. */
	inline constexpr std::string_view LightNamePrefix = "LP_Light[";

	/** @brief A light one config entry places. */
	struct ConfigLight
	{
		std::string light;                                   ///< the config's "light" value
		std::vector<std::string> models;                     ///< normalized mesh paths; empty for entries placed by form ID
		float fade = -1.0f;                                  ///< negative when the config leaves it to the record
		float size = -1.0f;                                  ///< negative when the config leaves it to the record
		std::optional<FireProfiles::Assignment> assignment;  ///< set by Candela Converter once the rules are built
	};

	/** @brief Every light in the Light Placer configs, by config and light value. */
	struct Configs
	{
		std::unordered_map<std::string, std::vector<ConfigLight>> lights;  ///< keyed by Key()
		std::size_t files = 0;
		std::vector<std::string> errors;

		/**
		 * @brief The light a config places on a mesh.
		 * @param a_config The config's path under Data\LightPlacer, with or without ".json".
		 * @param a_light The config's "light" value.
		 * @param a_model The normalized mesh the light is on, or empty.
		 * @return The entry naming the mesh, else the first entry with that light, else nullptr.
		 */
		const ConfigLight* Find(std::string_view a_config, std::string_view a_light, std::string_view a_model) const;
	};

	/** @brief Lookup key for a config path, with or without ".json", and a light value, case-insensitive. */
	std::string Key(std::string_view a_config, std::string_view a_light);

	/** @brief Reads every config under Data\LightPlacer. */
	Configs Load();

	/**
	 * @brief Splits a Light Placer light's name into its config path and light value.
	 * @return Nothing when the name isn't one Light Placer gives.
	 */
	std::optional<std::pair<std::string_view, std::string_view>> ParseLightName(std::string_view a_name);
}
