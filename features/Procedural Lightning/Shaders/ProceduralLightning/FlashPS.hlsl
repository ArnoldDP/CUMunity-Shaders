#include "Common/Color.hlsli"
#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/PreExposure.hlsli"
#include "Common/SharedData.hlsli"
#include "Common/Spherical Harmonics/SphericalHarmonics.hlsli"
#include "ProceduralLightning/Common.hlsli"

#if defined(TERRAIN_BLENDING)
Texture2D<float> SceneDepth : register(t0);
#else
Texture2D<SCENE_DEPTH_FORMAT> SceneDepth : register(t0);
#endif
Texture2D<unorm float3> AlbedoTexture : register(t1);
Texture2D<unorm float3> NormalRoughnessTexture : register(t2);

#define SKYLIGHTING_PROBE_REGISTER t3
#include "Skylighting/Skylighting.hlsli"

cbuffer FlashFrame : register(b0)
{
	float4 FlashSource[ProceduralLightning::MaxStrikes];  // xyz world position, w radius of even light under the cloud
	float4 FlashColor[ProceduralLightning::MaxStrikes];   // rgb linear, w unused
	float2 FlashRenderSize;
	uint FlashCount;
	float FlashPad;
};

float4 main(float4 position : SV_POSITION) : SV_Target
{
	int3 pixel = int3(position.xy, 0);
	float depth = SceneDepth.Load(pixel);
	if (abs(depth - FrameBuffer::FarPlaneDepth()) < 1e-6)
		discard;

	float2 uv = position.xy / FlashRenderSize;
	float4 positionWS = mul(FrameBuffer::CameraViewProjInverse, float4(2.0 * float2(uv.x, 1.0 - uv.y) - 1.0, depth, 1.0));
	positionWS.xyz /= positionWS.w;

	float3 normalWS = normalize(mul(FrameBuffer::CameraViewInverse, float4(GBuffer::DecodeNormal(NormalRoughnessTexture.Load(pixel).xy), 0.0)).xyz);
	sh2 skylightingSH = Skylighting::Sample(positionWS.xyz, normalWS);
	float fadeOut = Skylighting::GetFadeOutFactor(positionWS.xyz);

	float3 irradiance = 0.0;
	[loop] for (uint i = 0; i < FlashCount; ++i)
	{
		float3 toSource = FlashSource[i].xyz - FrameBuffer::CameraPosAdjust.xyz - positionWS.xyz;
		float distance = length(toSource);
		float3 lightDirection = toSource / max(distance, 1.0);
		float spread = distance / FlashSource[i].w;
		// The lit cloud base is a broad source: part comes from its direction, part from the whole open sky.
		float facing = 0.6 * saturate(dot(normalWS, lightDirection)) + 0.4 * saturate(normalWS.z * 0.5 + 0.5);
		float visibility = Skylighting::CosineLobeVisibility(skylightingSH, normalize(lightDirection + normalWS), fadeOut);
		irradiance += FlashColor[i].rgb * facing * visibility / (1.0 + spread * spread);
	}

	float3 albedo = ColorManagement::SceneToLinear(AlbedoTexture.Load(pixel) / Color::PBRLightingScale);
	float3 radiance = albedo * irradiance;
	if (all(radiance <= 0.0))
		discard;
	return float4(PreExposure::Encode(radiance), 0.0);
}
