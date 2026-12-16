#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <numbers>

/// CPU side of the AgX display transform (Include/AgX.hlsli): the formation's inset and outset
/// matrices and its sigmoid, built from tunable parameters the way tools/agx_reference.py derives
/// them. The defaults reproduce Blender's AgX.
///
/// The working space follows Troy Sobotka's AgX construction. Each BT.2020 primary is rotated about
/// D65 in CIE xy, clipped to the BT.2020 gamut along that ray, and moved toward white by an
/// attenuation fraction. The inset matrix takes BT.2020 into that space; the outset matrix takes the
/// formed image back, built the same way with no rotation and Blender's smaller outset attenuation.
/// The sigmoid is Jed Smith's tunable sigmoid with a zero-length linear section, through (0, 0), the
/// pivot and (1, 1).
namespace AgXFormation
{
	using Matrix3 = std::array<std::array<double, 3>, 3>;

	/// Blender's formation parameters.
	inline constexpr std::array<double, 3> kInsetRotateDegrees = { 2.13976149, -1.22827335, -3.05174246 };
	inline constexpr std::array<double, 3> kInsetAttenuation = { 0.32965205, 0.28051336, 0.12475368 };
	inline constexpr std::array<double, 3> kOutsetAttenuation = { 0.32317438, 0.28325605, 0.0374326 };
	inline constexpr double kMinEV = -10.0;
	inline constexpr double kMidGrey = 0.18;
	inline constexpr double kSlope = 2.4;

	/// Share of each colour's pre-formation hue the result keeps. Blender moves 0.4 of the way from
	/// the pre-formation hue to the formed hue, so it keeps 0.6; the shader takes 1 - restore.
	inline constexpr float kDefaultHueRestore = 0.6f;
	inline constexpr float kDefaultHighlightDesaturation = 1.f;
	inline constexpr float kDefaultWhitePoint = 6.5f;  // stops above middle grey that reach white
	inline constexpr float kDefaultToePower = 1.5f;
	inline constexpr float kDefaultShoulderPower = 1.5f;

	/// Slider ranges. The white point range keeps both sigmoid segments solvable: the segment
	/// leaving the pivot at kSlope must be steep enough to reach (0, 0) and (1, 1).
	inline constexpr float kMinHighlightDesaturation = 0.f;
	inline constexpr float kMaxHighlightDesaturation = 2.f;  // largest attenuation stays below 1
	inline constexpr float kMinWhitePoint = 4.f;
	inline constexpr float kMaxWhitePoint = 12.f;
	inline constexpr float kMinPower = 0.5f;
	inline constexpr float kMaxPower = 5.f;

	struct Parameters
	{
		double highlightDesaturation = kDefaultHighlightDesaturation;  ///< scales inset and outset attenuation together
		double whitePoint = kDefaultWhitePoint;                        ///< stops above middle grey that reach white
		double toePower = kDefaultToePower;
		double shoulderPower = kDefaultShoulderPower;
	};

	struct Constants
	{
		Matrix3 inset{};   ///< BT.2020 to the AgX working space, row-major, out = M * in
		Matrix3 outset{};  ///< AgX working space back to BT.2020
		double minEV = kMinEV;
		double maxEV = kDefaultWhitePoint;
		double pivotX = 0.0;
		double toeScale = 0.0;
		double shoulderScale = 0.0;
		double toePower = kDefaultToePower;
		double shoulderPower = kDefaultShoulderPower;
	};

	namespace Detail
	{
		struct XY
		{
			double x, y;
		};

		inline constexpr std::array<XY, 3> kBT2020 = { XY{ 0.708, 0.292 }, XY{ 0.170, 0.797 }, XY{ 0.131, 0.046 } };
		inline constexpr XY kD65 = { 0.3127, 0.3290 };

		inline Matrix3 Multiply(const Matrix3& a, const Matrix3& b)
		{
			Matrix3 r{};
			for (int i = 0; i < 3; ++i)
				for (int j = 0; j < 3; ++j)
					for (int k = 0; k < 3; ++k)
						r[i][j] += a[i][k] * b[k][j];
			return r;
		}

		inline Matrix3 Inverse(const Matrix3& m)
		{
			const double c00 = m[1][1] * m[2][2] - m[1][2] * m[2][1];
			const double c01 = m[1][2] * m[2][0] - m[1][0] * m[2][2];
			const double c02 = m[1][0] * m[2][1] - m[1][1] * m[2][0];
			const double invDet = 1.0 / (m[0][0] * c00 + m[0][1] * c01 + m[0][2] * c02);
			return { { { c00 * invDet, (m[0][2] * m[2][1] - m[0][1] * m[2][2]) * invDet, (m[0][1] * m[1][2] - m[0][2] * m[1][1]) * invDet },
				{ c01 * invDet, (m[0][0] * m[2][2] - m[0][2] * m[2][0]) * invDet, (m[0][2] * m[1][0] - m[0][0] * m[1][2]) * invDet },
				{ c02 * invDet, (m[0][1] * m[2][0] - m[0][0] * m[2][1]) * invDet, (m[0][0] * m[1][1] - m[0][1] * m[1][0]) * invDet } } };
		}

