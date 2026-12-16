#pragma once

#include "Buffer.h"
#include "PhysicalWater/ShallowWater.h"
#include "PhysicalWater/ShoreWaves.h"
#include "PhysicalWater/WaterMirror.h"
#include "PhysicalWater/WaterOptics.h"
#include "PhysicalWater/Waterfalls.h"

/**
 * @brief Simulates wind-driven waves with an FFT ocean and shades water with a physical model.
 *
 * Every frame the feature evolves an empirical directional wave spectrum (JONSWAP with TMA
 * depth attenuation and Donelan-Banner spreading), inverse-transforms it into three periodic
 * cascades of surface slopes, displacements and foam, and binds the slopes to water draws.
 * The weather's wind sets the sea state. A smaller water body carries less of it: its preset's
 * fetch, how far the wind blows over it, limits how large its waves grow, so a lake keeps its
 * chop but loses the sea's swell. Water types without a preset scale the waves by their vanilla
 * noise amplitude instead. Flowmapped rivers carry the waves downstream with their current.
 * Water Ice Cover freezes carries no waves (PhysicalWater/IceCalm.hlsli).
 *
 * While loaded it also replaces the water pixel shader (PhysicalWater/WaterSurface.hlsli),
 * which reads the vanilla water flags at runtime, so water compiles one pixel shader per
 * technique instead of one per flag combination.
 *
 * Near the camera the water surface is tessellated and displaced by the simulated waves
 * (PhysicalWater/Tessellation.hlsl). Gameplay, the planar reflection and the underwater test
 * keep the flat water plane.
 *
 * Within about 25 m of the camera a shallow-water simulation (PhysicalWater/ShallowWater.h)
 * carries the waves with its own current, which flows around rocks and bodies, tilts the
 * surface where water piles against them, and breaks into whitewater where it runs fast. It
 * takes over the game's rapids meshes there: the river breaks over boulders beneath them, and
 * their foam fades out where the simulated water covers it (PhysicalWater/Rapids.h).
 *
 * The water column's colour and clarity, and the fetch, come from a preset per water type
 * (PhysicalWater/WaterOptics.h, PhysicalWater/WaterTypes.h), uploaded for each water draw. A
 * draw's water type is its loaded water's, or for Unified Water's distant tiles the one each
 * tile was built for, so near and distant water of one type shade alike.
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
	/** @brief Exponent on the calmness of a water type without a preset, per cascade: calm water loses long waves first. */
	static constexpr std::array<float, kCascades> kCalmnessExponents = { 2.0f, 1.0f, 0.5f };
	/** @brief Pixel shader slots the water draws read; free in Water.hlsl. */
	static constexpr uint32_t kSlopeSlot = 112;
	static constexpr uint32_t kDisplacementSlot = 113;
	static constexpr uint32_t kConstantBufferSlot = 7;
	/** @brief Pixel shader slot of the current draw's water body (WaterBodyCB); free in Water.hlsl. */
	static constexpr uint32_t kWaterBodySlot = 8;
	/** @brief Pixel shader slots of the flow simulation's current and slope, and its whitewater and weight; free in Water.hlsl. */
	static constexpr uint32_t kShallowSurfaceSlot = 117;
	static constexpr uint32_t kShallowCoverSlot = 118;
	/** @brief Pixel shader slot of the shore waves' travel times (ShoreWaves::GetFieldSRV); free in Water.hlsl. */
	static constexpr uint32_t kShoreFieldSlot = 119;
	/** @brief Domain shader slot of the shore waves' travel times. */
	static constexpr uint32_t kDomainShoreFieldSlot = 3;
	/** @brief Domain shader slot of the feature data, whose frozen lakes PhysicalWater/IceCalm.hlsli reads. Mirrors FeatureData in Common/SharedData.hlsli. */
	static constexpr uint32_t kDomainFeatureDataSlot = 6;
	/** @brief Domain shader slot of Snow Cover's snow map, whose snow line freezes the lakes. Mirrors IceCover::FarSnowMap. */
	static constexpr uint32_t kDomainSnowMapSlot = 44;
	/** @brief Waves after which a water body's shore clock starts over. Mirrors ShoreWaves::kWaveIndexPeriod. */
	static constexpr double kShorePhaseLoop = 4096.0;
	/**
	 * @brief Pixel shader slot of the flow simulation's cover for the Lighting and Effect shaders, which fade the rapids
	 * meshes it takes over. Every pixel slot is taken, so it shares Landscape Seams' Normal0 (LandscapeSeams::FirstPSTexture
	 * + 3), which only landscape draws read: SetupGeometry binds the cover right before each rapids draw, and Landscape
	 * Seams binds its textures right before each landscape draw.
	 */
	static constexpr uint32_t kMeshCoverSlot = 107;
	/**
	 * @brief Largest share of a cascade's waves a water body may carry beyond the simulated sea's. A short fetch puts
	 * more energy in the shortest waves than a long one, so a lake's ripples are rougher than the sea's.
	 */
	static constexpr float kMaxSlopeScale = 2.0f;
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
	virtual inline bool HasShaderDefine(RE::BSShader::Type type) override
	{
		// Lighting and Effect fade the rapids meshes the flow simulation takes over (PhysicalWater/MeshCover.hlsli)
		return type == RE::BSShader::Type::Water || type == RE::BSShader::Type::Lighting || type == RE::BSShader::Type::Effect;
	}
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
		/** @brief Sunlight focused onto the bed by the waves. */
		bool Caustics = true;
		/** @brief Shadows falling through the water along the view, not only onto the bed. */
		bool LightShafts = true;
		bool Displacement = true;
		float TrianglePixels = 12.0f;
		float DisplacementDistance = 300.0f;
		float ShoreDepth = 2.0f;
		float ShoreFoam = 1.0f;
		/** @brief Waves turn toward the shore, grow and break over the terrain near the camera. */
		bool ShoreWaves = true;
		/** @brief Scale on everything the water holds besides the water itself, in every preset. */
		float Turbidity = 1.0f;
		/** @brief Tint of all the water, sRGB: a dye that deep water and the view through it take on; white adds none. */
		std::array<float, 3> WaterTint{ 1.0f, 1.0f, 1.0f };
		/** @brief Current of a river at full flow strength, m/s; the flowmap gives only its direction and strength. */
		float RiverSpeed = 1.5f;
		/** @brief Simulates the water's flow around the camera. */
		bool ShallowWater = true;
		/** @brief Scale on the whitewater the simulated flow breaks into. */
		float Whitewater = 1.0f;
		/** @brief Hands the rapids meshes near the camera to the flow simulation. */
		bool SimulateRapids = true;
		/** @brief Draws falling water along the game's waterfall meshes instead of their own look. */
		bool DrawWaterfalls = true;
		/** @brief Presets the user picked, by PhysicalWaterTypes::GetKey; water types not listed use their automatic preset. */
		std::map<std::string, int> WaterTypePresets;
		/** @brief Face size of the game's reflection cubemap, and so of the mirror, texels; read once, when the game creates it at startup. */
		uint32_t ReflectionCubeSize = 256;
		/** @brief Reflects what lies off screen from a render at the camera mirrored through the water (WaterMirror). */
		bool MirrorReflections = true;
		/** @brief WaterMirror::Mode: the planar view, or a cubemap. */
		int MirrorType = 0;
		/** @brief The planar mirror's resolution: 0 the screen's, 1 half, 2 a quarter, on each side. */
		int MirrorResolution = 1;
		/** @brief Most mirror faces rendered a frame. */
		int MirrorFacesPerFrame = 2;
	} settings;

	/** @brief The water's mirror reflection while this feature is loaded and its mirror enabled, else nullptr. */
	WaterMirror* GetMirror() { return loaded && settings.MirrorReflections ? &mirror : nullptr; }

	/** @brief Face sizes ReflectionCubeSize may take. */
	static constexpr std::array<uint32_t, 3> kReflectionCubeSizes{ 256, 512, 1024 };
	/** @brief Face size the game's reflection cubemap is created with (Hooks.cpp): the setting's while this feature is loaded, else 256. */
	uint32_t GetReflectionCubeSize() const { return loaded ? settings.ReflectionCubeSize : kReflectionCubeSizes[0]; }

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
		uint Active;
		float CrestScattering;
		float ShoreFoam;
		float4 ShallowWindow;  // ShallowWater::GetWindow
		float FlowClock;
		float ShallowLevelBase;
		float RiverSpeed;         // game units per second
		uint32_t LightFlags;      // LightFlags
		float4 ShoreWindow;       // ShoreWaves::GetWindow
		uint32_t ReflectionView;  // ReflectionView
		float Pad[3];
	};
	static_assert(sizeof(WaterCB) == 128);

	/** @brief How the sunlight inside the water is drawn; mirrors kLightCaustics and kLightShafts in PhysicalWater/PhysicalWater.hlsli. */
	enum LightFlags : uint32_t
	{
		kLightCaustics = 1u << 0,
		kLightShafts = 1u << 1,
	};

	/** @brief Mirrors PhysicalWaterSettings in Common/SharedData.hlsli, for the Lighting and Effect shaders. */
	struct alignas(16) CommonBufferData
	{
		float4 ShallowWindow;  // ShallowWater::GetWindow, w = 0 while no rapids mesh is taken over
		float ShallowLevelBase;
		float FlowClock;  // seconds, looping after kLoopPeriod
		float Pad0[2];
	};
	static_assert(sizeof(CommonBufferData) == 32);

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
		float4 WaveHeight;  // xyz = the draw's WaveScales::height
		float4 Shore;       // the draw's WaterBodyCB::Shore, with w = its phase last frame
	};
	static_assert(sizeof(DrawCB) == 32);

	/** @brief Mirrors PhysicalWaterBodyCB in PhysicalWater/PhysicalWater.hlsli. */
	struct alignas(16) WaterBodyCB
	{
		float4 DeepAlbedo;  // w = 1 when the draw uses an optics preset, 0 to keep the water type's colours
		float4 Beam;
		float4 Diffuse;
		float4 WaveSlope;         // xyz = WaveScales::slope, w = WaveScales::ripples
		float4 WaveHeight;        // xyz = WaveScales::height
		float4 WaterTint;         // xyz = PhysicalWater::waterTint, for the water type's colours; a preset's optics carry it already
		float4 Shore;             // x = waves come ashore, looping after kShorePhaseLoop; y = seconds between them; z = the body's significant wave height, metres
		float4 Mirror;            // x = 1 when the draw reads the mirror (WaterMirror); y = the cube's current faces, a bit mask; z = its mip offset; w = 1 when planar
		float4 MirrorOrigin;      // xyz = the draw's camera origin less the planar view's, game units; w = share of the target's rows the view filled
		float4x4 MirrorViewProj;  // the planar view's view-projection, from its camera origin, row-major
	};
	static_assert(sizeof(WaterBodyCB) == 208);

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

	/** @brief The flow simulation's window, for the Lighting and Effect shaders to fade the rapids meshes it takes over, and the clock waterfalls run on. */
	CommonBufferData GetCommonBufferData() const;
	/**
	 * @brief Flags a Lighting or Effect draw that is a foam or water shape of a rapids mesh the flow simulation takes over,
	 * so its shader fades it where the simulation covers the water (State::ExtraShaderDescriptors::ShallowWaterMesh, with
	 * the cover bound at kMeshCoverSlot), and a Lighting draw of a waterfall shape, whose water the shader draws itself (State::ExtraShaderDescriptors::Waterfall,
	 * with the falls' lip in PermutationCB::WaterfallData).
	 * @param a_pass The draw
	 * @param a_effectShader The draw uses the Effect shader rather than the Lighting shader
	 */
	void SetupGeometry(RE::BSRenderPass* a_pass, bool a_effectShader);

	/**
	 * @brief Routes the current water draw through the displacement stages.
	 *
	 * Called from State::Draw, after the engine has flushed its state for the draw. Leaves the
	 * draw flat when its topology or bound shaders cannot take the tessellation stages.
	 */
	void ApplyDrawState();

