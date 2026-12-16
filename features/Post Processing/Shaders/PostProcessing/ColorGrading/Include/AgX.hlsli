#ifndef POST_PROCESSING_COLOR_GRADING_AGX_HLSLI
#define POST_PROCESSING_COLOR_GRADING_AGX_HLSLI

// AgX display rendering transform, reproducing Blender's "AgX" view (Blender 4.x / 5.x) for an
// sRGB display, plus a contrast/saturation look applied the way Blender applies its AgX looks.
//
// AgX is Troy Sobotka's image formation (https://github.com/sobotka/AgX), developed further for
// Blender by Eary Chow, Mark Faderbauer and Sakari Kapanen (https://github.com/EaryChow/AgX).
// Blender ships the formation as baked LUTs; this file evaluates it procedurally from the published
// description and constants. The formation's inset and outset matrices, sigmoid and hue restore come
// from the constant buffer (agxInset, agxOutset, agxCurve, agxSigmoid, agxLook.z), built on the CPU by
// src/Features/PostProcessing/AgXFormation.h; its defaults are Blender's. tools/agx_reference.py
// derives the same values and compares the result against Blender's own OCIO config.
//
// Input: scene-linear BT.2020. Output: linear Rec.709 display light in [0, 1].

#include "Common/TransferFunctions.hlsli"

namespace AgX
{
	// Middle grey sits at the sigmoid pivot; agxCurve gives the stops the formation spans around it.
	static const float MidGrey = 0.18;

	// AgX Log, the space Blender's looks run in: 25 stops of absolute log2, 0.18 at 0.4.
	static const float LogMin = -12.47393;
	static const float LogRange = 24.9999988117;  // 12.5260688117 - (-12.47393)
	// OpenColorIO GradingPrimary LOG pivot: 0.5 + (-0.2) * 0.5.
	static const float LookPivot = 0.4;
	static const float3 LookLumaWeights = float3(0.2126, 0.7152, 0.0722);

	// Guard rail luminance: CIE 2015 colour matching functions, D65, BT.2020 primaries.
	static const float3 GuardLumaWeights = float3(0.2589235355689848, 0.6104985346066525, 0.13057792982436284);

	// AgX Log's inset, which the look encodes with: Blender's published matrix (BT.2020 primaries
	// rotated by (2.13976149, -1.22827335, -3.05174246) degrees about D65 and moved toward white by
	// (0.32965205, 0.28051336, 0.12475368) in CIE xy). It stays fixed when Highlight Desaturation
	// changes the formation's own inset (agxInset), as Blender's AgX Log colourspace does.
	static const float3x3 LogInset = float3x3(
		0.856627153315983, 0.0951212405381588, 0.0482516061458583,
		0.137318972929847, 0.761241990602591, 0.101439036467562,
		0.11189821299995, 0.0767994186031903, 0.811302368396859);
	static const float3x3 LogInsetInverse = float3x3(
		1.19744108, -0.144261513, -0.0531795642,
		-0.196474626, 1.35409513, -0.157620505,
		-0.146557417, -0.108284059, 1.25484148);

	static const float3x3 BT2020ToBT709 = float3x3(
		1.660491, -0.587641139, -0.0728498633,
		-0.124550475, 1.1328999, -0.0083494226,
		-0.0181507634, -0.100578898, 1.11872966);
	static const float3x3 BT709ToBT2020 = float3x3(
		0.627403896, 0.329283038, 0.0433130657,
		0.0690972894, 0.919540395, 0.0113623156,
		0.0163914389, 0.0880133079, 0.895595253);

	// Tunable sigmoid (Jed Smith) through (0, 0), the pivot and (1, 1), with a zero-length linear
	// section. The pivot maps middle grey to 0.18 in a 2.4 power display encoding. Each side is
	// scale * u / (1 + u^p)^(1/p) + PivotY with u = Slope * (x - pivot x) / scale; agxSigmoid holds
	// the scales solved so the toe ends at (0, 0) and the shoulder at (1, 1), and the powers.
	static const float PivotY = 0.48943709;  // 0.18^(1 / 2.4)
	static const float Slope = 2.4;

	float MinComponent(float3 c)
	{
		return min(c.r, min(c.g, c.b));
	}

	float MaxComponent(float3 c)
	{
		return max(c.r, max(c.g, c.b));
	}

	/// Lower guard rail for BT.2020: lifts negative components to zero, then scales the colour down so
	/// its luminance stays near the original. Colours without a negative component pass unchanged.
	float3 GuardRailBT2020(float3 rgb)
	{
		const float m = MinComponent(rgb);
		if (m >= 0.0)
			return rgb;
		const float target = 2.0 * dot(rgb, GuardLumaWeights) - m;
		const float3 shifted = rgb - m;
		const float shiftedLuma = 2.0 * dot(shifted, GuardLumaWeights);
		const float ratio = shiftedLuma > target ? target / max(shiftedLuma, 1e-10) : 1.0;
		return shifted * max(ratio, 0.0);
	}

	/// Compensated luminance of a Rec.709 colour, measured in BT.2020. Dark colours lean on the
	/// compensated value, bright ones on plain luminance.
	float GuardTargetBT709(float3 rgb709)
	{
		const float y = dot(mul(BT709ToBT2020, rgb709), GuardLumaWeights);
		const float compensated = 2.0 * y - MinComponent(rgb709);
		return lerp(compensated, y, saturate(pow(max(y, 0.0), 0.08)));
	}

