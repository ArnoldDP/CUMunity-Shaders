#pragma once

#include "Buffer.h"
#include "ExtendedEffect.h"

class ENBEffectPrePass : public EffectBase
{
public:
	virtual std::string GetName() const override { return "enbeffectprepass.fx"; }

	virtual void Execute() override;
	virtual void UpdateEffectVariables() override;

	void ClearShaderCache();

	bool BeginRenderResolution(uint32_t a_width, uint32_t a_height);

	void FinishRenderResolution();

protected:
	void CreateEffectTextures() override;

private:
	struct alignas(16) GBufferCB
	{
		float2 ResolutionScale;
		float2 pad0;
	};

	bool RenderGBufferTexture();
	bool RenderDepthTexture();
	bool CreateRenderResolutionTextures(const D3D11_TEXTURE2D_DESC& a_mainDesc, DXGI_FORMAT a_viewFormat, uint32_t a_width, uint32_t a_height);

	TextureManager::Texture textureGBuffer;
	ID3D11PixelShader* gbufferPS = nullptr;
	bool gbufferPSFailed = false;
	std::unique_ptr<ConstantBuffer> gbufferCB;
	bool wantsDepth = false;

	bool renderResolution = false;
	uint32_t renderWidth = 0;
	uint32_t renderHeight = 0;
	DXGI_FORMAT renderFormat = DXGI_FORMAT_UNKNOWN;
	TextureManager::Texture renderColor;
	winrt::com_ptr<ID3D11UnorderedAccessView> renderColorUAV;
	TextureManager::Texture renderTemp;
	TextureManager::Texture renderTemp2;
	TextureManager::Texture renderGBuffer;
	TextureManager::Texture renderDepth;
	TextureManager::Texture* renderResult = nullptr;
	ID3D11PixelShader* depthCropPS = nullptr;
	bool depthCropPSFailed = false;
};
