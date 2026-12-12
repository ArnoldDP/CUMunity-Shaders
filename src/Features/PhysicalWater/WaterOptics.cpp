#include "WaterOptics.h"

#include <algorithm>
#include <cmath>

namespace
{
	constexpr float kPi = 3.14159265f;
	// Sunlight refracted into the water travels about 30 degrees from vertical on average
	constexpr float kRefractedSunCosine = 0.85f;
	// The darkest tint a dye gives a channel, short of making the water opaque in it
	constexpr float kMinTint = 0.02f;

	// The visible spectrum, 380 to 720 nm in 10 nm steps
	constexpr std::size_t kSamples = 35;
	constexpr float kFirstWavelength = 380.0f;
	constexpr float kWavelengthStep = 10.0f;

	constexpr float Wavelength(std::size_t a_index) { return kFirstWavelength + kWavelengthStep * static_cast<float>(a_index); }

	using Spectrum = std::array<float, kSamples>;
	using Rgb = std::array<float, 3>;

	// Pure water absorption, 1/m (Pope and Fry 1997, Appl. Opt. 36, 8710)
	constexpr Spectrum kWaterAbsorption = {
		0.01137f, 0.00851f, 0.00663f, 0.00473f, 0.00454f, 0.00495f, 0.00635f, 0.00922f, 0.00979f, 0.0106f,
		0.0127f, 0.015f, 0.0204f, 0.0325f, 0.0409f, 0.0434f, 0.0474f, 0.0565f, 0.0619f, 0.0695f,
		0.0896f, 0.1351f, 0.2224f, 0.2644f, 0.2755f, 0.2916f, 0.3108f, 0.34f, 0.41f, 0.439f,
		0.465f, 0.516f, 0.624f, 0.827f, 1.231f
	};

	// Phytoplankton absorption at 1 mg/m^3 of chlorophyll a, 1/m, every 20 nm from 380 nm: a smooth approximation of
	// the measured shape, with chlorophyll's peaks near 440 and 675 nm and its trough near 580 nm. Real cells shade
	// their own pigment, so absorption grows as chlorophyll^0.65 rather than in proportion.
	constexpr std::array<float, 18> kPhytoplanktonAbsorption = {
		0.022f, 0.030f, 0.037f, 0.040f, 0.036f, 0.030f, 0.022f, 0.014f, 0.009f,
		0.006f, 0.005f, 0.005f, 0.006f, 0.006f, 0.011f, 0.017f, 0.004f, 0.001f
	};

	float PhytoplanktonAbsorption(float a_wavelength)
	{
		const float position = std::clamp((a_wavelength - kFirstWavelength) / 20.0f, 0.0f, 17.0f);
		const auto index = std::min(static_cast<std::size_t>(position), std::size_t{ 16 });
		const float t = position - static_cast<float>(index);
		return kPhytoplanktonAbsorption[index] + t * (kPhytoplanktonAbsorption[index + 1] - kPhytoplanktonAbsorption[index]);
	}

	/** One lobe of the CIE matching function fit: a Gaussian with a different width on each side of its peak. */
	float Lobe(float a_wavelength, float a_peak, float a_below, float a_above)
	{
		const float t = (a_wavelength - a_peak) / (a_wavelength < a_peak ? a_below : a_above);
		return std::exp(-0.5f * t * t);
	}

	/** CIE 1931 2-degree colour matching functions, the multi-lobe fit of Wyman, Sloan and Shirley (JCGT 2013). */
	Rgb MatchingFunctions(float a_wavelength)
	{
		return {
			1.056f * Lobe(a_wavelength, 599.8f, 37.9f, 31.0f) + 0.362f * Lobe(a_wavelength, 442.0f, 16.0f, 26.7f) - 0.065f * Lobe(a_wavelength, 501.1f, 20.4f, 26.2f),
			0.821f * Lobe(a_wavelength, 568.8f, 46.9f, 40.5f) + 0.286f * Lobe(a_wavelength, 530.9f, 16.3f, 31.1f),
			1.217f * Lobe(a_wavelength, 437.0f, 11.8f, 36.0f) + 0.681f * Lobe(a_wavelength, 459.0f, 26.0f, 13.8f)
		};
	}

	/** Daylight, as a black body at D65's correlated colour temperature, relative units. */
	float Daylight(float a_wavelength)
	{
		const double metres = a_wavelength * 1e-9;
		return static_cast<float>(1e-30 / (std::pow(metres, 5.0) * (std::exp(1.4388e-2 / (metres * 6504.0)) - 1.0)));
	}

