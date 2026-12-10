#pragma once

#include <string>

#include "WaterOptics.h"

/**
 * Which preset each of the game's water types uses, and the water body each preset stands for.
 *
 * The base game's and its DLCs' water types have a preset each, matched by FormID, so a water mod that edits those
 * records keeps them. The worldspace water types the sea shares with inland lakes use the coastal sea preset at sea
 * level and their fresh-water preset above it. Water types other plugins add, and the fantastical ones (lava, blood,
 * Apocrypha's ink), keep their own colours until the user picks a preset for them.
 */
namespace PhysicalWaterTypes
{
	/** @brief The key a water type's chosen preset is saved under: "Plugin.esp:XXXXXX", its defining plugin and its FormID within it. */
	std::string GetKey(const RE::TESWaterForm* a_form);

	/** @brief The name the menu shows for a water type: its editor ID where the game kept it, else its key. */
	std::string GetDisplayName(const RE::TESWaterForm* a_form);

	/**
	 * @brief The preset a water type uses unless the user picks another.
	 * @param a_atSeaLevel The water lies at its worldspace's sea level
	 */
	PhysicalWaterOptics::Preset GetAutomaticPreset(const RE::TESWaterForm* a_form, bool a_atSeaLevel);

	/**
	 * @brief Open water upwind on the kind of water body a preset stands for, metres: how far the wind can build waves
	 * on it. Infinite for the sea, whose waves are the simulation's own, and for WaterType, which has no body.
	 */
	float GetFetch(PhysicalWaterOptics::Preset a_preset);
}
