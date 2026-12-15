#pragma once

#include "CandelaConverter/LightPlacer.h"
#include "CandelaConverter/Profiles.h"
#include "CandelaConverter/RuleMatcher.h"

/**
 * @brief Expresses every inverse-square light in candela and lets the user scale them all at once, with optional
 *        fire profiles that give matched fires their real-world values.
 *
 * Every inverse-square light in the scene (from ISL Helper, Light Placer or any other mod) takes four global
 * multipliers: brightness, colour temperature, sphere-light size and cut-off. Lights on the blacklist, negative
 * lights, and lights without the inverse-square flag are left as their mod made them. Each frame, right before
 * Light Limit Fix gathers the lights, the brightness goes into the light's colour and the inverse into its
 * cut-off, so Light Limit Fix shades and sizes it as if its fade carried the gain. The fade itself stays the
 * source's: Light Placer and the engine rewrite it from the game thread, which runs alongside rendering, so a fade
 * written over theirs would lose on some frames. Their colour, cut-off and size are written once, at creation or
 * by an animation, and a value that isn't the one Candela Converter wrote is taken as the source's new value.
 *
 * With profiles on, fires that a rule assigns to a profile take the profile instead of the multipliers. Fuels and
 * flame profiles come from Data\Shaders\CandelaConverter\Profiles, rules from Data\Shaders\CandelaConverter\Rules.
 * At data load every matched TESObjectLIGH record gets an sRGB colour from its temperature, the inverse-square
 * flag, a sphere-light size from its flame, a cut-off, and the fade that makes Light Limit Fix and Linear Lighting
 * shade it at the profile's candela when Point Light Mult is 1. Lights already built from a record keep their old
 * values until their cell reloads. Light Placer builds its lights from its own configs, so a Light Placer light a
 * rule makes a fire gets the profile's colour, cut-off and size in memory, with the profile's fade over Light
 * Placer's base fade folded into the colour and cut-off as above (see FireLightPlacer).
 *
 * A placed record fire can carry a fade offset (XLIG) that the engine adds to the record's fade, tuned for the
 * original value: on a physical record it can push the fade below zero and switch the fire off. The same pass
 * drops the offset from those placements, rewriting the engine's flickered fade right before Light Limit Fix
 * reads it.
 *
 * The values only mean candela under Linear Lighting, so with it off, or the feature disabled, every light and
 * record gets its own values back.
 */
