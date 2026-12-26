#include "Skin.h"
#include "Skin/Editor/Files.h"
#include "Utils/DebugSection.h"
#include "Utils/MathUtils.h"
#include "Utils/UI.h"

#include <cmath>
#include <imgui_stdlib.h>
#include <limits>

using namespace SkinMaterials;

void Skin::LoadSettings(json& a_json)
{
	std::lock_guard lock(mutex);
	Settings next;
	try {
		next.EnableSkin = a_json.value("EnableSkin", next.EnableSkin);
		next.DetailTexture = a_json.value("DetailTexture", next.DetailTexture);
		next.MaterialOutputFolder = a_json.value("MaterialOutputFolder", next.MaterialOutputFolder);
		auto number = [&](const char* name, float& value, float minimum, float maximum) {
			const float input = a_json.value(name, value);
			if (!std::isfinite(input))
				throw std::runtime_error(std::string(T("feature.skin.invalid_setting", "Invalid setting: ")) + name);
			value = std::clamp(input, minimum, maximum);
		};
		const auto& profile = a_json.contains("DefaultProfile") ? a_json.at("DefaultProfile") : a_json;
		const auto fields = ParameterTable();
		for (size_t i = 0; i < fields.size(); ++i) {
			const auto& field = fields[i];
			float value = field.integer ? (profile.value(SettingName(i), field.initial != 0) ? 1.0f : 0.0f) : profile.value(SettingName(i), field.initial);
			if (!std::isfinite(value))
				throw std::runtime_error(std::string(T("feature.skin.invalid_setting", "Invalid setting: ")) + SettingName(i));
			next.DefaultProfile.values[i] = std::clamp(value, field.minimum, field.maximum);
		}
		if (!a_json.contains("DefaultProfile")) {
			if (a_json.contains("EnableDetail"))
				next.DefaultProfile[Parameter::DetailEnabled] = a_json.at("EnableDetail").get<bool>() ? 1.0f : 0.0f;
			number("DetailStrength", next.DefaultProfile[Parameter::DetailStrength], -2, 2);
			number("DetailTiling", next.DefaultProfile[Parameter::DetailTiling], 0.1f, 100);
			number("BodyTiling", next.DefaultProfile[Parameter::BodyTilingMultiplier], 0.1f, 5);
		}
		number("ExtraSkinWetness", next.ExtraSkinWetness, 0, 2);
		number("WetFadeTime", next.WetFadeTime, 0, std::numeric_limits<float>::max());
		number("StartSweat", next.StartSweat, 0, 1);
		number("FullSweat", next.FullSweat, 0, 1);
		number("EyelidShadow", next.EyelidShadow, 0, 1);
		number("EyeSmoothNormal", next.EyeSmoothNormal, 0, 1);
		next.ProjectedDetail = a_json.value("ProjectedDetail", next.ProjectedDetail);
		next.ShapeCorrection = a_json.value("ShapeCorrection", next.ShapeCorrection);
		next.EnableWrinkles = a_json.value("EnableWrinkles", next.EnableWrinkles);
		// Both strengths were global settings before they became per-material parameters.
		if (!profile.contains("WrinkleStrength"))
			number("WrinkleStrength", next.DefaultProfile[Parameter::WrinkleStrength], 0, 3);
		if (!profile.contains("CreaseStrength"))
			number("CreaseStrength", next.DefaultProfile[Parameter::CreaseStrength], 0, 3);
		number("CreaseDensity", next.CreaseDensity, 20, 400);
		number("WrinkleDistance", next.WrinkleDistance, 100, 10000);
		if (a_json.contains("GearWetness") && a_json.at("GearWetness").is_boolean())
			next.GearWetness = a_json.at("GearWetness").get<bool>();
		number("GearSoakTime", next.GearSoakTime, 1, 300);
		number("GearDryTime", next.GearDryTime, 1, 900);
		number("GearDarkening", next.GearDarkening, 0, 3);
		number("GearGloss", next.GearGloss, 0, 1);
		if (a_json.contains("WetParams")) {
			next.WetParams = a_json.at("WetParams").get<float4>();
			const auto& w = next.WetParams;
			if (!std::isfinite(w.x) || !std::isfinite(w.y) || !std::isfinite(w.z) || !std::isfinite(w.w) ||
				w.x < 0 || w.x > 1024 || w.y < 0 || w.y > 2 || w.z < 0 || w.z > 20 || w.w < 0 || w.w > 20)
				throw std::runtime_error(T("feature.skin.invalid_global_wetness_parameters", "Invalid global wetness parameters."));
		}
		settings = next;
	} catch (const std::exception& e) {
		logger::warn("[Advanced Skin] Global settings retained: {}", e.what());
	}
	Invalidate(true);
}