		/// Normalised primary matrix: RGB to XYZ, with RGB (1, 1, 1) mapping to the white point.
		inline Matrix3 RGBToXYZ(const std::array<XY, 3>& primaries, XY white)
		{
			Matrix3 p{};
			for (int c = 0; c < 3; ++c) {
				p[0][c] = primaries[c].x / primaries[c].y;
				p[1][c] = 1.0;
				p[2][c] = (1.0 - primaries[c].x - primaries[c].y) / primaries[c].y;
			}
			const Matrix3 inv = Inverse(p);
			const std::array<double, 3> w = { white.x / white.y, 1.0, (1.0 - white.x - white.y) / white.y };
			for (int c = 0; c < 3; ++c) {
				const double s = inv[c][0] * w[0] + inv[c][1] * w[1] + inv[c][2] * w[2];
				for (int r = 0; r < 3; ++r)
					p[r][c] *= s;
			}
			return p;
		}

		/// Distance from a point inside the BT.2020 triangle along a unit direction to its edge.
		inline double RayToGamutEdge(XY origin, XY direction)
		{
			double best = INFINITY;
			for (int i = 0; i < 3; ++i) {
				const XY a = kBT2020[i];
				const XY b = kBT2020[(i + 1) % 3];
				const XY e = { b.x - a.x, b.y - a.y };
				// Solve origin + t * direction = a + u * e.
				const double det = direction.x * -e.y + e.x * direction.y;
				if (std::abs(det) < 1e-15)
					continue;
				const XY d = { a.x - origin.x, a.y - origin.y };
				const double t = (d.x * -e.y + e.x * d.y) / det;
				const double u = (direction.x * d.y - direction.y * d.x) / det;
				if (t > 1e-12 && u >= -1e-12 && u <= 1.0 + 1e-12)
					best = std::min(best, t);
			}
			return best;
		}

		/// AgX working-space primaries: each BT.2020 primary rotated about D65 (degrees,
		/// counter-clockwise), clipped to BT.2020 along that ray, then moved toward D65 by its
		/// attenuation fraction.
		inline std::array<XY, 3> WorkingPrimaries(const std::array<double, 3>& rotateDegrees, const std::array<double, 3>& attenuation)
		{
			std::array<XY, 3> out{};
			for (int i = 0; i < 3; ++i) {
				const double a = rotateDegrees[i] * std::numbers::pi / 180.0;
				const XY d = { kBT2020[i].x - kD65.x, kBT2020[i].y - kD65.y };
				XY dir = { d.x * std::cos(a) - d.y * std::sin(a), d.x * std::sin(a) + d.y * std::cos(a) };
				const double len = std::hypot(dir.x, dir.y);
				dir = { dir.x / len, dir.y / len };
				const double reach = RayToGamutEdge(kD65, dir) * (1.0 - attenuation[i]);
				out[i] = { kD65.x + dir.x * reach, kD65.y + dir.y * reach };
			}
			return out;
		}

		/// Scale for which the sigmoid segment leaving the pivot at `slope` reaches the limit (dx, dy) away.
		inline double SigmoidScale(double dx, double dy, double power, double slope)
		{
			return std::pow(std::pow(slope * dx, -power) * (std::pow(slope * dx / dy, power) - 1.0), -1.0 / power);
		}
	}

	/// Builds the formation constants; out-of-range parameters are clamped to the slider ranges.
	inline Constants Compute(const Parameters& parameters)
	{
		using namespace Detail;

		const double k = std::clamp(parameters.highlightDesaturation, double(kMinHighlightDesaturation), double(kMaxHighlightDesaturation));
		std::array<double, 3> insetAttenuation{}, outsetAttenuation{};
		for (int i = 0; i < 3; ++i) {
			insetAttenuation[i] = kInsetAttenuation[i] * k;
			outsetAttenuation[i] = kOutsetAttenuation[i] * k;
		}

		const Matrix3 xyzToBT2020 = Inverse(RGBToXYZ(kBT2020, kD65));
		Constants c;
		c.inset = Multiply(xyzToBT2020, RGBToXYZ(WorkingPrimaries(kInsetRotateDegrees, insetAttenuation), kD65));
		c.outset = Inverse(Multiply(xyzToBT2020, RGBToXYZ(WorkingPrimaries({ 0.0, 0.0, 0.0 }, outsetAttenuation), kD65)));

		c.maxEV = std::clamp(parameters.whitePoint, double(kMinWhitePoint), double(kMaxWhitePoint));
		c.toePower = std::clamp(parameters.toePower, double(kMinPower), double(kMaxPower));
		c.shoulderPower = std::clamp(parameters.shoulderPower, double(kMinPower), double(kMaxPower));
		c.pivotX = -c.minEV / (c.maxEV - c.minEV);
		const double pivotY = std::pow(kMidGrey, 1.0 / 2.4);  // middle grey's display code value
		c.toeScale = -SigmoidScale(c.pivotX, pivotY, c.toePower, kSlope);
		c.shoulderScale = SigmoidScale(1.0 - c.pivotX, 1.0 - pivotY, c.shoulderPower, kSlope);
		return c;
	}
}