	/// Lower guard rail for the Rec.709 display gamut, applied after the conversion from BT.2020.
	float3 GuardRailBT709(float3 rgb709)
	{
		const float m = MinComponent(rgb709);
		if (m >= 0.0)
			return rgb709;
		const float3 shifted = rgb709 - m;
		const float target = GuardTargetBT709(rgb709);
		const float shiftedTarget = GuardTargetBT709(shifted);
		const float ratio = shiftedTarget > target ? target / max(shiftedTarget, 1e-10) : 1.0;
		return shifted * max(ratio, 0.0);
	}

	/// Hexcone hue in [0, 1), saturation and value.
	float3 RGBToHSV(float3 c)
	{
		const float mx = MaxComponent(c);
		const float delta = mx - MinComponent(c);
		float hue = 0.0;
		if (delta > 0.0) {
			if (mx == c.r)
				hue = (c.g - c.b) / delta;
			else if (mx == c.g)
				hue = 2.0 + (c.b - c.r) / delta;
			else
				hue = 4.0 + (c.r - c.g) / delta;
			hue = frac(hue / 6.0);
		}
		return float3(hue, mx > 0.0 ? delta / mx : 0.0, mx);
	}

	float3 HSVToRGB(float3 hsv)
	{
		const float3 k = fmod(float3(5.0, 3.0, 1.0) + hsv.x * 6.0, 6.0);
		return hsv.z - hsv.z * hsv.y * saturate(min(k, 4.0 - k));
	}

	/// Moves hue a fraction of the way from one hue to another along the shorter arc.
	float LerpHue(float from, float to, float t)
	{
		float delta = to - from;
		delta -= delta > 0.5 ? 1.0 : 0.0;
		delta += delta < -0.5 ? 1.0 : 0.0;
		return frac(from + t * delta);
	}

	float3 Sigmoid(float3 x)
	{
		const float pivotX = agxCurve.z;
		const bool3 toe = x < pivotX;
		const float3 scale = toe ? agxSigmoid.xxx : agxSigmoid.yyy;
		const float3 power = toe ? agxSigmoid.zzz : agxSigmoid.www;
		// x and scale share a sign on each side of the pivot, so u is never negative.
		const float3 u = abs(Slope * (x - pivotX) / scale);
		return scale * u * pow(1.0 + pow(u, power), -1.0 / power) + PivotY;
	}

	/// Look in AgX Log, as Blender's contrast looks do it: encode, contrast and saturation about the
	/// pivot, decode back to scene-linear BT.2020.
	float3 ApplyLook(float3 rgb2020, float contrast, float saturation)
	{
		const float3 inset = max(mul(LogInset, GuardRailBT2020(rgb2020)), exp2(LogMin));
		float3 encoded = (log2(inset) - LogMin) / LogRange;
		encoded = (encoded - LookPivot) * contrast + LookPivot;
		const float luma = dot(encoded, LookLumaWeights);
		encoded = luma + saturation * (encoded - luma);
		return mul(LogInsetInverse, exp2(encoded * LogRange + LogMin));
	}

	/// The AgX formation: scene-linear BT.2020 to linear BT.2020 display light (unclipped).
	float3 Formation(float3 rgb2020)
	{
		const float3x3 inset = float3x3(agxInset[0].xyz, agxInset[1].xyz, agxInset[2].xyz);
		const float3x3 outset = float3x3(agxOutset[0].xyz, agxOutset[1].xyz, agxOutset[2].xyz);

		const float3 working = mul(inset, GuardRailBT2020(rgb2020));
		const float preHue = RGBToHSV(working).x;

		const float3 encoded = max((log2(max(working, 1e-10) / MidGrey) - agxCurve.x) * agxCurve.y, 0.0);
		const float3 formed = pow(max(Sigmoid(encoded), 0.0), 2.4);

		// agxLook.z is the share of the way from the pre-formation hue to the formed hue (Blender: 0.4).
		float3 hsv = RGBToHSV(formed);
		hsv.x = LerpHue(preHue, hsv.x, agxLook.z);
		return mul(outset, HSVToRGB(hsv));
	}
}

/// TONEMAP_FUNC for the AgX display transform. agxLook.x is the look contrast, agxLook.y its saturation.
float3 AgXTransform(float3 rgb2020)
{
	[branch] if (agxLook.x != 1.0 || agxLook.y != 1.0)
		rgb2020 = AgX::ApplyLook(rgb2020, agxLook.x, agxLook.y);

	const float3 rgb709 = mul(AgX::BT2020ToBT709, AgX::Formation(rgb2020));
	const float3 light = saturate(AgX::GuardRailBT709(rgb709));

	// Blender sends this light to an sRGB display through the piecewise sRGB encoding, while the
	// rest of this pipeline encodes SDR output with a 2.2 power. Pre-compensating here makes the
	// final code values, and so the picture on screen, match Blender's.
	return TransferFunctions::Gamma22ToLinear(TransferFunctions::LinearToSRGB(light));
}

#endif  // POST_PROCESSING_COLOR_GRADING_AGX_HLSLI
