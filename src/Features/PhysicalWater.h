#pragma once

#include "Buffer.h"

/**
 * @brief Simulates wind-driven waves with an FFT ocean and shades water with a physical model.
 *
 * Every frame the feature evolves an empirical directional wave spectrum (JONSWAP with TMA
 * depth attenuation and Hasselmann spreading), inverse-transforms it into three periodic
 * cascades of surface slopes, displacements and foam, and binds the slopes to water draws.
 * The weather's wind sets the sea state; each water type's vanilla noise amplitude sets how
 * rough it is relative to the open sea. Flowmapped rivers keep their vanilla normals.
 *
 * While loaded it also replaces the water pixel shader (PhysicalWater/WaterSurface.hlsli),
 * which reads the vanilla water flags at runtime, so water compiles one pixel shader per
 * technique instead of one per flag combination.
 */
struct PhysicalWater : Feature
{
	static constexpr uint32_t kSize = 256;
	static constexpr uint32_t kCascades = 3;
	static constexpr uint32_t kMipLevels = 9;
	/** @brief Skyrim units per metre. */
	static constexpr float kUnitsPerMetre = 70.0f;
	/** @brief Seconds after which every simulated wave has completed a whole number of cycles. */
	static constexpr float kLoopPeriod = 1024.0f;
	/** @brief Tile side of each cascade, metres; ratios are irregular so the tiles never repeat together. */
	static constexpr std::array<float, kCascades> kCascadeLengths = { 250.0f, 37.0f, 5.3f };
	/** @brief Exponent on a water type's calmness per cascade: calm water loses long waves first. */
	static constexpr std::array<float, kCascades> kCalmnessExponents = { 2.0f, 1.0f, 0.5f };
	/** @brief Pixel shader slots the water draws read; free in Water.hlsl. */
	static constexpr uint32_t kSlopeSlot = 112;
	static constexpr uint32_t kConstantBufferSlot = 7;
	/** @brief Bits of a water shader descriptor holding the technique; light-pass techniques 1 to 7 are the light count. */
	static constexpr uint32_t kWaterTechniqueShift = 11;
	static constexpr uint32_t kWaterTechniqueMask = 0xFu << kWaterTechniqueShift;

	/**
	 * @brief Water pixel shader lookup while the feature is loaded, which gives each technique one pixel shader.
	 *
	 * Drops the flags the Physical Water pixel shader reads from the uploaded descriptor instead
	 * (PhysicalWater/WaterSurface.hlsli) and folds the light-pass techniques into technique 1;
	 * State::GetRuntimePixelBits keeps the real technique in the upload.
	 * @param a_descriptor Water pixel descriptor after State::ModifyShaderLookup's common stripping
	 */
	static uint32_t CollapsePixelLookup(uint32_t a_descriptor);

