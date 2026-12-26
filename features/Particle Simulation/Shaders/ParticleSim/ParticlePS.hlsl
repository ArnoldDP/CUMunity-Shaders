#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/Random.hlsli"
#include "Common/SharedData.hlsli"
#include "ParticleSim/Common.hlsli"

#define BLUE_NOISE_REGISTER t5
#include "Common/BlueNoise/BlueNoise.hlsli"

SamplerState LinearSampler : register(s0);

#if defined(TERRAIN_BLENDING)
Texture2D<float> SceneDepth : register(t0);
#else
Texture2D<SCENE_DEPTH_FORMAT> SceneDepth : register(t0);
#endif
Texture2D<float4> ShadowMaskTexture : register(t1);
Texture2D<float> FrontDepth : register(t4);

#define SampColorSampler LinearSampler

#if defined(SKYLIGHTING)
#	include "Skylighting/Skylighting.hlsli"
#endif

#if defined(IBL)
#	include "IBL/IBL.hlsli"
#endif

#if defined(EXP_HEIGHT_FOG)
#	include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#endif

#if defined(PHYSICAL_SKY)
#	include "PhysicalSky/Common.hlsli"
#endif

#if defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG)
#	include "Common/ViewMedium.hlsli"
#endif

#include "Common/ShadowSampling.hlsli"

#if defined(LIGHT_LIMIT_FIX)
#	include "LightLimitFix/LightLimitFix.hlsli"
#endif

float3 GetSunlight(float3 positionWS)
{
	float3 directional = ShadowSampling::GetDirectionalLighting() * Color::BRDFScale;
#if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled) {
		directional *= PhysSky::SampleDirLightTr(LinearSampler);
		directional *= PhysSky::GetDirlightTransmittance(positionWS + FrameBuffer::CameraPosAdjust.xyz, LinearSampler, true);
	}
#endif
	return directional;
}

/** Sky light on an up-facing surface, or with volume set the mean over all directions, which is what a scattering medium receives. */
float3 GetSkyAmbient(float3 positionWS, float3 normal, bool volume = false)
{
	float3 ambient = volume ? Color::Ambient(max(0, SharedData::GetAmbient(float3(0.0, 0.0, 0.0)))) : ShadowSampling::GetRawAmbientLighting();
	float visibility = 1.0;
#if defined(SKYLIGHTING)
	if (!SharedData::InInterior) {
		sh2 skylightingSH = Skylighting::SampleNoBias(positionWS);
		visibility = Skylighting::EvaluateDiffuse(skylightingSH, normal, Skylighting::GetFadeOutFactor(positionWS));
	}
#endif
	float3 occluded = ColorManagement::SceneColor::ScaleByLinear(ambient, visibility);
#if defined(IBL)
	if (SharedData::iblSettings.EnableIBL)
		occluded = ImageBasedLighting::GetDiffuseIBLOccluded(ambient, volume ? float3(0.0, 0.0, 0.0) : ShadowSampling::ImageBasedLightingNormal, visibility, positionWS);
#endif
	return occluded;
}

float GetSunShadow(float3 positionWS, float2 screenUV)
{
	float shadow = 1.0;
	if (ShadowSampling::HasDirectionalShadows()) {
#if defined(VOLUMETRIC_SHADOWS)
		float detailedShadow;
		shadow = VolumetricShadows::GetVSMShadow2D(positionWS, detailedShadow);
#else
		shadow = ShadowMaskTexture.SampleLevel(LinearSampler, screenUV, 0).x;
#endif
	}
	return shadow * ShadowSampling::GetWorldShadow(positionWS, FrameBuffer::CameraPosAdjust.xyz);
}

struct PS_INPUT
{
	float4 Position : SV_POSITION;
	float2 TexCoord : TEXCOORD0;
	nointerpolation float4 Color : COLOR0;
	float3 WorldPosition : POSITION1;
	float4 FogParam : COLOR1;
	nointerpolation uint Type : TEXCOORD1;
	nointerpolation float Seed : TEXCOORD2;
	nointerpolation float Softness : TEXCOORD3;
	float ViewDepth : TEXCOORD4;
	float2 SphereCoord : TEXCOORD5;
	nointerpolation float3 Normal : NORMAL0;
	nointerpolation float4 Volume : TEXCOORD6;
#if defined(MOUNTAIN_CLOUD)
	float3 ThinLight : TEXCOORD7;
	float3 DenseLight : TEXCOORD8;
#endif
};

float3 GetPointLighting(float3 positionWS, float2 screenPosition, bool shadowed = true)
{
	float3 lighting = 0.0;
#if defined(LIGHT_LIMIT_FIX)
	float3 viewPosition = FrameBuffer::WorldToView(positionWS);
	float2 screenUV = clamp(FrameBuffer::ViewToUV(viewPosition), 0.0, 0.9999);
	uint clusterIndex = 0;
	if (LightLimitFix::GetClusterIndex(screenUV, viewPosition.z, clusterIndex)) {
		uint lightCount = LightLimitFix::lightGrid[clusterIndex].lightCount;
		uint lightOffset = LightLimitFix::lightGrid[clusterIndex].offset;
		float noise = Random::InterleavedGradientNoise(screenPosition, SharedData::FrameCount);
		[loop] for (uint i = 0; i < lightCount; i++)
		{
			LightLimitFix::Light light = LightLimitFix::lights[LightLimitFix::lightList[lightOffset + i]];
			const bool localShadow = light.lightFlags & LightLimitFix::LightFlags::LocalShadow;
			if (LightLimitFix::IsLightIgnored(light) || ((light.lightFlags & LightLimitFix::LightFlags::ShadowCaster) && !localShadow))
				continue;
			float3 toLight = light.positionWS.xyz - positionWS;
			float lightDistance = length(toLight);
			float3 lightDirection = toLight / max(lightDistance, 1e-5);
			float attenuation = LightLimitFix::GetAttenuation(lightDistance, light);
			[branch] if (shadowed && attenuation > 1e-5 && localShadow)
				attenuation *= LightLimitFix::GetLocalShadowWithLightFade(LinearSampler, light.localShadowIndex, positionWS, FrameBuffer::CameraPosAdjust.xyz, lightDirection, false, noise);
			lighting += Color::PointLight(light.color.xyz) * attenuation * light.fade * 0.5 * Color::EffectLightingScale;
		}
	}
#endif
	return lighting;
}

static float3 Additive = 0.0;
static float OITDepth = 0.0;

float4 Compose(PS_INPUT input, float3 color, float3 highlight, float alpha, float coverage)
{
	if (ParticleSim::FrameFlags & ParticleSim::FrameFlagWBOIT) {
		Additive = PreExposure::Encode(max(highlight * coverage * saturate(input.Color.a * 2.0), 0.0));
		return float4(PreExposure::Encode(max(color * alpha, 0.0)), alpha);
	}
	return float4(PreExposure::Encode(max(color * alpha + highlight * coverage * saturate(input.Color.a * 2.0), 0.0)), alpha);
}

