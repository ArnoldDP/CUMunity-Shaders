#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

/**
 * Optical properties of natural waters, for Physical Water's water column.
 *
 * A preset is pure water plus what it holds: phytoplankton (chlorophyll), dissolved organic matter and mineral
 * particles. Their absorption and scattering are built across the visible spectrum and reduced to the three RGB
 * quantities the water shader uses: the colour of deep water, and how fast the view and the daylight fade with
 * distance through it. Which colour deep water takes on follows from the balance of backscattering and absorption
 * at each wavelength, so every preset is a colour real water can have.
 */
namespace PhysicalWaterOptics
{
	/** @brief Water presets. WaterType keeps the water type's own colours instead of computing them. */
	enum class Preset : std::uint8_t
	{
		WaterType,
		OpenSea,
		CoastalSea,
		ClearFresh,
		Lake,
		Marsh,
		Muddy,
		Glacial,
		Count
	};

	inline constexpr std::size_t kPresetCount = static_cast<std::size_t>(Preset::Count);

	/** @brief A preset's RGB optical coefficients, linear sRGB. */
	struct Coefficients
	{
		/**
		 * Radiance leaving infinitely deep water, per unit radiance of a white Lambertian surface under the same light,
		 * before the surface's own transmission on the way out.
		 */
		std::array<float, 3> deepAlbedo{};
		/** Beam attenuation c = a + b, 1/m: how fast the scene seen through the water fades. */
		std::array<float, 3> beam{};
		/** Diffuse attenuation K_d, 1/m: how fast daylight fades with depth below the surface. */
		std::array<float, 3> diffuse{};
	};

	/**
	 * @brief The RGB optical coefficients of a preset.
	 * @param a_preset Any preset but WaterType, which has none
	 * @param a_turbidity Scale on everything the water holds besides the water itself; 1 is the preset as defined
	 */
	Coefficients Compute(Preset a_preset, float a_turbidity);

	/**
	 * @brief The optics of water with a dye dissolved in it that tints its deep colour.
	 * @param a_coefficients The water without the dye
	 * @param a_tint Linear factor on each channel of the deep colour, in (0, 1]; 1 adds no dye to that channel
	 */
	Coefficients Dye(const Coefficients& a_coefficients, const std::array<float, 3>& a_tint);
}
