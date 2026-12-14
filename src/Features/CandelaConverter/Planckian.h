#pragma once

/** @brief Colour and brightness of thermal emitters, for Candela Converter's flame profiles. */
namespace Planckian
{
	/** @brief Lowest temperature the locus fit covers, in kelvin. */
	inline constexpr float MinKelvin = 1000.0f;
	/** @brief Highest temperature the locus fit covers, in kelvin. */
	inline constexpr float MaxKelvin = 15000.0f;

	/**
	 * @brief CIE 1931 xy chromaticity of a blackbody.
	 * @param a_kelvin Temperature, clamped to MinKelvin..MaxKelvin.
	 * @return x and y, from Krystek's (1985) rational fit of the Planckian locus in CIE 1960 uv.
	 */
	std::pair<double, double> Chromaticity(float a_kelvin);

	/**
	 * @brief Linear Rec.709 colour of a blackbody, with no chromatic adaptation.
	 * @param a_kelvin Temperature, clamped to MinKelvin..MaxKelvin.
	 * @return The colour with negative channels clamped to zero and the largest channel at 1.
	 *         Below about 1800 K blue leaves the gamut, so it clamps to zero.
	 */
	RE::NiColor LinearColor(float a_kelvin);

	/**
	 * @brief Luminance of a blackbody surface, 683 lm/W times the integral of the CIE 1931
	 *        luminosity function over Planck's spectral radiance from 360 to 830 nm.
	 * @param a_kelvin Temperature in kelvin; at or below zero the result is 0.
	 * @return Luminance in cd/m². A blackbody at 2042 K, the platinum point of the old
	 *         candela standard, gives 600,000 cd/m² (60 cd/cm²).
	 */
	float BlackbodyLuminance(float a_kelvin);
}