void Skin::SaveSettings(json& a_json)
{
	std::lock_guard lock(mutex);
	json profile = json::object();
	const auto fields = ParameterTable();
	for (size_t i = 0; i < fields.size(); ++i)
		profile[SettingName(i)] = fields[i].integer ? json(settings.DefaultProfile.values[i] != 0) : json(settings.DefaultProfile.values[i]);
	a_json = { { "EnableSkin", settings.EnableSkin }, { "DefaultProfile", profile },
		{ "DetailTexture", settings.DetailTexture }, { "MaterialOutputFolder", settings.MaterialOutputFolder },
		{ "ExtraSkinWetness", settings.ExtraSkinWetness }, { "WetFadeTime", settings.WetFadeTime },
		{ "StartSweat", settings.StartSweat }, { "FullSweat", settings.FullSweat }, { "WetParams", settings.WetParams },
		{ "EyelidShadow", settings.EyelidShadow }, { "EyeSmoothNormal", settings.EyeSmoothNormal },
		{ "ProjectedDetail", settings.ProjectedDetail }, { "ShapeCorrection", settings.ShapeCorrection }, { "EnableWrinkles", settings.EnableWrinkles },
		{ "CreaseDensity", settings.CreaseDensity }, { "WrinkleDistance", settings.WrinkleDistance },
		{ "GearWetness", settings.GearWetness }, { "GearSoakTime", settings.GearSoakTime }, { "GearDryTime", settings.GearDryTime },
		{ "GearDarkening", settings.GearDarkening }, { "GearGloss", settings.GearGloss } };
}

void Skin::RestoreDefaultSettings()
{
	std::lock_guard lock(mutex);
	settings = {};
	Invalidate(true);
}

