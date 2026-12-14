#pragma once

#include "CandelaConverter/LightPlacer.h"
#include "CandelaConverter/Profiles.h"
#include "CandelaConverter/RuleMatcher.h"

/**
 * @brief Gives fire lights their real-world intensity, colour temperature and flame size.
 *
 * Fuels and flame profiles come from Data\Shaders\CandelaConverter\Profiles, and rules assigning lights
 * to profiles from Data\Shaders\CandelaConverter\Rules. At data load every matched TESObjectLIGH record gets
 * an sRGB colour from its temperature, the inverse-square flag, a sphere-light size from its flame, a
 * cut-off, and the fade that makes Light Limit Fix and Linear Lighting shade it at the profile's candela
 * when Point Light Mult is 1. Raising Point Light Mult scales fires like every other point light.
 * Disabling the feature restores the original record values, and so does Linear Lighting being off,
 * since the values only mean candela under it. Lights already built from a record keep their old values
 * until their cell reloads. Records no rule matches, and negative lights, are never touched.
 *
 * Light Placer builds its lights from its own configs, so record edits can't reach them. Each frame, right
 * before Light Limit Fix gathers the lights, Candela Converter gives every Light Placer light a rule makes a fire
 * the profile's colour, cut-off and size (see FireLightPlacer). Light Placer rewrites the fade every frame from
 * the game thread, which runs alongside rendering, so a fade written over it would lose to Light Placer's on
 * some frames. The fade stays Light Placer's, with its flicker, keyframes, dimming and reference scale, and the
 * profile's fade over Light Placer's base fade goes into the colour and the cut-off, which Light Placer sets
 * once. Light Limit Fix then shades and sizes the light as if the fade carried it. Turning the feature off puts
 * back what Light Placer wrote.
 *
 * A placed record fire can carry a fade offset (XLIG) that the engine adds to the record's fade, tuned for the
 * original value: on a physical record it can push the fade below zero and switch the fire off. The same pass
 * drops the offset from those placements, rewriting the engine's flickered fade right before Light Limit Fix
 * reads it.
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
		return { T("feature.candela_converter.description", "Gives candles, torches, campfires and other fires their real-world brightness, colour and flame size."),
			{ T("feature.candela_converter.key_feature_1", "Profiles describe the flame: fuel, width and height, and how much an enclosure lets through"),
				T("feature.candela_converter.key_feature_2", "Colour from the flame temperature, brightness in candela"),
				T("feature.candela_converter.key_feature_3", "Point Light Mult 1.0 is physical; raising it scales fires like the sun and moons"),
				T("feature.candela_converter.key_feature_4", "Rules files assign light records to profiles, so any load order can be covered") } };
	}

	struct Settings
	{
		bool Enabled = true;
	};

	Settings settings;

	/** @brief Draws the enable toggle, the Linear Lighting status and the profile editor. */
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	/** @brief Draws the rule match counts, file problems and the fires near the camera with their candela and lux. */
	virtual void DrawDebugSection() override;

	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;

	/** @brief Loads profiles and rules, matches light records and applies the profiles to them. */
	virtual void DataLoaded() override;

	/**
	 * @brief Runs UpdateSceneLights as the CandelaConverter::SceneLights pass of the performance overlay. Physical
	 *        Fire comes right before Light Limit Fix in the feature list, so this runs just before it gathers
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

	/**
	 * @brief A light in the scene Candela Converter adjusts each frame, with what its source wrote and what Physical
	 *        Fire wrote over it: a Light Placer fire (`config` set), or a placed record fire with a fade offset.
	 */
	struct PlacedLight
	{
		RE::NiPointer<RE::NiLight> light;                      ///< held so the entry can't outlive its light, nor a new light reuse its address
		std::uint32_t generation = 0;                          ///< placerGeneration the entry was resolved against
		const FireLightPlacer::ConfigLight* config = nullptr;  ///< the Light Placer config light a rule makes a fire
		RE::TESObjectLIGH* record = nullptr;
		float fadeOffset = 0.0f;  ///< a record fire's placement fade offset; zero leaves the light alone
		bool recordFire = false;  ///< built from a record a rule matched, rather than by Light Placer
		bool applied = false;

		// What Light Placer, or the engine for a record fire, wrote.
		float placerFade = 0.0f;  ///< a record fire's fade; a Light Placer light's fade is never written
		float placerCutoff = 0.0f;
		float placerSize = 0.0f;
		RE::NiColor placerDiffuse;
		std::uint32_t placerFlags = 0;  ///< Light Placer's InverseSquare and Linear bits
		float baseFade = 0.0f;          ///< the fade placerFade was built from: the record fade plus the offset
		float scale = 1.0f;             ///< the reference scale Light Placer gave the size

		// What Candela Converter last wrote.
		float fade = 0.0f;  ///< record fires only
		float cutoff = 0.0f;
		float size = 0.0f;
		RE::NiColor diffuse;
	};

	/** @brief Profile values the user edited, as JSON keyed by profile name, laid over the file values. */
	json GetProfileOverrides() const;

	/** @brief Rebuilds the effective profiles from the file profiles and the user's overrides. Caller holds dataMutex. */
	void RebuildProfiles();

	/** @brief Rereads the profile and rule files and matches light records again. Game thread. */
	void Reload();

	/** @brief Writes the effective profiles into the matched records, or restores the originals when inactive. Game thread. */
	void ApplyRecords();

	/** @brief Restores every matched record. Caller holds dataMutex. */
	void RestoreRecords();

	/** @brief Queues ApplyRecords on the game thread, rereading the files first when asked. */
	void QueueApply(bool a_reload);

	/** @brief Values for every effective profile, indexed like `profiles`. Caller holds dataMutex. */
	std::vector<FireProfiles::LightValues> DeriveAll() const;

	/**
	 * @brief Resolves a Light Placer "light" value to its record. Caller holds dataMutex.
	 * @param a_light An editor ID, "Plugin.esp|0xID" or "0xID~Plugin.esp".
	 * @param a_editorId Set to the record's lowercase editor ID, or the value itself when it is an editor ID.
	 */
	RE::FormID ResolvePlacerLight(std::string_view a_light, std::string& a_editorId) const;

	/**
	 * @brief Writes the profiles over the Light Placer fires and offset record fires in the scene, or puts back
	 *        their own values when inactive, and counts the fires' reach for the Debug section.
	 */
	void UpdateSceneLights(RE::ShadowSceneNode& a_shadowSceneNode);

	/** @brief The fade a Light Placer light was built from: its config's, else its record's current one. */
	static float PlacerBaseFade(const PlacedLight& a_light);

	/** @brief The size a Light Placer light was built from, before reference scale, as Light Placer clamps it. */
	static float PlacerBaseSize(const PlacedLight& a_light);

	/** @brief Finds the config light a Light Placer light came from and whether a rule makes it a fire. Caller holds dataMutex. */
	void ResolvePlacedLight(PlacedLight& a_entry, std::string_view a_config, std::string_view a_light);

	/**
	 * @brief Writes a fire profile over a Light Placer light, keeping Light Placer's latest values to put back.
	 *        Caller holds dataMutex.
	 * @param a_linearLighting Whether Linear Lighting decodes light colours from sRGB this frame, which decides
	 *        how a brightness gain goes into the colour.
	 */
	void ApplyPlacedLight(PlacedLight& a_entry, bool a_linearLighting);

	/** @brief Finds a record fire's placement and its fade offset. */
	static void ResolveRecordLight(PlacedLight& a_entry, RE::TESObjectLIGH* a_record);

	/** @brief Drops a record fire's placement fade offset, keeping the engine's flicker. */
	static void ApplyOffsetLight(PlacedLight& a_entry);

	/** @brief Puts back what Light Placer or the engine wrote, where Candela Converter's values are still in place. */
	static void RestorePlacedLight(PlacedLight& a_entry);

	void DrawProfileEditor();
	void DrawLightPlacerSection();

	FireProfiles::Library library;
	FireProfiles::RuleMatcher matcher;
	std::vector<FireProfiles::Profile> profiles;  ///< file profiles with the user's overrides applied, in file order
	json profileOverrides = json::object();
	std::vector<Match> matches;
	std::unordered_map<RE::FormID, std::size_t> matchByForm;
	std::vector<std::size_t> ruleMatchCounts;
	std::vector<std::size_t> rulePlacerCounts;
	std::vector<std::string> unresolvedLights;
	std::unordered_map<std::string, RE::FormID> lightsByEditorId;  ///< lowercase editor ID of every light record

	FireLightPlacer::Configs placer;
	std::size_t placerFireLights = 0;  ///< config lights a rule makes fires
	std::size_t placerFireFiles = 0;   ///< configs holding at least one
	std::uint32_t placerGeneration = 0;
	std::unordered_map<RE::NiLight*, PlacedLight> placedLights;
	std::vector<FireProfiles::LightValues> placerValues;  ///< DeriveAll() as of the last profile change
	bool placerValuesDirty = true;
	std::uint32_t placerFrame = 0;
	std::size_t placedFires = 0;  ///< Light Placer fires adjusted in the last frame
	std::size_t offsetFires = 0;  ///< record fires whose placement fade offset was dropped in the last frame

	/** @brief The fire lights the renderer used last frame, and how far Light Limit Fix let them reach. */
	struct FireReach
	{
		std::size_t lights = 0;
		std::size_t shadowLights = 0;
		float radiusSum = 0.0f;  ///< game units
		float radiusMax = 0.0f;  ///< game units
	};
	FireReach fireReach;
	mutable std::mutex dataMutex;

	std::atomic<bool> dataLoaded = false;
	std::atomic<bool> applyQueued = false;
	std::atomic<bool> reloadQueued = false;
	bool recordsApplied = false;

	std::size_t selectedProfile = 0;
};