float4 Finish(PS_INPUT input, float3 color, float3 highlight, float alpha, float coverage)
{
	float3 positionWS = input.WorldPosition;
	OITDepth = input.ViewDepth;

#if defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG)
	// Mirrors Effect.hlsl: sprites drawn after the post-water composite take the shared view medium in place of fog.
	[branch] if (SharedData::PostWaterComposite)
	{
		const float2 screenUV = input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy * SharedData::BufferDim.zw;
		const ViewAtmosphere::Medium medium = ViewMedium::SampleViewMedium(positionWS, screenUV, LinearSampler);
		if (input.Type & (ParticleSim::FlagBird | ParticleSim::FlagBat)) {
			const float visibility = saturate(Color::RGBToLuminance(medium.transmittance));
			alpha *= visibility;
			coverage *= visibility;
		} else {
			color = ColorManagement::SceneColor::ScaleAndAddLinear(color, medium.transmittance, medium.luminance);
			highlight = ColorManagement::SceneColor::ScaleByLinear(highlight, medium.transmittance);
		}
		return Compose(input, color, highlight, alpha, coverage);
	}
#endif

	float fogFactor = 0.0;
	float3 fogColor = 0.0;
	if (ParticleSim::FrameFlags & ParticleSim::FrameFlagFog) {
		fogFactor = input.FogParam.w;
		fogColor = input.FogParam.xyz;
#if defined(IBL)
		if (SharedData::iblSettings.EnableIBL)
			fogColor = ImageBasedLighting::GetFogIBLColor(fogColor);
#endif
	}

	float heightFogFactor = 0.0;
	float3 heightFogColor = 0.0;
#if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled) {
		float4 heightFog = ExponentialHeightFog::GetExponentialHeightFog(positionWS, FrameBuffer::CameraPosAdjust.xyz, fogColor, float4(input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy, input.Position.z, 1.0));
		heightFogColor = heightFog.xyz;
		heightFogFactor = heightFog.w;
		if (ExponentialHeightFog::ShouldDisableVanillaFog())
			fogFactor = 0.0;
	}
#endif

	// Birds and bats are seen against the sky, which carries its own inscatter: fog fades them out rather than tinting them fog-coloured.
	if (input.Type & (ParticleSim::FlagBird | ParticleSim::FlagBat)) {
		alpha *= 1.0 - fogFactor;
		coverage *= 1.0 - fogFactor;
		fogFactor = 0.0;
		heightFogColor = color;
	}
	color = lerp(color, fogColor, fogFactor);
	color = lerp(color, heightFogColor, heightFogFactor);
	highlight *= (1.0 - fogFactor) * (1.0 - heightFogFactor);
	alpha *= 1.0 - heightFogFactor;
	coverage *= 1.0 - heightFogFactor;
	return Compose(input, color, highlight, alpha, coverage);
}

float SeedPuff(float2 uv, float seedValue, float axisView, float spin, float aaWidth, out float body, out float fibre)
{
	static const uint FibreCount = 28;
	static const float FibreWidth = 0.0075;
	static const float TipSize = 0.018;
	static const float StalkWidth = 0.011;

	uint id = asuint(seedValue);
	bool tuft = ParticleSim::Hash(id, 11u) < 0.3;
	float inPlane = sqrt(saturate(1.0 - axisView * axisView));
	float2 hub = float2(0.0, tuft ? 0.0 : 0.2 * inPlane);
	float2 achene = hub - float2(0.0, (tuft ? 0.2 : 0.8) * inPlane);
	float reach = tuft ? 0.78 : 0.7;
	float width = max(FibreWidth, aaWidth * 0.5);
	float gain = FibreWidth / width;
	float tipRadius = max(TipSize, aaWidth * 0.7);
	float tipGain = (TipSize * TipSize) / (tipRadius * tipRadius);
	float2 offset = uv - hub;

	float through = 1.0;
	float glint = 0.0;
	float2 spanSum = 0.0;
	[loop] for (uint i = 0; i < FibreCount; i++)
	{
		float r0 = ParticleSim::Hash(id, 20u + i);
		float r1 = frac(r0 * 7.31 + 0.17);
		float r2 = frac(r0 * 13.7 + 0.61);
		float phi = spin + (float(i) + (r0 - 0.5) * 0.7) * (Math::TAU / float(FibreCount));
		float cosCone = tuft ? lerp(-0.85, 0.9, frac(float(i) * 0.618034 + r1 * 0.2)) : lerp(0.05, 0.45, r1);
		float sinCone = sqrt(1.0 - cosCone * cosCone);
		float sinPhi, cosPhi;
		sincos(phi, sinPhi, cosPhi);
		float fibreLength = reach * lerp(0.78, 1.0, r2);
		float2 bend = float2(0.0, tuft ? 0.0 : 0.22 * inPlane * fibreLength);
		float2 span = float2(sinCone * cosPhi, cosCone * inPlane - sinCone * sinPhi * axisView) * fibreLength + bend;
		spanSum += span;

		float along = saturate(dot(offset, span) / max(dot(span, span), 1e-6));
		float2 curve = span * along + bend * (along * along - along);
		float2 tangent = span + bend * (2.0 * along - 1.0);
		along = saturate(along + dot(offset - curve, tangent) / max(dot(tangent, tangent), 1e-6));
		curve = span * along + bend * (along * along - along);
		float strand = saturate(0.5 + (width - length(offset - curve)) / aaWidth) * gain * lerp(0.8, 0.48, along);
		through *= 1.0 - strand;

		float2 toTip = offset - span;
		glint += exp(-dot(toTip, toTip) / (tipRadius * tipRadius));
	}
	float strands = 1.0 - through;
	float tips = saturate(glint * tipGain * 0.35);
	float2 middle = offset - spanSum * (0.5 / float(FibreCount));
	float fuzz = saturate(1.0 - dot(middle, middle) / (0.55 * 0.55));
	fuzz = 0.07 * fuzz * fuzz;

	float stalkWidth = max(StalkWidth, aaWidth * 0.5);
	float2 stalk = achene - hub;
	float stalkAlong = saturate(dot(offset, stalk) / max(dot(stalk, stalk), 1e-6));
	float stem = inPlane > 0.02 ? saturate(0.5 + (stalkWidth - length(offset - stalk * stalkAlong)) / aaWidth) * (StalkWidth / stalkWidth) : 0.0;

	float2 halfSize = float2(0.042, max(0.11 * inPlane, 0.045));
	float2 local = (uv - (achene - float2(0.0, halfSize.y * 0.8))) / halfSize;
	float inside = (1.0 - length(local)) * min(halfSize.x, halfSize.y);
	float area = halfSize.x * halfSize.y * Math::PI;
	float kernel = aaWidth * 0.5;
	float achenes = saturate(0.5 + inside / (2.0 * kernel)) * min(1.0, area / max(kernel * kernel * 4.0, area));

	float soft = 1.0 - (1.0 - strands) * (1.0 - tips) * (1.0 - fuzz);
	soft = saturate(soft * (1.0 + 0.8 * smoothstep(0.12, 0.45, aaWidth)));
	float dark = saturate(max(achenes, stem * 0.85));
	float coverage = 1.0 - (1.0 - soft) * (1.0 - dark);
	body = coverage > 1e-4 ? saturate(dark / coverage) : 0.0;
	fibre = saturate(strands + tips);
	return coverage;
}

