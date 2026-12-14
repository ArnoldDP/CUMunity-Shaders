#pragma once

/** @brief Fuels, flame profiles and light rules for Candela Converter, and the light values a profile works out to. */
namespace FireProfiles
{
	/** @brief Folder of the JSON files defining fuels and profiles. */
	inline constexpr std::string_view ProfilesPath = "Data\\Shaders\\CandelaConverter\\Profiles";
	/** @brief Folder of the JSON files assigning lights to profiles. */
	inline constexpr std::string_view RulesPath = "Data\\Shaders\\CandelaConverter\\Rules";

	/**
	 * @brief I [cd] = ShadingScale × S × fade × Y for an inverse-square light: Light Limit Fix shades
	 *        colour × fade × 4 × 0.8 / d² [m], and Linear Lighting multiplies by π × Point Light Mult (S).
	 */
	inline constexpr float ShadingScale = 3.2f * std::numbers::pi_v<float>;

	/** @brief What emits the light. */
	enum class Emitter : std::uint8_t
	{
		Flame,         ///< Sooty flame: its brightness is entered, since thin soot is far from opaque
		GlowingSolid,  ///< Coals and embers: 0.9 × blackbody brightness at its temperature
	};

	/** @brief Emissivity used for glowing solids. */
	inline constexpr float SolidEmissivity = 0.9f;

	/** @brief A fuel preset: the brightness per area and colour temperature its flame has. */
	struct Fuel
	{
		std::string name;
		Emitter emitter = Emitter::Flame;
		float brightness = 1000.0f;   ///< cd/m², flames only
		float temperature = 1800.0f;  ///< K
		bool estimate = true;         ///< Whether the values are estimates rather than measured or computed
	};

	/** @brief A fire type, described by what can be seen of it. */
	struct Profile
	{
		std::string name;
		std::string fuel;  ///< The fuel preset the emitter values came from; empty when they were edited by hand
		Emitter emitter = Emitter::Flame;
		float brightness = 1000.0f;   ///< cd/m², flames only
		float temperature = 1800.0f;  ///< K
		float width = 10.0f;          ///< cm, the flame seen from the side
		float height = 10.0f;         ///< cm
		float letThrough = 100.0f;    ///< %, the part an enclosure (glass, walls, a bowl) lets out
		float trim = 0.0f;            ///< EV, an artistic offset from physical
		float cutoff = 0.05f;         ///< lux at Point Light Mult 1, where the light ends
		bool estimate = true;
	};

	/**
	 * @brief Assigns lights to a profile.
	 *
	 * A rule with only `lights` matches light records, and Light Placer lights built from them. A rule with
	 * `models` matches only Light Placer lights attached to one of those meshes, and, when it also has
	 * `lights`, only those built from one of its records. For a Light Placer light, a rule with models beats
	 * one without; otherwise the later rule wins.
	 */
	struct Rule
	{
		std::vector<std::string> lights;  ///< "0xLOCAL~Plugin.esp" form IDs, or editor IDs with * and ? wildcards
		std::vector<std::string> models;  ///< mesh paths under meshes\, with * and ? wildcards
		std::string profile;
		float flames = 1.0f;   ///< How many flames the light stands for, such as a chandelier's candles
		bool exclude = false;  ///< Leaves matched lights as they are, for non-fires built from a fire's record
		std::string file;      ///< Rule file name, for diagnostics
		std::size_t index = 0;
	};

	/** @brief Everything read from the profile and rule folders. */
	struct Library
	{
		std::vector<Fuel> fuels;
		std::vector<Profile> profiles;
		std::vector<Rule> rules;
		std::vector<std::string> errors;
		std::vector<std::string> skipped;  ///< Rule files left out because none of the plugins they require is loaded

		/** @brief The fuel with this name (case-insensitive), or nullptr. */
		const Fuel* FindFuel(std::string_view a_name) const;
		/** @brief The profile with this name (case-insensitive), or nullptr. */
		const Profile* FindProfile(std::string_view a_name) const;
	};

	/** @brief What a profile works out to, in the units of a light record. */
	struct LightValues
	{
		float luminance = 0.0f;               ///< cd/m² of the emitting surface
		float candela = 0.0f;                 ///< luminous intensity at Point Light Mult 1
		float size = 0.01f;                   ///< m, the equal-area sphere-light radius written to the record's FOV
		std::array<std::uint8_t, 3> color{};  ///< sRGB-encoded record colour
		RE::NiColor linear;                   ///< the record colour decoded back to linear Rec.709
		float colorLuminance = 0.0f;          ///< Rec.709 luminance of `linear`
		float fade = 0.0f;                    ///< record fade
		float cutoff = 0.5f;                  ///< record cut-off, inside Light Limit Fix's range
		bool cutoffClamped = false;           ///< Whether the profile's cut-off lux fell outside that range
		float radius = 0.0f;                  ///< m, where Light Limit Fix ends the light
	};

	/**
	 * @brief Reads every profile and rule file. Files load in name order; a fuel or profile defined
	 *        again replaces the earlier one in place. A rule file listing plugins under "requires" loads only
	 *        when one of them is loaded. Malformed files and entries are skipped and reported. Game thread,
	 *        after data load.
	 */
	Library Load();

	/** @brief Copies a fuel's emitter, brightness, temperature and estimate flag into a profile. */
	void ApplyFuel(Profile& a_profile, const Fuel& a_fuel);

	/** @brief Clamps every value to the range the editor offers; non-finite values fall back to the defaults. */
	void ClampProfile(Profile& a_profile);

	/**
	 * @brief Reads a profile's values from JSON over a base profile.
	 * @param a_object The JSON object; keys it lacks keep the base value.
	 * @param a_base The values to start from.
	 * @param a_fuels Fuel presets a "fuel" key may name; the preset fills emitter, brightness and temperature
	 *        unless the object sets them to something else, which makes the profile custom.
	 */
	Profile ReadProfile(const json& a_object, const Profile& a_base, const std::vector<Fuel>& a_fuels);

	/** @brief Writes a profile's values (not its name) as JSON that ReadProfile reads back. */
	json WriteProfile(const Profile& a_profile);

	/**
	 * @brief Works out the light record values for a profile.
	 * @param a_profile The profile.
	 * @param a_flames How many flames the light stands for; multiplies the candela.
	 */
	LightValues Derive(const Profile& a_profile, float a_flames = 1.0f);

	/** @brief Case-insensitive match of an editor ID or mesh path against a pattern with * and ? wildcards. */
	bool MatchesPattern(std::string_view a_pattern, std::string_view a_text);
}