private:
	/** @brief A water type's preset inland ([0]) and at sea level ([1]). */
	using PresetPair = std::array<PhysicalWaterOptics::Preset, 2>;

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
	/** @brief Records the water type of each loaded cell and of each loaded water's shader property, and the sea level, for this frame's draws. */
	void UpdateWaterTypes();
	/** @brief A water type's presets, cached for the frame; lists the type in the menu the first time it is seen. */
	const PresetPair& PresetsOf(RE::TESWaterForm* a_form);
	/** @brief The presets of the water type a draw shows: its loaded cell's, a loaded water's, a Unified Water tile's, else the distant water's. */
	const PresetPair& GetDrawPresets(const RE::BSRenderPass* a_pass);
	/** @brief Recomputes the presets' optics when the turbidity has changed. */
	void UpdateOptics();
	/** @brief The preset a water type uses inland and at sea level: the user's choice, else its automatic ones. */
	PresetPair GetPresets(const RE::TESWaterForm* a_form) const;
	/** @brief Uploads the optics and waves of the water body a draw shows, from its water type's preset. */
	void SetDrawWaterBody(const RE::BSRenderPass* a_pass);
	void DrawWaterTypeSettings();
	/** @brief Settings of the water's reflections: the mirror and the size of the cubemaps it is rendered into. */
	void DrawReflectionSettings();
	void UpdateTessellationData(uint32_t a_previousValid);
	void CompileShaders();
	/** @brief True when every compute pass compiled, so the simulation can run. */
	bool ShadersReady() const;
	SimulationCB BuildSimulationData(float deltaTime) const;
	void UpdateSpectrum(const SimulationCB& data);
	void RunSimulation();
	void RenderDebugView();
	/** @brief Debug controls for the game's reflection cubemap: what it holds, how often and how large it renders, and its cost. */
	void DrawReflectionDebug();
	/** @brief Size of the waves in each cascade's band of the spectrum. */
	struct CascadeWaves
	{
		/** Significant wave height, 4 standard deviations of the surface, metres. */
		std::array<float, kCascades> height{};
		/** Root mean square slope. */
		std::array<float, kCascades> slope{};
		/** Slope variance, summed over both axes, of the wind's ripples shorter than the finest cascade resolves. */
		float ripples = 0.0f;
	};
	/** @brief A water body's waves in each cascade, relative to the simulated sea's, and its ripples. */
	struct WaveScales
	{
		/** Scale on the slopes, which the shading reads. */
		std::array<float, kCascades> slope{};
		/** Scale on the displacement, height and foam; at most 1, so the displacement stays within its culling bound. */
		std::array<float, kCascades> height{};
		/** Slope variance of the body's ripples shorter than the finest cascade (CascadeWaves::ripples); not relative. */
		float ripples = 0.0f;
	};
	/** @brief Measures each cascade's waves. Mirrors SpectrumCS. The bands carry independent waves, so their variances add. */
	static CascadeWaves MeasureCascades(const SimulationCB& data);
	/** @brief Significant wave height of the whole spectrum, metres. */
	static float SignificantWaveHeight(const std::array<float, kCascades>& a_cascadeHeights);
	/** @brief Recomputes the wave sizes when the spectrum inputs of lastData have changed. */
	void UpdateWaveHeights();
	/**
	 * @brief The waves of a preset's water body: the sea's spectrum at the preset's fetch, against the simulated one.
	 * Computed on first use after the spectrum inputs change.
	 */
	const WaveScales& PresetWaves(PhysicalWaterOptics::Preset a_preset);
	/**
	 * @brief The waves of a water type without a preset, from its calmness: its noise amplitude relative to the open sea's.
	 * @param a_seaRipples The simulated sea's CascadeWaves::ripples
	 */
	static WaveScales CalmnessWaves(float a_calmness, float a_seaRipples);
	/** @brief Significant wave height of a water body with these waves, metres. */
	float BodyWaveHeight(const WaveScales& a_waves) const;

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
	eastl::unique_ptr<ConstantBuffer> waterBodyCB;

	winrt::com_ptr<ID3D11ComputeShader> spectrumCS;
	winrt::com_ptr<ID3D11ComputeShader> rowsCS;
	winrt::com_ptr<ID3D11ComputeShader> columnsCS;
	winrt::com_ptr<ID3D11ComputeShader> debugCS;
	std::array<winrt::com_ptr<ID3D11HullShader>, static_cast<size_t>(TessellationVariant::Count)> hullShaders;
	std::array<winrt::com_ptr<ID3D11DomainShader>, static_cast<size_t>(TessellationVariant::Count)> domainShaders;
	winrt::com_ptr<ID3D11SamplerState> displacementSampler;
	/** @brief Trilinear, clamped: the mirror is read with it, whatever filter the game gives the cubemap's sampler. */
	winrt::com_ptr<ID3D11SamplerState> mirrorSampler;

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
	ID3D11Buffer* savedWaterBodyBuffer = nullptr;
	ID3D11ShaderResourceView* savedShallowSurface = nullptr;
	ID3D11ShaderResourceView* savedShallowCover = nullptr;
	ID3D11ShaderResourceView* savedShoreField = nullptr;
	bool waterResourcesBound = false;

	ShallowWater shallowWater;
	ShoreWaves shoreWaves;
	WaterMirror mirror;
	/** @brief Seconds between the open sea's waves, which the shore waves' travel times are measured with; follows the sea slowly. */
	float shorePeriod = 0.0f;

	/** @brief A water body's waves coming ashore: how many have, and how often they come. */
	struct ShoreClock
	{
		double phase = 0.0;
		/** @brief simulationTime the phase was advanced to. */
		double time = 0.0;
		/** @brief The phase a frame earlier, unwrapped, for motion vectors. */
		double previousPhase = 0.0;
		float period = 0.0f;
		uint32_t frame = UINT32_MAX;
	};
	/** @brief Each water body's shore clock, by ShoreClockKey. */
	std::unordered_map<uint64_t, ShoreClock> shoreClocks;
	/** @brief The current draw's WaterBodyCB::Shore, with w = its phase last frame, from SetDrawWaterBody for BeginWaterDraw. */
	float4 drawShore{};
	/**
	 * @brief Advances a water body's shore clock to this frame and returns its WaterBodyCB::Shore, with w = its phase last frame.
	 * @param a_key The body: its preset, or its water type's wave amplitude
	 * @param a_waveHeight The body's significant wave height, metres
	 */
	float4 AdvanceShoreClock(uint64_t a_key, float a_waveHeight);
	Waterfalls waterfalls;

	/** @brief Each preset's optics at opticsTurbidity. */
	std::array<PhysicalWaterOptics::Coefficients, PhysicalWaterOptics::kPresetCount> presetOptics{};
	float opticsTurbidity = -1.0f;
	/** @brief Settings::WaterTint, linear. */
	std::array<float, 3> waterTint{ 1.0f, 1.0f, 1.0f };
	/** @brief What waterBodyCB holds, so draws of the same water body skip the upload. */
	std::optional<WaterBodyCB> uploadedWaterBody;
	/** @brief Each preset's waves for the spectrum inputs in waveHeightData, valid where presetWavesValid is set. */
	std::array<WaveScales, PhysicalWaterOptics::kPresetCount> presetWaves{};
	std::array<bool, PhysicalWaterOptics::kPresetCount> presetWavesValid{};
	/** @brief The simulated sea's own waves, for the presets whose fetch reaches as far as the sea's; ripples from cascadeWaves. */
	WaveScales seaWaves = { { 1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }, 0.0f };
	/** @brief The current draw's waves, from SetDrawWaterBody for BeginWaterDraw. */
	WaveScales drawWaves{};
	/** @brief Presets of each water type seen this frame. */
	std::unordered_map<const RE::TESWaterForm*, PresetPair> formPresets;
	/** @brief Presets of each loaded water's shader property, rebuilt every frame. */
	std::unordered_map<const RE::BSShaderProperty*, PresetPair> drawPresets;
	/** @brief Where a water draw's water type came from. */
	enum class WaterSource : uint8_t
	{
		Cell,     // the loaded cell it lies in, at that cell's water level
		Loaded,   // the loaded water object whose mesh it is
		Tile,     // the Unified Water tile it is
		Distant,  // none of those: the worldspace's LOD water
		Count
	};
	static constexpr size_t kWaterSourceCount = static_cast<size_t>(WaterSource::Count);
	/** @brief The presets of a water draw, and where its water type came from. */
	struct DrawWater
	{
		PresetPair presets{};
		WaterSource source = WaterSource::Distant;
	};
	/** @brief Water draws seen this frame, by geometry. */
	std::unordered_map<const RE::NiAVObject*, DrawWater> drawWater;
	/** @brief A loaded exterior cell's water: its grid position, level and water type's presets. */
	struct CellWater
	{
		int32_t x = 0;
		int32_t y = 0;
		float level = 0.0f;
		PresetPair presets{};
	};
	/** @brief The loaded cells that have water, rebuilt every frame. */
	std::vector<CellWater> cellWater;
	/** @brief Presets of draws whose water type is unknown, such as vanilla LOD water: those of the worldspace's LOD water. */
	PresetPair distantPresets{};
	/** @brief Water types in the order first found this frame (loaded water, the worldspace's LOD water, then Unified Water tiles), for the menu. */
	std::vector<RE::TESWaterForm*> nearbyWaterTypes;
	/** @brief The worldspace's sea level, game units; only meaningful while hasSeaLevel. */
	float seaLevel = 0.0f;
	bool hasSeaLevel = false;

	/** @brief Tessellation stages of the technique being drawn. */
	TessellationVariant techniqueVariant = TessellationVariant::None;
	/** @brief A water draw is between SetupGeometry and RestoreGeometry and may be displaced. */
	bool drawActive = false;
	/** @brief The current draw has the tessellation stages bound. */
	bool stagesBound = false;
	/** @brief The current draw lies on the mirror's plane, so it reads the mirror (WaterMirror::Covers). */
	bool mirrorDraw = false;
	/** @brief The mirror is bound in the draw's mirrorSlot, in place of savedMirrorSlot, and its sampler in place of
	 * savedMirrorSampler. */
	bool mirrorBound = false;
	uint32_t mirrorSlot = 0;
	winrt::com_ptr<ID3D11ShaderResourceView> savedMirrorSlot;
	winrt::com_ptr<ID3D11SamplerState> savedMirrorSampler;
	/** @brief Pixel shader slots the mirror takes. Mirror Water.hlsl: the planar mirror is read as ReflectionTex, which the
	 * game's water no longer uses, and the cube mirror as CubeMapTex, in place of the game's reflection cubemap; either is
	 * read with ReflectionSampler, which the game's water no longer uses either. */
	static constexpr uint32_t kReflectionTexSlot = 0;
	static constexpr uint32_t kCubeMapSlot = 3;
	static constexpr uint32_t kMirrorSamplerSlot = 0;
	/** @brief Puts the mirror settings into the mirror. */
	void ApplyMirrorSettings();
	winrt::com_ptr<ID3D11RasterizerState> savedRasterizer;
	winrt::com_ptr<ID3D11RasterizerState> wireframeRasterizer;

	struct DrawStats
	{
		uint32_t displaced = 0;
		uint32_t rejected = 0;
		/** @brief Water draws by where their water type came from. */
		std::array<uint32_t, kWaterSourceCount> sources{};
		/** @brief Water draws per preset they were shaded with. */
		std::array<uint32_t, PhysicalWaterOptics::kPresetCount> presets{};
	};
	DrawStats drawStats;
	DrawStats lastDrawStats;

	/** @brief Each cascade's waves for the spectrum inputs in waveHeightData; the water shader scales its crests and shore breaking by their heights. */
	CascadeWaves cascadeWaves{};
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
	/** @brief Debug: where the water's reflections come from. Mirrors kReflectionView* in PhysicalWater/PhysicalWater.hlsli. */
	enum class ReflectionView : uint32_t
	{
		Normal,
		GameCube,             // the game's reflection cubemap alone
		GameCubeUnderScreen,  // the game's reflection cubemap, with screen-space and traced reflections over it
	};
	int reflectionView = static_cast<int>(ReflectionView::Normal);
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