static const uint WingOutlineCount = 24;
static const float2 WingOutline[96] = {
	float2(0, 0), float2(0.034, 0.094), float2(0.141, 0.282), float2(0.252, 0.428), float2(0.351, 0.526), float2(0.591, 0.706),
	float2(0.736, 0.783), float2(0.83, 0.813), float2(0.907, 0.792), float2(0.933, 0.646), float2(0.877, 0.501), float2(0.834, 0.295),
	float2(0.834, 0.227), float2(0.796, 0.09), float2(0.903, -0.047), float2(0.95, -0.15), float2(0.92, -0.287), float2(0.847, -0.415),
	float2(0.753, -0.509), float2(0.676, -0.565), float2(0.539, -0.595), float2(0.471, -0.548), float2(0.321, -0.381), float2(0.034, -0.103),
	float2(0, 0), float2(0.013, 0.042), float2(0.157, 0.28), float2(0.339, 0.5), float2(0.467, 0.628), float2(0.594, 0.721),
	float2(0.687, 0.768), float2(0.789, 0.793), float2(0.891, 0.793), float2(0.95, 0.751), float2(0.942, 0.666), float2(0.861, 0.505),
	float2(0.84, 0.293), float2(0.819, 0.191), float2(0.746, 0.076), float2(0.831, 0.034), float2(0.912, -0.072), float2(0.933, -0.165),
	float2(0.882, -0.36), float2(0.806, -0.462), float2(0.649, -0.564), float2(0.454, -0.513), float2(0.267, -0.344), float2(0.034, -0.102),
	float2(0, 0), float2(0.221, 0.351), float2(0.442, 0.651), float2(0.534, 0.742), float2(0.703, 0.82), float2(0.82, 0.82),
	float2(0.872, 0.755), float2(0.878, 0.625), float2(0.826, 0.364), float2(0.833, 0.143), float2(0.807, -0.052), float2(0.891, -0.104),
	float2(0.898, -0.234), float2(0.846, -0.482), float2(0.709, -0.703), float2(0.709, -0.794), float2(0.781, -0.937), float2(0.95, -1.1),
	float2(0.93, -1.21), float2(0.566, -0.846), float2(0.508, -0.755), float2(0.267, -0.482), float2(0.169, -0.299), float2(0, -0.039),
	float2(0, 0), float2(0.026, 0.131), float2(0.105, 0.288), float2(0.288, 0.498), float2(0.563, 0.839), float2(0.721, 0.943),
	float2(0.799, 0.963), float2(0.898, 0.943), float2(0.904, 0.668), float2(0.95, 0.446), float2(0.93, 0.38), float2(0.924, 0.17),
	float2(0.891, 0.092), float2(0.76, 0.085), float2(0.747, 0.066), float2(0.878, -0.033), float2(0.911, -0.203), float2(0.871, -0.413),
	float2(0.767, -0.563), float2(0.649, -0.603), float2(0.426, -0.544), float2(0.321, -0.459), float2(0.19, -0.38), float2(0.118, -0.288)
};
static const float4 WingMarks[4] = {
	float4(0.796, 0.09, 0.907, 0.792),
	float4(0.746, 0.076, 0.95, 0.751),
	float4(0.807, -0.052, 0.82, 0.82),
	float4(0.747, 0.066, 0.898, 0.943)
};
static const uint WingLeadEdges[4] = { 8, 9, 5, 7 };

float WingDistance(float2 p, uint species, out float lead)
{
	uint first = species * WingOutlineCount;
	float nearest = dot(p, p);
	float leadNearest = 1e9;
	float side = -1.0;
	float2 previous = WingOutline[first + WingOutlineCount - 1];
	for (uint i = 0; i < WingOutlineCount; i++) {
		float2 current = WingOutline[first + i];
		float2 span = previous - current;
		float2 offset = p - current;
		float2 toEdge = offset - span * saturate(dot(offset, span) / dot(span, span));
		float distanceSq = dot(toEdge, toEdge);
		nearest = min(nearest, distanceSq);
		if (i >= 1 && i <= WingLeadEdges[species])
			leadNearest = min(leadNearest, distanceSq);
		bool3 crossing = bool3(p.y >= current.y, p.y < previous.y, span.x * offset.y > span.y * offset.x);
		if (all(crossing) || !any(crossing))
			side = -side;
		previous = current;
	}
	lead = sqrt(leadNearest);
	return side * sqrt(nearest);
}

float3 WingColor(float2 p, float edge, float lead, uint species, float seed)
{
	float2 notch = WingMarks[species].xy;
	float2 tip = WingMarks[species].zw;
	bool foreWing = p.y * notch.x > p.x * notch.y;
	float reach = length(p);
	float vein = (1.0 - smoothstep(0.004, 0.01, abs(frac(atan2(p.y, p.x) * 4.5) - 0.5) / 4.5 * reach)) * smoothstep(0.1, 0.3, reach);
	float rimCell = frac(atan2(p.y - 0.05, p.x - 0.45) * 8.0) - 0.5;
	float rimDots = (1.0 - smoothstep(0.012, 0.02, length(float2(rimCell * 0.1, edge - 0.04)))) * smoothstep(0.5, 0.65, reach);
	float tipDistance = length(p - tip);
	float seam = (1.0 - smoothstep(0.006, 0.014, abs(p.y * notch.x - p.x * notch.y) / length(notch))) * step(p.x, notch.x);

	if (species == ParticleSim::WingMonarch) {
		float3 color = lerp(float3(0.95, 0.5, 0.1), float3(0.85, 0.27, 0.04), smoothstep(0.2, 0.9, reach));
		float border = 1.0 - smoothstep(0.06, 0.1, edge);
		float apex = foreWing ? 1.0 - smoothstep(0.32, 0.45, tipDistance) : 0.0;
		float apexSpots = (1.0 - smoothstep(0.02, 0.035, length(float2(rimCell * 0.12, edge - 0.15)))) * apex;
		color = lerp(color, 0.015, max(max(border, max(vein * 0.85, seam)), apex * 0.92));
		color = lerp(color, float3(0.95, 0.6, 0.25), apexSpots);
		return lerp(color, float3(0.95, 0.93, 0.88), rimDots);
	}
	if (species == ParticleSim::WingMorpho) {
		float3 color = lerp(float3(0.3, 0.82, 0.95), float3(0.08, 0.55, 0.9), smoothstep(0.2, 0.95, reach)) * (1.0 - 0.15 * vein - 0.4 * seam);
		float width = foreWing ? lerp(0.03, 0.16, 1.0 - smoothstep(0.2, 0.5, tipDistance)) : 0.035;
		color = lerp(color, float3(0.03, 0.02, 0.02), 1.0 - smoothstep(width * 0.5, width, edge));
		return lerp(color, float3(0.95, 0.93, 0.88), rimDots * (foreWing ? 1.0 - smoothstep(0.3, 0.36, tipDistance) : 0.0));
	}
	if (species == ParticleSim::WingLuna) {
		float3 color = lerp(float3(0.85, 0.92, 0.62), float3(0.62, 0.8, 0.45), smoothstep(0.1, 0.7, reach)) * (1.0 - 0.1 * vein - 0.2 * seam);
		color = lerp(color, float3(0.78, 0.72, 0.42), 1.0 - smoothstep(0.008, 0.02, edge));
		if (foreWing)
			color = lerp(color, float3(0.42, 0.22, 0.25), 1.0 - smoothstep(0.025, 0.05, lead));
		float eye = length(p - (foreWing ? float2(0.384, 0.267) : float2(0.527, -0.384)));
		color = lerp(color, float3(0.3, 0.14, 0.12), 1.0 - smoothstep(0.04, 0.052, eye));
		return lerp(color, float3(0.92, 0.86, 0.5), 1.0 - smoothstep(0.02, 0.03, eye));
	}
	float mottle = Random::perlinNoise(float3(p * 3.0, seed * 37.0));
	float lines = 1.0 - smoothstep(0.0, 0.15, abs(sin(p.x * 13.0 + p.y * 2.0 + mottle * 1.5)));
	float3 color = lerp(float3(0.45, 0.37, 0.29), float3(0.4, 0.38, 0.36), smoothstep(0.4, 0.9, mottle * 0.5 + 0.5));
	color *= (1.0 - 0.45 * lines) * (1.0 - 0.2 * vein - 0.35 * seam) * (0.9 + 0.2 * mottle);
	return lerp(color, float3(0.62, 0.55, 0.45), 1.0 - smoothstep(0.008, 0.025, edge));
}

