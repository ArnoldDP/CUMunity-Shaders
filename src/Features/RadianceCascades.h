#pragma once

#include "Buffer.h"

#include <optional>

/// Hybrid GI built on radiance cascades. A screen-space near layer handles
/// contact light and AO; off-screen and distant light comes from a radiance cache on
/// Skylighting's probe grid outdoors, or from probes tracing a hashed surface cache indoors.
struct RadianceCascades : public Feature
{
	virtual inline std::string GetName() override { return "Radiance Cascades GI"; }
	virtual inline std::string GetShortName() override { return "RadianceCascades"; }
	virtual inline std::string_view GetCategory() const override { return FeatureCategories::kLighting; }
	virtual inline std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return {
			"Indirect lighting and ambient occlusion from radiance cascades.",
			{
				"Screen-space cascades for nearby light and contact shadowing",
				"Per-pixel ray-traced ambient occlusion (CORTAO)",
				"Distant light from Skylighting's probes outdoors",
				"Sparse world-space probes indoors",
			}
		};
	}

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void DrawSettings() override;
	virtual bool HasDebugSection() const override { return true; }
	virtual void DrawDebugSection() override;

	virtual void SetupResources() override;
	virtual void ClearShaderCache() override;

	/** @brief Runs the GI layers for this frame. Called from the deferred pass before Radiance Reflections. */
	void Draw();

	/** @brief Irradiance (rgb) and ambient visibility (a), or nullptr when the feature is off. */
	ID3D11ShaderResourceView* GetOutputSRV() const;

	/** @brief True when this frame's result lights the scene: enabled with Light the Scene on. */
	bool LightsScene() const;

	/** @brief Full-resolution irradiance (rgb) and AO (a) for the deferred composite, or null when not lighting the scene this frame. */
	ID3D11ShaderResourceView* GetCompositeSRV() const;

	/** @brief Full-resolution visibility of the game's ambient for the deferred composite, or null while Traced Ambient is off. */
	ID3D11ShaderResourceView* GetCompositeAmbientSRV() const;

	/// World probe layers lit this frame; a layer that did not run has null views.
	struct ProbeSources
	{
		ID3D11ShaderResourceView* interiorFaces[6] = {};  ///< World cache clipmap faces +X -X +Y -Y +Z -Z, toroidal, rgb radiance times validity.
		ID3D11ShaderResourceView* interiorInfo = nullptr;  ///< Per probe: face reaches, validity and relocation (PackProbeState).
		float interiorStrength = 1.0f;
		ID3D11ShaderResourceView* farLayer = nullptr;  ///< Exterior far layer, six faces stacked along z.
		uint farDims[3] = { 0, 0, 0 };
		float farSky = 0.0f;
		ID3D11ShaderResourceView* cascade1 = nullptr;       ///< Merged cascade 1, for Radiance Reflections' rough lobes.
		ID3D11ShaderResourceView* cascade1Share = nullptr;  ///< Cascade 1's open share per direction, which cascade 0 fills with off-screen light.
	};

	/** @brief The world probes this frame's Draw lit, for features that read them after it (Radiance Reflections). */
	const ProbeSources& GetProbeSources() const { return probeSources; }

	/// Mirrors SharedData::RadianceCascadesSettings.
	struct CommonBufferData
	{
		uint ReplaceAmbient;  ///< 1 while the composite replaces the game's ambient this frame.
		float AmbientKept;    ///< Share of the game's ambient the composite leaves in place.
		uint ProbeFlags;      ///< kForwardProbeInterior / kForwardProbeFar: which world probes ran last frame, for forward passes (ForwardProbes.hlsli).
		float InteriorStrength;  ///< Multiplier on interior-layer light, as the cascades apply it.
		uint FarDims[3];         ///< Far layer cells per axis; its six faces are stacked along z.
		float FarSky;            ///< Sky light already in the far layer (RC's Sky Light setting).
	};

	/// Bit in CommonBufferData::ProbeFlags. Mirrors kForwardProbeInterior in RadianceCascades/ForwardProbes.hlsli.
	static constexpr uint kForwardProbeInterior = 1;
	/// Bit in CommonBufferData::ProbeFlags. Mirrors kForwardProbeFar in RadianceCascades/ForwardProbes.hlsli.
	static constexpr uint kForwardProbeFar = 2;

	/** @brief Settings the deferred composite and forward passes read from the shared feature buffer. */
	CommonBufferData GetCommonBufferData() const;

	/// Resolution of the exterior radiance cache, relative to Skylighting's grid.
	enum ExteriorResolution : int
	{
		kExteriorHalf = 0,
		kExteriorQuarter = 1,
		kExteriorResolutionCount = 2,
	};

	/// Where the ambient occlusion comes from.
	enum AOSource : int
	{
		kAOCascades = 0,  ///< By-product of the cascade trace, half resolution.
		kAOTraced = 1,    ///< CORTAO: circular occluders ray traced per pixel at full resolution.
		kAOSourceCount = 2,
	};

	/// Depth samples per pixel of the traced AO; one shader permutation each.
	enum AOQuality : int
	{
		kAOQualityLow = 0,
		kAOQualityMedium = 1,
		kAOQualityHigh = 2,
		kAOQualityUltra = 3,
		kAOQualityCount = 4,
	};

	struct Settings
	{
		bool Enabled = true;
		int ExteriorResolution = kExteriorHalf;  ///< ExteriorResolution: half or quarter of Skylighting's grid per axis.
		int CascadeCount = 6;                    ///< Screen-space cascades; each reaches four times further than the last.
		float BaseInterval = 4.0f;               ///< Ray length of cascade 0, in half-resolution pixels.
		int StepCount = 2;                       ///< Depth samples per ray interval.
		float Thickness = 1.0f;                  ///< Assumed depth of surfaces seen on screen, game units.
		float Strength = 1.0f;                   ///< Indirect Lighting: multiplier on all gathered light; 1 is one physical bounce.
		int AOCascades = 5;                      ///< Cascades whose occlusion counts toward AO; more gives broader, darker AO.
		float AOPower = 1.0f;
		int AOSource = kAOTraced;            ///< AOSource; falls back to the cascades when the traced AO cannot run.
		int AOQuality = kAOQualityMedium;    ///< AOQuality of the traced AO.
		float AORadius = 150.0f;             ///< Distance past which a surface no longer darkens the AO, game units.
		bool LightScene = true;              ///< Apply this result's light and AO in the deferred composite.
		float Temporal = 0.9f;               ///< Share of last frame kept each frame; averages out the probe jitter.
		bool FarLayer = true;                ///< Outdoor far layer on Skylighting's grid; needs Skylighting.
		float FarBounce = 0.2f;              ///< Albedo assumed for the surfaces the far layer bounces sunlight from.
		bool InteriorLayer = true;           ///< Interior layer: world-space surface cache and probe clipmap.
		float InteriorStrength = 1.0f;       ///< Multiplier on interior-layer light.
		float InteriorBlend = 0.2f;          ///< Share of a probe replaced per update (applied per cycle of eight updates); lower is steadier, higher reacts faster.
		float InteriorScreenReach = 256.0f;  ///< Indoors, distance in game units past which screen rays leave light to the probes; 0 = whole screen.
		float InteriorAmbientBounce = 0.0f;  ///< Share of the game's ambient term that bounces indoors.
		float FarSky = 0.01f;                ///< Sky light in the far layer; leave at 0 while the game's ambient is kept.
		bool FarMeasureAlbedo = true;        ///< Off-screen bounce takes the average albedo on screen; FarBounce is the fallback.
		float TracedAmbient = 1.0f;          ///< Share of the ambient's occlusion taken from the environment traced through the cascades; 0 keeps plain AO.
		bool ReplaceAmbient = true;          ///< The game's flat ambient gives way to the traced light, down to the kept shares below.
		float InteriorAmbient = 0.25f;       ///< Share of the game's ambient left indoors under ReplaceAmbient.
		float ExteriorAmbient = 1.0f;        ///< Share of the game's ambient left outdoors under ReplaceAmbient; FarSky returns the sky through the far layer.
		float MultiBounce = 0.5f;            ///< Share of last frame's indirect light that bounces again.
		float E11AOScale = 0.25f;
		float E11ILScale = 0.25f;
	} settings;
	Settings userSettings;

	struct E11Overlay
	{
		bool active = false;
		bool enabled = false;
		float aoPower = 1.0f;
		float strength = 0.0f;
		bool operator==(const E11Overlay&) const = default;
	};
	E11Overlay appliedE11Overlay;

	bool IsManagedByE11() const;
	E11Overlay GetE11Overlay() const;
	void RefreshE11Overlay();

