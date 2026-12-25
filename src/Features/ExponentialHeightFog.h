#pragma once

#include "Buffer.h"

struct ExponentialHeightFog : Feature
{
private:
	static constexpr std::string_view MOD_ID = "180146";

public:
	virtual inline std::string GetName() override { return "Exponential Height Fog"; }
	virtual std::string GetDisplayName() override { return T("feature.exponential_height_fog.name", "Exponential Height Fog"); }
	virtual inline std::string GetShortName() override { return "ExponentialHeightFog"; }
	virtual inline std::string GetFeatureModLink() override { return MakeNexusModURL(MOD_ID); }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kSkyAndWeather; }

	virtual inline std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override
	{
		return { T("feature.exponential_height_fog.description", "Exponential Height Fog adds a realistic fog effect that increases in density with height, enhancing atmospheric depth and immersion in the game environment."),
			{ T("feature.exponential_height_fog.key_feature_1", "Added exponential height fog effect"),
				T("feature.exponential_height_fog.key_feature_2", "Adapted to vanilla fog settings"),
				T("feature.exponential_height_fog.key_feature_3", "Creates atmospheric depth") } };
	};

	virtual inline std::string_view GetShaderDefineName() override { return "EXP_HEIGHT_FOG"; }
	bool HasShaderDefine(RE::BSShader::Type) override { return true; };

	/** @brief Draws the ImGui settings UI for fog parameters and volumetric fog options. */
	virtual void DrawSettings() override;
	/** @brief Creates samplers and the volumetric fog constant buffer. */
	virtual void SetupResources() override;
	/** @brief Releases all cached volumetric fog compute shaders so they can be recompiled. */
	virtual void ClearShaderCache() override;
	/**
	 * @brief Runs the volumetric fog pipeline: material setup, conservative depth,
	 * light scattering, and front-to-back integration.
	 */
	virtual void Prepass() override;

	virtual void RestoreDefaultSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void MigrateLegacySettings(json& o_json) override;

	struct alignas(16) Settings
	{
		uint enabled = 0;
		uint useDynamicCubemaps = 1;
		float startDistance = 0.0f;
		float fogHeight = 0.0f;
		float fogHeightFalloff = 0.2f;
		float fogDensity = 0.005f;
		float fogHeight2 = 0.0f;
		float fogHeightFalloff2 = 0.2f;
		float fogDensity2 = 0.0f;
		float directionalInscatteringMultiplier = 1.0f;
		float directionalInscatteringAnisotropy = 0.2f;
		uint useSkyIBL = 1;
		float4 inscatteringTint = { 1.0f, 1.0f, 1.0f, 1.0f };
		float cubemapMipLevel = 8.0f;
		float sunlightAttenuationAmount = 1.0f;
		uint respectVanillaFogFade = 1;
		uint disableVanillaFog = 1;
		float4 fogInscatteringColor = { 0.0f, 0.0f, 0.0f, 1.0f };
		float originalFogColorAmount = 0.0f;
		uint volumetricFogEnabled = 0;
		float volumetricFogStartDistance = 0.0f;
		float volumetricFogNearFadeInDistance = 1000.0f;
		float4 volumetricFogAlbedo = { 1.0f, 1.0f, 1.0f, 1.0f };
		float4 volumetricFogEmissive = { 0.0f, 0.0f, 0.0f, 0.0f };
		float volumetricDirectionalScatteringIntensity = 1.0f;
		float volumetricSkyLightingIntensity = 1.0f;
		float volumetricFogScatteringDistribution = 0.2f;
		float volumetricFogExtinctionScale = 1.0f;
		float volumetricLocalLightScatteringIntensity = 1.0f;
		float volumetricFogNoiseScale = 0.0f;  // noise frequency per unit; 0 = disabled
		float volumetricFogNoiseThreshold = 0.5f;
		float valleyMistDensity = 0.0f;  // runtime, from ValleyMistSettings
		float3 volumetricFogNoiseVelocity = { 0.0f, 0.0f, 0.0f };
		float valleyMistThickness = 0.0f;
		uint useVanillaFogSettings = 0;
		float vanillaFogMaxOpacity = 1.0f;
		float vanillaFogDensity = 0.0f;
		float vanillaFogNear = 0.0f;
		float vanillaFogFar = 40960.0f;
		float vanillaFogPower = 1.0f;
		float vanillaFogStrength = 1.25f;
		float valleyMistDepth = 0.0f;
		float4 vanillaFogNearColor = {};
		float4 vanillaFogFarColor = {};
		float fogLightingInfluence = 0.35f;
		float distanceHazeMaxOpacity = 0.0f;
		float distanceHazeStartDistance = 15000.0f;
		float distanceHazeFadeDistance = 60000.0f;
		float4 originalFogColorOverride = { 1.0f, 1.0f, 1.0f, 0.0f };  // rgb = replaces the weather fog colour, a = blend amount
		float interiorFogStrength = 1.0f;
		float interiorFogBrightness = 1.0f;
		float2 valleyMistHeightRange = {};
		float4 interiorFogTint = { 1.0f, 1.0f, 1.0f, 0.0f };
	} settings;
	STATIC_ASSERT_ALIGNAS_16(Settings);
	static_assert(offsetof(Settings, volumetricFogNoiseVelocity) == 176);
	static_assert(offsetof(Settings, useVanillaFogSettings) == 192);
	static_assert(offsetof(Settings, vanillaFogNearColor) == 224);
	static_assert(offsetof(Settings, fogLightingInfluence) == 256);
	static_assert(offsetof(Settings, distanceHazeMaxOpacity) == 260);
	static_assert(offsetof(Settings, originalFogColorOverride) == 272);
	static_assert(offsetof(Settings, interiorFogTint) == 304);
	static_assert(sizeof(Settings) == 320);

	struct MapFogSettings
	{
		bool enabled = true;
		float strength = 1.0f;
		float weatherInfluence = 1.0f;
		float hazeHeight = -14000.0f;
		float mistHeight = -9000.0f;
		float mistAmount = 0.5f;
		float sunScattering = 1.0f;
		float horizonHaze = 0.3f;
		float brightness = 1.0f;
		float weatherDesaturation = 0.4f;
		float weatherTint = 0.2f;
		float weatherDarkening = 0.15f;
	} mapFog;

	struct ValleyMistSettings
	{
		bool enabled = false;
		float amount = 1.0f;
		float thickness = 1200.0f;
		float afterRain = 1.0f;
	} valleyMist;

	Settings GetCommonBufferData() const;
	void GradeMapWeather(RE::RENDER_TARGET a_target);
	/** @brief Reports whether height fog contributes in the current scene. */
	bool IsActive() const { return loaded && settings.enabled && !IsSuppressed(); }