float4 ShadeLeaf(PS_INPUT input, float aaWidth)
{
	bool needle = (input.Type & ParticleSim::FlagNeedle) != 0;
	bool fluff = (input.Type & ParticleSim::FlagFluff) != 0;
	bool firefly = (input.Type & ParticleSim::FlagFirefly) != 0;
	bool ember = (input.Type & ParticleSim::FlagEmber) != 0;
	bool gnat = (input.Type & ParticleSim::FlagGnat) != 0;
	bool winged = (input.Type & ParticleSim::FlagWinged) != 0;
	bool dragonfly = (input.Type & ParticleSim::FlagDragonfly) != 0;
	bool bird = (input.Type & ParticleSim::FlagBird) != 0;
	bool bat = (input.Type & ParticleSim::FlagBat) != 0;
	bool sliver = needle && !fluff;
	bool seedPuff = fluff && (input.Type & ParticleSim::FlagPollen) == 0;
	float2 uv = input.TexCoord;

	float coverage;
	float vein = 0.0;
	float blotch = 0.0;
	float seedBody = 0.0;
	float seedFibre = 0.0;
	float fireflyCore = 0.0;
	float fireflySpill = 0.0;
	float insectDark = 0.0;
	float wingFilm = 0.0;
	float3 insectColor = 1.0;
	if (bat) {
		float span = abs(uv.y) / max(input.SphereCoord.x, 0.3);
		float halfChord = 0.34 * sqrt(saturate(1.0 - span * span));
		float centreLine = 0.05 - 0.15 * span;
		float scallop = 0.09 * abs(sin(span * 7.85));
		float wing = span < 1.0 ? min(halfChord - (uv.x - centreLine), halfChord - scallop - (centreLine - uv.x)) : -1.0;
		float body = (1.0 - length(float2((uv.x - 0.02) / 0.32, uv.y / 0.09))) * 0.09;
		coverage = saturate(max(wing, body) / aaWidth + 0.5);
	} else if (bird) {
		float span = abs(uv.y) / max(input.SphereCoord.x, 0.3);
		float halfChord = 0.3 * sqrt(saturate(1.0 - span * span)) * (1.0 - 0.35 * span);
		float wing = span < 1.0 ? halfChord - abs(uv.x - (0.12 - 0.3 * span * sqrt(span))) : -1.0;
		float body = (1.0 - length(float2((uv.x - 0.05) / 0.6, uv.y / 0.1))) * 0.1;
		float tail = (uv.x > -0.8 && uv.x < -0.3) ? 0.05 + 0.11 * saturate((-0.3 - uv.x) / 0.45) - abs(uv.y) : -1.0;
		coverage = saturate(max(max(wing, body), tail) / aaWidth + 0.5);
	} else if (winged) {
		uint species = ParticleSim::WingSpecies(input.Type, input.Seed);
		float2 bodyAxis = ParticleSim::WingBodyAxis(species);
		float2 wingUV = float2(abs(uv.y) / lerp(0.12, 1.0, input.SphereCoord.x) - 0.02, uv.x * bodyAxis.x + bodyAxis.y);
		float lead;
		float edge = WingDistance(wingUV, species, lead);
		float wings = saturate((edge + 0.008) / aaWidth + 0.5);
		float bodyWidth = species >= ParticleSim::WingLuna ? 0.075 : 0.055;
		float trunk = (1.0 - length(float2(abs(uv.y) / bodyWidth, (wingUV.y + 0.13) / 0.34))) * bodyWidth;
		float head = (1.0 - length(float2(abs(uv.y), wingUV.y - 0.25) / 0.055)) * 0.055;
		float body = saturate(max(trunk, head) / aaWidth + 0.5);
		coverage = max(wings, body);
		float3 bodyColor = species == ParticleSim::WingLuna ? float3(0.85, 0.82, 0.72) : (species == ParticleSim::WingBrownMoth ? float3(0.5, 0.42, 0.33) : float3(0.03, 0.025, 0.02));
		insectColor = Color::Albedo(ColorManagement::DiffuseToWorking(lerp(WingColor(wingUV, max(edge, 0.0), lead, species, input.Seed), bodyColor, body)));
		insectDark = max(body, 1.0 - saturate(Color::RGBToLuminance(insectColor) * 6.0));
		blotch = 0.6;
	} else if (dragonfly) {
		float abdomen = saturate((0.035 + 0.03 * smoothstep(0.1, 0.5, uv.x) - abs(uv.y)) / aaWidth + 0.5) * step(-0.95, uv.x) * step(uv.x, 0.72);
		float head = saturate((0.09 - length(uv - float2(0.78, 0.0))) / aaWidth + 0.5);
		float body = max(abdomen, head);
		float foreWing = 1.0 - length(float2((uv.x - 0.45 - 0.08 * abs(uv.y)) / 0.11, uv.y / 0.95));
		float hindWing = 1.0 - length(float2((uv.x - 0.2 + 0.1 * abs(uv.y)) / 0.12, uv.y / 0.88));
		float wings = saturate(max(foreWing, hindWing) * 0.11 / aaWidth + 0.5);
		wingFilm = wings * (1.0 - body);
		coverage = max(body, wings * 0.3);
	} else if (firefly) {
		float streak = input.SphereCoord.x;
		float2 head = float2(uv.x * (1.0 + streak), uv.y);
		float radiusSquared = dot(head, head);
		float sharp = 500.0 / (1.0 + 750.0 * aaWidth * aaWidth);
		float tailLength = streak + rsqrt(sharp);
		float tail = head.x < 0.0 ? exp(-uv.y * uv.y * sharp - head.x * head.x / (tailLength * tailLength)) * 0.7 * smoothstep(0.05, 0.5, input.SphereCoord.y) * saturate((1.0 - abs(uv.x)) * 4.0) : 0.0;
		fireflyCore = max(exp(-radiusSquared * sharp), tail) * pow(sharp / 500.0, 0.4);
		float window = saturate(1.0 - radiusSquared);
		window *= window;
		coverage = fireflyCore + (exp(-radiusSquared * 40.0) * 0.3 + exp(-radiusSquared * 5.0) * 0.035) * window;
		fireflySpill = exp(-radiusSquared * 1.6) * 0.1 * window;
	} else if (gnat) {
		coverage = saturate((1.0 - length(uv)) * 3.0);
	} else if (seedPuff) {
		coverage = SeedPuff(uv, input.Seed, input.SphereCoord.x, input.SphereCoord.y, aaWidth, seedBody, seedFibre);
	} else if (fluff) {
		float radius = length(uv);
		float fibres = Random::perlinNoise(float3(normalize(uv + 1e-4) * 3.0, input.Seed * 41.0)) * 0.25;
		float core = 1.0 - smoothstep(0.0, 0.25, radius);
		float halo = saturate(1.0 - radius / (0.85 + fibres));
		coverage = max(core, halo * halo * 0.55);
	} else if (sliver) {
		uint id = asuint(input.Seed);
		uint count = ParticleSim::Hash(id, 1u) < 0.55 ? 2u : 3u;
		float travel = saturate(uv.x * 0.5 + 0.5);
		coverage = 0.0;
		[unroll] for (uint strandIndex = 0; strandIndex < 3; strandIndex++)
		{
			float spread = (float(strandIndex) - float(count - 1u) * 0.5) / float(max(count - 1u, 1u)) * 2.0;
			float slope = spread * lerp(0.4, 0.68, ParticleSim::Hash(id, 10u + strandIndex * 3u));
			float bend = (ParticleSim::Hash(id, 11u + strandIndex * 3u) - 0.5) * 0.5;
			float reach = lerp(0.82, 1.0, ParticleSim::Hash(id, 12u + strandIndex * 3u));
			float width = 0.12 * (1.0 - 0.65 * saturate(travel / reach));
			float strand = saturate((width - abs(uv.y - slope * travel - bend * travel * travel)) / aaWidth + 0.5) * step(travel, reach) * saturate((travel - 0.02) / 0.03);
			coverage = max(coverage, strandIndex < count ? strand : 0.0);
		}
		float sheath = saturate((0.17 - length(float2((uv.x + 0.9) / 0.5, uv.y))) / aaWidth + 0.5);
		coverage = max(coverage, sheath);
		vein = sheath * 1.5;
	} else {
		float along = saturate((uv.x + 0.8) / 1.8);
		float profile = pow(saturate(sin(along * Math::PI)), 0.75) * (1.0 - 0.25 * along);
		float serration = Random::perlinNoise(float3(uv * 6.0, input.Seed * 31.0)) * 0.08;
		float edge = uv.x < -0.8 ? -1.0 : profile * (1.0 + serration) - abs(uv.y);
		float blade = saturate(edge / aaWidth + 0.5);
		float stemEdge = 0.09 - abs(uv.y);
		float stem = uv.x < -0.78 ? saturate(stemEdge / aaWidth + 0.5) : 0.0;
		coverage = max(blade, stem);

		float midrib = 1.0 - smoothstep(0.02, 0.07, abs(uv.y));
		float lateral = smoothstep(0.82, 0.97, abs(frac(along * 6.0 - abs(uv.y) * 0.9) - 0.5) * 2.0);
		vein = saturate(midrib + lateral * 0.5 * saturate(1.0 - abs(uv.y) / max(profile, 1e-3)));
		blotch = saturate(Random::perlinNoise(float3(uv * 2.3, input.Seed * 57.0 + 3.0)) * 0.9 + 0.1);
	}

	if (ParticleSim::LeafFlags & ParticleSim::LeafFlagHighlight) {
		float shown = saturate(max(coverage, 0.35));
		return float4(PreExposure::Encode(float3(4.0, 0.0, 4.0)) * shown, shown);
	}

	float sceneDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(input.Position.xy, 0)));
	float softness = saturate((sceneDepth - input.ViewDepth) / max(input.Softness, 0.1));
	if (firefly) {
		float nearSurface = saturate(1.0 - (sceneDepth - input.ViewDepth) / 30.0);
		float glow = (coverage + fireflySpill * nearSurface * nearSurface) * softness * input.Color.a;
		if (glow <= 0.002)
			discard;
		float peak = max(input.Color.r, max(input.Color.g, input.Color.b));
		float3 tint = lerp(input.Color.rgb, peak * float3(1.0, 1.0, 0.82), saturate(fireflyCore) * 0.75 * (ember ? saturate(input.SphereCoord.y) : 1.0));
		if (ember)
			tint = max(lerp(Color::RGBToLuminance(tint).xxx, tint, SharedData::fireColorSettings.Saturation), 0.0) * SharedData::fireColorSettings.Tint.xyz;
		return Finish(input, 0.0, tint, 0.0, glow);
	}
	coverage = saturate(coverage * softness);
	float alpha = saturate(coverage * input.Color.a);
	if (alpha <= 0.002)
		discard;

	float3 positionWS = input.WorldPosition;
	float3 viewDirection = normalize(positionWS);
	float3 lightDirection = SharedData::DirLightDirection.xyz;

	float3 ambient = GetSkyAmbient(positionWS, float3(0.0, 0.0, 1.0));
	float3 directional = GetSunlight(positionWS);

