#pragma once

#include "RuleMatcher.h"

/**
 * @brief Converts Light Placer configs so their fire lights carry profile values.
 *
 * Light Placer lights take colour, fade, size, cut-off and flags from their config rather than their light
 * record, so record edits can't reach them. The converter writes copies of the configs that hold fire lights
 * to Output, at the same paths under LightPlacer, with each fire light's colour, fade, size and cut-off set
 * from its profile, the inverse-square flag on and the linear-colour flag off (the colour is sRGB, like a
 * record's). Fade animation keys scale with the fade, so flicker keeps its shape. Negative lights and lights
 * an exclude rule matches are copied unchanged, like every non-fire light. Installed as a mod after the source
 * mods, the copies replace the originals. Values are absolute, so converting a converted file changes nothing:
 * a config is current exactly when converting it gives the file the game loads.
 */
namespace FireLightPlacer
{
	/** @brief Folder Light Placer reads its configs from. */
	inline constexpr std::string_view ConfigPath = "Data\\LightPlacer";
	/** @brief Folder the converted configs go to, laid out like a mod's root. */
	inline constexpr std::string_view OutputPath = "Data\\SKSE\\Plugins\\CommunityShaders\\PhysicalFire\\Output";

	/** @brief A Light Placer light a rule assigned to a profile. */
	struct Light
	{
		std::size_t entry = 0;  ///< index in the config's top-level array
		std::size_t light = 0;  ///< index in that entry's "lights" array
		FireProfiles::Assignment assignment;
		double baseFade = 1.0;  ///< the record's fade, which Light Placer uses when the config gives none
	};

	/** @brief A config file holding at least one fire light. */
	struct Config
	{
		std::filesystem::path relative;  ///< path under LightPlacer
		std::string text;                ///< the file the game loads, normalized for comparison
		nlohmann::ordered_json document;
		std::vector<Light> lights;
	};

	/** @brief Every Light Placer config holding fire lights. */
	struct Configs
	{
		std::vector<Config> files;
		std::size_t scanned = 0;  ///< config files read
		std::vector<std::string> errors;
	};

	/** @brief How the converted configs relate to what the game loads. */
	struct Status
	{
		std::size_t current = 0;       ///< the game loads the converted file for the current profiles
		std::size_t notInstalled = 0;  ///< converted in Output, but the game loads another version
		std::size_t outdated = 0;      ///< needs converting: never converted, or the source or a profile changed
		std::size_t lights = 0;        ///< fire lights across all configs
	};

	/**
	 * @brief Decides a Light Placer light.
	 * @param a_light The config's "light" value: an editor ID, "Plugin.esp|0xID", or empty.
	 * @param a_models The entry's normalized mesh paths.
	 * @param a_baseFade Set to the record's fade, for lights whose config gives none.
	 */
	using Classifier = std::function<std::optional<FireProfiles::Assignment>(std::string_view a_light, const std::vector<std::string>& a_models, double& a_baseFade)>;

	/** @brief Reads every config under LightPlacer and keeps the ones with fire lights. Game thread. */
	Configs Load(const Classifier& a_classify);

	/**
	 * @brief The converted text of a config.
	 * @param a_config The config.
	 * @param a_values Values per profile, indexed like Assignment::profile.
	 */
	std::string Convert(const Config& a_config, std::span<const FireProfiles::LightValues> a_values);

	/** @brief Compares each config's conversion with the file the game loads and with Output. */
	Status Check(const Configs& a_configs, std::span<const FireProfiles::LightValues> a_values);

	/**
	 * @brief Writes every converted config to Output.
	 * @return How many files Output holds for the current profiles.
	 */
	std::size_t Write(const Configs& a_configs, std::span<const FireProfiles::LightValues> a_values, std::vector<std::string>& a_errors);
}
