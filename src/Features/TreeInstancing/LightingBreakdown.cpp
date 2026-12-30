#include "LightingBreakdown.h"

#include "I18n/I18n.h"

#define I18N_KEY_PREFIX "feature.tree_instancing."

namespace
{
	constexpr std::uint32_t kEnoughCopies = 4;  // Mirrors kMinLightingStaticInstances in TreeInstancing.cpp

	// Words of the group key by what they describe. Mirrors TreeInstancing::MakeKey.
	constexpr std::array<std::uint16_t, LightingBreakdown::kKeyParts> kKeyPartWords{
		1u << 3,                       // technique
		1u << 4 | 1u << 5 | 1u << 8,   // render state
		1u << 6 | 1u << 7 | 1u << 10,  // object flags
		1u << 9,                       // transparency and distance fade
		1u << 11 | 1u << 12,           // glow
		1u << 13,                      // specular and reflection distance fade
		1u << 14 | 1u << 15            // lights and wetness
	};

	// Calls a_function with the first and the past-the-end index of every run of equal elements
	void ForEachRun(const auto& a_items, auto&& a_equal, auto&& a_function)
	{
		for (std::size_t first = 0; first < a_items.size();) {
			auto last = first + 1;
			while (last < a_items.size() && a_equal(a_items[first], a_items[last])) {
				++last;
			}
			a_function(first, last);
			first = last;
		}
	}

	void DrawSlots(const char* a_label, const auto& a_counts)
	{
		std::string text;
		for (std::size_t i = 0; i < a_counts.size(); ++i) {
			if (a_counts[i]) {
				text += std::format("{}#{} ({})", text.empty() ? "" : ", ", i, a_counts[i]);
			}
		}
		if (!text.empty()) {
			ImGui::TextWrapped("%s %s", a_label, text.c_str());  // i18n-ignore: a translated label and numbers
		}
	}
}

void LightingBreakdown::NextFrame(bool a_record)
{
	if (recording) {
		last = current;
		repeats = CountRepeats(objects);
	}
	current = {};
	objects.clear();
	recording = a_record;
}

void LightingBreakdown::AddDraw(Kind a_kind, Reason a_reason, std::uint32_t a_objects, float a_milliseconds)
{
	auto& counts = current.kinds[static_cast<std::size_t>(a_kind)];
	++counts.draws;
	counts.objects += a_objects;
	counts.milliseconds += a_milliseconds;
	if (a_kind == Kind::Solid) {
		current.solid[static_cast<std::size_t>(a_reason)] += a_objects;
	} else if (a_kind == Kind::Tree) {
		current.tree[static_cast<std::size_t>(a_reason)] += a_objects;
	}
}

LightingBreakdown::Repeats LightingBreakdown::CountRepeats(std::vector<Object>& a_objects)
{
	Repeats result;
	result.objects = static_cast<std::uint32_t>(a_objects.size());

	std::vector<std::uint64_t> materials;
	materials.reserve(a_objects.size());
	for (const auto& object : a_objects) {
		materials.push_back(object.key[2]);
	}
	std::ranges::sort(materials);
	result.materials = static_cast<std::uint32_t>(std::unique(materials.begin(), materials.end()) - materials.begin());

	// Word 1 is the mesh and word 2 the material, so equal meshes, then materials, then whole keys end up together
	std::ranges::sort(a_objects, {}, &Object::key);
	ForEachRun(
		a_objects, [](const Object& a_left, const Object& a_right) { return a_left.key[1] == a_right.key[1]; },
		[&](std::size_t a_first, std::size_t a_last) {
			const auto count = static_cast<std::uint32_t>(a_last - a_first);
			++result.meshes;
			result.sameMesh += count >= kEnoughCopies ? count : 0;
		});
	ForEachRun(
		a_objects, [](const Object& a_left, const Object& a_right) { return a_left.key == a_right.key; },
		[&](std::size_t a_first, std::size_t a_last) {
			const auto count = static_cast<std::uint32_t>(a_last - a_first);
			if (count >= kEnoughCopies) {
				result.sameKey += count;
				++result.sameKeySets;
			}
		});
	ForEachRun(
		a_objects, [](const Object& a_left, const Object& a_right) { return a_left.key[1] == a_right.key[1] && a_left.key[2] == a_right.key[2]; },
		[&](std::size_t a_first, std::size_t a_last) {
			const auto count = static_cast<std::uint32_t>(a_last - a_first);
			if (count < kEnoughCopies) {
				return;
			}
			result.sameMaterial += count;
			++result.sameMaterialSets;
			std::uint32_t differing = 0;
			for (auto i = a_first + 1; i < a_last; ++i) {
				for (std::size_t word = 0; word < kKeyWords; ++word) {
					differing |= (a_objects[i].key[word] != a_objects[a_first].key[word]) ? 1u << word : 0u;
				}
			}
			for (std::size_t part = 0; part < kKeyParts; ++part) {
				result.split[part] += (differing & kKeyPartWords[part]) ? count : 0;
			}
		});
	return result;
}