#if defined(EFFECTS11)
	if (SharedData::enbSettings.EnableParticle) {
		directional *= SharedData::enbSettings.ParticleLightingInfluence;
		ambient *= SharedData::enbSettings.ParticleAmbientInfluence;
	}
#endif

	float2 screenUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy * SharedData::BufferDim.zw);
	float shadow = GetSunShadow(positionWS, screenUV);

#if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled)
		directional *= ExponentialHeightFog::GetSunlightFogAttenuation(positionWS, FrameBuffer::CameraPosAdjust.xyz);
#endif

	float3 normal = normalize(input.Normal);
	if (dot(normal, viewDirection) > 0.0)
		normal = -normal;

	float3 albedo = input.Color.rgb * (1.0 - 0.22 * vein) * lerp(0.85, 1.1, blotch);
	albedo *= lerp(1.0, float3(0.12, 0.058, 0.018), seedBody);
	albedo = lerp(albedo * insectColor, float3(0.7, 0.72, 0.75), wingFilm);
	float lightFacing = dot(normal, lightDirection);
	float diffuse = saturate(lightFacing) * 0.85 + 0.15;
	float transmission = saturate(-lightFacing) * (needle ? 0.12 : (fluff ? 1.0 - seedBody : 0.45)) * (1.0 - 0.6 * vein);
	if (fluff)
		diffuse = 0.75;
	float wingGlint = 0.0;
	if (gnat) {
		diffuse = 0.6;
		transmission = 0.0;
		float flutter = 0.5 + 0.5 * sin(ParticleSim::Time * 47.0 + input.Seed * 91.0);
		wingGlint = pow(saturate(dot(viewDirection, lightDirection)), 6.0) * (0.35 + 0.65 * flutter);
	}
	if (winged) {
		diffuse = 0.65;
		transmission *= 1.0 - insectDark;
	}
	if (bird)
		transmission = 0.0;
	if (dragonfly) {
		diffuse = 0.65;
		transmission = 0.0;
		float shimmer = 0.5 + 0.5 * sin(ParticleSim::Time * 61.0 + input.Seed * 91.0);
		wingGlint = wingFilm * (0.15 + pow(saturate(dot(viewDirection, lightDirection)), 4.0)) * (0.4 + 0.6 * shimmer);
	}
	float3 transmitted = albedo * saturate(albedo * 2.2);

	float3 color = albedo * (ambient + directional * shadow * diffuse + GetPointLighting(positionWS, input.Position.xy)) + transmitted * directional * shadow * transmission;
	float sheen = pow(saturate(dot(reflect(viewDirection, normal), lightDirection)), 24.0) * 0.05;
	float backGlow = pow(saturate(dot(viewDirection, lightDirection)), 6.0) * seedFibre * (1.0 - seedBody);
	float3 highlight = directional * shadow * (sheen + wingGlint * 0.8 + backGlow);
	// Dust is seen by the sunlight it scatters toward the eye, so it all but vanishes outside the beams.
	[branch] if (input.Type & ParticleSim::FlagMote)
	{
		float forward = pow(saturate(dot(viewDirection, lightDirection)), 4.0);
		color = albedo * ambient * 0.15;
		highlight = directional * shadow * albedo * (0.25 + 1.5 * forward);
		alpha *= lerp(0.1, 1.0, shadow);
	}

	return Finish(input, color, highlight, alpha, coverage);
}

