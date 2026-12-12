#pragma once

/**
 * @brief The rapids, waterfall churn and creek meshes inside the shallow-water simulation's window, which it takes over.
 *
 * Skyrim draws rapids as placed meshes of scrolling foam (Effects\FXRapids*.nif and kin) floating on a flat river.
 * Inside the window this finds them by mesh and hands each to the simulation as a source of turbulence over its
 * footprint: boulders under the surface for the flow to break over, a stirred current, a boil where a fall lands, and
 * whitewater (ShallowWaterCS.hlsl, TERRAIN pass). Their foam and water shapes are flagged so the Lighting and Effect
 * shaders fade them where the simulation covers the water (PhysicalWater/MeshCover.hlsli); their rocks and spray
 * particles stay. A waterfall that reaches down to the water churns it where it lands the same way, but keeps its
 * shapes, which Physical Water draws as falling water (PhysicalWater/Waterfalls.h).
 */
class Rapids
{
public:
	/** @brief Sources the simulation takes at once. Mirrors kMaxSources in ShallowWater.hlsli. */
	static constexpr uint32_t kMaxSources = 48;

	/** @brief A source as the simulation reads it. Mirrors ShallowWaterCB's Sources. */
	struct Source
	{
		float4 placement;  // xy = centre, game units; zw = cosine and sine of the angle from world east to its local x axis
		float4 extent;     // xy = half its size along its local x and y axes, game units
		float4 effect;     // x = whitewater, 1/s; y = roughness, the share of the depth its tallest boulders rise; z = stir, m/s; w = boil, m/s
	};

	/**
	 * @brief Finds the sources inside the window, at most twice a second.
	 * @param a_deltaTime Seconds since the last call
	 * @param a_windowMin South-west corner of the window, game units
	 * @param a_windowMax North-east corner of the window, game units
	 * @param a_camera Camera position, game units: the nearest sources are kept when there are too many
	 */
	void Update(float a_deltaTime, float2 a_windowMin, float2 a_windowMax, const RE::NiPoint3& a_camera);
	/** @brief Forgets the sources, so no mesh is flagged and the next Update scans at once. */
	void Clear();

	/** @brief The sources found, nearest the camera first. */
	std::span<const Source> GetSources() const { return sources; }
	/** @brief Rapids references found inside the window at the last scan, including any past kMaxSources. */
	uint32_t GetFoundCount() const { return found; }

	/**
	 * @brief Whether a draw is a foam or water shape of a source, which the simulation draws instead.
	 * @param a_geometry The draw's geometry
	 * @param a_shader The draw's shader property
	 * @param a_effectShader The draw uses the Effect shader: every shape but particles floats on the water. Otherwise it
	 * uses the Lighting shader, where the alpha-blended or alpha-tested shapes and the env-mapped water sheets do, and
	 * the plainly lit rest are riverbeds and rocks.
	 */
	bool Replaces(RE::BSGeometry* a_geometry, const RE::BSShaderProperty* a_shader, bool a_effectShader) const;

private:
	/** @brief Which entry of the known rapids meshes a base object draws, or -1; cached per base object. */
	int8_t MeshOf(const RE::TESBoundObject* a_base);
	/** @brief Adds a reference as a source if its mesh is one and its footprint reaches into the window. */
	void Consider(RE::TESObjectREFR* a_reference, float2 a_windowMin, float2 a_windowMax, const RE::NiPoint3& a_camera);

	struct Found
	{
		Source source;
		RE::FormID formID;
		float distanceSquared;
		bool replace;  // the simulation draws the mesh in its place, rather than the mesh only landing in it
	};

	std::unordered_map<RE::FormID, int8_t> meshes;
	std::vector<Found> candidates;
	std::vector<Source> sources;
	/** @brief Form IDs of the sources' references, sorted, for Replaces. */
	std::vector<RE::FormID> replaced;
	float sinceScan = 0.0f;
	bool scanned = false;
	uint32_t found = 0;
};
