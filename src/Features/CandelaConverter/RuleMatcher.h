#pragma once

#include "Profiles.h"

namespace FireProfiles
{
	/** @brief What a rule assigned to a light. */
	struct Assignment
	{
		std::size_t rule = 0;     ///< index in Library::rules
		std::size_t profile = 0;  ///< index in the profile list; meaningless when `exclude` is set
		float flames = 1.0f;
		bool exclude = false;  ///< The rule leaves the light as it is
	};

	/** @brief Lowercases a mesh path, turns '/' into '\\' and drops a leading "meshes\\", so paths compare as Light Placer and rules write them. */
	std::string NormalizeModelPath(std::string_view a_path);

	/** @brief Rules resolved against the loaded forms, classifying light records and Light Placer lights alike. */
	class RuleMatcher
	{
	public:
		/**
		 * @brief Resolves each rule's light entries and profile.
		 * @param a_rules The rules, in load order.
		 * @param a_profiles The profiles rule profile names refer to.
		 * @param a_unresolved Receives the form IDs no loaded record has.
		 */
		void Build(const std::vector<Rule>& a_rules, const std::vector<Profile>& a_profiles, std::vector<std::string>& a_unresolved);

		/**
		 * @brief Finds the rule that decides a light.
		 * @param a_form The light record, or 0 when there is none.
		 * @param a_editorId The record's lowercase editor ID, or empty.
		 * @param a_models Normalized meshes a Light Placer light is attached to, or nullptr for a light record,
		 *        which only rules without models match.
		 * @return The deciding rule's assignment, or nothing when no rule matches.
		 */
		std::optional<Assignment> Classify(RE::FormID a_form, std::string_view a_editorId, const std::vector<std::string>* a_models) const;

	private:
		struct Resolved
		{
			std::unordered_set<RE::FormID> forms;
			std::unordered_set<std::string> editorIds;  ///< lowercase
			std::vector<std::string> patterns;          ///< lowercase
			std::vector<std::string> models;            ///< normalized
			bool hasLights = false;
			Assignment assignment;
		};

		bool MatchesLight(const Resolved& a_rule, RE::FormID a_form, std::string_view a_editorId) const;

		std::vector<Resolved> rules;
	};

	/**
	 * @brief Lights named by form ID ("0xID~Plugin.esp"), editor ID (with * and ? wildcards) or mesh path (an entry
	 *        ending in ".nif", also with wildcards), for the blacklist.
	 */
	class LightList
	{
	public:
		/**
		 * @brief Resolves the entries against the loaded forms.
		 * @param a_entries The entries; blank ones are skipped.
		 * @param a_unresolved Receives the form IDs no loaded record has.
		 */
		void Build(const std::vector<std::string>& a_entries, std::vector<std::string>& a_unresolved);

		/**
		 * @brief Whether an entry names a light.
		 * @param a_form The light's record, or 0.
		 * @param a_editorId The record's lowercase editor ID, or empty.
		 * @param a_model The normalized mesh the light belongs to, or empty.
		 */
		bool Contains(RE::FormID a_form, std::string_view a_editorId, std::string_view a_model) const;

		/** @brief Whether the list has no entries. */
		bool Empty() const { return forms.empty() && editorIds.empty() && patterns.empty() && models.empty(); }

	private:
		std::unordered_set<RE::FormID> forms;
		std::unordered_set<std::string> editorIds;  ///< lowercase
		std::vector<std::string> patterns;          ///< lowercase
		std::vector<std::string> models;            ///< normalized, possibly with wildcards
	};
}
