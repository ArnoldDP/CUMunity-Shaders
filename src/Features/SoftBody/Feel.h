#pragma once
// How a body moves, worked out from its own measurements. Sizes are in game units (1 unit is 1.43 cm).
#include "Cage.h"

#include <algorithm>
#include <cmath>

namespace SkinCage
{
	/// How a bone or a region swings: frequency, damping ratio, furthest travel in game units.
	struct Swing
	{
		float hertz, damping, travel;
	};

	/// How a region moves when every body moves alike.
	constexpr Swing kPlainSwing[kRegions] = {
		{ 3.0f, 0.4f, 1.5f }, { 3.0f, 0.4f, 1.5f }, { 2.5f, 0.5f, 1.2f }, { 4.5f, 0.75f, 0.8f }, { 4.5f, 0.75f, 0.8f },
		{ 1.8f, 0.25f, 2.5f }, { 1.8f, 0.25f, 2.5f }
	};

	struct Feel
	{
		Swing swing;
		float turn = 0;   // breasts: 0 slides along the chest wall, 1 swings from its upper edge
		float press = 1;  // breasts: share of the movement towards and away from the chest wall that shows
		float trail = 1;  // how far the tip and the outer skin trail, against the default
	};

	constexpr float kUnitsToCc = 2.924f;

	/// fit blends from the plain swing at 0 to the one the body's measurements call for at 1.
	inline Feel Fit(uint32_t region, const Size& size, float fit)
	{
		const auto smoothstep = [](float low, float high, float x) {
			const float t = std::clamp((x - low) / (high - low), 0.0f, 1.0f);
			return t * t * (3 - 2 * t);
		};
		Feel feel{ kPlainSwing[region] };
		fit = std::clamp(fit, 0.0f, 1.0f);
		if (fit <= 0 || size.width <= 0)
			return feel;
		const Swing plain = feel.swing;
		const float cc = std::max(size.volume * kUnitsToCc, 1.0f);
		Feel own = feel;
		// Soft tissue of one stiffness swings slower the longer it is, so frequency falls with the cube root of the volume.
		// Travel follows the sag under its own weight, which grows as the inverse square of the frequency.
		if (region >= kBreastLeft) {
			const float across = std::cbrt(cc / 650.0f);
			own.swing.hertz = std::clamp(2.2f / across, 1.3f, 4.2f);
			own.swing.damping = std::clamp(0.25f * std::pow(across, -0.7f), 0.18f, 0.5f);
			own.swing.travel = std::clamp(0.4f * size.projection, 0.2f, 3.2f);
			// Flat tissue lies on the chest wall and can only shift along it. What stands out or hangs turns about its upper edge.
			const float stands = size.projection / size.width + 0.3f * std::max(size.hang / size.width - 0.3f, 0.0f);
			own.turn = smoothstep(0.4f, 1.7f, stands);
			own.press = 0.3f + 0.2f * own.turn;  // the chest wall is in the way however large they are
			own.trail = 0.6f + 0.4f * own.turn;
		} else if (region == kThighLeft || region == kThighRight) {
			const float across = size.width / 6.5f;
			own.swing = { std::clamp(plain.hertz * std::pow(across, -1.5f), 3.0f, 7.0f), plain.damping, std::clamp(plain.travel * across * across, 0.2f, 1.1f) };
		} else {
			const float across = std::cbrt(cc / (region == kBelly ? 260.0f : 1000.0f));
			own.swing = { std::clamp(plain.hertz / across, 0.6f * plain.hertz, 1.7f * plain.hertz), plain.damping, std::clamp(plain.travel * across, 0.25f * plain.travel, 1.3f * plain.travel) };
		}
		const auto blend = [&](float a, float b) { return a + (b - a) * fit; };
		feel.swing = { blend(plain.hertz, own.swing.hertz), blend(plain.damping, own.swing.damping), blend(plain.travel, own.swing.travel) };
		feel.turn = blend(feel.turn, own.turn);
		feel.press = blend(feel.press, own.press);
		feel.trail = blend(feel.trail, own.trail);
		return feel;
	}

	/// A turn about a pivot, then a shift. The turn is its axis times its angle.
	struct Motion
	{
		Float3 axis{ 0, 0, 1 };
		float angle = 0;
		Float3 shift{ 0, 0, 0 };
	};

	namespace FeelMath
	{
		inline float Dot(const Float3& a, const Float3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		inline Float3 Add(const Float3& a, const Float3& b, float s = 1) { return { a.x + b.x * s, a.y + b.y * s, a.z + b.z * s }; }
		inline Float3 Cross(const Float3& a, const Float3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		inline Float3 Turn(const Float3& v, const Float3& axis, float angle)
		{
			const float c = std::cos(angle), s = std::sin(angle), along = Dot(axis, v) * (1 - c);
			const Float3 side = Cross(axis, v);
			return { v.x * c + side.x * s + axis.x * along, v.y * c + side.y * s + axis.y * along, v.z * c + side.z * s + axis.z * along };
		}
	}

	/// Carries a breast by an offset of its middle: partly by turning about the pivot on its upper edge, the rest by shifting.
	inline Motion Carry(const Feel& feel, const Float3& pivot, const Float3& middle, const Float3& outward, const Float3& offset)
	{
		using namespace FeelMath;
		Motion motion;
		motion.shift = Add(offset, outward, -Dot(outward, offset) * (1 - feel.press));
		const Float3 arm = Add(middle, pivot, -1), moved = Add(arm, motion.shift);
		const Float3 axis = Cross(arm, moved);
		const float sine = std::sqrt(Dot(axis, axis));
		if (sine < 1e-6f)
			return motion;
		motion.axis = { axis.x / sine, axis.y / sine, axis.z / sine };
		motion.angle = feel.turn * std::atan2(sine, Dot(arm, moved));
		motion.shift = Add(Add(motion.shift, arm), Turn(arm, motion.axis, motion.angle), -1);
		return motion;
	}
}