void LightingBreakdown::Draw() const
{
	const std::array<const char*, kKinds> kindNames{
		T(TKEY("kind_reflection"), "Reflections"),
		T(TKEY("kind_other_view"), "Outside the main pass"),
		T(TKEY("kind_blended"), "Transparent"),
		T(TKEY("kind_skinned"), "Characters and other skinned meshes"),
		T(TKEY("kind_land"), "Land"),
		T(TKEY("kind_lod_land"), "Distant land"),
		T(TKEY("kind_lod_object"), "Distant objects and trees"),
		T(TKEY("kind_decal"), "Decals"),
		T(TKEY("kind_tree"), "Tree leaves"),
		T(TKEY("kind_solid"), "Solid objects"),
		T(TKEY("kind_special"), "Hair, faces, eyes and refraction")
	};
	const std::array<const char*, kReasons> reasonNames{
		T(TKEY("reason_grouped"), "Drawn in groups"),
		T(TKEY("reason_off"), "Option is off"),
		T(TKEY("reason_unsupported"), "Kind of object that can't group"),
		T(TKEY("reason_no_shader"), "Batched shader not ready or not usable"),
		T(TKEY("reason_few"), "Too few copies in view"),
		T(TKEY("reason_moved"), "Turned, or unexpected constants"),
		T(TKEY("reason_textures"), "Different textures"),
		T(TKEY("reason_permutation"), "Different shader options"),
		T(TKEY("reason_constants"), "Different pixel shader constants"),
		T(TKEY("reason_state"), "Different render state"),
		T(TKEY("reason_lights"), "Different room or shadow lights")
	};
	const std::array<const char*, kKeyParts> partNames{
		T(TKEY("part_technique"), "shader"),
		T(TKEY("part_state"), "render state"),
		T(TKEY("part_flags"), "object flags"),
		T(TKEY("part_fade"), "transparency or fade"),
		T(TKEY("part_glow"), "glow"),
		T(TKEY("part_lod_fade"), "shine fading with distance"),
		T(TKEY("part_lights"), "lights")
	};

	ImGui::SeparatorText(T(TKEY("lighting_breakdown"), "Lighting draw calls, last frame with rocks and walls batched"));
	constexpr auto flags = ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;
	if (ImGui::BeginTable("##LightingKinds", 4, flags)) {
		ImGui::TableSetupColumn(T(TKEY("column_kind"), "Kind"));
		ImGui::TableSetupColumn(T(TKEY("column_draws"), "Draw calls"));
		ImGui::TableSetupColumn(T(TKEY("column_objects"), "Objects"));
		ImGui::TableSetupColumn(T(TKEY("column_cpu"), "CPU"));
		ImGui::TableHeadersRow();
		const auto row = [](const char* a_label, const Counts& a_counts) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(a_label);
			ImGui::TableNextColumn();
			ImGui::Text("%u", a_counts.draws);  // i18n-ignore: a number
			ImGui::TableNextColumn();
			ImGui::Text("%u", a_counts.objects);  // i18n-ignore: a number
			ImGui::TableNextColumn();
			ImGui::Text(T(TKEY("milliseconds"), "%.2f ms"), a_counts.milliseconds);
		};
		Counts total;
		for (std::size_t kind = 0; kind < kKinds; ++kind) {
			const auto& counts = last.kinds[kind];
			row(kindNames[kind], counts);
			total.draws += counts.draws;
			total.objects += counts.objects;
			total.milliseconds += counts.milliseconds;
		}
		row(T(TKEY("total"), "Total"), total);
		ImGui::EndTable();
	}

	if (ImGui::BeginTable("##LightingReasons", 3, flags)) {
		ImGui::TableSetupColumn(T(TKEY("column_reason"), "Main pass objects"));
		ImGui::TableSetupColumn(T(TKEY("kind_solid"), "Solid objects"));
		ImGui::TableSetupColumn(T(TKEY("kind_tree"), "Tree leaves"));
		ImGui::TableHeadersRow();
		for (std::size_t reason = 0; reason < kReasons; ++reason) {
			ImGui::TableNextRow();
			ImGui::TableNextColumn();
			ImGui::TextUnformatted(reasonNames[reason]);
			ImGui::TableNextColumn();
			ImGui::Text("%u", last.solid[reason]);  // i18n-ignore: a number
			ImGui::TableNextColumn();
			ImGui::Text("%u", last.tree[reason]);  // i18n-ignore: a number
		}
		ImGui::EndTable();
	}

	ImGui::TextWrapped(T(TKEY("repeats_total"), "Solid objects: %u, with %u different meshes and %u different materials"), repeats.objects, repeats.meshes, repeats.materials);
	ImGui::TextWrapped(T(TKEY("repeats_mesh"), "With 4 or more copies of the mesh: %u"), repeats.sameMesh);
	ImGui::TextWrapped(T(TKEY("repeats_material"), "With 4 or more copies of the mesh and material: %u, in %u sets"), repeats.sameMaterial, repeats.sameMaterialSets);
	ImGui::TextWrapped(T(TKEY("repeats_key"), "With 4 or more copies that also share every setting: %u, in %u sets"), repeats.sameKey, repeats.sameKeySets);
	std::string split;
	for (std::size_t part = 0; part < kKeyParts; ++part) {
		split += std::format("{}{} {}", part ? ", " : "", partNames[part], repeats.split[part]);
	}
	ImGui::TextWrapped("%s %s", T(TKEY("repeats_split"), "Copies kept apart by:"), split.c_str());  // i18n-ignore: translated parts and numbers
	DrawSlots(T(TKEY("differing_constants"), "Pixel shader constants that differed inside groups:"), constants);
	DrawSlots(T(TKEY("differing_permutation"), "Shader options that differed inside groups:"), permutations);
}

#undef I18N_KEY_PREFIX
