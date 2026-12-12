#pragma once

#include <deque>

/**
 * @brief Finds the game's waterfall meshes as they are drawn, so Physical Water can draw falling water along them.
 *
 * A waterfall mesh only gives the path the water takes; the Lighting shader draws the water itself
 * (PhysicalWater/Waterfall.hlsli). The water speeds up and whitens with the height it has fallen from the lip, so each
 * drawn shape needs the height of the lip its water left. That is the top of its own vertices, or, where the shape
 * continues a falls stacked above it, as long falls are built from several pieces, the lip of that falls.
 *
 * Describe runs on the render thread for every Lighting draw. References it has not seen are queued, and Update, on the
 * same thread before the frame's draws, looks for the falls above a few of them each frame. A falls with none above it
 * is looked at again now and then, as the cells around it may not have loaded the first time.
 */
class Waterfalls
{
public:
	/** @brief How a waterfall mesh's water is drawn. Mirrors PhysicalWater::Waterfall::kChurn. */
	enum class Kind : int8_t
	{
		None = -1,
		Falling,  // water falling or sliding down from a lip
		Churn     // the whitewater skirt where a falls lands
	};

	/** @brief What the Lighting shader is told about a waterfall draw. Mirrors Permutation::WaterfallData. */
	struct Draw
	{
		float lip = 0.0f;  // absolute world height of the lip the water left, game units
		Kind kind = Kind::None;
	};

	/**
	 * @brief The waterfall water of a Lighting draw, if it is one.
	 * @param a_pass The draw
	 * @return Its lip and kind, or a kind of None for any other draw
	 */
	Draw Describe(RE::BSRenderPass* a_pass);

	/**
	 * @brief Looks for the falls above waterfalls drawn since they were last looked at. Render thread, before the frame's draws.
	 * @param a_time Seconds, from any start
	 */
	void Update(float a_time);

	/** @brief Forgets every waterfall, as when the feature is switched off or the world is left. */
	void Clear();

	/** @brief Waterfall shapes drawn last frame, for the Debug section. */
	uint32_t GetDrawnCount() const { return drawnLastFrame; }

private:
	/** @brief The kind of a base object's mesh, cached by its FormID. */
	Kind KindOf(const RE::TESBoundObject* a_base);
	/** @brief Absolute world height of the highest vertex of a drawn shape, cached while the shape stays put. */
	float TopOf(RE::BSGeometry* a_geometry);
	/** @brief World bounds of a waterfall reference from its base object's bound, or false without one. */
	static bool BoundsOf(const RE::TESObjectREFR* a_reference, RE::NiPoint3& a_min, RE::NiPoint3& a_max);
	/** @brief The lip of the highest falls a waterfall reference continues, found through the references above it. */
	float FindUpstreamLip(RE::TESObjectREFR* a_reference, int a_depth);

	struct Top
	{
		RE::NiPoint3 translate;  // where the shape was when its top was measured
		float top;
	};

	struct Upstream
	{
		float lip;      // the lip of the falls a reference continues; lowest float where it continues none
		float checked;  // when it was looked for, Update's seconds
	};

	/** @brief A falls found to continue none above it, long enough ago to look again. */
	bool Stale(const Upstream& a_upstream) const;

	std::unordered_map<RE::FormID, Kind> kinds;
	std::unordered_map<const RE::BSGeometry*, Top> tops;
	std::unordered_map<RE::FormID, Upstream> upstreams;
	std::deque<RE::FormID> pending;  // references drawn whose falls above are to be looked for, oldest first
	float now = 0.0f;
	uint32_t drawnThisFrame = 0;
	uint32_t drawnLastFrame = 0;
};
