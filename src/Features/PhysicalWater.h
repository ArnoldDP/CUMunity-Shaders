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
 *
 * Near the camera the water surface is tessellated and displaced by the simulated waves
 * (PhysicalWater/Tessellation.hlsl). Gameplay, the planar reflection and the underwater test
 * keep the flat water plane.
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
	static constexpr uint32_t kDisplacementSlot = 113;
	static constexpr uint32_t kConstantBufferSlot = 7;
	/** @brief The water vertex shader's PerGeometry slot (World, PreviousWorld, WorldViewProj), which the domain stage shares. */
	static constexpr uint32_t kPerGeometrySlot = 2;
	/** @brief Bits of a water shader descriptor holding the technique; light-pass techniques 1 to 7 are the light count. */
	static constexpr uint32_t kWaterTechniqueShift = 11;
	static constexpr uint32_t kWaterTechniqueMask = 0xFu << kWaterTechniqueShift;
	/** @brief Water techniques: 0 to 7 are the surface with that many lights. */
	static constexpr uint32_t kUnderwaterTechnique = 8;
	static constexpr uint32_t kStencilTechnique = 10;
	/** @brief Finest vertex spacing of the displaced surface, game units: a one-cell water tile at the 64x tessellation limit. */
	static constexpr float kMinVertexSpacing = 4096.0f / 64.0f;
	/** @brief Displacement fades out over the last quarter of its distance. */
	static constexpr float kFadeStartFraction = 0.75f;
	/** @brief Largest displacement relative to the significant wave height, for culling tessellated patches. */
	static constexpr float kDisplacementBound = 2.5f;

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
		bool Displacement = true;
		float TrianglePixels = 12.0f;
		float DisplacementDistance = 300.0f;
		float ShoreDepth = 2.0f;
		float ShoreFoam = 1.0f;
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
		float ShoreFoam;
		float Pad0[3];
	};
	static_assert(sizeof(WaterCB) == 80);

	/** @brief Mirrors TessellationCB in PhysicalWater/Tessellation.hlsl. */
	struct alignas(16) TessellationCB
	{
		float TrianglePixels;
		float MinSpacing;
		float RenderHeight;
		float FadeStart;
		float FadeEnd;
		float ShoreDepth;
		float MaxHorizontal;
		float MaxVertical;
		uint PreviousValid;
		float Pad0[3];
	};
	static_assert(sizeof(TessellationCB) == 48);

	/** @brief Mirrors DrawCB in PhysicalWater/Tessellation.hlsl. */
	struct alignas(16) DrawCB
	{
		float Calmness;
		float Pad0[3];
	};
	static_assert(sizeof(DrawCB) == 16);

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
	/** @brief Installs the BSWaterShader technique and geometry hooks that bind the surface to water draws. */
	virtual void PostPostLoad() override;

	/** @brief Binds the slopes and constants for a water draw, saving what the slots held. */
	void BindWaterResources();
	/** @brief Puts back the slots BindWaterResources replaced. */
	void RestoreWaterResources();

	/**
	 * @brief Routes the current water draw through the displacement stages.
	 *
	 * Called from State::Draw, after the engine has flushed its state for the draw. Leaves the
	 * draw flat when its topology or bound shaders cannot take the tessellation stages.
	 */
	void ApplyDrawState();