	/**
	 * Linear sRGB per unit of each wavelength's daylight: the matching functions weighted by the illuminant, through the
	 * XYZ to sRGB matrix, and normalised so a flat spectrum gives white.
	 */
	const std::array<Rgb, kSamples>& RgbWeights()
	{
		static const std::array<Rgb, kSamples> weights = [] {
			std::array<Rgb, kSamples> result{};
			Rgb white{};
			for (std::size_t i = 0; i < kSamples; ++i) {
				const float wavelength = Wavelength(i);
				const Rgb cmf = MatchingFunctions(wavelength);
				const float daylight = Daylight(wavelength);
				const float x = daylight * cmf[0];
				const float y = daylight * cmf[1];
				const float z = daylight * cmf[2];
				result[i] = {
					3.2406f * x - 1.5372f * y - 0.4986f * z,
					-0.9689f * x + 1.8758f * y + 0.0415f * z,
					0.0557f * x - 0.2040f * y + 1.0570f * z
				};
				for (std::size_t channel = 0; channel < 3; ++channel)
					white[channel] += result[i][channel];
			}
			for (auto& weight : result)
				for (std::size_t channel = 0; channel < 3; ++channel)
					weight[channel] /= white[channel];
			return result;
		}();
		return weights;
	}

	/** Linear sRGB of a reflectance or transmittance spectrum under daylight. */
	Rgb ToRgb(const Spectrum& a_spectrum)
	{
		const auto& weights = RgbWeights();
		Rgb result{};
		for (std::size_t i = 0; i < kSamples; ++i)
			for (std::size_t channel = 0; channel < 3; ++channel)
				result[channel] += weights[i][channel] * a_spectrum[i];
		return result;
	}

	/**
	 * Per channel, the attenuation coefficient whose exponential matches the spectral transmittance at the distance
	 * where that channel has fallen to 1/e, so each channel fades as the real spectrum does over the distances where
	 * it still shows.
	 */
	Rgb EffectiveAttenuation(const Spectrum& a_coefficient)
	{
		Rgb result{};
		for (std::size_t channel = 0; channel < 3; ++channel) {
			double nearer = 1e-4;  // metres
			double farther = 1e5;
			for (int iteration = 0; iteration < 60; ++iteration) {
				const double distance = std::sqrt(nearer * farther);
				Spectrum transmittance;
				for (std::size_t i = 0; i < kSamples; ++i)
					transmittance[i] = static_cast<float>(std::exp(-a_coefficient[i] * distance));
				if (ToRgb(transmittance)[channel] > 0.36787944f)
					nearer = distance;
				else
					farther = distance;
			}
			result[channel] = static_cast<float>(1.0 / std::sqrt(nearer * farther));
		}
		return result;
	}

	/** What a preset's water holds. */
	struct Constituents
	{
		bool sea;           // salt water scatters about 30% more than fresh
		float chlorophyll;  // phytoplankton, mg/m^3 of chlorophyll a
		float organic;      // dissolved organic matter, its absorption at 440 nm in 1/m
		float minerals;     // suspended mineral particles, g/m^3
		bool rockFlour;     // glacial rock flour rather than silt and clay
	};

	// Open sea: clear oceanic water. Coastal sea: a temperate shelf sea with some plankton and silt. Clear fresh water:
	// a mountain lake or stream. Lake: a lowland lake with plankton and humic matter. Marsh: tea-coloured bog water.
	// Muddy: a river carrying silt. Glacial: meltwater clouded by rock flour.
	constexpr std::array<Constituents, PhysicalWaterOptics::kPresetCount> kConstituents = { {
		{},
		{ true, 0.15f, 0.01f, 0.05f, false },
		{ true, 0.8f, 0.04f, 0.6f, false },
		{ false, 0.2f, 0.04f, 0.2f, false },
		{ false, 3.0f, 0.3f, 1.0f, false },
		{ false, 6.0f, 3.0f, 3.0f, false },
		{ false, 1.5f, 0.5f, 40.0f, false },
		{ false, 0.05f, 0.02f, 6.0f, true },
	} };

	/** Spectral absorption a, scattering b and backscattering b_b of a preset's water, 1/m. */
	struct InherentOptics
	{
		Spectrum absorption;
		Spectrum scattering;
		Spectrum backscattering;
	};