	virtual inline std::string GetName() override { return "Physical Water"; }
	virtual std::string GetDisplayName() override { return T("feature.physical_water.name", "Physical Water"); }
	virtual inline std::string GetShortName() override { return "PhysicalWater"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kWater; }
	virtual inline std::string_view GetShaderDefineName() override { return "PHYSICAL_WATER"; }
	virtual inline bool HasShaderDefine(RE::BSShader::Type type) override { return type == RE::BSShader::Type::Water; }
	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.physical_water.description", "Replaces vanilla water with a simulated sea whose waves follow the weather's wind, lit by a physically based water shader."),
			{ T("feature.physical_water.key_feature_1", "FFT ocean simulation from an empirical wave spectrum"),
				T("feature.physical_water.key_feature_2", "Wave height and direction follow the weather's wind"),
				T("feature.physical_water.key_feature_3", "Ponds and puddles stay calmer than lakes and the sea"),
				T("feature.physical_water.key_feature_4", "Seamless across cells, with no visible tiling"),
				T("feature.physical_water.key_feature_5", "Sun glitter, foam and depth-based colour from the simulated surface"),
				T("feature.physical_water.key_feature_6", "Compiles a handful of water shaders instead of hundreds") } };
	}

	struct Settings
	{
		float WindSpeedScale = 15.0f;
		float MinWindSpeed = 1.0f;
		float FetchKm = 30.0f;
		float Depth = 50.0f;
		float Swell = 0.3f;
		float PeakSharpening = 3.3f;
		float WaveHeight = 1.0f;
		float Choppiness = 0.8f;
		float NormalStrength = 1.0f;
		float ReferenceAmplitude = 1.8f;
		float FoamCoverage = 0.3f;
		float FoamLifetime = 2.0f;
		float CrestScattering = 1.0f;
	} settings;

	struct alignas(16) CascadeParams
	{
		float Length;
		float KMin;
		float KMax;
		float Pad;
	};

	/** @brief Mirrors SimulationCB in PhysicalWater/Simulation.hlsli. */
	struct alignas(16) SimulationCB
	{
		CascadeParams Cascades[kCascades];
		float WindSpeed;
		float Fetch;
		float Depth;
		float Swell;
		float2 WindDirection;
		float PeakSharpening;
		float Amplitude;
		float Time;
		float LoopPeriod;
		float Choppiness;
		float FoamBias;
		float FoamDecay;
		float FoamGain;
		uint DebugCascade;
		uint DebugMode;
		float DebugScale;
		float Pad0[3];
	};
	static_assert(sizeof(SimulationCB) == 128);

	/** @brief Mirrors PhysicalWaterCB in PhysicalWater/PhysicalWater.hlsli. */
	struct alignas(16) WaterCB
	{
		float4 CascadeScale[kCascades];
		float NormalStrength;
		float ReferenceAmplitude;
		uint Active;
		float CrestScattering;
	};
	static_assert(sizeof(WaterCB) == 64);

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void DrawSettings() override;

	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;

	virtual void SetupResources() override;
	virtual void ClearShaderCache() override;
	/** @brief Advances the simulation once per frame while water is on screen. */
	virtual void Prepass() override;
	/** @brief Installs the BSWaterShader technique hooks that bind the surface to water draws. */
	virtual void PostPostLoad() override;

	/** @brief Binds the slopes and constants for a water draw, saving what the slots held. */
	void BindWaterResources();
	/** @brief Puts back the slots BindWaterResources replaced. */
	void RestoreWaterResources();

private:
	void CompileShaders();
	/** @brief True when every compute pass compiled, so the simulation can run. */
	bool ShadersReady() const;
	SimulationCB BuildSimulationData(float deltaTime) const;
	void UpdateSpectrum(const SimulationCB& data);
	void RunSimulation();
	void RenderDebugView();
	/** @brief Significant wave height (4 standard deviations of the surface), metres. Mirrors SpectrumCS. */
	static float SignificantWaveHeight(const SimulationCB& data);

	eastl::unique_ptr<Texture2D> texSpectrum;
	eastl::unique_ptr<Texture2D> texRowsAB;
	eastl::unique_ptr<Texture2D> texRowsCD;
	eastl::unique_ptr<Texture2D> texDisplacement;
	eastl::unique_ptr<Texture2D> texSlope;
	eastl::unique_ptr<Texture2D> texFoam;
	eastl::unique_ptr<Texture2D> texDebug;
	eastl::unique_ptr<ConstantBuffer> simulationCB;
	eastl::unique_ptr<ConstantBuffer> waterCB;

	winrt::com_ptr<ID3D11ComputeShader> spectrumCS;
	winrt::com_ptr<ID3D11ComputeShader> rowsCS;
	winrt::com_ptr<ID3D11ComputeShader> columnsCS;
	winrt::com_ptr<ID3D11ComputeShader> debugCS;

	/** @brief Simulation clock, seconds of unpaused game time. */
	double simulationTime = 0.0;
	float lastTimer = 0.0f;
	/** @brief Spectrum inputs the current spectrum was built from; rebuilt when they change. */
	SimulationCB builtSpectrum{};
	bool spectrumValid = false;
	bool simulated = false;
	uint32_t lastWaterFrame = 0;
	uint32_t lastSimulatedFrame = UINT32_MAX;
	SimulationCB lastData{};

	ID3D11ShaderResourceView* savedSlope = nullptr;
	ID3D11Buffer* savedConstantBuffer = nullptr;
	bool waterResourcesBound = false;

	bool showVanillaNormals = false;
	int debugMode = 0;
	int debugCascade = 0;
	float debugHeightScale = 1.0f;

	struct Hooks
	{
		struct BSWaterShader_SetupTechnique
		{
			static bool thunk(RE::BSShader* This, uint32_t Technique);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSWaterShader_RestoreTechnique
		{
			static void thunk(RE::BSShader* This, uint32_t Technique);
			static inline REL::Relocation<decltype(thunk)> func;
		};
	};
};
