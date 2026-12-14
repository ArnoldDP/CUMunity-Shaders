#include "Planckian.h"

namespace
{
	/** @brief One lobe of Wyman, Sloan and Shirley's (2013) piecewise Gaussian fit to the CIE 1931 colour matching functions. */
	double Lobe(double a_nm, double a_mean, double a_sigmaBelow, double a_sigmaAbove)
	{
		const double t = (a_nm - a_mean) / (a_nm < a_mean ? a_sigmaBelow : a_sigmaAbove);
		return std::exp(-0.5 * t * t);
	}

	/** @brief CIE 1931 luminosity function ȳ(λ), the two-lobe fit from the same paper. */
	double LuminosityFunction(double a_nm)
	{
		return 0.821 * Lobe(a_nm, 568.8, 46.9, 40.5) + 0.286 * Lobe(a_nm, 530.9, 16.3, 31.1);
	}
}

std::pair<double, double> Planckian::Chromaticity(float a_kelvin)
{
	const double t = std::clamp(std::isfinite(a_kelvin) ? a_kelvin : MinKelvin, MinKelvin, MaxKelvin);
	const double t2 = t * t;
	// Krystek (1985): CIE 1960 uv of the Planckian locus, 1000 to 15000 K.
	const double u = (0.860117757 + 1.54118254e-4 * t + 1.28641212e-7 * t2) / (1.0 + 8.42420235e-4 * t + 7.08145163e-7 * t2);
	const double v = (0.317398726 + 4.22806245e-5 * t + 4.20481691e-8 * t2) / (1.0 - 2.89741816e-5 * t + 1.61456053e-7 * t2);
	const double d = 2.0 * u - 8.0 * v + 4.0;
	return { 3.0 * u / d, 2.0 * v / d };
}

RE::NiColor Planckian::LinearColor(float a_kelvin)
{
	const auto [x, y] = Chromaticity(a_kelvin);
	// XYZ at Y = 1, then the sRGB (Rec.709, D65) matrix. No adaptation: the white point stays D65,
	// as Physical Sky treats the sun.
	const double X = x / y;
	const double Z = (1.0 - x - y) / y;
	const double r = 3.2404542 * X - 1.5371385 - 0.4985314 * Z;
	const double g = -0.9692660 * X + 1.8760108 + 0.0415560 * Z;
	const double b = 0.0556434 * X - 0.2040259 + 1.0572252 * Z;
	const double rc = std::max(r, 0.0);
	const double gc = std::max(g, 0.0);
	const double bc = std::max(b, 0.0);
	const double peak = std::max({ rc, gc, bc, 1e-9 });
	return { static_cast<float>(rc / peak), static_cast<float>(gc / peak), static_cast<float>(bc / peak) };
}

float Planckian::BlackbodyLuminance(float a_kelvin)
{
	if (!std::isfinite(a_kelvin) || a_kelvin <= 0.0f)
		return 0.0f;
	constexpr double h = 6.62607015e-34;
	constexpr double c = 2.99792458e8;
	constexpr double k = 1.380649e-23;
	constexpr double luminousEfficacy = 683.0;
	double sum = 0.0;
	for (int nm = 360; nm <= 830; ++nm) {
		const double lambda = nm * 1e-9;
		const double exponent = h * c / (lambda * k * a_kelvin);
		if (exponent > 700.0)
			continue;
		// Planck's spectral radiance, W/(sr·m²·m), times 1 nm.
		const double radiance = 2.0 * h * c * c / std::pow(lambda, 5) / std::expm1(exponent) * 1e-9;
		sum += LuminosityFunction(nm) * radiance;
	}
	return static_cast<float>(luminousEfficacy * sum);
}