	InherentOptics BuildOptics(const Constituents& a_water, float a_turbidity)
	{
		const float chlorophyll = a_water.chlorophyll * a_turbidity;
		const float organic = a_water.organic * a_turbidity;
		const float minerals = a_water.minerals * a_turbidity;

		// Phytoplankton scattering and its backscattered share fall as chlorophyll rises: blooms are made of larger
		// cells, which scatter more of their light forward (Morel 1988's case 1 water model)
		const float planktonScattering550 = chlorophyll > 0.0f ? 0.30f * std::pow(chlorophyll, 0.62f) : 0.0f;
		const float planktonBackscatterSlope = chlorophyll > 0.0f ? 0.02f * std::max(0.5f - 0.25f * std::log10(chlorophyll), 0.0f) : 0.0f;

		// Mineral particles, per g/m^3 (after Babin et al. 2003): silt and clay absorb in the blue from their iron
		// oxides; rock flour is finer and paler, so it absorbs less and scatters more, and more of it backward
		const float mineralAbsorption443 = a_water.rockFlour ? 0.012f : 0.035f;
		const float mineralScattering555 = a_water.rockFlour ? 1.0f : 0.5f;
		const float mineralScatteringExponent = a_water.rockFlour ? 1.0f : 0.5f;
		const float mineralBackscatterRatio = a_water.rockFlour ? 0.025f : 0.019f;

		InherentOptics optics;
		for (std::size_t i = 0; i < kSamples; ++i) {
			const float wavelength = Wavelength(i);

			// Water itself scatters like small molecules, steeply toward the blue, and as much backward as forward
			// (Morel 1974)
			const float waterScattering = (a_water.sea ? 0.00288f : 0.00222f) * std::pow(wavelength / 500.0f, -4.32f);
			float absorption = kWaterAbsorption[i];
			float scattering = waterScattering;
			float backscattering = 0.5f * waterScattering;

			if (chlorophyll > 0.0f) {
				absorption += PhytoplanktonAbsorption(wavelength) * std::pow(chlorophyll, 0.65f);
				const float planktonScattering = planktonScattering550 * (550.0f / wavelength);
				scattering += planktonScattering;
				backscattering += (0.002f + planktonBackscatterSlope * (550.0f / wavelength)) * planktonScattering;
			}

			// Dissolved organic matter only absorbs, falling off exponentially toward the red (Bricaud et al. 1981)
			absorption += organic * std::exp(-0.015f * (wavelength - 440.0f));

			if (minerals > 0.0f) {
				absorption += minerals * mineralAbsorption443 * std::exp(-0.0123f * (wavelength - 443.0f));
				const float mineralScattering = minerals * mineralScattering555 * std::pow(555.0f / wavelength, mineralScatteringExponent);
				scattering += mineralScattering;
				backscattering += mineralBackscatterRatio * mineralScattering;
			}

			optics.absorption[i] = absorption;
			optics.scattering[i] = scattering;
			optics.backscattering[i] = backscattering;
		}
		return optics;
	}
}

namespace PhysicalWaterOptics
{
	Coefficients Compute(Preset a_preset, float a_turbidity)
	{
		const auto index = static_cast<std::size_t>(a_preset);
		if (a_preset == Preset::WaterType || index >= kPresetCount)
			return {};

		const InherentOptics optics = BuildOptics(kConstituents[index], std::max(a_turbidity, 0.0f));

		// Kirk's (1991) scattering weight for the refracted sun's angle
		constexpr float kScatteringWeight = 0.425f * kRefractedSunCosine - 0.19f;

		Spectrum albedo;
		Spectrum beam;
		Spectrum diffuse;
		for (std::size_t i = 0; i < kSamples; ++i) {
			const float a = optics.absorption[i];
			const float b = optics.scattering[i];
			const float bb = optics.backscattering[i];

			// Radiance leaving deep water per unit downwelling irradiance below the surface (Gordon et al. 1988),
			// carried through the surface and its internal reflection (Lee et al. 2002), as the radiance of a
			// Lambertian surface would be: pi times the ratio. The surface's own Fresnel transmission on the way out is
			// left to the shader.
			const float u = bb / (a + bb);
			const float belowSurface = 0.0949f * u + 0.0794f * u * u;
			albedo[i] = kPi * 0.53f * belowSurface / (1.0f - 1.7f * belowSurface);

			beam[i] = a + b;
			// Diffuse attenuation of daylight (Kirk 1984): forward scattering barely slows it, backscattering does
			diffuse[i] = std::sqrt(a * a + kScatteringWeight * a * b) / kRefractedSunCosine;
		}

		Coefficients result;
		const Rgb deep = ToRgb(albedo);
		for (std::size_t channel = 0; channel < 3; ++channel)
			result.deepAlbedo[channel] = std::max(deep[channel], 0.0f);
		result.beam = EffectiveAttenuation(beam);
		result.diffuse = EffectiveAttenuation(diffuse);
		return result;
	}

	Coefficients Dye(const Coefficients& a_coefficients, const std::array<float, 3>& a_tint)
	{
		// Deep water's colour follows b_b / (a + b_b) and daylight fades with depth at about (a + b_b) / mu (Gordon 1989),
		// so a dye that scales the colour by t raises a + b_b by 1 / t: it absorbs (1 / t - 1)(a + b_b), with a + b_b read
		// back from the diffuse attenuation. The view through the water fades by the same absorption.
		Coefficients result = a_coefficients;
		for (std::size_t channel = 0; channel < 3; ++channel) {
			const float tint = std::clamp(a_tint[channel], kMinTint, 1.0f);
			const float absorption = (1.0f / tint - 1.0f) * a_coefficients.diffuse[channel] * kRefractedSunCosine;
			result.deepAlbedo[channel] *= tint;
			result.beam[channel] += absorption;
			result.diffuse[channel] += absorption / kRefractedSunCosine;
		}
		return result;
	}
}
