#pragma once

#include "PhysicalFire/LightPlacer.h"
#include "PhysicalFire/Profiles.h"
#include "PhysicalFire/RuleMatcher.h"

/**
 * @brief Gives fire lights their real-world intensity, colour temperature and flame size.
 *
 * Fuels and flame profiles come from Data\Shaders\PhysicalFire\Profiles, and rules assigning lights
 * to profiles from Data\Shaders\PhysicalFire\Rules. At data load every matched TESObjectLIGH record gets
 * an sRGB colour from its temperature, the inverse-square flag, a sphere-light size from its flame, a
 * cut-off, and the fade that makes Light Limit Fix and Linear Lighting shade it at the profile's candela
 * when Point Light Mult is 1. Raising Point Light Mult scales fires like every other point light.
 * Disabling the feature restores the original record values, and so does Linear Lighting being off,
 * since the values only mean candela under it. Lights already built from a record keep their old values
 * until their cell reloads. Records no rule matches, and negative lights, are never touched.
 *
 * Light Placer lights set their own values, so the same rules drive a converter (FireLightPlacer) that
 * writes physical copies of their configs for the user to install as a mod.
 */
struct PhysicalFire : Feature
{
	virtual inline std::string GetName() override { return "Physical Fire"; }
	virtual std::string GetDisplayName() override { return T("feature.physical_fire.name", "Physical Fire"); }
	virtual inline std::string GetShortName() override { return "PhysicalFire"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kLighting; }

	/** @brief Returns a description and list of key features for the UI summary. */
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.physical_fire.description", "Gives candles, torches, campfires and other fires their real-world brightness, colour and flame size."),
			{ T("feature.physical_fire.key_feature_1", "Profiles describe the flame: fuel, width and height, and how much an enclosure lets through"),
				T("feature.physical_fire.key_feature_2", "Colour from the flame temperature, brightness in candela"),
				T("feature.physical_fire.key_feature_3", "Point Light Mult 1.0 is physical; raising it scales fires like the sun and moons"),
				T("feature.physical_fire.key_feature_4", "Rules files assign light records to profiles, so any load order can be covered") } };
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

private:
	/** @brief A record's values before Physical Fire wrote to it. */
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
	FireLightPlacer::Status placerStatus;
	bool placerStatusDirty = true;
	double placerCheckTime = -1.0;
	std::string placerMessage;  ///< outcome of the last conversion
	mutable std::mutex dataMutex;

	std::atomic<bool> dataLoaded = false;
	std::atomic<bool> applyQueued = false;
	std::atomic<bool> reloadQueued = false;
	bool recordsApplied = false;

	std::size_t selectedProfile = 0;
};