private:
	void DrawHeightFogSettings();
	void DrawVolumetricSettings();
	void DrawMapFogSettings();
	void DrawValleyMistSettings();
	void UpdateValleyMist();
	void FillValleyMist(Settings& a_data) const;
	bool IsValleyMistReady() const;

	float valleyMistLevel = 0.0f;
	float valleyMistRecentRain = 0.0f;
	float valleyMistLastHours = -1.0f;
	float valleyMistTarget = 0.0f;

	Settings previousFogSettings = {};

	struct VolumetricFogCB
	{
		DirectX::XMUINT4 gridSizeAndFlags = {};
		float4 invGridSizeAndNearFade = {};
		float4 gridZParams = {};
		float4x4 clipToWorld = {};
		float4 frameJitterOffsets[16] = {};
		float4 historyParameters = {};  // x = near weight, y = miss sample count, z = far weight, w = unused
		float4 jitterParameters = {};   // x = LightScatteringSampleJitterMultiplier, y = StateFrameIndexMod8, zw = unused
		// The far grid continues from the near grid to the shared local range.
		DirectX::XMUINT4 farGridSizeAndFlags = {};
		float4 farInvGridSizeAndNearFade = {};
		float4 farGridZParams = {};
		float4 farRange = {};  // x = far start depth, y = far end depth, zw = unused
	};
	STATIC_ASSERT_ALIGNAS_16(VolumetricFogCB);

	/** @brief Shaders see height fog as disabled while the map is open with World Map fog off. */
	bool IsSuppressed() const;
	/** @brief Follow Vanilla Fog applies outdoors only; interiors always use the manual height fog. */
	bool FollowsVanillaFog() const;
	void EnsureVolumetricResources();
	void ReleaseVolumetricResources();
	void BindIntegratedLightScattering();
	ID3D11ComputeShader* GetMaterialSetupCS();
	ID3D11ComputeShader* GetFarMaterialSetupCS();
	ID3D11ComputeShader* GetConservativeDepthCS(bool a_groupReduce);
	ID3D11ComputeShader* GetFarConservativeDepthCS(bool a_groupReduce);
	ID3D11ComputeShader* GetLightScatteringCS();
	ID3D11ComputeShader* GetFarLightScatteringCS();
	ID3D11ComputeShader* GetIntegrationCS();
	ID3D11ComputeShader* GetFarIntegrationCS();
	ID3D11ComputeShader* GetFogIBLColorCS();
	void UpdateFogIBLColor();
	ID3D11ComputeShader* GetMapGradeCS();

	struct alignas(16) MapGradeCB
	{
		float4 tintColor = {};
		float4 gradeParams = {};
	};
	STATIC_ASSERT_ALIGNAS_16(MapGradeCB);

	std::unique_ptr<Texture3D> vBufferA;
	std::unique_ptr<Texture3D> vBufferAFar;
	std::unique_ptr<Texture2D> conservativeDepth;
	std::unique_ptr<Texture2D> conservativeDepthHistory;
	std::unique_ptr<Texture2D> conservativeDepthFar;
	std::unique_ptr<Texture2D> conservativeDepthFarHistory;
	std::unique_ptr<Texture3D> lightScattering;
	std::unique_ptr<Texture3D> lightScatteringHistory;
	std::unique_ptr<Texture3D> lightScatteringFar;
	std::unique_ptr<Texture3D> lightScatteringFarHistory;
	std::unique_ptr<Texture3D> integratedLightScattering;
	std::unique_ptr<Texture3D> integratedLightScatteringFar;
	std::unique_ptr<ConstantBuffer> volumetricFogCB;
	winrt::com_ptr<ID3D11SamplerState> linearSampler;
	winrt::com_ptr<ID3D11SamplerState> shadowSampler;
	ID3D11ComputeShader* materialSetupCS = nullptr;
	ID3D11ComputeShader* farMaterialSetupCS = nullptr;
	ID3D11ComputeShader* conservativeDepthCS = nullptr;
	ID3D11ComputeShader* farConservativeDepthCS = nullptr;
	ID3D11ComputeShader* conservativeDepthGroupCS = nullptr;
	ID3D11ComputeShader* farConservativeDepthGroupCS = nullptr;
	ID3D11ComputeShader* lightScatteringCS = nullptr;
	ID3D11ComputeShader* farLightScatteringCS = nullptr;
	ID3D11ComputeShader* integrationCS = nullptr;
	ID3D11ComputeShader* farIntegrationCS = nullptr;
	ID3D11ComputeShader* fogIBLColorCS = nullptr;
	ID3D11ComputeShader* mapGradeCS = nullptr;
	std::unique_ptr<Texture2D> mapGradeCopy;
	std::unique_ptr<ConstantBuffer> mapGradeCB;
	uint32_t lastMapGradeFrame = UINT32_MAX;
	std::unique_ptr<Texture2D> fogIBLColor;
	DirectX::XMUINT4 currentGridSize = {};
	DirectX::XMUINT4 currentFarGridSize = {};
	bool hasLightScatteringHistory = false;
	bool hasConservativeDepthHistory = false;
	bool hasLightScatteringFarHistory = false;
	bool hasConservativeDepthFarHistory = false;
	uint32_t lastPrepassFrame = UINT32_MAX;
};
