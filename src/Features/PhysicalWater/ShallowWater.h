#pragma once

#include "Buffer.h"
#include "Rapids.h"

// C4324: the 16-byte-aligned SimulationCB member pads ShallowWater.
#pragma warning(push)
#pragma warning(disable: 4324)

/**
 * @brief Shallow-water simulation of the water around the camera, which Physical Water's surface follows.
 *
 * Solves the shallow-water equations (PhysicalWater/ShallowWaterCS.hlsl) on a grid of 10 cm cells that follows the
 * camera, so water flows around rocks and bodies, piles up against them, eddies behind them, and breaks into
 * whitewater where it runs fast and turbulent. The water is held to the game's own: its level, sampled here from the
 * game's water at a coarser grid of points, and its current, Unified Water's flowmap. The riverbed comes from
 * Skylighting's top-down capture of the scene where that has one, else the terrain. Actors standing or swimming in
 * the water push it aside, and the game's rapids meshes inside the window are handed to it (Rapids.h).
 *
 * The water pixel shader reads the current, the slope of the water piled above or drawn below its level, and the
 * whitewater (PhysicalWater/ShallowWater.hlsli). Exteriors only: interiors keep the plain Physical Water surface.
 */
class ShallowWater
{
public:
	/** @brief Cells along each side of the window. Mirrors kSize in ShallowWater.hlsli. */
	static constexpr uint32_t kSize = 512;
	/** @brief Cell size, game units. Mirrors kCellUnits. */
	static constexpr float kCellUnits = 7.0f;
	/** @brief Cells along each side of a water level sample. Mirrors kLevelCells. */
	static constexpr uint32_t kLevelCells = 8;
	/** @brief Water level samples along each side of the window. */
	static constexpr uint32_t kLevelSize = kSize / kLevelCells;
	/** @brief Size of a water level sample, game units; the window moves in steps of it. */
	static constexpr float kLevelUnits = kCellUnits * kLevelCells;
	/** @brief Actors that can push the water at once. Mirrors kMaxActors. */
	static constexpr uint32_t kMaxActors = 16;
	/** @brief Water level, and terrain height, where there is none. Mirrors kNoLevel. */
	static constexpr float kNoLevel = -1.0e6f;

	/** @brief Mirrors ShallowWaterCB in PhysicalWater/ShallowWaterCS.hlsl. */
	struct alignas(16) SimulationCB
	{
		float2 Origin;
		int32_t Shift[2];
		float DeltaTime;
		float FrameTime;
		float BedBlend;
		uint32_t Reset;
		float2 FlowOffset;
		float2 FlowSize;
		float FoamGain;
		float FoamDecay;
		uint32_t ActorCount;
		uint32_t DebugView;
		float2 Camera;
		float LevelBase;
		float RiverSpeed;
		uint32_t SourceCount;
		float Clock;
		float2 Pad0;
		float4 Actors[kMaxActors * 2];
		float4 Sources[Rapids::kMaxSources * 3];
	};
	static_assert(sizeof(SimulationCB) == 2912);

	/** @brief Creates the simulation's textures and compiles its passes. */
	void SetupResources();
	/** @brief Recompiles the passes. */
	void ClearShaderCache();
	/** @brief True when every pass compiled, so the simulation can run. */
	bool ShadersReady() const;

	/**
	 * @brief Moves the window with the camera and advances the simulation by a frame.
	 * @param a_deltaTime Unpaused game time since the last frame, seconds
	 * @param a_whitewater Scale on the whitewater turbulence makes
	 * @param a_riverSpeed Current of a river at full flow strength, m/s
	 * @param a_rapids Hand the rapids meshes inside the window to the simulation
	 */
	void Update(float a_deltaTime, float a_whitewater, float a_riverSpeed, bool a_rapids);
	/** @brief Stops the water shader reading the simulation, and starts it afresh when it next runs. */
	void Deactivate();
	/** @brief The simulation has run this frame and the water shader reads it. */
	bool IsActive() const { return active; }
	/** @brief Whether a draw is a foam or water shape of a rapids mesh the simulation draws instead (Rapids::Replaces). */
	bool ReplacesMesh(RE::BSGeometry* a_geometry, const RE::BSShaderProperty* a_shader, bool a_effectShader) const { return active && rapids.Replaces(a_geometry, a_shader, a_effectShader); }

