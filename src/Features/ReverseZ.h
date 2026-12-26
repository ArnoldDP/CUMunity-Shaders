#pragma once

#include "Feature.h"

struct ID3D11DepthStencilState;
struct ID3D11RasterizerState;
struct ID3D11DepthStencilView;
struct D3D11_VIEWPORT;

namespace globals
{
	struct FrameBuffer;
}

struct ReverseZ : Feature
{
	virtual inline std::string GetName() override { return "Reverse Z-Buffer"; }
	virtual inline std::string GetShortName() override { return "ReverseZ"; }
	virtual inline std::string_view GetShaderDefineName() override { return "REVERSE_Z"; }
	virtual std::string_view GetCategory() const override { return FeatureCategories::kDisplay; }
	virtual bool IsCore() const override { return true; }

	virtual std::pair<std::string, std::vector<std::string>> GetFeatureSummary() override;

	struct Settings
	{
		bool EnableReverseZ = true;
		float NearPlane = 0.0f;
		int ViewportBiasShift = 0;
	};

	Settings settings;

	virtual void DrawSettings() override;
	virtual void LoadSettings(json& o_json) override;
	virtual void SaveSettings(json& o_json) override;
	virtual void RestoreDefaultSettings() override;
	virtual std::span<const Util::Settings::RestartFieldInfo> GetRestartRequiredFields() const override;
	virtual const void* GetSettingsBlob() const override { return &settings; }
	virtual size_t GetSettingsBlobSize() const override { return sizeof(settings); }

	virtual bool HasShaderDefine(RE::BSShader::Type) override;

	virtual void PostPostLoad() override;
	virtual void DataLoaded() override;

	void LatchBootState();
	void SetupDepthTargets();
	void InstallRuntimeHooks();
	void ApplyReverseProjection(void* a_cameraStateEntry, const RE::NiCamera* a_camera);
	void ReversePublishedProjection();
	bool FixupMappedFrameBuffer(globals::FrameBuffer& a_frameBuffer);
	void TracePublishedCamera(const RE::NiCamera* a_camera);
	[[nodiscard]] bool IsConvertedDepthTarget(uint32_t a_target) const;
	[[nodiscard]] bool ExpectPublishedReversal(const RE::NiCamera* a_camera, bool a_renderingCubemap) const;

	[[nodiscard]] bool IsActive() const { return activeThisBoot; }
	[[nodiscard]] float GetViewportBiasScale() const;
	[[nodiscard]] float GetNearPlaneRatio() const;
	/** @brief Records whether the current pass draws a skinned mesh, for UpdateDecalOffset. */
	void SetSkinnedGeometry(bool a_skinned);
	/** @brief Moves the game's viewport depth offset for the draw being committed to where it does no harm: raster bias on skinned meshes, a capped offset in our vertex shader for other decals. */
	void UpdateDecalOffset();
	void ApplyNearPlane(const RE::NiCamera* a_camera);
	void ClearSkyDepthBias();

	[[nodiscard]] bool IsReverseDepthView(ID3D11DepthStencilView* a_view) const;
	/** @brief Reads the immediate context's raster state and viewports as requested, before mirroring; false when the hooks aren't tracking them. */
	bool GetRequestedRasterization(ID3D11RasterizerState*& a_state, D3D11_VIEWPORT* a_viewports, UINT& a_count) const;
	[[nodiscard]] ID3D11DepthStencilView* ResolveCubemapFaceDepthView(ID3D11RenderTargetView* a_renderTarget, ID3D11DepthStencilView* a_depthView) const;
	[[nodiscard]] ID3D11DepthStencilState* GetReversedState(ID3D11DepthStencilState* a_state);
	[[nodiscard]] ID3D11RasterizerState* GetReversedRasterizerState(ID3D11RasterizerState* a_state, int a_depthBias = 0);

	[[nodiscard]] static bool IsReversedUploadedProjection(const Matrix& a_projection);
	static void FlipUploadedProjection(Matrix& a_matrix);
	static void FlipUploadedInverse(Matrix& a_matrix);

private:
	bool bootLatched = false;
	bool activeThisBoot = false;
	bool depthTargetsConverted = false;
	bool conversionFailed = false;
	bool runtimeHooksInstalled = false;
	bool nearPlaneOverridden = false;
	float engineNearPlane = 0.0f;
	RE::Setting* nearPlaneSetting = nullptr;
	uint32_t convertedTargetMask = 0;
};
