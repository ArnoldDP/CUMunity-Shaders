#include "WaterTypes.h"

#include <algorithm>
#include <array>
#include <cstring>
#include <format>
#include <limits>
#include <string_view>

namespace
{
	using PhysicalWaterOptics::Preset;

	struct Assignment
	{
		std::string_view plugin;
		RE::FormID formID;  // within the plugin
		Preset preset;
		bool seaAtSeaLevel;  // the coastal sea preset where the water lies at the sea's level
	};

	// The base game's and DLCs' water types by what they are used for. Lava, blood, Blackreach, Shadowmere's pool and
	// Apocrypha are left out, so they keep their own colours.
	constexpr std::array kAssignments = {
		Assignment{ "Skyrim.esm", 0x000018, Preset::ClearFresh, true },           // DefaultWater: the sea and most lakes
		Assignment{ "Skyrim.esm", 0x10639F, Preset::ClearFresh, true },           // DefaultWaterNW
		Assignment{ "Skyrim.esm", 0x10CC8E, Preset::OpenSea, false },             // DefaultWaterKatariahWorld
		Assignment{ "Skyrim.esm", 0x015427, Preset::ClearFresh, false },          // DefaultCreekWater
		Assignment{ "Skyrim.esm", 0x015429, Preset::ClearFresh, false },          // CreekWaterFlow
		Assignment{ "Skyrim.esm", 0x106A20, Preset::ClearFresh, false },          // CreekWaterFlowSE
		Assignment{ "Skyrim.esm", 0x106A24, Preset::ClearFresh, false },          // CreekWaterFlowSW
		Assignment{ "Skyrim.esm", 0x105CE1, Preset::ClearFresh, false },          // DefaultRiverWater
		Assignment{ "Skyrim.esm", 0x0E717C, Preset::ClearFresh, false },          // RiverWaterFlowNE
		Assignment{ "Skyrim.esm", 0x1063AA, Preset::ClearFresh, false },          // RiverWaterFlowNW
		Assignment{ "Skyrim.esm", 0x108AC7, Preset::ClearFresh, false },          // RiverWaterFlowSE
		Assignment{ "Skyrim.esm", 0x074EEA, Preset::ClearFresh, false },          // WRWaterType: the White River
		Assignment{ "Skyrim.esm", 0x085FC8, Preset::ClearFresh, false },          // WRWaterFlow
		Assignment{ "Skyrim.esm", 0x07A5F6, Preset::ClearFresh, false },          // MarkarthWater
		Assignment{ "Skyrim.esm", 0x10B1D7, Preset::ClearFresh, false },          // MarkarthWaterFlow
		Assignment{ "Skyrim.esm", 0x0E3812, Preset::ClearFresh, false },          // DeepwoodRedoubtWater
		Assignment{ "Skyrim.esm", 0x033DA7, Preset::ClearFresh, false },          // DefaultIntWaterWaistHeightFlow
		Assignment{ "Skyrim.esm", 0x0CC7B4, Preset::ClearFresh, false },          // DefaultIntWaterWaistHeightStill
		Assignment{ "Skyrim.esm", 0x0CC7B7, Preset::ClearFresh, false },          // DefaultIntWaterAnkleHeightStill
		Assignment{ "Skyrim.esm", 0x0CB11F, Preset::ClearFresh, false },          // ClearInteriorWaterAnkleHeightStill
		Assignment{ "Skyrim.esm", 0x04CC4B, Preset::ClearFresh, false },          // PuddleWater
		Assignment{ "Skyrim.esm", 0x0FD0DB, Preset::ClearFresh, false },          // PuddleWaterLiteFog
		Assignment{ "Skyrim.esm", 0x0FE092, Preset::ClearFresh, false },          // PuddleWaterFlow
		Assignment{ "Skyrim.esm", 0x0F762D, Preset::ClearFresh, false },          // HorseTroughWater01
		Assignment{ "Skyrim.esm", 0x0F2407, Preset::Lake, false },                // RiftenWater: Lake Honrich and the canals
		Assignment{ "Skyrim.esm", 0x0C1D45, Preset::Lake, false },                // HelgenWater
		Assignment{ "Skyrim.esm", 0x0261EA, Preset::Lake, false },                // dunSleepingTreeCampWater
		Assignment{ "Skyrim.esm", 0x105CC3, Preset::Marsh, false },               // DefaultMarshWater: Hjaalmarch
		Assignment{ "Skyrim.esm", 0x105CC4, Preset::Marsh, false },               // DefaultMarshWaterTransition
		Assignment{ "Skyrim.esm", 0x062A72, Preset::Marsh, false },               // MurkyWater
		Assignment{ "Skyrim.esm", 0x0713C4, Preset::Glacial, false },             // DefaultVolcanicWater: milky mineral springs
		Assignment{ "Update.esm", 0x001232, Preset::ClearFresh, true },           // RiverWaterFlow: rivers, and the bays and estuaries they end in
		Assignment{ "Update.esm", 0x001233, Preset::ClearFresh, true },           // RiverWaterFlowBlend
		Assignment{ "Update.esm", 0x001234, Preset::ClearFresh, true },           // DefaultWaterFlow
		Assignment{ "Update.esm", 0x001235, Preset::ClearFresh, true },           // DefaultWaterFlowBlend
		Assignment{ "Dawnguard.esm", 0x001C18, Preset::Glacial, false },          // DefaultWaterCold: the Forgotten Vale
		Assignment{ "Dawnguard.esm", 0x002932, Preset::Glacial, false },          // DefaultWaterColdDUPLICATE000
		Assignment{ "Dawnguard.esm", 0x00CE71, Preset::Glacial, false },          // DLC1FrostreachWaterFlowSE
		Assignment{ "Dawnguard.esm", 0x00CE72, Preset::Glacial, false },          // DLC1FrostreachWaterFlowNE
		Assignment{ "Dawnguard.esm", 0x019C98, Preset::Glacial, false },          // DLC1FrostreachWaterNoFlow
		Assignment{ "Dawnguard.esm", 0x006AEB, Preset::ClearFresh, false },       // DLC1DungeonWaterFlow
		Assignment{ "Dawnguard.esm", 0x006AFD, Preset::ClearFresh, false },       // DLC1WaterFastFlow
		Assignment{ "Dawnguard.esm", 0x00C7C2, Preset::ClearFresh, false },       // DLC01DarkFallCaveDarkStillWater
		Assignment{ "Dragonborn.esm", 0x028644, Preset::ClearFresh, true },       // DLC2DefaultWater: Solstheim's sea and lakes
		Assignment{ "Dragonborn.esm", 0x0173B6, Preset::ClearFresh, false },      // DLC2_MQDwarven_AnimWaterType
		Assignment{ "Dragonborn.esm", 0x03805D, Preset::ClearFresh, false },      // DLC2StandingStoneWater
		Assignment{ "ccbgssse025-advdsgs.esm", 0x000AC8, Preset::Marsh, false },  // ccBGSSSE025_MurkyWaterFlow
		Assignment{ "ccbgssse025-advdsgs.esm", 0x000BBB, Preset::Marsh, false },  // ccBGSSSE025_MurkyWaterFlow2
	};