	/** @brief For the water shader: xy = the window's south-west corner, game units; z = 1 / its size; w = 1 while active. */
	float4 GetWindow() const;
	/** @brief Height the water levels in the cover texture are relative to, metres. */
	float GetLevelBase() const { return levelBase; }
	/** @brief Current and slope for the water shader: xy = current, m/s; zw = slope of the water's rise above its level. */
	ID3D11ShaderResourceView* GetSurfaceSRV() const;
	/** @brief Whitewater and weight for the water shader: x = whitewater, y = the simulation's weight, z = water level less GetLevelBase(), metres. */
	ID3D11ShaderResourceView* GetCoverSRV() const;

	/** @brief Draws the simulation's state and a top-down view of it, inside Physical Water's Debug section. */
	void DrawDebug();

private:
	/** @brief Why the simulation is or isn't running, for the Debug section. */
	enum class Status : uint8_t
	{
		Off,
		Interior,
		NoWater,
		ShadersFailed,
		Running
	};

	/** @brief A water level sample: the game's water level and the terrain height at its centre, metres. */
	struct LevelSample
	{
		float level = kNoLevel;
		float land = kNoLevel;
	};

	void CompileShaders();
	/** @brief Samples the game's water and terrain at a level sample of the window at @p a_corner, in level samples from the world origin. */
	LevelSample SampleLevel(RE::TES* a_tes, int32_t a_cornerX, int32_t a_cornerY, uint32_t a_x, uint32_t a_y, float a_cameraZ) const;
	/** @brief Places the window around the camera, moving the level samples with it and sampling those it uncovers. */
	void PlaceWindow(RE::TES* a_tes, const RE::NiPoint3& a_camera, SimulationCB& a_data);
	/** @brief Adds the actors in the water inside the window to @p a_data. */
	void GatherActors(SimulationCB& a_data) const;
	/** @brief The water level of the level sample under a point, metres, or kNoLevel. */
	float LevelAt(float a_x, float a_y) const;
	/** @brief Runs one pass over the whole window. */
	void Dispatch(ID3D11ComputeShader* a_shader, std::initializer_list<ID3D11ShaderResourceView*> a_resources, std::initializer_list<ID3D11UnorderedAccessView*> a_targets);
	void RenderDebugView();

	eastl::unique_ptr<Texture2D> texState[2];
	eastl::unique_ptr<Texture2D> texTerrain[2];
	eastl::unique_ptr<Texture2D> texLevels;
	eastl::unique_ptr<Texture2D> texSurface;
	eastl::unique_ptr<Texture2D> texCover;
	eastl::unique_ptr<Texture2D> texDebug;
	eastl::unique_ptr<ConstantBuffer> simulationCB;
	winrt::com_ptr<ID3D11SamplerState> linearClamp;

	winrt::com_ptr<ID3D11ComputeShader> terrainCS;
	winrt::com_ptr<ID3D11ComputeShader> momentumCS;
	winrt::com_ptr<ID3D11ComputeShader> continuityCS;
	winrt::com_ptr<ID3D11ComputeShader> foamCS;
	winrt::com_ptr<ID3D11ComputeShader> debugCS;

	/** @brief Which of texState and texTerrain hold the current state. */
	uint32_t stateIndex = 0;
	uint32_t terrainIndex = 0;
	/** @brief Level samples of the window, row-major from its south-west corner. */
	std::vector<LevelSample> levels;
	/** @brief The window's south-west corner, in level samples from the world origin. */
	int32_t cornerX = 0;
	int32_t cornerY = 0;
	/** @brief The worldspace the window lies in; the window starts afresh in another. */
	const RE::TESWorldSpace* worldSpace = nullptr;
	/** @brief The window and its state carry over from the last frame. */
	bool windowValid = false;
	/** @brief The passes rested while the window moved, so the state no longer matches it and starts afresh. */
	bool stateStale = false;
	bool active = false;
	Status status = Status::Off;
	/** @brief Row of level samples sampled again next frame, so changes to the game's water show within a second. */
	uint32_t refreshRow = 0;
	/** @brief Game time not yet simulated, seconds: less than a substep. */
	float accumulator = 0.0f;
	float levelBase = 0.0f;
	/** @brief Seconds simulated, looping, for the eddies rapids stir. */
	float clock = 0.0f;
	Rapids rapids;
	SimulationCB lastData{};

	int debugView = 0;
	uint32_t lastSampled = 0;
	uint32_t lastSubsteps = 0;
	bool zenithAvailable = false;
	bool flowmapAvailable = false;
};

#pragma warning(pop)
