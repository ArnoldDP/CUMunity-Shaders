#include "RuleMatcher.h"

#include "Utils/Form.h"
#include "Utils/Format.h"

std::string FireProfiles::NormalizeModelPath(std::string_view a_path)
{
	std::string path = Util::ToLower(std::string(a_path));
	std::ranges::replace(path, '/', '\\');
	constexpr std::string_view meshes = "meshes\\";
	if (path.starts_with(meshes))
		path.erase(0, meshes.size());
	return path;
}

void FireProfiles::RuleMatcher::Build(const std::vector<Rule>& a_rules, const std::vector<Profile>& a_profiles, std::vector<std::string>& a_unresolved)
{
	rules.clear();
	rules.reserve(a_rules.size());
	for (std::size_t r = 0; r < a_rules.size(); ++r) {
		const auto& rule = a_rules[r];
		Resolved resolved;
		resolved.hasLights = !rule.lights.empty();
		resolved.assignment.rule = r;
		resolved.assignment.flames = rule.flames;
		resolved.assignment.exclude = rule.exclude;
		const auto profile = std::ranges::find_if(a_profiles, [&](const Profile& a_profile) { return Util::IEquals(a_profile.name, rule.profile); });
		resolved.assignment.profile = static_cast<std::size_t>(std::distance(a_profiles.begin(), profile));
		if (!rule.exclude && resolved.assignment.profile >= a_profiles.size())
			resolved.assignment.exclude = true;

		for (const auto& light : rule.lights) {
			if (light.find('~') != std::string::npos) {
				if (const auto formId = Util::SpidToFormId(light))
					resolved.forms.insert(formId);
				else
					a_unresolved.push_back(std::format("{} #{}: {}", rule.file, rule.index, light));
			} else if (light.find_first_of("*?") != std::string::npos) {
				resolved.patterns.push_back(Util::ToLower(light));
			} else {
				resolved.editorIds.insert(Util::ToLower(light));
			}
		}
		for (const auto& model : rule.models)
			resolved.models.push_back(NormalizeModelPath(model));
		rules.push_back(std::move(resolved));
	}
}

bool FireProfiles::RuleMatcher::MatchesLight(const Resolved& a_rule, RE::FormID a_form, std::string_view a_editorId) const
{
	if (a_form && a_rule.forms.contains(a_form))
		return true;
	if (a_editorId.empty())
		return false;
	return a_rule.editorIds.contains(std::string(a_editorId)) ||
	       std::ranges::any_of(a_rule.patterns, [&](const std::string& a_pattern) { return MatchesPattern(a_pattern, a_editorId); });
}

std::optional<FireProfiles::Assignment> FireProfiles::RuleMatcher::Classify(RE::FormID a_form, std::string_view a_editorId, const std::vector<std::string>* a_models) const
{
	// Mesh rules are the more specific, so they decide a Light Placer light first. Later rules win within each pass.
	if (a_models && !a_models->empty()) {
		for (std::size_t r = rules.size(); r-- > 0;) {
			const auto& rule = rules[r];
			if (rule.models.empty() || (rule.hasLights && !MatchesLight(rule, a_form, a_editorId)))
				continue;
			const bool meshMatches = std::ranges::any_of(*a_models, [&](const std::string& a_model) {
				return std::ranges::any_of(rule.models, [&](const std::string& a_pattern) { return MatchesPattern(a_pattern, a_model); });
			});
			if (meshMatches)
				return rule.assignment;
		}
	}
	for (std::size_t r = rules.size(); r-- > 0;) {
		const auto& rule = rules[r];
		if (rule.models.empty() && rule.hasLights && MatchesLight(rule, a_form, a_editorId))
			return rule.assignment;
	}
	return std::nullopt;
}

void FireProfiles::LightList::Build(const std::vector<std::string>& a_entries, std::vector<std::string>& a_unresolved)
{
	forms.clear();
	editorIds.clear();
	patterns.clear();
	models.clear();
	for (const auto& raw : a_entries) {
		const auto first = raw.find_first_not_of(" \t");
		if (first == std::string::npos)
			continue;
		const std::string entry = raw.substr(first, raw.find_last_not_of(" \t") - first + 1);
		if (Util::ToLower(entry).ends_with(".nif")) {
			models.push_back(NormalizeModelPath(entry));
		} else if (entry.find('~') != std::string::npos) {
			if (const auto formId = Util::SpidToFormId(entry))
				forms.insert(formId);
			else
				a_unresolved.push_back(entry);
		} else if (entry.find_first_of("*?") != std::string::npos) {
			patterns.push_back(Util::ToLower(entry));
		} else {
			editorIds.insert(Util::ToLower(entry));
		}
	}
}

bool FireProfiles::LightList::Contains(RE::FormID a_form, std::string_view a_editorId, std::string_view a_model) const
{
	if (a_form && forms.contains(a_form))
		return true;
	if (!a_editorId.empty()) {
		if (editorIds.contains(std::string(a_editorId)))
			return true;
		if (std::ranges::any_of(patterns, [&](const std::string& a_pattern) { return MatchesPattern(a_pattern, a_editorId); }))
			return true;
	}
	return !a_model.empty() && std::ranges::any_of(models, [&](const std::string& a_pattern) { return MatchesPattern(a_pattern, a_model); });
}