	bool SamePlugin(std::string_view a_left, std::string_view a_right)
	{
		return a_left.size() == a_right.size() &&
		       std::equal(a_left.begin(), a_left.end(), a_right.begin(), [](char a, char b) { return std::tolower(static_cast<unsigned char>(a)) == std::tolower(static_cast<unsigned char>(b)); });
	}

	const Assignment* FindAssignment(const RE::TESWaterForm* a_form)
	{
		const auto* file = a_form ? a_form->GetFile(0) : nullptr;
		if (!file)
			return nullptr;
		const auto found = std::ranges::find_if(kAssignments, [&, plugin = std::string_view(file->GetFilename()), formID = a_form->GetLocalFormID()](const Assignment& a_assignment) {
			return a_assignment.formID == formID && SamePlugin(a_assignment.plugin, plugin);
		});
		return found != kAssignments.end() ? &*found : nullptr;
	}

	// Worldspaces whose water uses the sea's water types but is no sea
	constexpr std::array<std::string_view, 2> kInlandWorldSpaces = { "Sovngarde", "SkuldafnWorld" };
}

namespace PhysicalWaterTypes
{
	std::string GetKey(const RE::TESWaterForm* a_form)
	{
		if (!a_form)
			return {};
		const auto* file = a_form->GetFile(0);
		if (!file)
			return std::format("{:08X}", a_form->GetFormID());
		return std::format("{}:{:06X}", file->GetFilename(), a_form->GetLocalFormID());
	}

	std::string GetDisplayName(const RE::TESWaterForm* a_form)
	{
		if (!a_form)
			return {};
		const char* editorID = a_form->GetFormEditorID();
		return editorID && editorID[0] ? std::string(editorID) : GetKey(a_form);
	}

	const RE::TESWaterForm* GetOriginal(const RE::TESWaterForm* a_form)
	{
		auto* dataHandler = RE::TESDataHandler::GetSingleton();
		if (!a_form || !dataHandler || FindAssignment(a_form))
			return a_form;
		for (const auto& assignment : kAssignments) {
			const auto* original = dataHandler->LookupForm<RE::TESWaterForm>(assignment.formID, assignment.plugin);
			if (original && std::memcmp(&original->data, &a_form->data, sizeof(a_form->data)) == 0)
				return original;
		}
		return a_form;
	}

	PhysicalWaterOptics::Preset GetAutomaticPreset(const RE::TESWaterForm* a_form, bool a_atSeaLevel)
	{
		const auto* assignment = FindAssignment(a_form);
		if (!assignment)
			return Preset::WaterType;
		return assignment->seaAtSeaLevel && a_atSeaLevel ? Preset::CoastalSea : assignment->preset;
	}

	bool HasSea(const RE::TESWorldSpace* a_worldSpace)
	{
		const char* editorID = a_worldSpace ? a_worldSpace->GetFormEditorID() : nullptr;
		return a_worldSpace && std::ranges::find(kInlandWorldSpaces, std::string_view(editorID ? editorID : "")) == kInlandWorldSpaces.end();
	}

	float GetFetch(PhysicalWaterOptics::Preset a_preset)
	{
		switch (a_preset) {
		case Preset::ClearFresh:
			return 2000.0f;  // inland lakes and ponds a kilometre or two across
		case Preset::Lake:
			return 5000.0f;  // the great lakes, such as Lake Honrich
		case Preset::Muddy:
		case Preset::Glacial:
			return 1000.0f;  // silty ponds and meltwater pools
		case Preset::Marsh:
			return 300.0f;  // pools among reeds and islets
		default:
			return std::numeric_limits<float>::infinity();
		}
	}
}