private:
	static constexpr uint kProbeSpacing0 = 2;  ///< Work pixels between cascade-0 probes.
	static constexpr uint kTile0 = 2;          ///< Cascade 0 traces 2x2 = 4 directions per probe.
	static constexpr int kMaxCascades = 6;
	static constexpr int kAlbedoCells = 256;         ///< Albedo map cells per axis; mirrors Common.hlsli, a power of two.
	static constexpr float kAlbedoCellSize = 64.0f;  ///< Game units per albedo map cell; mirrors Common.hlsli.

	struct alignas(16) PassCB
	{
		float NDCToViewMul[2];
		float NDCToViewAdd[2];
		uint WorkSize[2];
		float RcpWorkSize[2];
		float FullUVScale[2];
		uint CascadeIndex;
		uint CascadeCount;
		uint ProbeSpacing;
		uint TileSize;
		float IntervalStart;
		float IntervalLength;
		uint StepCount;
		float Thickness;
		float Strength;
		uint AOCascades;
		uint ParentProbes[2];
		uint FrameIndex;
		float HistoryWeight;
		float ProbeJitter[2];
		float DirectionOffset;
		float AOPower;
		float RcpTextureSize[2];
		uint FullSize[2];
		uint FarDims[3];
		uint FarEnabled;
		float FarBounce;
		float FarSky;
		float AORadius;
		float AmbientAmount;
		int InteriorBase[3];
		uint InteriorEnabled;
		float InteriorStrength;
		float InteriorBlend;
		uint InteriorReset;
		float AmbientBounce;
		uint EnvFlags;
		float MultiBounce;
		uint DetailAO;
		float DetailAOHistory;
		uint TerrainBound;
		uint MeasureAlbedo;
		float TerrainHeightRange[2];
		float InteriorReach;
		float _padReach[3];
		int AlbedoOrigin[2];
		int AlbedoPrevOrigin[2];
	};
	static_assert(sizeof(PassCB) % 16 == 0, "PassCB must be 16-byte aligned");

	void CompileShaders();
	/// Clamps settings read from disk or the menu into their valid ranges.
	void ValidateSettings();
	void ApplyE11Overlay();
	bool ShadersReady() const { return prepCS && cascadeCS && resolveCS && packCS; }
	/// Whether the albedo map's shaders compiled, so the measured bounce albedo can be kept per world cell.
	bool AlbedoMapReady() const { return albedoSplatCS && albedoMapCS && texAlbedoSplat; }
	/// Builds the radiance mip chain: tent-filtered when the downsample shader compiled, else GenerateMips.
	void BuildRadianceMips();
	/// (Re)creates the far-layer texture for the chosen resolution; no-op when it already matches.
	void SetupFarResources();
	/// Whether the far layer can be built this frame: enabled, outdoors, with Skylighting's probes.
	bool FarLayerActive() const;
	/// Whether Terrain Shadows' heightmap for this worldspace is ready for the far layer: outdoors, Terrain Shadows loaded.
	bool TerrainHeightmapReady() const;
	/// Creates the interior layer's cache buffers, probe records and face textures.
	void SetupInteriorResources();
	/// Whether the interior layer runs this frame: indoors, enabled, shaders compiled.
	bool InteriorLayerActive() const;
	/// Ages, fills and gathers the interior layer; call after the prep pass and before the cascades.
	void DrawInterior(PassCB& cb);
	/// Creates the traced-ambient textures on first use.
	void SetupAmbientResources();
	/// Creates the traced AO's textures and loads its occluder table on first use.
	void SetupAOResources();
	/// Whether the traced AO can run: shaders compiled and its occluder table not known to be missing.
	bool TracedAOAvailable() const;
	/// Runs the traced AO at full resolution and leaves its flags in cb; false when the cascade AO has to stand in.
	bool DrawTracedAO(PassCB& cb);

	/// Mirrors CORTAOPrepassParameters, CORTAOMainPassParameters and CORTAOFilterPassParameters, in that order.
	struct alignas(16) AOCB
	{
		uint PrepassPackedResolution;
		float DepthScale;
		float DepthOffset;
		uint PrepassSeed;
		uint MipCount;
		uint _pad0[3];

		uint PackedResolution;
		uint RandomSeed;
		float NormalBias;
		float Radius;
		float UnprojectParams[4];
		float ProjectionParams[4];
		float MaxApparentCircleRadiusCoefficient;
		float MipBias;
		float InverseMaxSlopeCompensation;
		float BackfaceThreshold;
		float BackfaceBoost;
		uint _pad1[3];

		uint FilterPackedResolution;
		float DepthSensitivity;
		float NormalSensitivity;
		uint _pad2;
	};
	static_assert(sizeof(AOCB) == 128, "AOCB must match the three CORTAO parameter structs");
	static constexpr uint kAOMaxMips = 8;

	eastl::unique_ptr<ConstantBuffer> passCB = nullptr;
	eastl::unique_ptr<Texture2D> texDepthNormal[2] = { nullptr, nullptr };  ///< Half res view z and normal; this frame and last.
	eastl::unique_ptr<Texture2D> texDepthSlope = nullptr;                   ///< Half res slope of 1 / view z across the screen.
	static constexpr uint kRadianceMips = 6;
	eastl::unique_ptr<Texture2D> texRadiance = nullptr;  ///< Half res lit radiance with a mip chain.
	winrt::com_ptr<ID3D11UnorderedAccessView> uavRadianceMips[kRadianceMips];
	winrt::com_ptr<ID3D11ShaderResourceView> srvRadianceMips[kRadianceMips];
	eastl::unique_ptr<Texture2D> texCascade[2] = { nullptr, nullptr };        ///< Ping-pong merged cascades.
	eastl::unique_ptr<Texture2D> texCascadeMoment[2] = { nullptr, nullptr };  ///< Ping-pong direction of the merged light, alongside texCascade.
	eastl::unique_ptr<Texture2D> texCascadeShare[2] = { nullptr, nullptr };
	eastl::unique_ptr<Texture2D> texIrradianceAO[2] = { nullptr, nullptr };  ///< Half res near-layer output; this frame and last.
	eastl::unique_ptr<Texture2D> texHistoryStats[2] = { nullptr, nullptr };  ///< Half res frames accumulated and temporal spread; this frame and last.
	eastl::unique_ptr<Texture2D> texMoment[2] = { nullptr, nullptr };        ///< Half res direction of the near-layer light; this frame and last.
	eastl::unique_ptr<Texture2D> texPacked = nullptr;                        ///< Full res irradiance + AO for the deferred composite.
	eastl::unique_ptr<Texture2D> texCascadeEnv[2] = { nullptr, nullptr };    ///< Ping-pong environment light surviving the trace, alongside texCascade.
	eastl::unique_ptr<Texture2D> texAmbient[2] = { nullptr, nullptr };       ///< Half res share of the environment reaching each pixel; this frame and last.
	eastl::unique_ptr<Texture2D> texPackedAmbient = nullptr;                 ///< Full res ambient visibility for the deferred composite.
	eastl::unique_ptr<ConstantBuffer> aoCB = nullptr;
	eastl::unique_ptr<Texture2D> texAOPacked = nullptr;  ///< Full res linear depth with a coarse normal in its low bits, with mips.
	winrt::com_ptr<ID3D11UnorderedAccessView> uavAOPackedMips[kAOMaxMips];
	eastl::unique_ptr<Texture2D> texAORaw = nullptr;                     ///< Full res traced AO before its spatial filter.
	eastl::unique_ptr<Texture2D> texAOFiltered = nullptr;                ///< Full res traced AO before temporal accumulation.
	eastl::unique_ptr<Texture2D> texAO[2] = { nullptr, nullptr };        ///< Full res traced AO (x) and the view depth it was made at (y); this frame and last.
	winrt::com_ptr<ID3D11ShaderResourceView> aoOccluderTable = nullptr;  ///< Rays blocked by an occluder of a given direction and size.
	winrt::com_ptr<ID3D11ComputeShader> aoPrepassCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> aoMainCS[kAOQualityCount];
	winrt::com_ptr<ID3D11ComputeShader> aoFilterCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> aoTemporalCS = nullptr;
	uint aoMips = 0;
	uint aoHistoryFrame = 0;  ///< Frame the traced AO last ran; its history is usable on the next one only.
	bool aoSetupDone = false;
	bool ambientReady = false;
	bool ambientHasHistory = false;
	int current = 0;  ///< Which of the history pairs is written this frame.
	bool hasHistory = false;
	bool packedReady = false;
	std::optional<bool> gameSAO;  ///< The game's own SSAO switch as first seen; restored while this does not light the scene.
	winrt::com_ptr<ID3D11SamplerState> pointSampler = nullptr;
	winrt::com_ptr<ID3D11SamplerState> linearSampler = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> prepCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> cascadeCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> resolveCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> packCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> downsampleCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> farCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> albedoSplatCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> albedoMapCS = nullptr;
	eastl::unique_ptr<Texture2D> texAlbedoSplat = nullptr;                ///< Per-frame fixed-point albedo sums, five texels per map cell, plus a row for the screen totals.
	eastl::unique_ptr<Texture2D> texAlbedoMap[2] = { nullptr, nullptr };  ///< Ping-pong top-down albedo per world cell, plus a row for the screen-wide average.
	int albedoMapCurrent = 0;                                             ///< Which albedo map holds this frame's result.
	int albedoOrigin[2] = { 0, 0 };                                       ///< World cell of the map's lowest corner when it was last updated.
	bool albedoMapValid = false;                                          ///< Whether the other map holds last frame's cells; false starts it over.
	const void* albedoOwner = nullptr;                                    ///< Worldspace the albedo map was filled in; a change starts it over.
	eastl::unique_ptr<Texture3D> texFar = nullptr;                        ///< Far layer ambient cubes, six faces stacked along z.
	uint farDims[3] = { 0, 0, 0 };
	ProbeSources probeSources;

	// Interior layer; sizes mirror Interior.hlsli.
	static constexpr uint kInteriorCacheLevels = 3;
	static constexpr uint kInteriorCacheSlots = 1u << 15;
	static constexpr uint kInteriorCacheFaces = 6;
	static constexpr uint kInteriorProbeDim = 32;
	static constexpr float kInteriorProbeSpacing = 64.0f;
	eastl::unique_ptr<StructuredBuffer> interiorKeys = nullptr;
	eastl::unique_ptr<StructuredBuffer> interiorAccums = nullptr;
	eastl::unique_ptr<StructuredBuffer> interiorBins = nullptr;
	eastl::unique_ptr<StructuredBuffer> interiorProbes = nullptr;
	eastl::unique_ptr<StructuredBuffer> interiorCycles = nullptr;  ///< per probe: running mean of its current cycle of eight ray rotations
	eastl::unique_ptr<Texture3D> interiorFaces[6];
	eastl::unique_ptr<Texture3D> interiorInfo = nullptr;  ///< per probe: face reaches, validity and offset
	winrt::com_ptr<ID3D11SamplerState> wrapSampler = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> interiorAgeCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> interiorInjectCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> interiorCoarsenCS[2];  ///< cache levels 1 and 2 rebuilt from the level below
	winrt::com_ptr<ID3D11ComputeShader> interiorProbeCS = nullptr;
	winrt::com_ptr<ID3D11ComputeShader> interiorPublishCS = nullptr;
	const void* interiorOwner = nullptr;  ///< Interior cell (or no-sky worldspace) the caches were filled in; a change resets them.
	bool interiorNeedsReset = true;
	uint outputSize[2] = { 0, 0 };
	uint cascadeTexSize[2] = { 0, 0 };
};