void Skin::DrawSettings()
{
	std::lock_guard lock(mutex);
	bool changed = ImGui::Checkbox(T("feature.skin.enable_advanced_skin", "Enable Advanced Skin"), &settings.EnableSkin);
	ImGui::TextWrapped("%s", T("feature.skin.global_material_inheritance_v2", "Applies to all compatible skin. A skin texture's material file and per-character adjustments override only the values they explicitly set. Edit them in CS Editor > Skin Editor."));
	if (ImGui::CollapsingHeader(T("feature.skin.common_parameters", "Common skin parameters"), ImGuiTreeNodeFlags_DefaultOpen)) {
		const auto fields = ParameterTable();
		for (const auto parameter : ParameterOrder) {
			const auto i = static_cast<size_t>(parameter);
			auto& value = settings.DefaultProfile.values[i];
			if (fields[i].integer) {
				bool enabled = value != 0;
				changed |= ImGui::Checkbox(ParameterLabel(i), &enabled);
				value = enabled ? 1.0f : 0.0f;
			} else {
				changed |= ImGui::SliderFloat(ParameterLabel(i), &value, fields[i].minimum, fields[i].maximum, "%.3f", ImGuiSliderFlags_AlwaysClamp);
			}
		}
	}
	ImGui::TextWrapped("%s", T("feature.skin.global_detail_applies_when_a_material_has_no_detail_texture", "Global detail applies when a material has no detail texture. Its alpha mask uses the model's main UV, independently of tiling."));
	changed |= ImGui::InputText(T("feature.skin.global_detail_dds", "Global detail DDS"), &settings.DetailTexture);
	ImGui::SameLine();
	if (const auto chosen = SkinEditor::ResourcePicker(editor.browser, T("feature.skin.choose_dds", "Choose DDS"), settings.DetailTexture, ".dds")) {
		settings.DetailTexture = *chosen;
		changed = true;
	}
	if (Util::Button(T("feature.skin.reload_skin_resources", "Reload skin resources")))
		ReloadResources();
	DrawGlobalSettings();
	changed |= ImGui::SliderFloat(T("feature.skin.eyelid_shadow", "Eyelid shadow"), &settings.EyelidShadow, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.eyelid_shadow_tooltip", "Darkens the eyeball towards the upper lid, and a little towards the lower one, as the lids and lashes shade it. 0 turns it off. Assumes the head is roughly upright."));
	}
	changed |= ImGui::SliderFloat(T("feature.skin.eye_smooth_normal", "Smooth eyeball shading"), &settings.EyeSmoothNormal, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.eye_smooth_normal_tooltip", "At 1, eyes are lit as a perfect sphere around the centre of each eye, which gives a clean, round, wet highlight. At 0 they use their own mesh and normal map, as before."));
	}
	ImGui::Checkbox(T("feature.skin.shape_correction", "Fit body normal maps to the body shape"), &settings.ShapeCorrection);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.shape_correction_tooltip", "A body normal map is sculpted on one body shape. On a body built with another preset, or changed by morphs, it lights the shape it was made for instead of the one you see. When on, each body compares its real shape with the one in its normal map and turns the lighting to fit, keeping sculpted detail such as muscles and collarbones. Prepared once per body in the background, and again when the body changes."));
	}
	ImGui::Checkbox(T("feature.skin.projected_detail", "Seamless detail normals on bodies"), &settings.ProjectedDetail);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.projected_detail_tooltip", "When on, the detail normal pattern on bodies is laid out from the shape of the mesh instead of its texture layout, so it does not break where the texture is cut and has the same size on body, hands and feet. Each body shape gets a small map, prepared once in the background. When off, the pattern follows the texture layout."));
	}
	ImGui::Checkbox(T("feature.skin.enable_wrinkles", "Expression wrinkles"), &settings.EnableWrinkles);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.enable_wrinkles_tooltip", "Turns the surface normals of heads with model-space normal maps to follow facial expressions. Each head type is prepared once, in the background, from its expression morphs. Wrinkle and crease strength are common skin parameters, so a skin texture or a character can set its own."));
	}
	{
		auto disabled = Util::DisableGuard(!settings.EnableWrinkles);
		ImGui::SliderFloat(T("feature.skin.crease_density", "Crease density"), &settings.CreaseDensity, 20, 400, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T("feature.skin.crease_density_tooltip", "How closely the crease lines are spaced. Higher is finer."));
		}
		ImGui::SliderFloat(T("feature.skin.wrinkle_distance", "Wrinkle distance"), &settings.WrinkleDistance, 100, 10000, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T("feature.skin.wrinkle_distance_tooltip", "Distance from the camera, in game units, beyond which heads skip wrinkles entirely. Creases stop at 40 percent of it. About 70 units make a metre."));
		}
	}
	if (changed)
		Invalidate();
}