#if defined(MOUNTAIN_CLOUD)
Texture2D<float4> CloudSheet : register(t2);
Texture2D<float4> MistTile : register(t3);
SamplerState CloudSampler : register(s1);
SamplerState MistSampler : register(s2);

/** Light scattered towards the eye by a cloud or mist fragment of the given opacity: mean sky light plus sunlight through a Henyey-Greenstein lobe. Sunlight from behind the cloud only crosses its thin parts, so the forward lobe lights the fringe and leaves the dense body to the sky light. The dense body also shadows itself, so it takes less of the sun from any side and less of the sky. */
float3 CloudLighting(float3 positionWS, float3 viewDirection, float density, float shadow)
{
	float3 ambient = GetSkyAmbient(positionWS, float3(0.0, 0.0, 1.0), true);
	float3 directional = GetSunlight(positionWS) * shadow;

#	if defined(EFFECTS11)
	if (SharedData::enbSettings.EnableParticle) {
		directional *= SharedData::enbSettings.ParticleLightingInfluence;
		ambient *= SharedData::enbSettings.ParticleAmbientInfluence;
	}
#	endif

#	if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled)
		directional *= ExponentialHeightFog::GetSunlightFogAttenuation(positionWS, FrameBuffer::CameraPosAdjust.xyz);
#	endif

	const float g = 0.45;
	float towardLight = dot(viewDirection, SharedData::DirLightDirection.xyz);
	float denominator = 1.0 + g * g - 2.0 * g * towardLight;
	float phase = lerp(0.6, (1.0 - g * g) / (denominator * sqrt(denominator)), 0.4);
	float body = saturate(density);
	phase *= lerp(1.0, lerp(0.55, 0.0, saturate(towardLight)), body);
	return ambient * lerp(1.0, 0.7, body) + directional * phase;
}

float4 MistFogParam(float3 positionWS)
{
	if (!(ParticleSim::FrameFlags & ParticleSim::FrameFlagFog))
		return 0.0;
	float distanceFactor = saturate(length(positionWS) * ParticleSim::FogParams.y - ParticleSim::FogParams.x);
	float fogFactor = distanceFactor > 0.0 ? min(ParticleSim::FogParams.w, exp2(ParticleSim::FogParams.z * log2(distanceFactor))) : 0.0;
	return float4(lerp(ColorManagement::SRGBToWorking(ParticleSim::FogNearColor.xyz), ColorManagement::SRGBToWorking(ParticleSim::FogFarColor.xyz), fogFactor), fogFactor);
}

/** Mist density in a patch volume: world-anchored noise, thickest just above the water with a ragged top, fading towards the patch rim. */
float MistDensity(float3 positionWS, float3 base, float radius, float thickness, float lod)
{
	float2 uv = (positionWS.xy + FrameBuffer::CameraPosAdjust.xy) / 2400.0;
	float height = saturate((positionWS.z - base.z) / thickness);
	float coarse = MistTile.SampleLevel(MistSampler, uv + ParticleSim::Time * float2(0.0040, 0.0017), lod).a;
	float fine = MistTile.SampleLevel(MistSampler, uv * 2.6 + ParticleSim::Time * float2(-0.0060, 0.0031) + height * 0.08, lod).a;
	float wisps = saturate((coarse * 0.6 + fine * 0.4 - 0.14) / 0.32);
	float top = 0.3 + 0.7 * wisps;
	float profile = smoothstep(0.0, 0.06, height) * (1.0 - smoothstep(top * 0.2, top, height));
	float rim = length(positionWS.xy - base.xy) / radius;
	float radial = 1.0 - smoothstep(0.35, 1.0, rim + (0.5 - wisps) * 0.4);
	return wisps * profile * radial;
}

/** Ray-marches one river mist patch: a vertical cylinder from the water surface (Volume.xyz, camera-relative) up by Softness, radius Volume.w. */
float4 ShadeRiverMist(PS_INPUT input)
{
	float3 rayDirection = normalize(input.WorldPosition);
	float3 base = input.Volume.xyz;
	float radius = input.Volume.w;
	float thickness = input.Softness;

	float slabNear = 0.0;
	float slabFar = 1e9;
	if (abs(rayDirection.z) > 1e-5) {
		float a = base.z / rayDirection.z;
		float b = (base.z + thickness) / rayDirection.z;
		slabNear = min(a, b);
		slabFar = max(a, b);
	} else if (base.z > 0.0 || base.z + thickness < 0.0) {
		discard;
	}

	float planar = dot(rayDirection.xy, rayDirection.xy);
	float along = dot(rayDirection.xy, base.xy);
	float offset = dot(base.xy, base.xy) - radius * radius;
	float rimNear = 0.0;
	float rimFar = 1e9;
	if (planar > 1e-8) {
		float discriminant = along * along - planar * offset;
		if (discriminant <= 0.0)
			discard;
		float root = sqrt(discriminant);
		rimNear = (along - root) / planar;
		rimFar = (along + root) / planar;
	} else if (offset > 0.0) {
		discard;
	}

	float sceneDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(input.Position.xy, 0)));
	float sceneDistance = sceneDepth * length(input.WorldPosition) / max(input.ViewDepth, 1e-3);
	float rayNear = max(max(slabNear, rimNear), 0.0);
	float rayFar = min(min(slabFar, rimFar), sceneDistance);
	if (rayFar <= rayNear)
		discard;

	const uint steps = 8;
	float stepLength = (rayFar - rayNear) / steps;
	float jitter = BlueNoise::Sample(uint2(input.Position.xy), SharedData::FrameCount);
	float opticalDepth = 0.0;
	[loop] for (uint i = 0; i < steps; i++)
	{
		float t = rayNear + (i + jitter) * stepLength;
		float lod = clamp(log2(max(t, 1.0) / 800.0), 0.0, 6.0);
		opticalDepth += MistDensity(rayDirection * t, base, radius, thickness, lod) * stepLength;
	}
	float alpha = 1.0 - exp(-opticalDepth * 0.0025 * input.Color.a);
	if (alpha <= 0.002)
		discard;

	PS_INPUT shaded = input;
	shaded.WorldPosition = rayDirection * (rayNear + rayFar) * 0.5;
	float4 clip = mul(FrameBuffer::CameraViewProj, float4(shaded.WorldPosition, 1.0));
	shaded.Position.z = clip.z / max(clip.w, 1e-5);
	shaded.ViewDepth = clip.w;
	OITDepth = clip.w;
	if (ParticleSim::FrameFlags & ParticleSim::FrameFlagFrontPass)
		return float4(0.0, 0.0, 0.0, alpha);
	shaded.FogParam = MistFogParam(shaded.WorldPosition);
	float3 albedo = Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.84, 0.84, 0.84)));
	return Finish(shaded, albedo * CloudLighting(shaded.WorldPosition, rayDirection, alpha, ShadowSampling::GetWorldShadow(shaded.WorldPosition, FrameBuffer::CameraPosAdjust.xyz)), 0.0, alpha, alpha);
}