struct CandelaConverter : Feature
{
	virtual inline std::string GetName() override { return "Candela Converter"; }
	virtual std::string GetDisplayName() override { return T("feature.candela_converter.name", "Candela Converter"); }
	virtual inline std::string GetShortName() override { return "CandelaConverter"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	/** @brief Returns a description and list of key features for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.candela_converter.description", "Puts every inverse-square light in candela, with global sliders to tune them all and optional real-world profiles for fires."),
			{ T("feature.candela_converter.key_feature_1", "Brightness, colour temperature, size and cut-off for every inverse-square light at once"),
				T("feature.candela_converter.key_feature_2", "Optional fire profiles: fuel, flame size and enclosure give each fire its real candela and colour"),
				T("feature.candela_converter.key_feature_3", "Works on ISL Helper and Light Placer lights in memory, without editing any config"),
				T("feature.candela_converter.key_feature_4", "A blacklist for lights that should keep their own values") } };
	}

	struct Settings
	{
		bool Enabled = true;
		bool UseProfiles = true;             ///< Fires a rule matches take their profile instead of the multipliers
		float Brightness = 1.0f;             ///< Multiplies the candela of every other inverse-square light
		float Temperature = 1.0f;            ///< Multiplies their colour temperature, estimated from their colour
		float Size = 1.0f;                   ///< Multiplies their sphere-light size
		float Cutoff = 1.0f;                 ///< Multiplies their cut-off; below 1 they reach further
		std::vector<std::string> Blacklist;  ///< Lights left as their mod made them, as FireProfiles::LightList reads them
	};

	Settings settings;

	/** @brief Draws the enable toggle, the Linear Lighting status, the global multipliers, the profiles and the blacklist. */
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	/** @brief Draws the rule match counts, file problems, the lights' reach and the lights near the camera with their candela and lux. */
	virtual void DrawDebugSection() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Loads profiles and rules, matches light records and applies the profiles to them. */
	virtual void DataLoaded() override;

	/**
	 * @brief Runs UpdateSceneLights as the CandelaConverter::SceneLights pass of the performance overlay. Candela
	 *        Converter comes right before Light Limit Fix in the feature list, so this runs just before it gathers
	 *        the lights.
	 */
	virtual void Prepass() override;

private:
	/** @brief A record's values before Candela Converter wrote to it. */
	struct Original
	{
		RE::Color color;
		float fade = 0.0f;
		std::uint32_t flags = 0;
		float fov = 0.0f;
		float cutoff = 0.0f;
	};

	/** @brief A light record a rule assigned to a profile. */
	struct Match
	{
		RE::TESObjectLIGH* light = nullptr;
		std::size_t profile = 0;
		std::size_t rule = 0;
		float flames = 1.0f;
		Original original;
	};

	/** @brief How Candela Converter treats a light in the scene. */
	enum class SceneLightKind : std::uint8_t
	{
		Ignored,      ///< Not inverse-square, or negative: left alone
		Blacklisted,  ///< On the blacklist: left alone
		Placer,       ///< A Light Placer light a rule makes a fire: takes its profile
		RecordFire,   ///< Built from a record a rule matched: the record holds the profile; a placement fade offset is dropped
		Global,       ///< Any other inverse-square light: takes the global multipliers
	};

	/** @brief A light in the scene, with what its source wrote and what Candela Converter wrote over it. */
	struct SceneLight
	{
		RE::NiPointer<RE::NiLight> light;  ///< held so the entry can't outlive its light, nor a new light reuse its address
		std::uint32_t generation = 0;      ///< sceneGeneration the entry was resolved against
		SceneLightKind kind = SceneLightKind::Ignored;
		const FireLightPlacer::ConfigLight* config = nullptr;  ///< Placer only: the config light a rule makes a fire
		RE::TESObjectLIGH* record = nullptr;
		float fadeOffset = 0.0f;  ///< RecordFire only: the placement's fade offset; zero leaves the light alone
		bool shadow = false;      ///< casts shadows, which gives it Light Limit Fix's shadow-caster default cut-off
		bool applied = false;

		// What the light's source (Light Placer, or the engine for a record light) wrote.
		float sourceFade = 0.0f;  ///< RecordFire only; no other light's fade is written
		float sourceCutoff = 0.0f;
		float sourceSize = 0.0f;
		RE::NiColor sourceDiffuse;
		std::uint32_t sourceFlags = 0;  ///< the source's InverseSquare and Linear bits
		float baseFade = 0.0f;          ///< RecordFire only: the fade sourceFade was built from, the record fade plus the offset
		float scale = 1.0f;             ///< Placer only: the reference scale Light Placer gave the size

		// What Candela Converter last wrote.
		float fade = 0.0f;  ///< RecordFire only
		float cutoff = 0.0f;
		float size = 0.0f;
		RE::NiColor diffuse;
	};

	/** @brief The lights Candela Converter adjusted last frame, and how far Light Limit Fix let them reach. */
	struct Reach
	{
		std::size_t lights = 0;
		std::size_t profiled = 0;  ///< of `lights`, those a profile sets
		std::size_t shadowLights = 0;
		float radiusSum = 0.0f;  ///< game units
		float radiusMax = 0.0f;  ///< game units
	};

	/** @brief The global multipliers, copied out of Settings once a frame. */
	struct Multipliers
	{
		float brightness = 1.0f;
		float temperature = 1.0f;
		float size = 1.0f;
		float cutoff = 1.0f;

		/** @brief Whether every multiplier is 1, so the global pass would change nothing. */
		bool IsIdentity() const { return brightness == 1.0f && temperature == 1.0f && size == 1.0f && cutoff == 1.0f; }
	};

	/** @brief Clamps the multipliers to the slider ranges and tidies the blacklist; non-finite values fall back to 1. */
	static void ClampSettings(Settings& a_settings);

	/** @brief The multipliers in a_settings. */
	static Multipliers GetMultipliers(const Settings& a_settings);

	/** @brief Rebuilds the effective profiles from the file profiles and the user's overrides. Caller holds dataMutex. */
	void RebuildProfiles();

	/** @brief Rereads the profile and rule files and the blacklist, and matches light records again. Game thread. */
	void Reload();

	/** @brief Writes the effective profiles into the matched records, or restores the originals when profiles are inactive. Game thread. */
	void ApplyRecords();

	/** @brief Restores every matched record. Caller holds dataMutex. */
	void RestoreRecords();

	/** @brief Queues ApplyRecords on the game thread, rereading the files and the blacklist first when asked. */
	void QueueApply(bool a_reload);

	/** @brief Adds an entry to the blacklist, unless it is already there, and queues a reload. */
	void AddToBlacklist(const std::string& a_entry);

	/** @brief Values for every effective profile, indexed like `profiles`. Caller holds dataMutex. */
	std::vector<FireProfiles::LightValues> DeriveAll() const;

	/**
	 * @brief Resolves a Light Placer "light" value to its record. Caller holds dataMutex.
	 * @param a_light An editor ID, "Plugin.esp|0xID" or "0xID~Plugin.esp".
	 * @param a_editorId Set to the record's lowercase editor ID, or the value itself when it is an editor ID.
	 */
	RE::FormID ResolvePlacerLight(std::string_view a_light, std::string& a_editorId) const;

	/** @brief The normalized mesh of the reference a light belongs to, or empty. */
	static std::string FindOwnerModel(RE::NiAVObject* a_light);

	/**
	 * @brief Sets the profiles on Light Placer fires and offset record fires in the scene and the multipliers on every
	 *        other inverse-square light, or puts back their own values when inactive, and measures their reach for the
	 *        Debug section.
	 */
	void UpdateSceneLights(RE::ShadowSceneNode& a_shadowSceneNode);

	/**
	 * @brief Works out how a light in the scene is treated. Caller holds dataMutex.
	 * @param a_entry The entry, holding the light.
	 * @param a_bsLight The renderer's light, for whether it is a point light and casts shadows.
	 */
	void ResolveSceneLight(SceneLight& a_entry, RE::BSLight& a_bsLight);

	/** @brief The fade a Light Placer light was built from: its config's, else its record's current one. */
	static float PlacerBaseFade(const SceneLight& a_light);

	/** @brief The size a Light Placer light was built from, before reference scale, as Light Placer clamps it. */
	static float PlacerBaseSize(const SceneLight& a_light);

	/**
	 * @brief Records what the light's source wrote: everything the first time, then any value that isn't the one
	 *        Candela Converter wrote, which is a new write from the source.
	 * @return Whether this was the first capture.
	 */
	static bool CaptureSource(SceneLight& a_entry);

	/** @brief Writes a colour, cut-off and size over the light and remembers them. */
	static void WriteLight(SceneLight& a_entry, const RE::NiColor& a_diffuse, float a_cutoff, float a_size);

	/**
	 * @brief Writes a fire profile over a Light Placer light. Caller holds dataMutex.
	 * @param a_linearLighting Whether Linear Lighting decodes light colours from sRGB this frame, which decides
	 *        how a brightness gain goes into the colour.
	 */
	void ApplyPlacedLight(SceneLight& a_entry, bool a_linearLighting);

	/** @brief Writes the global multipliers over an inverse-square light. Linear Lighting is active. */
	static void ApplyGlobalLight(SceneLight& a_entry, const Multipliers& a_multipliers);

	/** @brief Finds a record fire's placement and its fade offset. */
	static void ResolveRecordLight(SceneLight& a_entry, RE::TESObjectLIGH* a_record);

	/** @brief Drops a record fire's placement fade offset, keeping the engine's flicker. */
	static void ApplyOffsetLight(SceneLight& a_entry);

	/** @brief Puts back what the source wrote, where Candela Converter's values are still in place. */
	static void RestoreSceneLight(SceneLight& a_entry);

	void DrawGlobalSection();
	void DrawProfileEditor();
	void DrawLightPlacerSection();
	void DrawBlacklistSection();

	/**
	 * @brief Draws the Debug section's body. Caller holds dataMutex.
	 * @param o_blacklist Set to a light the user asked to blacklist, for the caller to add once the lock is released.
	 */
	void DrawDebugContents(std::string& o_blacklist);

	FireProfiles::Library library;
	FireProfiles::RuleMatcher matcher;
	FireProfiles::LightList blacklist;
	std::vector<std::string> blacklistUnresolved;  ///< blacklist form IDs no loaded record has
	std::vector<FireProfiles::Profile> profiles;   ///< file profiles with the user's overrides applied, in file order
	json profileOverrides = json::object();
	std::vector<Match> matches;
	std::unordered_map<RE::FormID, std::size_t> matchByForm;
	std::vector<std::size_t> ruleMatchCounts;
	std::vector<std::size_t> rulePlacerCounts;
	std::vector<std::string> unresolvedLights;
	std::unordered_map<std::string, RE::FormID> lightsByEditorId;  ///< lowercase editor ID of every light record

	FireLightPlacer::Configs placer;
	std::size_t placerFireLights = 0;   ///< config lights a rule makes fires
	std::size_t placerFireFiles = 0;    ///< configs holding at least one
	std::uint32_t sceneGeneration = 1;  ///< bumped whenever what decides a scene light's kind changes; entries start at 0
	bool resolvedWithProfiles = false;  ///< recordsApplied as of sceneGeneration
	std::unordered_map<RE::NiLight*, SceneLight> sceneLights;
	std::vector<FireProfiles::LightValues> placerValues;  ///< DeriveAll() as of the last profile change
	bool placerValuesDirty = true;
	std::uint32_t sceneFrame = 0;
	std::size_t placedFires = 0;   ///< Light Placer fires adjusted in the last frame
	std::size_t offsetFires = 0;   ///< record fires whose placement fade offset was dropped in the last frame
	std::size_t globalLights = 0;  ///< lights the multipliers adjusted in the last frame

	Reach reach;
	mutable std::mutex dataMutex;

	std::atomic<bool> dataLoaded = false;
	std::atomic<bool> applyQueued = false;
	std::atomic<bool> reloadQueued = false;
	bool recordsApplied = false;

	std::size_t selectedProfile = 0;
	std::string blacklistInput;
};