void Skin::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	std::lock_guard lock(mutex);

	ImGui::Checkbox(T("feature.skin.debug_face_weights", "Show face weights"), &debugExpressionWeights);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.debug_face_weights_tooltip", "Tints heads by facial animation: red for brows, green for mouth, blue for eyes. Not saved."));
	}
	if (ImGui::TreeNode(T("feature.skin.debug_player_face_weights", "Player face weights (left / right)"))) {
		const auto& w = playerFaceWeights;
		ImGui::Text(T("feature.skin.debug_face_brows", "Brow raise %.2f / %.2f  Brow furrow %.2f / %.2f"), w.browRaiseLeft, w.browRaiseRight, w.browFurrowLeft, w.browFurrowRight);
		ImGui::Text(T("feature.skin.debug_face_eyes", "Squint %.2f / %.2f  Blink %.2f / %.2f"), w.squintLeft, w.squintRight, w.blinkLeft, w.blinkRight);
		ImGui::Text(T("feature.skin.debug_face_mouth", "Smile %.2f  Snarl %.2f  Shout %.2f  Sad %.2f"), w.smile, w.snarl, w.shout, w.sad);
		ImGui::Text(T("feature.skin.debug_face_speech", "Strongest lip-sync shape %.2f"), *std::max_element(std::begin(w.phonemes), std::end(w.phonemes)));
		ImGui::TreePop();
	}

	ImGui::Checkbox(T("feature.skin.debug_wrinkle_normals", "Show wrinkle normal change"), &debugWrinkleNormals);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.debug_wrinkle_normals_tooltip", "Shows how far the current expression turns each head normal. Black means no change. Not saved."));
	}
	ImGui::Checkbox(T("feature.skin.debug_creases", "Show crease amount"), &debugCreases);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.debug_creases_tooltip", "Shows how strongly the current expression squeezes each head pixel, before the crease lines are drawn. Not saved."));
	}
	if (ImGui::TreeNode(T("feature.skin.debug_condition", "Preview skin condition"))) {
		Util::Text::WrappedSecondary("%s", T("feature.skin.debug_condition_help", "Other mods set these per actor. The sliders apply them to everyone, to see what each looks like. Not saved."));
		ImGui::SliderFloat(T("feature.skin.debug_condition_flush", "Flush"), &debugCondition[0], 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T("feature.skin.debug_condition_pallor", "Pallor"), &debugCondition[1], 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T("feature.skin.debug_condition_frostbite", "Frostbite"), &debugCondition[2], 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::TreePop();
	}
	ImGui::Checkbox(T("feature.skin.debug_shape_correction", "Show body shape correction"), &debugShapeCorrection);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.debug_shape_correction_tooltip", "Colours bodies by how far their normal map is turned to fit the mesh. Black means no change, which is what a body with the shape its normal map was made for should show. Bright areas are where the shape differs. Not saved."));
	}
	ImGui::Checkbox(T("feature.skin.debug_mesh_positions", "Show mesh positions"), &debugMeshPositions);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T("feature.skin.debug_mesh_positions_tooltip", "Colours bodies that have a mesh position map with repeating bands. The bands should run unbroken across the whole body, including where the texture layout is cut. Black marks places where the layout is too squeezed for detail. Bodies without a map keep their normal shading. Not saved."));
	}
	if (ImGui::TreeNode(T("feature.skin.debug_mesh_position_maps", "Body maps"))) {
		for (const auto& map : SkinFrames::Entries()) {
			if (!map->done)
				ImGui::Text(T("feature.skin.debug_mesh_position_map_baking", "%u vertices: baking"), map->vertexCount);
			else if (!map->valid)
				ImGui::Text(T("feature.skin.debug_mesh_position_map_failed", "%u vertices: not used, texture layout overlaps"), map->vertexCount);
			else if (!map->corrected)
				ImGui::Text(T("feature.skin.debug_mesh_position_map_ready", "%u vertices, %u triangles: ready"), map->vertexCount, map->triangleCount);
			else
				ImGui::Text(T("feature.skin.debug_body_map_corrected", "%u vertices, %u triangles: ready, shape change %.3f"), map->vertexCount, map->triangleCount, map->meanChange);
		}
		ImGui::TreePop();
	}
	if (ImGui::TreeNode(T("feature.skin.debug_wrinkle_maps", "Wrinkle maps"))) {
		for (const auto& map : SkinWrinkles::Entries()) {
			if (!map->done)
				ImGui::Text(T("feature.skin.debug_wrinkle_map_baking", "%s: baking"), map->path.c_str());
			else if (!map->valid)
				ImGui::Text(T("feature.skin.debug_wrinkle_map_failed", "%s: not available, see the log"), map->path.c_str());
			else
				ImGui::Text(T("feature.skin.debug_wrinkle_map_ready", "%s: %u vertices, %u layers missing"), map->path.c_str(), map->vertexCount, map->missingLayers);
		}
		ImGui::TreePop();
	}

	const auto entry = textures.find(settings.DetailTexture);
	if (entry == textures.end() || !entry->second->resource.view)
		return;

	const auto& view = entry->second->resource.view;
	winrt::com_ptr<ID3D11Resource> resource;
	view->GetResource(resource.put());
	const auto texture = resource.as<ID3D11Texture2D>();
	D3D11_TEXTURE2D_DESC desc{};
	texture->GetDesc(&desc);
	if (ImGui::TreeNode("##skin_detail", "%s (%ux%u)", T("feature.skin.global_detail_dds", "Global detail DDS"), desc.Width, desc.Height)) {
		ImGui::Image(view.get(), ImVec2(static_cast<float>(desc.Width), static_cast<float>(desc.Height)));
		ImGui::TreePop();
	}
}

