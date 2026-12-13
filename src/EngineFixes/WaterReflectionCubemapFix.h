#pragma once

#include "EngineFix.h"

class WaterMirror;

struct WaterReflectionCubemapFix : EngineFix
{
	std::string GetName() override { return "Water Reflection Cubemap Fix"; }

	void Install() override;

	static bool HasExteriorCapture() { return captureCell != nullptr; }

	/// Reflection cubemap controls and measurements, set and read from Physical Water's Debug section.
	struct Experiment
	{
		/// TESWaterReflections::Flags bits added to every reflection the engine renders, on top of its own.
		std::uint16_t forcedFlags = 0;
		/// Renders CS's exterior cubemap one face per frame without the pause between refreshes.
		bool continuousRefresh = false;
	};
	static inline Experiment experiment{};

	/// Cost of every reflection cubemap render, the engine's and CS's, averaged over about a second.
	struct Cost
	{
		float cpuMsPerFrame = 0.0f;
		float gpuMsPerFrame = 0.0f;
		/// The most GPU time the renders took in one frame.
		float gpuMsPeak = 0.0f;
		float rendersPerSecond = 0.0f;
		/// False until the GPU's timings are available.
		bool gpuMeasured = false;
	};
	/** @brief Reads back the GPU timings that finished and returns the last second's cost. Render thread only. */
	static Cost GetCost();

	/** @brief CS's own exterior reflection, or nullptr before it first renders. */
	static RE::TESWaterReflections* GetExteriorReflections() { return exteriorReflections; }

private:
	/** @brief Adds Experiment::forcedFlags to every live reflection, and takes back the bits it added that are no longer forced. */
	static void ApplyForcedFlags();
	/** @brief The flag bits ApplyForcedFlags added to each live reflection; pruned to the live set every frame. */
	static inline std::unordered_map<RE::TESWaterReflections*, std::uint16_t> addedFlags;

	/** @brief CS's exterior render in progress, as RenderExteriorCubemap set it up for the cube camera hook. */
	struct ExteriorPass
	{
		bool active = false;
		/** @brief The game's cubemap is due a face this frame. */
		bool refresh = false;
		/** @brief A face of the game's cubemap rendered. */
		bool rendered = false;
		/** @brief Physical Water's mirror, to render first, or nullptr. */
		WaterMirror* mirror = nullptr;
		bool mirrorDone = false;
	};
	static inline ExteriorPass exteriorPass{};

	static void ResetCubemapOnSceneChange();
	/** @brief Renders the reflection cubemap on sky-lit exterior frames where no water reflection rendered it. */
	static void RenderExteriorCubemap();

	/** @brief CS's own dynamic reflection, built like an exterior water's; it lives for the session. */
	static inline RE::TESWaterReflections* exteriorReflections = nullptr;
	static inline const RE::TESObjectCELL* captureCell = nullptr;
	/** @brief Frame in which a reflection cubemap face last rendered. */
	static inline uint lastCubemapFrame = UINT32_MAX;

	struct Main_RenderWaterEffects
	{
		static void thunk();
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSWaterShader_SetupGeometry
	{
		static void thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSCubeMapCamera_RenderCubemap
	{
		static void thunk(RE::NiAVObject* camera, int faces, bool a3, bool a4, bool a5);
		static inline REL::Relocation<decltype(thunk)> func;
	};
};