#	if defined(SMOKE_LIGHT)
/** Lights a smoke puff at its four corners, for a density of 0 (texels 0-3) and 1 (texels 4-7): puffs overlap many deep, so the draw only interpolates. CloudLighting is linear in density. */
float3 ShadeSmokeLight(PS_INPUT input)
{
	uint texel = (uint)input.Position.x;
	float2 corner = float2(texel & 1u, (texel >> 1u) & 1u) * 2.0 - 1.0;
	// 0.7 of the way out is the rim of the round puff.
	float3 positionWS = input.WorldPosition + (input.Volume.xyz * corner.x + input.Normal * corner.y) * 0.7;
	// A corner above the roof would bring full sun under it.
	positionWS.z = min(positionWS.z, input.Volume.w);
	float2 screenUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(saturate(FrameBuffer::ViewToUV(FrameBuffer::WorldToView(positionWS))));
	float3 lighting = CloudLighting(positionWS, normalize(positionWS), texel >> 2u, GetSunShadow(positionWS, screenUV));
	return lighting + GetPointLighting(positionWS, input.Position.xy, false) * 0.4;
}
#	endif

/** Smoke puff: a round density worn away by two octaves of drifting noise, so it has a torn outline that keeps changing and reaches zero before the sprite's edge. The same wear grows towards a roof (height Volume.w), where nothing is left. */
float4 ShadeFireSmoke(PS_INPUT input, float2 puffDdx, float2 puffDdy)
{
	float2 puff = input.SphereCoord;
	float dome = 1.0 - dot(puff, puff);
	if (dome <= 0.0)
		discard;
	const float coarseScale = 0.42;
	const float fineScale = 1.1;
	float2 origin = frac(input.Seed * float2(17.31, 41.77));
	float coarse = MistTile.SampleGrad(MistSampler, origin + puff * coarseScale + ParticleSim::Time * float2(0.006, -0.009), puffDdx * coarseScale, puffDdy * coarseScale).a;
	float fine = MistTile.SampleGrad(MistSampler, origin.yx + puff * fineScale + ParticleSim::Time * float2(-0.011, -0.019), puffDdx * fineScale, puffDdy * fineScale).a;
	float noise = saturate((coarse * 0.6 + fine * 0.4 - 0.14) / 0.32);
	float belowRoof = smoothstep(0.0, input.Softness, input.Volume.w - input.WorldPosition.z);
	float density = smoothstep(0.0, 1.0, dome * 1.5 - (1.0 - noise) * 1.2 - (1.0 - belowRoof) * 1.5);

	float sceneDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(input.Position.xy, 0)));
	density *= smoothstep(0.0, 1.0, (sceneDepth - input.ViewDepth) / max(input.Softness, 1.0));
	float alpha = 1.0 - exp(-density * input.Color.a);
	if (alpha <= 1e-4)
		discard;

	float3 lighting = lerp(input.ThinLight, input.DenseLight, density);
	return Finish(input, Color::Albedo(ColorManagement::DiffuseToWorking(input.Color.rgb)) * lighting, 0.0, alpha, alpha);
}

float4 ShadePixel(PS_INPUT input)
{
	float2 puffDdx = ddx(input.SphereCoord);
	float2 puffDdy = ddy(input.SphereCoord);
	if (input.Type == ParticleSim::TypeRiverMist)
		return ShadeRiverMist(input);
	if (input.Type == ParticleSim::TypeFireSmoke)
		return ShadeFireSmoke(input, puffDdx, puffDdy);

	float4 sheet = CloudSheet.Sample(CloudSampler, input.TexCoord);
	float2 edge = abs(input.SphereCoord);
	float window = (1.0 - smoothstep(0.4, 1.0, edge.x)) * (1.0 - smoothstep(0.8, 1.0, edge.y));
	float sceneDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(input.Position.xy, 0)));
	float softness = saturate((sceneDepth - input.ViewDepth) / max(input.Softness, 1.0));
	float proximity = smoothstep(input.Softness * 0.25, input.Softness * 2.5, length(input.WorldPosition));
	float coverage = saturate(sheet.a * window * softness * proximity);
	float alpha = saturate(coverage * input.Color.a);
	if (alpha <= 0.002)
		discard;
	if (ParticleSim::FrameFlags & ParticleSim::FrameFlagFrontPass)
		return float4(0.0, 0.0, 0.0, alpha);

	float3 positionWS = input.WorldPosition;
	float3 albedo = Color::Albedo(ColorManagement::DiffuseToWorking(sheet.rgb)) * input.Color.rgb;
	float3 lighting = CloudLighting(positionWS, normalize(positionWS), sheet.a * window, ShadowSampling::GetWorldShadow(positionWS, FrameBuffer::CameraPosAdjust.xyz));
#	if defined(PHYSICAL_SKY)
	// Mountain clouds stand in for sky statics, so they keep Physical Sky's brightness for them.
	if (input.Type == ParticleSim::TypeCloud && SharedData::physSkyData.enabled && SharedData::physSkyData.lightSkyStatics)
		lighting *= SharedData::physSkyData.skyStaticsBrightness;