void Skin::DrawGlobalSettings()
{
	bool changed = ImGui::SliderFloat(T("feature.skin.extra_skin_wetness", "Extra skin wetness"), &settings.ExtraSkinWetness, 0, 2, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	const float previousWetFadeTime = settings.WetFadeTime;
	if (ImGui::SliderFloat(T("feature.skin.wetness_fade_time", "Wetness fade time"), &settings.WetFadeTime, 0, 50, "%.3f")) {
		settings.WetFadeTime = Util::ClampFinite(settings.WetFadeTime, previousWetFadeTime, 0.0f, std::numeric_limits<float>::max());
		changed |= settings.WetFadeTime != previousWetFadeTime;
	}
	changed |= ImGui::SliderFloat(T("feature.skin.sweat_starts_below_stamina", "Sweat starts below stamina"), &settings.StartSweat, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat(T("feature.skin.full_sweat_below_stamina", "Full sweat below stamina"), &settings.FullSweat, 0, 1, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat(T("feature.skin.wetness_perlin_noise_scale", "Wetness Perlin Noise Scale"), &settings.WetParams.x, 0, 1024, "%.1f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat(T("feature.skin.wetness_perlin_noise_lacunarity", "Wetness Perlin Noise Lacunarity"), &settings.WetParams.y, 0, 2, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat(T("feature.skin.wetness_perlin_noise_persistence", "Wetness Perlin Noise Persistence"), &settings.WetParams.z, 0, 20, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	changed |= ImGui::SliderFloat(T("feature.skin.wetness_normal_scale", "Wetness Normal Scale"), &settings.WetParams.w, 0, 20, "%.3f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SeparatorText(T("feature.skin.gear_wetness_header", "Wet Clothing and Armour"));
	changed |= ImGui::Checkbox(T("feature.skin.gear_wetness", "Soak Clothing and Armour"), &settings.GearWetness);
	Util::HoverTip(T("feature.skin.gear_wetness_tooltip", "Clothing, armour and hair soak in rain and water, darken, and dry in patches. Needs Wetness Effects."));
	{
		Util::DisableGuard disabled(!settings.GearWetness);
		changed |= ImGui::SliderFloat(T("feature.skin.gear_soak_time", "Soak Time"), &settings.GearSoakTime, 1, 300, "%.0f s", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T("feature.skin.gear_soak_time_tooltip", "Seconds of steady rain until gear is soaked. Light rain takes longer; a roof overhead stops it."));
		changed |= ImGui::SliderFloat(T("feature.skin.gear_dry_time", "Dry Time"), &settings.GearDryTime, 1, 900, "%.0f s", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T("feature.skin.gear_dry_time_tooltip", "Seconds soaked gear takes to dry once out of the rain or water."));
		changed |= ImGui::SliderFloat(T("feature.skin.gear_darkening", "Darkening"), &settings.GearDarkening, 0, 3, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T("feature.skin.gear_darkening_tooltip", "How much soaked cloth and leather darken. Metal keeps its colour."));
		changed |= ImGui::SliderFloat(T("feature.skin.gear_gloss", "Wet Sheen"), &settings.GearGloss, 0, 1, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T("feature.skin.gear_gloss_tooltip", "Strength of the water film's highlight on soaked gear."));
	}
	if (changed)
		Invalidate();
}