private:
	enum class TessellationVariant : uint8_t
	{
		Surface,
		Stencil,
		Count,
		None = Count
	};

	/** @brief The tessellation stages a water technique's draws go through, from its pixel descriptor. */
	static TessellationVariant GetTessellationVariant(uint32_t a_pixelDescriptor);
	/** @brief True when the displacement stages compiled and the simulation has run. */
	bool DisplacementReady() const;
	/** @brief True when the bound vertex and pixel shaders are the replacements whose signatures match the tessellation stages. */
	bool IsDrawShaderValid() const;
	void BeginWaterDraw(const RE::BSRenderPass* a_pass);
	void EndWaterDraw();
	void UpdateTessellationData(uint32_t a_previousValid);
	void CompileShaders();
	/** @brief True when every compute pass compiled, so the simulation can run. */
	bool ShadersReady() const;
	SimulationCB BuildSimulationData(float deltaTime) const;
	void UpdateSpectrum(const SimulationCB& data);
	void RunSimulation();
	void RenderDebugView();
	/**
	 * @brief Significant wave height (4 standard deviations of the surface) of each cascade's band of the spectrum,
	 * metres. Mirrors SpectrumCS. The bands carry independent waves, so their variances add.
	 */
	static std::array<float, kCascades> CascadeWaveHeights(const SimulationCB& data);
	/** @brief Significant wave height of the whole spectrum, metres. */
	static float SignificantWaveHeight(const std::array<float, kCascades>& a_cascadeHeights);
	/** @brief Recomputes the wave heights when the spectrum inputs of lastData have changed. */
	void UpdateWaveHeights();

	eastl::unique_ptr<Texture2D> texSpectrum;
	eastl::unique_ptr<Texture2D> texRowsAB;
	eastl::unique_ptr<Texture2D> texRowsCD;
	eastl::unique_ptr<Texture2D> texDisplacement;
	/** @brief The previous frame's displacement, for the stencil pass's motion vectors. */
	eastl::unique_ptr<Texture2D> texDisplacementPrevious;
	eastl::unique_ptr<Texture2D> texSlope;
	eastl::unique_ptr<Texture2D> texFoam;
	eastl::unique_ptr<Texture2D> texDebug;
	eastl::unique_ptr<ConstantBuffer> simulationCB;
	eastl::unique_ptr<ConstantBuffer> waterCB;
	eastl::unique_ptr<ConstantBuffer> tessellationCB;
	eastl::unique_ptr<ConstantBuffer> drawCB;

	winrt::com_ptr<ID3D11ComputeShader> spectrumCS;
	winrt::com_ptr<ID3D11ComputeShader> rowsCS;
	winrt::com_ptr<ID3D11ComputeShader> columnsCS;
	winrt::com_ptr<ID3D11ComputeShader> debugCS;
	std::array<winrt::com_ptr<ID3D11HullShader>, static_cast<size_t>(TessellationVariant::Count)> hullShaders;
	std::array<winrt::com_ptr<ID3D11DomainShader>, static_cast<size_t>(TessellationVariant::Count)> domainShaders;
	winrt::com_ptr<ID3D11SamplerState> displacementSampler;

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
	/** @brief Displacement is on for this frame's water draws. */
	bool displacementActive = false;

	ID3D11ShaderResourceView* savedSlope = nullptr;
	ID3D11ShaderResourceView* savedDisplacement = nullptr;
	ID3D11Buffer* savedConstantBuffer = nullptr;
	bool waterResourcesBound = false;

	/** @brief Tessellation stages of the technique being drawn. */
	TessellationVariant techniqueVariant = TessellationVariant::None;
	/** @brief A water draw is between SetupGeometry and RestoreGeometry and may be displaced. */
	bool drawActive = false;
	/** @brief The current draw has the tessellation stages bound. */
	bool stagesBound = false;
	winrt::com_ptr<ID3D11RasterizerState> savedRasterizer;
	winrt::com_ptr<ID3D11RasterizerState> wireframeRasterizer;

	struct DrawStats
	{
		uint32_t displaced = 0;
		uint32_t rejected = 0;
	};
	DrawStats drawStats;
	DrawStats lastDrawStats;

	/** @brief Significant wave height of each cascade for the spectrum inputs in waveHeightData, metres; the water shader scales its crests and shore breaking by them. */
	std::array<float, kCascades> cascadeWaveHeights{};
	/** @brief Significant wave height of the spectrum inputs in waveHeightData, metres; bounds the displacement. */
	float significantWaveHeight = 0.0f;
	SimulationCB waveHeightData{};
	bool waveHeightValid = false;

	bool showWireframe = false;
	/** @brief Debug: which passes displacement reaches, so the surface's shading and the stencil pass's motion vectors can be told apart. */
	enum class DisplacedPasses : int
	{
		Both,
		SurfaceOnly,
		StencilOnly
	};
	int displacedPasses = static_cast<int>(DisplacedPasses::Both);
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

		struct BSWaterShader_SetupGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};

		struct BSWaterShader_RestoreGeometry
		{
			static void thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags);
			static inline REL::Relocation<decltype(thunk)> func;
		};
	};
};