#	endif
	return Finish(input, albedo * lighting, 0.0, alpha, coverage);
}
#else
float4 ShadeFlake(PS_INPUT input)
{
	uint type = input.Type & 0xFFu;
	bool snowy = (input.Type & 0x100u) != 0;
	float2 uv = input.TexCoord;
	float radiusSquared = dot(uv, uv);
	if (radiusSquared >= 1.0)
		discard;

	float shape;
	if (type == ParticleSim::TypeClod) {
		float lumpScale = snowy ? 2.3 : 1.7;
		float2 rotatedUV = float2(uv.x * 0.8 - uv.y * 0.6, uv.x * 0.6 + uv.y * 0.8);
		float lumps = Random::perlinNoise(float3(uv * lumpScale, input.Seed * 23.0)) * 0.7 + Random::perlinNoise(float3(rotatedUV * lumpScale * 2.1, input.Seed * 23.0 + 7.0)) * 0.3;
		float edge = snowy ? 0.66 + 0.3 * lumps : 0.76 + 0.22 * lumps;
		shape = saturate((edge - sqrt(radiusSquared)) * (snowy ? 3.5 : 6.0));
	} else if (type == ParticleSim::TypeDroplet) {
		shape = saturate((1.0 - radiusSquared) * 2.5);
	} else if (type == ParticleSim::TypeSnow && (input.Type & ParticleSim::FlagDrift)) {
		float streaks = Random::perlinNoise(float3(uv.x * 3.2, uv.y * 0.8, input.Seed * 17.0));
		float clumps = Random::perlinNoise(float3(uv * 1.4, input.Seed * 29.0 + 5.0));
		float falloff = 1.0 - radiusSquared;
		shape = falloff * sqrt(falloff) * saturate(0.45 + streaks * 1.1 + clumps * 0.5);
	} else {
		float noise = Random::perlinNoise(float3(uv * 1.7, input.Seed * 17.0)) * 0.5 + 0.5;
		float falloff = 1.0 - radiusSquared;
		shape = falloff * falloff * lerp(0.55, 1.25, noise);
	}

	float sceneDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(input.Position.xy, 0)));
	float softness = saturate((sceneDepth - input.ViewDepth) / max(input.Softness, 0.5));
	if (type == ParticleSim::TypeSnow && (input.Type & ParticleSim::FlagDrift))
		softness *= 1.0 - smoothstep(300.0, 900.0, sceneDepth - input.ViewDepth);
	float coverage = saturate(shape * softness);
	float alpha = saturate(coverage * input.Color.a);
	if (alpha <= 0.002)
		discard;

	float3 positionWS = input.WorldPosition;
	float3 viewDirection = normalize(positionWS);
	float3 lightDirection = SharedData::DirLightDirection.xyz;

	float3 ambient = GetSkyAmbient(positionWS, float3(0.0, 0.0, 1.0));
	float3 directional = GetSunlight(positionWS);

#if defined(EFFECTS11)
	if (SharedData::enbSettings.EnableParticle) {
		directional *= SharedData::enbSettings.ParticleLightingInfluence;
		ambient *= SharedData::enbSettings.ParticleAmbientInfluence;
	}
#endif

	float2 screenUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(input.Position.xy * FrameBuffer::DynamicResolutionParams2.xy * SharedData::BufferDim.zw);
	float shadow = GetSunShadow(positionWS, screenUV);

#if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled)
		directional *= ExponentialHeightFog::GetSunlightFogAttenuation(positionWS, FrameBuffer::CameraPosAdjust.xyz);
#endif

	float3 right = FrameBuffer::ViewToWorld(float3(1.0, 0.0, 0.0), false);
	float3 up = FrameBuffer::ViewToWorld(float3(0.0, 1.0, 0.0), false);
	float3 sphereNormal = normalize(right * input.SphereCoord.x + up * input.SphereCoord.y - viewDirection * sqrt(saturate(1.0 - radiusSquared)));

	float3 pointLighting = GetPointLighting(positionWS, input.Position.xy);
	float3 color;
	float3 highlight = 0.0;

	if (type == ParticleSim::TypeDroplet) {
		float fresnel = 0.02 + 0.98 * pow(1.0 - saturate(dot(-viewDirection, sphereNormal)), 5.0);
		float3 reflected = reflect(viewDirection, sphereNormal);
		float glint = min(pow(saturate(dot(reflected, lightDirection)), 64.0) * 33.0, 6.0) * fresnel;
		color = input.Color.rgb * (ambient * 0.6 + directional * shadow * 0.25 + pointLighting * 0.5) * (1.0 - fresnel);
		highlight = (ambient + pointLighting) * fresnel + directional * shadow * glint;
	} else if (type == ParticleSim::TypeClod) {
		float wrap = saturate(dot(sphereNormal, lightDirection) * 0.6 + 0.4);
		color = input.Color.rgb * (ambient + directional * shadow * wrap + pointLighting);
		if (snowy) {
			float3 reflected = reflect(viewDirection, sphereNormal);
			float specular = pow(saturate(dot(reflected, lightDirection)), 96.0);
			float fresnel = pow(1.0 - saturate(dot(-viewDirection, sphereNormal)), 3.0);
			highlight = directional * shadow * specular * 0.6 + ambient * fresnel * 0.1;
		}
	} else {
		const float g = 0.3;
		float cosTheta = dot(viewDirection, lightDirection);
		float denominator = 1.0 + g * g - 2.0 * g * cosTheta;
		float phase = lerp(1.0, (1.0 - g * g) / (denominator * sqrt(denominator)), 0.5);
		color = input.Color.rgb * (ambient + directional * shadow * phase + pointLighting);
		if (snowy) {
			float2 cellUV = uv * 6.0 + input.Seed * 37.0;
			float2 cell = floor(cellUV);
			float sparkle = step(0.93, ParticleSim::Hash(asuint(cell.x) * 73856093u ^ asuint(cell.y) * 19349663u, asuint(input.Seed)));
			sparkle *= 1.0 - smoothstep(0.08, 0.25, length(frac(cellUV) - 0.5));
			highlight = directional * shadow * sparkle * phase * 0.5;
		}
	}

	return Finish(input, color, highlight, alpha, coverage);
}

float4 ShadePixel(PS_INPUT input)
{
	float2 uvWidth = fwidth(input.TexCoord);
	float4 color;
	if ((input.Type & 0xFFu) == ParticleSim::TypeLeaf)
		color = ShadeLeaf(input, max(max(uvWidth.x, uvWidth.y), 1e-3));
	else
		color = ShadeFlake(input);
	return color;
}
#endif

// Weighted blended OIT (McGuire and Bavoil 2013): z^-1.2, times (front / z)^4 behind the pixel's front cloud depth so a dense cloud covers what lies behind it; the clamp keeps the RGBA16F sums finite.
float WBOITWeight(float viewDepth, float frontDepth)
{
	float behind = frontDepth > 0.0 ? viewDepth / frontDepth : 0.0;
	float relative = behind > 1.0 ? pow(behind, -4.0) : 1.0;
	return clamp(pow(16384.0 / max(viewDepth, 1.0), 1.2) * relative, 1e-3, 200.0);
}

struct PS_OUTPUT
{
	float4 Color : SV_Target0;
	float4 Revealage : SV_Target1;
};

#if defined(SMOKE_LIGHT)
float4 main(PS_INPUT input) : SV_Target0
{
	return float4(ShadeSmokeLight(input), 1.0);
}
#else
PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT output;
	OITDepth = input.ViewDepth;
	float4 color = ShadePixel(input);
	// Front depth for the min blend: a faint fragment reports itself further back, so the front moves continuously as fog thickens.
	if (ParticleSim::FrameFlags & ParticleSim::FrameFlagFrontPass) {
		float dense = smoothstep(0.05, 0.35, color.a);
		if (dense <= 0.0)
			discard;
		output.Color = OITDepth / dense;
		output.Revealage = 0.0;
		return output;
	}
	if (ParticleSim::FrameFlags & ParticleSim::FrameFlagWBOIT) {
		float weight = WBOITWeight(OITDepth, FrontDepth.Load(int3(input.Position.xy, 0)));
#if defined(MOUNTAIN_CLOUD)
		// Weighted by its nearness, the faintest wisp would repaint the clouds behind it and end in a hard outline, so smoke counts by its opacity alone.
		if (input.Type == ParticleSim::TypeFireSmoke)
			weight = 1.0;
#endif
		output.Color = color * weight;
	} else {
		output.Color = color;
	}
	output.Revealage = float4(Additive, color.a);
	return output;
}
#endif
