// SPDX-License-Identifier: MIT AND (LicenseRef-GPL-3.0-with-Modding-Exception WITH GPL-3.0-linking-source-exception)
// Original code Copyright (c) 2022 Ilya Perapechka (MIT), modifications GPL-3.0 with Modding Exception (see EXCEPTIONS.md)

#if defined(UNDERWATERMASK)

#	if defined(VSHADER)
struct VS_INPUT
{
	float4 Position: POSITION0;
};
#	endif

struct VS_OUTPUT
{
	float4 Position: SV_POSITION0;
};

#	ifdef VSHADER

VS_OUTPUT main(VS_INPUT input)
{
	VS_OUTPUT vsout;

#		ifdef REVERSE_Z
	float z = input.Position.z - min(1, 1e-4 * max(0, input.Position.z - 70000)) * 0.5;
#		else
	float z = min(1, 1e-4 * max(0, input.Position.z - 70000)) * 0.5 + input.Position.z;
#		endif
	vsout.Position = float4(input.Position.xy, z, 1);

	return vsout;
}
#	endif

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
	float4 Color: SV_Target0;
};

#	ifdef PSHADER
PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

	psout.Color = 1;

	return psout;
}
#	endif

#else

#	include "Common/FrameBuffer.hlsli"
#	include "Common/MotionBlur.hlsli"
#	include "Common/Permutation.hlsli"
#	include "Common/Random.hlsli"
#	include "Common/Shading.hlsli"
#	include "Common/ColorManagement.hlsli"
#	include "Common/BRDF.hlsli"
#	include "Common/LightDisk.hlsli"
#	include "Common/Game.hlsli"

#	define WATER

#	if defined(SPECULAR) || defined(UNDERWATER)
// WADING is undefined in pixel builds (read from the descriptor): `defined(WADING)` there is always false.
#		define WADING_RT
#		if defined(PSHADER)
#			undef WADING
#		endif
#	endif

#	if defined(PHYSICAL_WATER) && defined(PSHADER)
// Physical Water's pixel shaders read these flags from the draw's descriptor (PhysicalWater/WaterSurface.hlsli),
// so every water draw of a technique shares one pixel shader; the vertex shaders keep them.
#		undef VC
#		undef NORMAL_TEXCOORD
#		undef REFRACTIONS
#		undef DEPTH
#		undef VERTEX_ALPHA_DEPTH
#		undef FLOWMAP
#		undef BLEND_NORMALS
#	endif

#	include "Common/SharedData.hlsli"
#	if defined(EXTENDED_HORIZON)
#		include "Common/ExtendedHorizon.hlsli"
#	endif

// UNIFIED_WATER only means the feature is loaded. WaterFlowmapAtlas is set per draw once its ObjectUV and
// CellTexCoordOffset hold flowmap atlas values, so interior water and draws before the atlas loads keep vanilla UVs.
#	if defined(UNIFIED_WATER)
static const bool useFlowmapAtlas = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::WaterFlowmapAtlas) != 0;
#	else
static const bool useFlowmapAtlas = false;
#	endif

#	if defined(VC)
// Vertex-coloured streams keep native distance blending and per-vertex fog.
static const bool useUnifiedSurface = false;
#	else
// Native and replacement tiles meet at cell edges and must share distance and fog interpolation.
static const bool useUnifiedSurface = useFlowmapAtlas;
#	endif

#	if defined(VSHADER)
struct VS_INPUT
{
#		if defined(SPECULAR) || defined(UNDERWATER) || defined(STENCIL) || defined(SIMPLE)
	float4 Position: POSITION0;
#			if defined(NORMAL_TEXCOORD)
	float2 TexCoord0: TEXCOORD0;
#			endif
#			if defined(VC)
	float4 Color: COLOR0;
#			endif
#		endif

#		if defined(LOD)
	float4 Position: POSITION0;
#			if defined(VC)
	float4 Color: COLOR0;
#			endif
#		endif
};
#	endif

#	if defined(PHYSICAL_WATER) && (defined(SPECULAR) || defined(UNDERWATER) || defined(STENCIL))
#		include "PhysicalWater/WaterVertex.hlsli"
#	else
struct VS_OUTPUT
{
#		if defined(SPECULAR) || defined(UNDERWATER)
	float4 HPosition: SV_POSITION0;
	float4 FogParam: COLOR0;
	float4 WPosition: TEXCOORD0;
	float4 TexCoord1: TEXCOORD1;
	float4 TexCoord2: TEXCOORD2;
#			if defined(WADING_RT) || defined(WADING) || (defined(FLOWMAP) && (defined(REFRACTIONS) || defined(BLEND_NORMALS))) || (defined(VERTEX_ALPHA_DEPTH) && defined(VC)) || ((defined(SPECULAR) && NUM_SPECULAR_LIGHTS == 0) && defined(FLOWMAP) /*!defined(NORMAL_TEXCOORD) && !defined(BLEND_NORMALS) && !defined(VC)*/)
	float4 TexCoord3: TEXCOORD3;
#			endif
#			if defined(FLOWMAP)
	nointerpolation float2 TexCoord4: TEXCOORD4;
#			endif
#			if NUM_SPECULAR_LIGHTS == 0
	float4 MPosition: TEXCOORD5;
#			endif
#		endif

#		if defined(SIMPLE)
	float4 HPosition: SV_POSITION0;
	float4 FogParam: COLOR0;
	float4 WPosition: TEXCOORD0;
	float4 TexCoord1: TEXCOORD1;
	float4 TexCoord2: TEXCOORD2;
	float4 MPosition: TEXCOORD5;
#		endif

#		if defined(LOD)
	float4 HPosition: SV_POSITION0;
	float4 FogParam: COLOR0;
	float4 WPosition: TEXCOORD0;
	float4 TexCoord1: TEXCOORD1;
#		endif

#		if defined(STENCIL)
	float4 HPosition: SV_POSITION0;
	float4 WorldPosition: POSITION1;
	float4 PreviousWorldPosition: POSITION2;
#		endif

	float4 NormalsScale: TEXCOORD8;
};
#	endif

#	ifdef VSHADER

cbuffer PerTechnique : register(b0)
{
	float4 QPosAdjust : packoffset(c0);
};

cbuffer PerMaterial : register(b1)
{
	float4 VSFogParam : packoffset(c0);
	float4 VSFogNearColor : packoffset(c1);
	float4 VSFogFarColor : packoffset(c2);
	float4 NormalsScroll0 : packoffset(c3);
	float4 NormalsScroll1 : packoffset(c4);
	float4 NormalsScale : packoffset(c5);
};

cbuffer PerGeometry : register(b2)
{
	row_major float4x4 World : packoffset(c0);
	row_major float4x4 PreviousWorld : packoffset(c4);
	row_major float4x4 WorldViewProj : packoffset(c8);
	float3 ObjectUV : packoffset(c12);
	float4 CellTexCoordOffset : packoffset(c13);
};

VS_OUTPUT main(VS_INPUT input)
{
	VS_OUTPUT vsout = (VS_OUTPUT)0;

	vsout.NormalsScale = NormalsScale;

	float4 inputPosition = float4(input.Position.xyz, 1.0);
	float4 worldPos = mul(World, inputPosition);
	float4 worldViewPos = mul(WorldViewProj, inputPosition);

	const bool reverseProjection = FrameBuffer::IsReverseProjection();
	float heightMult = min((1.0 / 10000.0) * max(FrameBuffer::ToStandardClipZ(worldViewPos, reverseProjection) - 70000, 0), 1);

	vsout.HPosition.xy = worldViewPos.xy;
	vsout.HPosition.z = reverseProjection ? worldViewPos.z - heightMult * 0.5 : heightMult * 0.5 + worldViewPos.z;
	vsout.HPosition.w = worldViewPos.w;

#		if defined(EXTENDED_HORIZON)
	if (ExtendedHorizon::Enabled())
		vsout.HPosition.z = reverseProjection ? max(vsout.HPosition.z, vsout.HPosition.w * ExtendedHorizon::FoldedDepthReversed) : min(vsout.HPosition.z, vsout.HPosition.w * ExtendedHorizon::FoldedDepthStandard);
#		endif

#		if defined(STENCIL)
	vsout.WorldPosition = worldPos;
	vsout.PreviousWorldPosition = mul(PreviousWorld, inputPosition);
#		else

	float fogDistanceFactor = min(VSFogFarColor.w, pow(saturate(length(FrameBuffer::ToStandardClip(worldViewPos)) * VSFogParam.y - VSFogParam.x), NormalsScale.w));
	vsout.FogParam.xyz = lerp(ColorManagement::SRGBToWorking(VSFogNearColor.xyz), ColorManagement::SRGBToWorking(VSFogFarColor.xyz), fogDistanceFactor);
	vsout.FogParam.w = fogDistanceFactor;

	vsout.WPosition.xyz = worldPos.xyz;
	vsout.WPosition.w = length(worldPos.xyz);

#			if defined(LOD)
	float4 posAdjust =
		ObjectUV.x ? 0.0 : (QPosAdjust.xyxy + worldPos.xyxy) / NormalsScale.xxyy;

	vsout.TexCoord1.xyzw = NormalsScroll0 + posAdjust;
#			else
#				if !defined(SPECULAR) || (NUM_SPECULAR_LIGHTS == 0)
	vsout.MPosition.xyzw = inputPosition.xyzw;
#				endif

	float2 posAdjust = worldPos.xy + QPosAdjust.xy;

	float2 scrollAdjust1 = posAdjust / NormalsScale.xx;
	float2 scrollAdjust2 = posAdjust / NormalsScale.yy;
	float2 scrollAdjust3 = posAdjust / NormalsScale.zz;

#				if defined(UNIFIED_WATER) && defined(NORMAL_TEXCOORD)
	float2 cellShift = float2(floor(ObjectUV.z * 0.5), floor((ObjectUV.z - 1.0) * 0.5));
	float2 scaledUV = input.TexCoord0.xy * ObjectUV.z - cellShift;
#				endif

#				if !(defined(FLOWMAP) && (defined(REFRACTIONS) || defined(BLEND_NORMALS) || defined(DEPTH) || NUM_SPECULAR_LIGHTS == 0))
#					if defined(NORMAL_TEXCOORD)
	float3 normalsScale = 0.001 * NormalsScale.xyz;
	if (ObjectUV.x) {
		scrollAdjust1 = input.TexCoord0.xy / normalsScale.xx;
		scrollAdjust2 = input.TexCoord0.xy / normalsScale.yy;
		scrollAdjust3 = input.TexCoord0.xy / normalsScale.zz;
	}
#					else
	if (ObjectUV.x) {
		scrollAdjust1 = 0.0;
		scrollAdjust2 = 0.0;
		scrollAdjust3 = 0.0;
	}
#					endif
#				endif

	vsout.TexCoord1 = 0.0;
	vsout.TexCoord2 = 0.0;
#				if defined(WADING_RT)
	vsout.TexCoord3 = 0.0;
#				endif
#				if defined(FLOWMAP)
#					if !(((defined(SPECULAR) || NUM_SPECULAR_LIGHTS == 0) || (defined(UNDERWATER) && defined(REFRACTIONS))) && !defined(NORMAL_TEXCOORD))
#						if defined(BLEND_NORMALS)
	vsout.TexCoord1.xy = NormalsScroll0.xy + scrollAdjust1;
	vsout.TexCoord1.zw = NormalsScroll0.zw + scrollAdjust2;
	vsout.TexCoord2.xy = NormalsScroll1.xy + scrollAdjust3;
#						else
	vsout.TexCoord1.xy = NormalsScroll0.xy + scrollAdjust1;
	vsout.TexCoord1.zw = 0.0;
	vsout.TexCoord2.xy = 0.0;
#						endif
#					endif
#					if !defined(NORMAL_TEXCOORD)
	vsout.TexCoord3 = 0.0;
#					elif defined(WADING)
#						if defined(UNIFIED_WATER)
	if (useFlowmapAtlas) {
		float2 wadingUV = (input.TexCoord0.xy - 0.5f) * 0.5f;
		vsout.TexCoord2.zw = (CellTexCoordOffset.xy + wadingUV) / ObjectUV.xy;
		vsout.TexCoord3.xy = CellTexCoordOffset.zw + wadingUV;
	} else
#						endif
	{
		vsout.TexCoord2.zw = ((-0.5 + input.TexCoord0.xy) * 0.1 + CellTexCoordOffset.xy) +
		                     float2(CellTexCoordOffset.z, -CellTexCoordOffset.w + ObjectUV.x) / ObjectUV.xx;
		vsout.TexCoord3.xy = -0.25 + (input.TexCoord0.xy * 0.5 + ObjectUV.yz);
	}
	vsout.TexCoord3.zw = input.TexCoord0.xy;
#					elif (defined(REFRACTIONS) || NUM_SPECULAR_LIGHTS == 0 || defined(BLEND_NORMALS))
#						if defined(UNIFIED_WATER)
	if (useFlowmapAtlas) {
		float2 dims = float2(ObjectUV.x, ObjectUV.y);
		vsout.TexCoord2.zw = (CellTexCoordOffset.xy + scaledUV) / dims;
		vsout.TexCoord3.xy = CellTexCoordOffset.zw + scaledUV;
		vsout.TexCoord3.zw = scaledUV;
	} else
#						endif
	{
		vsout.TexCoord2.zw = (CellTexCoordOffset.xy + input.TexCoord0.xy) / ObjectUV.xx;
		vsout.TexCoord3.xy = CellTexCoordOffset.zw + input.TexCoord0.xy;
		vsout.TexCoord3.zw = input.TexCoord0.xy;
	}
#					endif
	vsout.TexCoord4 = ObjectUV.xy;
#				else
	vsout.TexCoord1.xy = NormalsScroll0.xy + scrollAdjust1;
	vsout.TexCoord1.zw = NormalsScroll0.zw + scrollAdjust2;
	vsout.TexCoord2.xy = NormalsScroll1.xy + scrollAdjust3;
	vsout.TexCoord2.z = worldViewPos.w;
	vsout.TexCoord2.w = 0;
#					if (defined(WADING) || (defined(VERTEX_ALPHA_DEPTH) && defined(VC)))
	vsout.TexCoord3 = 0.0;
#						if (defined(NORMAL_TEXCOORD) && ((!defined(BLEND_NORMALS) && !defined(VERTEX_ALPHA_DEPTH)) || defined(WADING)))
	vsout.TexCoord3.xy = input.TexCoord0;
#						endif
#						if defined(VERTEX_ALPHA_DEPTH) && defined(VC)
	vsout.TexCoord3.z = input.Color.w;
#						endif
#					endif
#				endif
#			endif
#		endif

	return vsout;
}

#	endif

typedef VS_OUTPUT PS_INPUT;

struct PS_OUTPUT
{
#	if defined(UNDERWATER) || defined(SIMPLE) || defined(LOD) || defined(SPECULAR)
	float4 Lighting: SV_Target0;
#	endif

#	if defined(STENCIL)
	float4 WaterMask: SV_Target0;
	float2 MotionVector: SV_Target1;
#	endif
};

#	ifdef PSHADER

SamplerState ReflectionSampler : register(s0);
SamplerState RefractionSampler : register(s1);
SamplerState DisplacementSampler : register(s2);
SamplerState CubeMapSampler : register(s3);
SamplerState Normals01Sampler : register(s4);
SamplerState Normals02Sampler : register(s5);
SamplerState Normals03Sampler : register(s6);
SamplerState DepthSampler : register(s7);
SamplerState FlowMapSampler : register(s8);
SamplerState FlowMapNormalsSampler : register(s9);
SamplerState SSRReflectionSampler : register(s10);
SamplerState RawSSRReflectionSampler : register(s11);
#		if defined(PHYSICAL_SKY)
SamplerState ApSampler : register(s13);
#		endif

Texture2D<float4> ReflectionTex : register(t0);
Texture2D<float4> RefractionTex : register(t1);
Texture2D<float4> DisplacementTex : register(t2);
TextureCube<float4> CubeMapTex : register(t3);
Texture2D<float4> Normals01Tex : register(t4);
Texture2D<float4> Normals02Tex : register(t5);
Texture2D<float4> Normals03Tex : register(t6);
Texture2D<float4> DepthTex : register(t7);
Texture2D<float4> FlowMapTex : register(t8);
Texture2D<float4> FlowMapNormalsTex : register(t9);
Texture2D<float4> SSRReflectionTex : register(t10);
Texture2D<float4> RawSSRReflectionTex : register(t11);

#		if defined(PARTICLE_SIM)
Texture2D<float2> BloodDyeTex : register(t13);

cbuffer BloodDyePerFrame : register(b10)
{
	float4 BloodDyeParams;
};

float3 ApplyBloodDye(float3 color, float2 worldPosition)
{
	[branch] if (BloodDyeParams.w > 0.0)
	{
		float2 uv = (worldPosition - BloodDyeParams.xy) / BloodDyeParams.z + 0.5;
		[branch] if (all(uv > 0.0) && all(uv < 1.0))
		{
			uint width, height;
			BloodDyeTex.GetDimensions(width, height);
			float2 texel = uv * float2(width, height) - 0.5;
			int2 corner = int2(floor(texel));
			float2 blend = texel - corner;
			float2 dye = lerp(lerp(BloodDyeTex.Load(int3(corner, 0)), BloodDyeTex.Load(int3(corner + int2(1, 0), 0)), blend.x),
				lerp(BloodDyeTex.Load(int3(corner + int2(0, 1), 0)), BloodDyeTex.Load(int3(corner + int2(1, 1), 0)), blend.x), blend.y);
			float2 amount = 1.0 - exp(-max(dye, 0.0) * 1.25);
			float luminance = dot(color, float3(0.2126, 0.7152, 0.0722));
			color = lerp(color, color * float3(0.75, 0.06, 0.05) + luminance * float3(0.3, 0.004, 0.004), amount.x);
			color = lerp(color, color * float3(0.3, 0.6, 0.06) + luminance * float3(0.1, 0.16, 0.01), amount.y);
		}
	}
	return color;
}
#		endif

cbuffer PerTechnique : register(b0)
{
	float4 VPOSOffset : packoffset(c0);  // inverse main render target width and height in xy, 0 in zw
	float4 PosAdjust : packoffset(c1);   // inverse framebuffer range in w
	float4 CameraDataWater : packoffset(c2);
	float4 SunDir : packoffset(c3);
	float4 SunColor : packoffset(c4);
}

cbuffer PerMaterial : register(b1)
{
	float4 ShallowColor : packoffset(c0);
	float4 DeepColor : packoffset(c1);
	float4 ReflectionColor : packoffset(c2);
	float4 FresnelRI : packoffset(c3);    // Fresnel amount in x, specular power in z
	float4 BlendRadius : packoffset(c4);  // flowmap scale in y, specular radius in z
	float4 VarAmounts : packoffset(c5);   // Sun specular power in x, reflection amount in y, alpha in z, refraction magnitude in w
	float4 NormalsAmplitude : packoffset(c6);
	float4 WaterParams : packoffset(c7);   // noise falloff in x, reflection magnitude in y, sun sparkle power in z, framebuffer range in w
	float4 FogNearColor : packoffset(c8);  // above water fog amount in w
	float4 FogFarColor : packoffset(c9);
	float4 FogParam : packoffset(c10);      // above water fog distance far in z, above water fog range in w
	float4 DepthControl : packoffset(c11);  // depth reflections factor in x, depth refractions factor in y, depth normals factor in z, depth specular lighting factor in w
	float4 SSRParams : packoffset(c12);     // fWaterSSRIntensity in x, fWaterSSRBlurAmount in y, inverse main render target width and height in zw
	float4 SSRParams2 : packoffset(c13);    // fWaterSSRNormalPerturbationScale in x
}

cbuffer PerGeometry : register(b2)
{
	float4x4 TextureProj : packoffset(c0);
	float4 ReflectPlane[1] : packoffset(c4);
	float4 ProjData : packoffset(c5);
	float4 LightPos[8] : packoffset(c6);
	float4 LightColor[8] : packoffset(c14);
}

#		define SampColorSampler Normals01Sampler
#		define LinearSampler Normals01Sampler

static const float WATER_F0 = 0.02f;
static const float WATER_SUN_ANGULAR_RADIUS = 0.00465f;

float GetWaterProjectedSolidAngle(float cosAngularRadius)
{
	return max(Math::PI * (1.0f - cosAngularRadius * cosAngularRadius), EPSILON_DIVISION);
}

float GetWaterLightDiskCos()
{
	float cosAngularRadius = cos(WATER_SUN_ANGULAR_RADIUS);
#		if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled)
		cosAngularRadius = cos(SharedData::physSkyData.diskAngularRadius.w);
#		endif
	return cosAngularRadius;
}

/** @brief Physical Sky switches water to a fixed-F0 fresnel and a sun disk highlight; otherwise the water form's values apply. */
bool UsePhysicalWaterReflections()
{
#		if defined(PHYSICAL_SKY)
	return SharedData::physSkyData.enabled != 0;
#		else
	return false;
#		endif
}

float GetWaterFresnel(float cosTheta)
{
	return BRDF::F_Schlick(WATER_F0.xxx, saturate(cosTheta)).x;
}

float GetWaterDirectSpecularScale()
{
	return Color::PBRLightingCompensation * Color::PBRLightingScale;
}

float GetWaterDeltaLightDistributionFromCos(float3 normal, float3 viewDirection, float3 lightDirection, float cosAngularRadius)
{
	float3 V = -viewDirection;
	float3 R = reflect(viewDirection, normal);

	float NdotV = saturate(dot(normal, V));
	float lightMask = step(cosAngularRadius, dot(R, lightDirection));

	return lightMask * GetWaterFresnel(NdotV) / GetWaterProjectedSolidAngle(cosAngularRadius);
}

#		if defined(SKYLIGHTING)
#			include "Skylighting/Skylighting.hlsli"
#		endif

#		if defined(EXP_HEIGHT_FOG)
#			include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#		endif

#		if defined(PHYSICAL_SKY)
#			include "PhysicalSky/Common.hlsli"
#		endif

#		if defined(EXTENDED_HORIZON) && (defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG))
#			include "Common/ViewMedium.hlsli"

/**
 * @brief Adds the view medium between where the scene depth puts this water and where it really is.
 *
 * The medium composite after water (ViewAtmosphere/Composite.cs.hlsl) fogs each pixel at the distance its
 * scene depth gives. With Extended Horizon that falls short of the water's true distance in two places: water past
 * the far plane is folded onto it (ExtendedHorizon::FoldedDepth), and on a triangle that crosses the far plane the
 * folded vertices also pull in the interpolated depth of the fragments in front of it. The skirt's tiles are
 * large, so that reaches well inside the far plane. This applies the medium from the stored point out to the
 * water itself; the composite's camera-to-stored part then completes it to the medium at the true distance:
 * (c * Tseg + Lseg) * Tnear + Lnear = c * Tfar + Lfar.
 *
 * @param color Water color before the medium, in scene space
 * @param worldPosition Camera-relative world position of the water
 * @param storedDepth The depth this fragment writes (SV_Position.z), which the composite reads back
 * @param screenUV Screen position of the pixel
 * @return Water color with the medium the stored depth misses applied
 */
float3 ApplyFarWaterMedium(float3 color, float3 worldPosition, float storedDepth, float2 screenUV)
{
	// Where the composite reconstructs this pixel from its stored depth
	const float4 clip = mul(FrameBuffer::CameraViewProj, float4(worldPosition, 1));
	float4 stored = mul(FrameBuffer::CameraViewProjInverse, float4(clip.xy / clip.w, storedDepth, 1));
	stored.xyz /= stored.w;

	// Only where the stored point falls measurably short of the water (about 0.2%); everywhere else the two
	// agree to depth rounding
	if (dot(stored.xyz, stored.xyz) * 1.004 >= dot(worldPosition, worldPosition))
		return color;

	const ViewAtmosphere::Medium nearMedium = ViewMedium::SampleHeightMedium(stored.xyz, screenUV, LinearSampler);
	const ViewAtmosphere::Medium farMedium = ViewMedium::SampleHeightMedium(worldPosition, screenUV, LinearSampler);

	// Where the near stretch is opaque the composite hides the water anyway, so skip the division
	const float3 seen = step(1e-4, nearMedium.transmittance);
	const float3 nearT = max(nearMedium.transmittance, 1e-4);
	const float3 segmentT = lerp(1.0, saturate(farMedium.transmittance / nearT), seen);
	const float3 segmentL = seen * max(farMedium.luminance - nearMedium.luminance, 0.0) / nearT;
	return ColorManagement::SceneColor::ScaleAndAddLinear(color, segmentT, segmentL);
}
#		endif

#		include "Common/ShadowSampling.hlsli"

#		if defined(SNOW_COVER)
#			include "IceCover/IceCover.hlsli"

float GetIceFlow(PS_INPUT input)
{
#			if defined(PHYSICAL_WATER) && (defined(SPECULAR) || defined(UNDERWATER))
	float flow = 0.0;
	[branch] if (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Flowmap)
		flow = FlowMapTex.SampleLevel(FlowMapSampler, input.TexCoord2.zw, 0).w;
	return flow;
#			elif defined(FLOWMAP) && (defined(SPECULAR) || defined(UNDERWATER))
	return FlowMapTex.SampleLevel(FlowMapSampler, input.TexCoord2.zw, 0).w;
#			else
	return 0.0;
#			endif
}
#		endif

#		if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
float GetWaterFogFade()
{
#			if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled) {
		return ExponentialHeightFog::GetVanillaFogFade(PosAdjust.w);
	}
#			endif
	return PosAdjust.w;
}

#			if defined(FLOWMAP) || (defined(PHYSICAL_WATER) && (defined(SPECULAR) || defined(UNDERWATER)))

/**
 * Structure containing complete flowmap information
 */
struct FlowmapData
{
	float4 color;       // Raw flowmap color (R=flow_x, G=flow_y, B=flow_strength, A=flow_mask)
	float2 flowVector;  // Flow vector (coordinate space depends on source function)
};

/**
 * Gets raw flowmap data before UV-space coordinate transformation
 *
 * @param input Pixel shader input containing texture coordinates
 * @param uvShift UV offset for sampling the flowmap texture
 * @return FlowmapData with raw components:
 *         - color: Raw flowmap texture sample (RG=rotation, B=strength, A=mask)
 *         - flowVector: Base flow vector before any coordinate transformation
 *                      Ready for direct application of rotation matrix for world positioning
 *
 * @details This function provides flowmap data in its original coordinate space, suitable
 *          for world-space positioning effects (like ripple movement). The flowVector has
 *          NOT been transformed for UV-space normal sampling - that transformation is only
 *          applied in GetFlowmapDataUV() which uses transpose for UV coordinate perturbation.
 *
 *          Use this function when you need to apply the rotation matrix directly for
 *          world-space effects without needing to reverse any existing transformations.
 *
 * @see GetFlowmapDataUV() for UV-space normal sampling (applies transpose transformation)
 */
FlowmapData GetFlowmapDataTextureSpace(PS_INPUT input, float2 uvShift)
{
	FlowmapData data;
	data.color = FlowMapTex.SampleLevel(FlowMapSampler, input.TexCoord2.zw + uvShift, 0);
	data.flowVector = (64 * input.TexCoord3.xy) * sqrt(1.01 - data.color.z);
	// NOTE: flowVector is NOT transformed yet - this is the raw vector before rotation matrix
	return data;
}
/**
 * Samples flowmap texture and calculates UV-space flow data for texture sampling
 *
 * @param input Pixel shader input containing texture coordinates and world position data
 * @param uvShift UV offset for sampling the flowmap texture (used for animation/variation)
 * @return FlowmapData Complete flowmap information with UV-space flow vector
 *
 * @details This function:
 *          - Samples the flowmap texture at the specified UV coordinates
 *          - Decodes flow direction from RG channels (remapped from [0,1] to [-1,1])
 *          - Calculates flow strength using the blue channel with sqrt falloff
 *          - Applies transpose rotation matrix to transform flow direction to UV space
 *          - Scales flow vector by world position and strength factors
 *
 * @note Flowmap format:
 *       - Red channel: Flow direction X component (0.5 = no flow, 0/1 = negative/positive flow)
 *       - Green channel: Flow direction Y component (0.5 = no flow, 0/1 = negative/positive flow)
 *       - Blue channel: Flow strength (0 = no flow, 1 = maximum flow)
 *       - Alpha channel: Flow mask/intensity multiplier
 */
FlowmapData GetFlowmapDataUV(PS_INPUT input, float2 uvShift)
{
	FlowmapData data = GetFlowmapDataTextureSpace(input, uvShift);
	float2 flowSinCos = data.color.xy * 2 - 1;
	float2x2 flowRotationMatrix = float2x2(flowSinCos.x, flowSinCos.y, -flowSinCos.y, flowSinCos.x);
	data.flowVector = mul(transpose(flowRotationMatrix), data.flowVector);
	return data;
}
// ----------------------------------------------------------------
// Flowmap Parallax Functions
// ----------------------------------------------------------------

/**
 * Samples height from flowmap texture using the same 4-sample blend as flowmap normals
 * This ensures height transitions match the normal transitions exactly
 *
 * @param input PS_INPUT for flowmap coordinate access
 * @param normalMul The blend weights from the flowmap system (same as used for normals)
 * @param uvShift The UV shift value (1 / (128 * flowmapDimensions))
 * @param mipLevel Mip level for texture sampling
 */
float GetFlowmapHeightBlended(PS_INPUT input, float2 normalMul, float2 uvShift, float mipLevel)
{
	// Sample height using the EXACT same UV computation as GetFlowmapNormal
	// This ensures the height blending matches the normal blending perfectly

	// Sample 0: uvShift, multiplier=9.92, offset=0
	FlowmapData flowData0 = GetFlowmapDataUV(input, uvShift);
	float2 uv0 = 0 + (flowData0.flowVector - float2(9.92 * ((0.001 * ReflectionColor.w) * flowData0.color.w), 0));
	float height0 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv0, mipLevel).w;

	// Sample 1: float2(0, uvShift.y), multiplier=10.64, offset=0.27
	FlowmapData flowData1 = GetFlowmapDataUV(input, float2(0, uvShift.y));
	float2 uv1 = 0.27 + (flowData1.flowVector - float2(10.64 * ((0.001 * ReflectionColor.w) * flowData1.color.w), 0));
	float height1 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv1, mipLevel).w;

	// Sample 2: 0.0.xx, multiplier=8, offset=0
	FlowmapData flowData2 = GetFlowmapDataUV(input, 0.0.xx);
	float2 uv2 = 0 + (flowData2.flowVector - float2(8 * ((0.001 * ReflectionColor.w) * flowData2.color.w), 0));
	float height2 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv2, mipLevel).w;

	// Sample 3: float2(uvShift.x, 0), multiplier=8.48, offset=0.62
	FlowmapData flowData3 = GetFlowmapDataUV(input, float2(uvShift.x, 0));
	float2 uv3 = 0.62 + (flowData3.flowVector - float2(8.48 * ((0.001 * ReflectionColor.w) * flowData3.color.w), 0));
	float height3 = FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, uv3, mipLevel).w;

	// Use the EXACT same blending formula as flowmap normals
	float blendedHeight =
		normalMul.y * (normalMul.x * height2 + (1 - normalMul.x) * height3) +
		(1 - normalMul.y) * (normalMul.x * height1 + (1 - normalMul.x) * height0);

	return blendedHeight;
}

// Keep this for compatibility - just forwards to the proper function
float GetFlowmapHeightBarycentric(PS_INPUT input, float2 flowmapDimensions, float2 baseUV, float mipLevel)
{
	// This is now unused - we use GetFlowmapHeightBlended directly
	return FlowMapNormalsTex.SampleLevel(FlowMapNormalsSampler, baseUV, mipLevel).w;
}

/**
 * Computes mip level from continuous (non-flowmapped) UVs.
 * Flow-rotated UVs have discontinuous ddx/ddy and must not be used for LOD.
 */
float GetFlowmapMipLevel(float2 baseUV)
{
	float2 textureDims;
	FlowMapNormalsTex.GetDimensions(textureDims.x, textureDims.y);

	float2 texCoordsPerSize = baseUV * textureDims;
	float2 dxSize = ddx(texCoordsPerSize);
	float2 dySize = ddy(texCoordsPerSize);
	float2 dTexCoords = dxSize * dxSize + dySize * dySize;
	float minTexCoordDelta = max(dTexCoords.x, dTexCoords.y);
	return max(0.5 * log2(minTexCoordDelta), 0);
}

/**
 * Samples height from flowmap texture (riverflow.dds alpha channel)
 * Uses the same UV calculation as GetFlowmapNormal for consistency
 */

/**
 * Generates flowmap-based normal (no parallax - flowmap normals are not parallax-shifted).
 * Mip LOD uses non-flowmapped TexCoord3 derivatives — flow-rotated UVs break hardware/manual
 * mip selection (stuck mip 0 shimmer, or excessive LOD + UV shrink that flattens normals).
 */
float3 GetFlowmapNormal(PS_INPUT input, float2 uvShift, float multiplier, float offset, float2 dx, float2 dy)
{
	FlowmapData flowData = GetFlowmapDataUV(input, uvShift);
	float2 uv = offset + (flowData.flowVector - float2(multiplier * ((0.001 * ReflectionColor.w) * flowData.color.w), 0));

	// Match UV footprint: flowVector scales by this (see GetFlowmapDataTextureSpace)
	float flowStrength = sqrt(1.01 - flowData.color.z);
	float mipScale = exp2(SharedData::MipBias) * flowStrength;

	return float3(FlowMapNormalsTex.SampleGrad(FlowMapNormalsSampler, uv, dx * mipScale, dy * mipScale).xy, flowData.color.z);
}

/**
 * Gets flowmap data with world-space flow vector for positioning effects
 *
 * @param input Pixel shader input containing texture coordinates
 * @param uvShift UV offset for flowmap sampling (used for animation phases)
 * @return FlowmapData Complete flowmap information with world-space flow vector
 *
 * @details This function:
 *          - Samples raw flowmap data (before UV-space transformations)
 *          - Decodes flow direction from flowmap RG channels
 *          - Applies component-wise directional transformation
 *          - Returns complete flowmap data with world-space flow vector
 *
 * @note Use this for effects that need to move with water current (ripples, debris, foam, etc.)
 *       For UV-space normal sampling, use GetFlowmapDataUV() instead
 */
FlowmapData GetFlowmapDataWorldSpace(PS_INPUT input, float2 uvShift)
{
	FlowmapData data = GetFlowmapDataTextureSpace(input, uvShift);
	float2 flowDirection = -(data.color.xy * 2 - 1);    // Decode direction with 180° correction
	data.flowVector = data.flowVector * flowDirection;  // Transform to world space
	return data;
}

/**
 * Converts existing texture-space flowmap data to world-space (avoids duplicate sampling)
 *
 * @param textureSpaceData FlowmapData from GetFlowmapDataTextureSpace()
 * @return FlowmapData Complete flowmap data with world-space flow vector
 *
 * @note Use this overload when you already have texture-space flowmap data to avoid duplicate texture sampling
 */
FlowmapData GetFlowmapDataWorldSpace(FlowmapData textureSpaceData)
{
	FlowmapData data = textureSpaceData;
	float2 flowDirection = -(data.color.xy * 2 - 1);    // Decode direction with 180° correction
	data.flowVector = data.flowVector * flowDirection;  // Transform to world space
	return data;
}
#			endif

#			if defined(LOD)
#				undef WATER_EFFECTS
#				undef WETNESS_EFFECTS
#			endif

// Physical Water lights still water with simulated waves, which leave nothing for the noise parallax to shift
#			if defined(WATER_EFFECTS) && !defined(VC) && !defined(PHYSICAL_WATER)
#				define WATER_PARALLAX
#				include "WaterEffects/WaterParallax.hlsli"
#			endif

#			if defined(PHYSICAL_WATER)
#				include "PhysicalWater/PhysicalWater.hlsli"
#			endif

#			if defined(DYNAMIC_CUBEMAPS)
#				include "DynamicCubemaps/DynamicCubemaps.hlsli"
#				include "RadianceCascades/ForwardProbes.hlsli"

static const float kProbeLitMaxRatio = 2.0;  // most the probes may brighten the cubemap
static const uint kProbeLitDebugView = 2;    // Mirrors WaterCustomization::kProbeLitDebugView.

// Ambient-cube view of a cubemap along d: its last mip holds per-face averages, the same quantity
// Radiance Cascades' probes store per face, so the two compare like for like.
float3 CubemapAmbientCube(TextureCube<float3> cube, float3 d)
{
	uint width, height, levels;
	cube.GetDimensions(0, width, height, levels);
	const float lod = levels - 1.0;
	const float3 w = d * d;
	float3 L = w.x * cube.SampleLevel(CubeMapSampler, float3(d.x >= 0 ? 1 : -1, 0, 0), lod);
	L += w.y * cube.SampleLevel(CubeMapSampler, float3(0, d.y >= 0 ? 1 : -1, 0), lod);
	L += w.z * cube.SampleLevel(CubeMapSampler, float3(0, 0, d.z >= 0 ? 1 : -1), lod);
	return L;
}

// The cubemap is captured once at the camera, so where the traced and screen-space reflections run
// out (screen edges, behind objects standing in the water) it shows the right detail at the wrong
// brightness: open sky under a bridge or an overhang. Radiance Cascades' probes know the light
// at the water along R, but only as a wide lobe, too blurry to show on a mirror. So the cubemap keeps
// its detail and takes the probes' brightness and tint: it is scaled by the probes over its own
// ambient cube along R.
// The far layer, Radiance Cascades' outdoor radiance cache on Skylighting's grid, is read at the water
// along R. It holds bounce light plus FarSky of the sky: a probe ray that escapes to the sky carries
// the rest of it nowhere, so that share comes from the game's ambient, as much of it as Skylighting
// says reaches the water. Without it the probes would scale open-water reflections toward black.
// Indoors and past the far layer's edge the plain cubemap is left.
float3 ProbeLitCubemap(float3 cubemapColor, float3 cubemapAmbient, float3 positionWS, float3 R, float skyVisibility)
{
	const uint mode = SharedData::waterCustomizationSettings.ProbeLitFallback;
	const bool debugView = mode == kProbeLitDebugView;
	// One exit: fxc reports early returns from branches as possibly uninitialized results
	float3 result = cubemapColor;
	[branch] if (mode != 0)
	{
		const bool farLayer = ForwardProbes::FarAvailable();
		float4 probe = 0.0;    // rgb: light along R, premultiplied by a, the share of it the far layer covers
		float skyShare = 0.0;  // share of the light along R whose sky the far layer leaves out
		[branch] if (farLayer)
		{
			probe = ForwardProbes::FarLight(positionWS, float3(0, 0, 1), R, CubeMapSampler);
			skyShare = probe.a * saturate(1.0 - SharedData::radianceCascadesSettings.FarSky);
		}
		[branch] if (skyShare > 0.0)
		{
			const float3 sky = ColorManagement::SceneToLinear(Color::Ambient(max(0, SharedData::GetAmbient(R))));
			probe.rgb += skyShare * skyVisibility * sky;
		}
		if (!farLayer && debugView)
			result = float3(1, 0, 0);

		[branch] if (farLayer && probe.a <= 0)
		{
			if (debugView)
				result = float3(1, 0, 1);
		}
		else if (farLayer)
		{
			const float3 ambient = max(ColorManagement::SceneToLinear(cubemapAmbient), 1e-4);
			const float3 scale = lerp(1.0, min(probe.rgb / probe.a / ambient, kProbeLitMaxRatio), probe.a);
			// Debug: grey 0.5 = unchanged, 1.0 = doubled, black = removed
			result = debugView ? ColorManagement::LinearToScene(0.5 * scale) : ColorManagement::SceneColor::ScaleByLinear(cubemapColor, scale);
		}
	}
	return result;
}
#			endif

#			if defined(WETNESS_EFFECTS)
#				include "WetnessEffects/WetnessEffects.hlsli"
#			endif

// Structure to return both normal and ripple/splash color information
struct WaterNormalData
{
	float3 normal;
	float4 rippleInfo;  // xyz = scaled ripple normal (normalized normal * intensity), w = splash effect intensity
};

WaterNormalData GetWaterNormal(PS_INPUT input, float distanceFactor, float normalsDepthFactor, float3 viewDirection, float depth, float wetnessOcclusion)
{
	WaterNormalData result;
	result.rippleInfo = float4(0, 0, 0, 0);

	float3 normalScalesRcp = rcp(input.NormalsScale.xyz);

	float4 normalsAmplitude = NormalsAmplitude;
	if (SharedData::enbSettings.EnableWater) {
		normalsAmplitude *= SharedData::enbSettings.WaterWavesAmplitude;
	}

#			if defined(WATER_PARALLAX)
	float2 parallaxOffset = WaterEffects::GetParallaxOffset(input, normalsAmplitude.xyz, normalScalesRcp);
#			endif

#			if defined(FLOWMAP)
#				if defined(UNIFIED_WATER)
	float2 flowmapDimensions = useFlowmapAtlas ? input.TexCoord4.xy : input.TexCoord4.xx;
#				else
	float2 flowmapDimensions = input.TexCoord4.xx;
#				endif
	float2 uvShift = 1 / (128 * flowmapDimensions);

	// Compute flowmap parallax and create parallaxed input for normal sampling
	PS_INPUT flowmapInput = input;
	float2 flowmapParallaxOffset = float2(0, 0);
#				if defined(WATER_PARALLAX) && !defined(LOD)
	float parallaxAmount = WaterEffects::GetFlowmapParallaxAmount(input, flowmapDimensions, viewDirection);
	float2 parallaxDir = viewDirection.xy / -viewDirection.z;
	parallaxDir.y = -parallaxDir.y;
	float viewDotUp = -viewDirection.z;
	parallaxDir *= 0.008 * saturate(viewDotUp * 2.0);
	flowmapInput.TexCoord3.xy = input.TexCoord3.xy + parallaxAmount * parallaxDir;
	flowmapParallaxOffset = WaterEffects::GetFlowmapParallaxOffset(input, flowmapDimensions, viewDirection, normalsAmplitude.x, normalScalesRcp);
#				endif

	// Calculate cell blend weights using parallaxed input
	float2 normalMul = 0.5 + -(-0.5 + abs(frac(flowmapInput.TexCoord2.zw * (64 * flowmapDimensions)) * 2 - 1));

	// Same UV scale as flowVector before rotation — shared so all 4 blend samples use matching LOD
	float2 baseUV = 64 * flowmapInput.TexCoord3.xy;
	float2 flowNormalDx = ddx(baseUV);
	float2 flowNormalDy = ddy(baseUV);

	// Sample flowmap normals with parallax applied
	float3 flowmapNormal0 = GetFlowmapNormal(flowmapInput, uvShift, 9.92, 0, flowNormalDx, flowNormalDy);
	float3 flowmapNormal1 = GetFlowmapNormal(flowmapInput, float2(0, uvShift.y), 10.64, 0.27, flowNormalDx, flowNormalDy);
	float3 flowmapNormal2 = GetFlowmapNormal(flowmapInput, 0.0.xx, 8, 0, flowNormalDx, flowNormalDy);
	float3 flowmapNormal3 = GetFlowmapNormal(flowmapInput, float2(uvShift.x, 0), 8.48, 0.62, flowNormalDx, flowNormalDy);

	float2 flowmapNormalWeighted =
		normalMul.y * (normalMul.x * flowmapNormal2.xy + (1 - normalMul.x) * flowmapNormal3.xy) +
		(1 - normalMul.y) *
			(normalMul.x * flowmapNormal1.xy + (1 - normalMul.x) * flowmapNormal0.xy);
	float2 flowmapDenominator = sqrt(normalMul * normalMul + (1 - normalMul) * (1 - normalMul));
	float3 flowmapNormal =
		float3(((-0.5 + flowmapNormalWeighted) / (flowmapDenominator.x * flowmapDenominator.y)) *
				   max(0.4, normalsDepthFactor),
			0);
	flowmapNormal.z =
		sqrt(saturate(1 - flowmapNormal.x * flowmapNormal.x - flowmapNormal.y * flowmapNormal.y));
	float2 baseNormalUv = input.TexCoord1.xy;
#				if defined(WATER_PARALLAX)
	// Use flowmap-derived parallax offset for base normals
	baseNormalUv += flowmapParallaxOffset.xy * normalScalesRcp.x;
#				endif
	float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, baseNormalUv, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#			endif  // End of FLOWMAP block

#			if !defined(FLOWMAP)
#				if defined(WATER_PARALLAX)
	float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, input.TexCoord1.xy + parallaxOffset.xy * normalScalesRcp.x, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#				else
	float3 normals1 = Normals01Tex.SampleBias(Normals01Sampler, input.TexCoord1.xy, SharedData::MipBias).xyz * 2.0 + float3(-1, -1, -2);
#				endif
#			endif  // End of !FLOWMAP block
#			if defined(FLOWMAP) && !defined(BLEND_NORMALS)
#				ifdef DISABLE_FLOWMAP_NORMALS
	// FLOWMAP NORMALS DISABLED: Using only base normals (flow system still active for ripples/splashes)
	float3 finalNormal = normalize(normals1 + float3(0, 0, 1));
#				else
	// FLOWMAP NORMALS ENABLED: Blending flow-based normals with base normals
	float3 finalNormal = normalize(lerp(normals1 + float3(0, 0, 1), flowmapNormal, distanceFactor));
#				endif
#			elif !defined(LOD)

#				if defined(WATER_PARALLAX)
	float3 normals2 = Normals02Tex.SampleBias(Normals02Sampler, input.TexCoord1.zw + parallaxOffset.xy * normalScalesRcp.y, SharedData::MipBias).xyz * 2.0 - 1.0;
	float3 normals3 = Normals03Tex.SampleBias(Normals03Sampler, input.TexCoord2.xy + parallaxOffset.xy * normalScalesRcp.z, SharedData::MipBias).xyz * 2.0 - 1.0;
#				else
	float3 normals2 = Normals02Tex.SampleBias(Normals02Sampler, input.TexCoord1.zw, SharedData::MipBias).xyz * 2.0 - 1.0;
	float3 normals3 = Normals03Tex.SampleBias(Normals03Sampler, input.TexCoord2.xy, SharedData::MipBias).xyz * 2.0 - 1.0;
#				endif

	float3 blendedNormal = normalize(float3(0, 0, 1) + normalsAmplitude.x * normals1 +
									 normalsAmplitude.y * normals2 + normalsAmplitude.z * normals3);
#				if defined(UNDERWATER)
	float3 finalNormal = blendedNormal;
#				else
	float3 finalNormal = normalize(lerp(float3(0, 0, 1), blendedNormal, normalsDepthFactor));
#				endif

#				if defined(FLOWMAP)
	float normalBlendFactor =
		normalMul.y * ((1 - normalMul.x) * flowmapNormal3.z + normalMul.x * flowmapNormal2.z) +
		(1 - normalMul.y) * (normalMul.x * flowmapNormal1.z + (1 - normalMul.x) * flowmapNormal0.z);
	finalNormal = normalize(lerp(normals1 + float3(0, 0, 1), normalize(lerp(finalNormal, flowmapNormal, normalBlendFactor)), distanceFactor));
#				endif
#			else
	float3 finalNormal =
		normalize(float3(0, 0, 1) + normalsAmplitude.xxx * normals1);
#			endif

#			if defined(WADING_RT) || defined(WADING)
#				if defined(WADING_RT)
	const bool isWading = Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Wading;
#				else
	const bool isWading = true;
#				endif
	if (isWading) {
#				if defined(FLOWMAP)
		float2 displacementUv = input.TexCoord3.zw;
#				else
		float2 displacementUv = input.TexCoord3.xy;
#				endif
		float3 displacement = normalize(float3(normalsAmplitude.w * (-0.5 + DisplacementTex.Sample(DisplacementSampler, displacementUv).zw),
			0.04));
		finalNormal = lerp(displacement, finalNormal, displacement.z);
	}
#			endif

#			if defined(WETNESS_EFFECTS)
	// Wetness Effects Debug System:
	// DEBUG_WETNESS_EFFECTS Color Legend:
	// - BRIGHT MAGENTA: Ripples, BRIGHT GREEN: Splashes, CYAN: Both effects
	float4 raindropInfo = float4(0, 0, 1, 0);
	float maxRainDropDistance = SharedData::wetnessEffectsSettings.RaindropFxRange * SharedData::wetnessEffectsSettings.RaindropFxRange * 3;
	float rainDropDistance = dot(input.WPosition.xyz, input.WPosition.xyz);
	float distanceFadeout = saturate((1 - saturate(rainDropDistance / maxRainDropDistance)) * 3);
	if (finalNormal.z > 0 && SharedData::wetnessEffectsSettings.Raining > 0.0f && SharedData::wetnessEffectsSettings.EnableRaindropFx &&
		(rainDropDistance < maxRainDropDistance) && wetnessOcclusion > 0.05) {
		float rippleStrengthModifier = (wetnessOcclusion * wetnessOcclusion) * distanceFadeout;
		float3 rippleWPosition = input.WPosition.xyz + finalNormal * 16;
#				if defined(WATER_PARALLAX)
		rippleWPosition.xy += parallaxOffset;
#				endif
#				if defined(FLOWMAP)
		// Flow-following ripple enhancement: Makes raindrops follow water current
		FlowmapData worldFlowData = GetFlowmapDataWorldSpace(input, float2(0, 0));

		// Calculate flow-aware ripple offset using centralized timing logic
		// Parameters: avgFlowmapMultiplier=9.26 (average of GetWaterNormal flowmap normal multipliers: 9.92, 10.64, 8, 8.48)
		// uvToWorldScale=0.125 (1/8 - relates to 64× texture coordinate scaling factor)
		float2 flowOffset = WetnessEffects::GetFlowAwareRippleOffset(
			worldFlowData.flowVector,
			worldFlowData.color.w,      // Flow strength from flowmap alpha
			0.001 * ReflectionColor.w,  // Reflection timing scale (matches GetFlowmapNormal)
			9.26,                       // Average flowmap normal multiplier
			0.125                       // UV-to-world scale factor (1/8)
		);

		rippleWPosition.xy += flowOffset;
#				endif
		float rippleLens;
		raindropInfo = WetnessEffects::GetRainDrops(rippleWPosition + FrameBuffer::CameraPosAdjust.xyz, SharedData::wetnessEffectsSettings.Time, finalNormal, rippleLens, rippleStrengthModifier);

		// Calculate ripple and splash color intensities
		float rippleIntensity = length(raindropInfo.xy) * rippleStrengthModifier;
		float splashIntensity = raindropInfo.w * distanceFadeout;

		// Store ripple and splash information for color effects
		result.rippleInfo.xyz = raindropInfo.xyz * rippleIntensity;
		result.rippleInfo.w = splashIntensity;
	}
	float3 rippleNormal = normalize(raindropInfo.xyz);
	finalNormal = ReorientNormal(rippleNormal, finalNormal);
#			endif

	const float waveAmplitude = SharedData::waterCustomizationSettings.WaveAmplitude;
	result.normal = waveAmplitude == 1.0 ? finalNormal : normalize(lerp(float3(0, 0, 1), finalNormal, waveAmplitude));
	return result;
}

float GetScreenDepthWater(float2 screenPosition)
{
	float depth = DepthTex.Load(float3(screenPosition, 0)).x;
#			ifdef REVERSE_Z
	return (CameraDataWater.w / (depth * CameraDataWater.z + CameraDataWater.y));
#			else
	return (CameraDataWater.w / (-depth * CameraDataWater.z + CameraDataWater.x));
#			endif
}

/**
 * @brief Whether this draw reads the scene depth behind the water (Depth without VertexAlphaDepth).
 * Physical Water reads the flags from the draw's descriptor; the vanilla shaders compile them in.
 */
bool WaterHasSceneDepth()
{
#			if defined(PHYSICAL_WATER)
	const uint flags = Permutation::PixelShaderDescriptor & (Permutation::WaterFlags::Depth | Permutation::WaterFlags::VertexAlphaDepth);
	return flags == Permutation::WaterFlags::Depth;
#			elif defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)
	return true;
#			else
	return false;
#			endif
}

#			if !defined(LOD) && NUM_SPECULAR_LIGHTS == 0
#				if ((defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)) || defined(PHYSICAL_WATER)) && !defined(UNDERWATER)
static const uint kTraceSteps = 20;
static const uint kTraceRefineSteps = 4;
static const float kTraceMaxDistance = 16384.0;
static const float kTraceNearDepth = 16.0;
static const float kTraceEdgeFade = 0.05;

// Screen-space reflection trace over RefractionTex; rgb = colour, a = confidence (0 on miss, edge-faded).
float4 TraceWaterReflection(float3 positionWS, float3 directionWS, float2 pixel)
{
	const float3 origin = FrameBuffer::WorldToView(positionWS);
	const float3 direction = FrameBuffer::WorldToView(directionWS, false);
	float rayLength = kTraceMaxDistance;
	if (direction.z < 0.0)
		rayLength = min(rayLength, (origin.z - kTraceNearDepth) / -direction.z);
	if (rayLength <= 0.0 || origin.z <= kTraceNearDepth)
		return 0.0;

	const float3 end = origin + direction * rayLength;
	const float2 uv0 = FrameBuffer::ViewToUV(origin);
	const float2 uv1 = FrameBuffer::ViewToUV(end);
	const float2 delta = uv1 - uv0;
	const float2 toEdge = (delta > 0.0 ? 1.0 - uv0 : uv0) / max(abs(delta), 1e-6);
	const float extent = saturate(min(toEdge.x, toEdge.y));
	const float invZ0 = 1.0 / origin.z;
	const float invZ1 = 1.0 / end.z;
	const float2 depthScale = FrameBuffer::DynamicResolutionParams1.xy / SSRParams.zw;

	const float jitter = Random::InterleavedGradientNoise(pixel, SharedData::FrameCount);
	float previous = 0.0;
	float hit = -1.0;
	[loop] for (uint i = 1; i <= kTraceSteps; ++i)
	{
		const float s = extent * (i - 1.0 + jitter) / (kTraceSteps - 1.0 + jitter);
		const float2 uv = uv0 + delta * s;
		const float rayDepth = 1.0 / lerp(invZ0, invZ1, s);
		const float sceneDepth = GetScreenDepthWater(uv * depthScale);
		const float previousDepth = 1.0 / lerp(invZ0, invZ1, previous);
		const float thickness = max(abs(rayDepth - previousDepth) * 1.5, sceneDepth * 0.02 + 8.0);
		if (rayDepth > sceneDepth && rayDepth - sceneDepth < thickness) {
			hit = s;
			break;
		}
		previous = s;
	}
	if (hit < 0.0)
		return 0.0;

	float lo = previous;
	float hi = hit;
	[loop] for (uint r = 0; r < kTraceRefineSteps; ++r)
	{
		const float mid = 0.5 * (lo + hi);
		const float2 uv = uv0 + delta * mid;
		if (1.0 / lerp(invZ0, invZ1, mid) > GetScreenDepthWater(uv * depthScale))
			hi = mid;
		else
			lo = mid;
	}
	const float2 hitUv = uv0 + delta * hi;
	const float2 edge = min(hitUv, 1.0 - hitUv) / kTraceEdgeFade;
	const float confidence = saturate(min(edge.x, edge.y));
	const float3 color = PreExposure::Decode(RefractionTex.SampleLevel(RefractionSampler, FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(hitUv), 0).xyz);
	return float4(max(color, 0.0), confidence);
}
#				endif
#			endif

/**
 * @brief Light the water reflects: the cubemaps, then screen-space and traced reflections where they hit.
 * @param cubemapLod Cubemap mip to read, for water rough enough to blur its reflection
 */
float3 GetWaterSpecularColor(PS_INPUT input, float3 normal, float3 viewDirection, float distanceFactor, float skylightingSpecular, float cubemapLod)
{
#			if !defined(DYNAMIC_CUBEMAPS)
	if (!(Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Reflections))
		return ReflectionColor.xyz * VarAmounts.y * SharedData::waterCustomizationSettings.ReflectionAmount;
#			endif

#			if defined(PHYSICAL_WATER)
	// Physical Water's normal is the simulated surface's own, so reflections follow it in full, as its sun glint and
	// Fresnel term do, rather than the share of it the water type's reflection magnitude gives the vanilla normals.
	// A ray a facet sends below the horizon meets the next wave and is reflected again, back above it.
	float3 R = reflect(viewDirection, normal);
#				if !defined(UNDERWATER)
	R.z = abs(R.z);
#				endif
#			else
	float3 R = reflect(viewDirection, WaterParams.y * normal + float3(0, 0, 1 - WaterParams.y));
#			endif

	// Interiors reflect the cubemap, outdoors the probe-lit sky-visibility mix of the cubemaps, or Physical Water's mirror
	// where it holds the reflection; screen-space and traced reflections blend over any of them where they hit.
	float3 reflectionColor;
#			if defined(PHYSICAL_WATER)
	// CubeMapTex holds a cube mirror in place of the game's reflection cubemap on draws on the mirror's plane; the planar
	// mirror is in ReflectionTex and leaves CubeMapTex the game's. Either mirror is read with ReflectionSampler, trilinear,
	// where the game's cubemap keeps its own sampler
	const bool planarMirror = PhysicalWater::MirrorBound() && PhysicalWater::MirrorPlanar();
	const bool gameCubeBound = !PhysicalWater::MirrorBound() || planarMirror;
	const float gameCubeLod = gameCubeBound ? cubemapLod : PhysicalWater::MirrorLod(cubemapLod);
#			else
	const bool gameCubeBound = true;
	const float gameCubeLod = cubemapLod;
#			endif
#			if defined(PHYSICAL_WATER) && !defined(UNDERWATER)
	[branch] if (!gameCubeBound && PhysicalWater::MirrorHolds(R))
	{
		reflectionColor = CubeMapTex.SampleLevel(ReflectionSampler, R, gameCubeLod).xyz;
	}
	else
#			endif
#			if defined(DYNAMIC_CUBEMAPS)
		[branch] if (SharedData::InInterior)
	{
		reflectionColor = DynamicCubemaps::EnvTexture.SampleLevel(CubeMapSampler, R, cubemapLod).xyz;
	}
	else
	{
		float3 workingSpecularIrradiance = 0.0;
		if (skylightingSpecular < 1.0)
			workingSpecularIrradiance = DynamicCubemaps::EnvTexture.SampleLevel(CubeMapSampler, R, cubemapLod).xyz;

		float3 workingSpecularIrradianceReflections = 0.0;
		if (skylightingSpecular > 0.0) {
			workingSpecularIrradianceReflections = DynamicCubemaps::EnvReflectionsTexture.SampleLevel(CubeMapSampler, R, cubemapLod).xyz;
			if ((Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Reflections) && !SharedData::HideSky && gameCubeBound) {
				// Only the sky-visible lobe, without the specular floor, fades to the engine cube
				float minVisibility = SharedData::skylightingSettings.MinSpecularVisibility;
				float skyVisibility = minVisibility < 1.0 ? saturate((skylightingSpecular - minVisibility) / (1.0 - minVisibility)) : 1.0;
				float reflectionAmount = saturate(length(input.WPosition.xyz) / 1024.0) * skyVisibility;
				workingSpecularIrradianceReflections = lerp(workingSpecularIrradianceReflections, CubeMapTex.SampleLevel(CubeMapSampler, R, cubemapLod).xyz, reflectionAmount);
			}
		}

		reflectionColor = ColorManagement::SceneColor::LerpInLinear(workingSpecularIrradiance, workingSpecularIrradianceReflections, skylightingSpecular);
		{
			// The ambient cube is taken from the same mix of cubemaps as the reflection it normalizes.
			const float3 ambientEnv = skylightingSpecular < 1.0 ? CubemapAmbientCube(DynamicCubemaps::EnvTexture, R) : 0.0;
			const float3 ambientReflections = skylightingSpecular > 0.0 ? CubemapAmbientCube(DynamicCubemaps::EnvReflectionsTexture, R) : 0.0;
			reflectionColor = ProbeLitCubemap(reflectionColor, ColorManagement::SceneColor::LerpInLinear(ambientEnv, ambientReflections, skylightingSpecular), input.WPosition.xyz, R, skylightingSpecular);
		}
	}
#			else
	{
		// The mirror's faces that do not hold the current view are left unread
		reflectionColor = gameCubeBound ? CubeMapTex.SampleLevel(CubeMapSampler, R, cubemapLod).xyz : ReflectionColor.xyz * VarAmounts.y;
	}
#			endif

#			if defined(PHYSICAL_WATER)
	// The planar mirror, over the cubemaps where it holds the reflection and its render drew; its colour is premultiplied
	// by the share it drew, in alpha, and the cubemaps fill the rest, the sky among it
	float4 planarColor = 0.0;
	float planarWeight = 0.0;
#				if !defined(UNDERWATER)
	[branch] if (planarMirror)
	{
		float2 planarUv;
		planarWeight = PhysicalWater::MirrorPlanarUv(input.WPosition.xyz, viewDirection, R, planarUv);
		[branch] if (planarWeight > 0.0)
			planarColor = ReflectionTex.SampleLevel(ReflectionSampler, planarUv, PhysicalWater::MirrorLod(cubemapLod));
	}
#				endif

	// Debug: the cubemap in CubeMapTex, a cube mirror or the game's, in place of the cubemaps above, with the planar mirror
	// over it, alone or under the screen-space reflections
	[branch] if (PhysicalWater::ReflectionView != PhysicalWater::kReflectionViewNormal)
		reflectionColor = gameCubeBound ? CubeMapTex.SampleLevel(CubeMapSampler, R, gameCubeLod).xyz : CubeMapTex.SampleLevel(ReflectionSampler, R, gameCubeLod).xyz;
	reflectionColor = reflectionColor * (1.0 - planarWeight * planarColor.a) + planarWeight * planarColor.rgb;
	const float3 gameCubeColor = reflectionColor;
#			endif

#			if !defined(LOD) && NUM_SPECULAR_LIGHTS == 0
	float pointingDirection = dot(viewDirection, R) * 0.5 + 0.5;
	float pointingAlignment = dot(reflect(viewDirection, float3(0, 0, 1)), R) * 0.5 + 0.5;
	float ssrAmount = sqrt(min(pointingAlignment, pointingDirection));
	float2 ssrUndistortedUv = (FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy) * SSRParams.zw;
	float2 ssrReflectionUv = ssrUndistortedUv + 0.05 * normal.xy;
#				if (defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)) || defined(PHYSICAL_WATER)
	float ssrForeground = 1.0;
	[branch] if (WaterHasSceneDepth() && all(ssrReflectionUv == saturate(ssrReflectionUv)))
	{
		float waterSurfaceDepth = max(mul(FrameBuffer::CameraView, float4(input.WPosition.xyz, 1)).z, 1e-3);
		float ssrLookupDepth = GetScreenDepthWater(FrameBuffer::DynamicResolutionParams1.xy * (ssrReflectionUv / SSRParams.zw));
		ssrForeground = saturate((waterSurfaceDepth - ssrLookupDepth) / (0.01 * waterSurfaceDepth));
	}
	ssrReflectionUv = lerp(ssrReflectionUv, ssrUndistortedUv, ssrForeground);
#				endif
	float2 ssrReflectionUvDR = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(ssrReflectionUv);
	float4 ssrReflectionColorBlurred = SSRReflectionTex.Sample(SSRReflectionSampler, ssrReflectionUvDR);
	float4 ssrReflectionColorRaw = RawSSRReflectionTex.Sample(RawSSRReflectionSampler, ssrReflectionUvDR);
	float4 ssrReflectionColor = lerp(ssrReflectionColorBlurred, ssrReflectionColorRaw, ssrAmount * 0.7);
	float3 finalSsrReflectionColor = max(0, PreExposure::Decode(ssrReflectionColor.xyz));
	float ssrFraction = saturate(ssrReflectionColor.w * distanceFactor * ssrAmount);
	reflectionColor = lerp(reflectionColor, finalSsrReflectionColor, ssrFraction);
#				if ((defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)) || defined(PHYSICAL_WATER)) && !defined(UNDERWATER)
	[branch] if (SharedData::waterCustomizationSettings.TracedReflections && WaterHasSceneDepth())
	{
		const float4 traced = TraceWaterReflection(input.WPosition.xyz, R, input.HPosition.xy);
		reflectionColor = lerp(reflectionColor, traced.rgb, traced.a);
	}
#				endif
#			endif

#			if defined(PHYSICAL_WATER)
	if (PhysicalWater::ReflectionView == PhysicalWater::kReflectionViewGameCube)
		reflectionColor = gameCubeColor;
#			endif

	return reflectionColor * SharedData::waterCustomizationSettings.ReflectionAmount;
}

static const float ShoreFadeDepth = 12.0;

float3 GetLdotN(float3 normal)
{
#			if defined(UNDERWATER)
	return 1;
#			else
	if (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior)
		return 1;
	return LightDisk::DiffuseCosine(dot(SunDir.xyz, normal), LightDisk::DirectionalSource());
#			endif
}

float GetFresnelValue(float3 normal, float3 viewDirection)
{
#			if defined(UNDERWATER)
	float3 actualNormal = -normal;
#			else
	float3 actualNormal = normal;
#			endif
	float viewAngle = 1 - saturate(dot(-viewDirection, actualNormal));

	if (SharedData::enbSettings.EnableWater) {
		float fresnelExponent = SharedData::enbSettings.WaterFresnelMultiplier;
		// pow(0, 0) is NaN on GPU
		float fresnelRI = fresnelExponent != 0.0 ? pow(abs(FresnelRI.x), fresnelExponent) : 1.0;
		float fresnel = (1 - fresnelRI) * pow(viewAngle, 5) + fresnelRI;
		fresnel = lerp(SharedData::enbSettings.WaterFresnelMin, SharedData::enbSettings.WaterFresnelMax, fresnel);
		return fresnel * SharedData::enbSettings.WaterReflectionAmount;
	}

	const float fresnelMin = SharedData::waterCustomizationSettings.FresnelMin;
	const float fresnelMax = SharedData::waterCustomizationSettings.FresnelMax;
	if (UsePhysicalWaterReflections())
		return lerp(fresnelMin, fresnelMax, GetWaterFresnel(dot(-viewDirection, actualNormal)));

	return lerp(fresnelMin, fresnelMax, (1 - FresnelRI.x) * pow(viewAngle, 5) + FresnelRI.x);
}

float3 GetWaterColor(float3 color)
{
#			if defined(EFFECTS11) && !defined(ENABLE_LL)
	if (SharedData::enbSettings.Enable && SharedData::linearLightingSettings.waterGamma > 0.0)
		return pow(abs(color), SharedData::linearLightingSettings.waterGamma);
#			endif
	return color;
}

struct DiffuseOutput
{
	float3 refractionColor;
	float3 refractionDiffuseColor;
	float depth;
	float refractionMul;
	float3 refractedViewDirection;
};

static const float MaxUnderwaterExposedRadiance = 2.0;

DiffuseOutput GetWaterDiffuseColor(PS_INPUT input, float3 normal, float3 viewDirection, inout float4 distanceMul, float refractionsDepthFactor, float fresnel, float3 viewPosition, float depth)
{
#			if defined(REFRACTIONS)
	float4 refractionNormal = mul(transpose(TextureProj), float4((VarAmounts.w * SharedData::waterCustomizationSettings.RefractionAmount * refractionsDepthFactor * normal.xy) + input.MPosition.xy, input.MPosition.z, 1));

	float2 refractionUvRaw = float2(refractionNormal.x, refractionNormal.w - refractionNormal.y) / refractionNormal.ww;
	// Tested before the clamp below, which would turn a NaN coordinate into a bound and hide it.
	bool refractionUvFinite = all(isfinite(refractionUvRaw));
	// Keep the refracted UV half a texel inside the rendered region of both the refraction and depth
	// targets: under dynamic resolution or upscaling, reads past it hit stale texels or out-of-range loads.
	uint2 refractionDimensions;
	RefractionTex.GetDimensions(refractionDimensions.x, refractionDimensions.y);
	float2 refractionRenderSize = float2(refractionDimensions) * FrameBuffer::DynamicResolutionParams1.xy;
	float2 depthRenderSize = FrameBuffer::DynamicResolutionParams1.xy / VPOSOffset.xy;
	float2 refractionMinUV = max(0.5 / refractionRenderSize, 0.5 / depthRenderSize);
	float2 refractionMaxUV = min((floor(refractionRenderSize) - 0.5) / refractionRenderSize, (floor(depthRenderSize) - 0.5) / depthRenderSize);
	refractionUvRaw = clamp(refractionUvRaw, refractionMinUV, refractionMaxUV);
	float2 screenPosition = FrameBuffer::DynamicResolutionParams1.xy * (FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy);

	float2 refractionScreenPosition = FrameBuffer::DynamicResolutionParams1.xy * (refractionUvRaw / VPOSOffset.xy);
	float4 refractionWorldPosition = float4(input.WPosition.xyz * depth / viewPosition.z, 0);

#				if defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH)
	float refractionRawDepth = DepthTex.Load(float3(refractionScreenPosition, 0)).x;
	float refractionDepth = GetScreenDepthWater(refractionScreenPosition);
	float refractionDepthMul = length(float3((((VPOSOffset.zw + refractionUvRaw) * 2 - 1)) * refractionDepth / ProjData.xy, refractionDepth));

	float3 refractionDepthAdjustedViewDirection = -viewDirection * refractionDepthMul;
	float refractionViewSurfaceAngle = dot(refractionDepthAdjustedViewDirection, ReflectPlane[0].xyz);

	float refractionPlaneMul = (1 - ReflectPlane[0].w / refractionViewSurfaceAngle);

	float muddiness = SharedData::enbSettings.EnableWater ? SharedData::enbSettings.WaterMuddiness : 1.0;
	float4 refractionDistanceMul = float4(1, muddiness, 1, 1) * refractionPlaneMul * float4(length(refractionDepthAdjustedViewDirection).xx, abs(refractionViewSurfaceAngle).xx) / FogParam.z;
	float4 refractionSamplePosition = mul(FrameBuffer::CameraViewProjInverse, float4((refractionUvRaw * 2 - 1) * float2(1, -1), refractionRawDepth, 1));
	float3 refractionSampleWorldPosition = refractionSamplePosition.xyz / refractionSamplePosition.w;

	// Coordinates, depth, distance and position are committed together from the distorted sample only when
	// it lies behind the water plane and its coordinates and every derived value are finite. Otherwise the
	// undistorted scene colour is used and the caller's depth, distance and position stay, so shading never
	// mixes two pixels' inputs.
	bool refractionSampleValid = refractionUvFinite && refractionRawDepth >= 0.0 && refractionRawDepth <= 1.0 && refractionPlaneMul >= 0.0 && isfinite(refractionDepth) && isfinite(refractionPlaneMul) &&
	                             all(isfinite(refractionDistanceMul)) && abs(refractionSamplePosition.w) > 1e-6 && all(isfinite(refractionSampleWorldPosition));
	[branch] if (refractionSampleValid)
	{
		depth = refractionDepth;
		distanceMul = saturate(refractionDistanceMul);
		refractionWorldPosition.xyz = refractionSampleWorldPosition;
#					if defined(EXTENDED_HORIZON)
		if (ExtendedHorizon::Enabled() && ExtendedHorizon::IsEmptyDepth(refractionRawDepth))
			distanceMul = 1.0.xxxx;
#					endif
	}
	else
	{
		refractionUvRaw = FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw;
	}
#				endif

	float2 refractionUV = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(clamp(refractionUvRaw, refractionMinUV, refractionMaxUV));
	float3 refractionColor = PreExposure::Decode(RefractionTex.Sample(RefractionSampler, refractionUV).xyz);

#				if defined(UNDERWATER)
	// Ripples scatter the sun disc into single pixels tens of thousands of times brighter than the sky, which flicker and flood bloom
	refractionColor *= min(1.0, MaxUnderwaterExposedRadiance * PreExposure::InverseScale / max(max(refractionColor.x, max(refractionColor.y, refractionColor.z)), 1e-6));
	float refractionMul = 0;
#				else
	float refractionMul = 1 - pow(saturate((-distanceMul.x * FogParam.z + FogParam.z) / FogParam.w), FogNearColor.w);
#				endif

	float3 refractionDiffuseColor;

	if (SharedData::enbSettings.EnableWater) {
		float3 shallowColor = ShallowColor.xyz;
		float maxValue = max(shallowColor.x, max(shallowColor.y, shallowColor.z));
		if (maxValue > 0.0)
			shallowColor /= maxValue;
		else
			shallowColor = 1.0;

		shallowColor = lerp(shallowColor.xyz * refractionColor, ShallowColor.xyz, lerp(SharedData::enbSettings.WaterMuddiness, 1.0, refractionMul));
		refractionDiffuseColor = lerp(GetWaterColor(shallowColor.xyz), GetWaterColor(DeepColor.xyz), distanceMul.y);
	} else {
		refractionDiffuseColor = lerp(GetWaterColor(ShallowColor.xyz), GetWaterColor(DeepColor.xyz), distanceMul.y);
	}

	DiffuseOutput output;
	output.refractionColor = refractionColor;
	output.refractionDiffuseColor = refractionDiffuseColor;
	output.depth = depth;
	output.refractionMul = saturate(refractionMul * SharedData::waterCustomizationSettings.Muddiness);
	// The refracted position can coincide with the surface (no valid sample, or a contact point); normalize would return NaN
	float3 refractedDelta = refractionWorldPosition.xyz - input.WPosition.xyz;
	output.refractedViewDirection = all(isfinite(refractedDelta)) && dot(refractedDelta, refractedDelta) > 1e-6 ? normalize(refractedDelta) : viewDirection;
	return output;
#			else
	DiffuseOutput output;
	output.refractionColor = lerp(GetWaterColor(ShallowColor.xyz), GetWaterColor(DeepColor.xyz), fresnel) * GetLdotN(normal);
	output.refractionDiffuseColor = output.refractionColor;
	output.depth = 1;
	output.refractionMul = 1;
	output.refractedViewDirection = viewDirection;
	return output;
#			endif
}

/**
 * @brief Sunlight arriving to reflect off the water along a direction, before the reflection lobe: the sun's
 * colour, the water type's specular magnitude, and the atmosphere and fog it passes through.
 */
float3 GetWaterSunLight(float3 reflectionDirection, float3 worldPosition)
{
	float3 sunColor = Color::DirectionalLight(ColorManagement::SRGBToWorking(SunColor.xyz)) * SunDir.w * (1.0 - exp(-DeepColor.w));
#			if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled) {
		sunColor *= PhysSky::SampleTr(normalize(reflectionDirection), DepthSampler);
		sunColor *= PhysSky::GetDirlightTransmittance(worldPosition + FrameBuffer::CameraPosAdjust.xyz, DepthSampler, true);
	}
#			endif

#			if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled) {
		sunColor *= ExponentialHeightFog::GetSunlightFogAttenuation(worldPosition.xyz, FrameBuffer::CameraPosAdjust.xyz);
	}
#			endif
	return sunColor * SharedData::waterCustomizationSettings.SunSpecularMultiplier;
}

float3 GetSunColor(float3 normal, float3 viewDirection, float3 worldPosition)
{
#			if defined(UNDERWATER)
	return 0.0.xxx;
#			else
	if (Permutation::PixelShaderDescriptor & Permutation::WaterFlags::Interior)
		return 0.0.xxx;

	float3 reflectionDirection = reflect(viewDirection, normal);
	float lightDistribution;
	if (UsePhysicalWaterReflections()) {
		lightDistribution = GetWaterDeltaLightDistributionFromCos(normal, viewDirection, SunDir.xyz, GetWaterLightDiskCos()) * GetWaterDirectSpecularScale();
	} else {
		lightDistribution = VarAmounts.x > 0 ? exp2(VarAmounts.x * log2(saturate(dot(reflectionDirection, SunDir.xyz)))) : 1.0;
	}

	return lightDistribution * GetWaterSunLight(reflectionDirection, worldPosition);
#			endif
}

static const float WaterRefractiveIndex = 1.333;

float GetWaterTransmissionToAir(float3 normal, float3 viewDirection, float f0)
{
	float cosIncident = saturate(dot(viewDirection, normal));
	float sinTransmittedSq = WaterRefractiveIndex * WaterRefractiveIndex * (1.0 - cosIncident * cosIncident);
	float cosTransmitted = sqrt(saturate(1.0 - sinTransmittedSq));
	float transmission = 1.0 - (f0 + (1.0 - f0) * pow(1.0 - cosTransmitted, 5));
	return transmission * saturate((1.0 - sinTransmittedSq) / max(fwidth(sinTransmittedSq), 1e-4));
}
#		endif

#		if defined(LIGHT_LIMIT_FIX)
#			include "LightLimitFix/LightLimitFix.hlsli"
#		endif

#		if defined(IBL)
#			include "IBL/IBL.hlsli"
#		endif

#		if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
/**
 * @brief Air between the camera and the water surface: Physical Sky's aerial perspective and clouds, then the
 * water form's fog, unless the medium composite after water applies it from depth.
 */
float3 ApplyWaterSurfaceMedium(float3 color, PS_INPUT input)
{
#			if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled) {
		const float3 waterViewDir = normalize(input.WPosition.xyz);
		const float waterDist = length(input.WPosition.xyz);
		const float4 apSample = PhysSky::SampleAp(waterViewDir, input.HPosition.xy, waterDist, ApSampler);
		color = color * apSample.w + apSample.xyz;
		if (!SharedData::PostWaterComposite && SharedData::physSkyData.enableVolumetricClouds)
			color = PhysSky::CompositeVolumetricClouds(color, input.HPosition.xy);
	}
#			endif

	if (!SharedData::PostWaterComposite) {
		float fogDistanceFactor = input.FogParam.w;
		float3 fogColor = input.FogParam.xyz;
		if (useUnifiedSurface) {
			fogDistanceFactor = min(FogFarColor.w, pow(saturate(length(input.WPosition.xyz) * FogParam.y - FogParam.x), FresnelRI.y));
			fogColor = lerp(ColorManagement::SRGBToWorking(FogNearColor.xyz), ColorManagement::SRGBToWorking(FogFarColor.xyz), fogDistanceFactor);
		}

#			if defined(IBL)
		if (SharedData::iblSettings.EnableIBL) {
			fogColor = ImageBasedLighting::GetFogIBLColor(fogColor, input.WPosition.xyz);
		}
#			endif
#			if defined(EXP_HEIGHT_FOG)
		if (SharedData::exponentialHeightFogSettings.enabled) {
			float4 exponentialHeightFog = ExponentialHeightFog::GetExponentialHeightFog(input.WPosition.xyz, FrameBuffer::CameraPosAdjust.xyz, fogColor, float4(input.HPosition.xy * FrameBuffer::DynamicResolutionParams2.xy, input.HPosition.z, 1));
			if (ExponentialHeightFog::ShouldDisableVanillaFog()) {
				fogColor = exponentialHeightFog.xyz;
				fogColor *= GetWaterFogFade();
				color = lerp(color, fogColor, exponentialHeightFog.w);
			} else {
				fogColor *= GetWaterFogFade();
				color = lerp(color, fogColor, fogDistanceFactor);
				float3 expFogColor = exponentialHeightFog.xyz * GetWaterFogFade();
				color = lerp(color, expFogColor, exponentialHeightFog.w);
			}
		} else {
			fogColor *= GetWaterFogFade();
			color = lerp(color, fogColor, fogDistanceFactor);
		}
#			else
		fogColor *= GetWaterFogFade();
		color = lerp(color, fogColor, fogDistanceFactor);
#			endif
	}
	return color;
}

/**
 * @brief The water form's fog over the scene seen through the water, at that scene's depth, unless the medium
 * composite after water applies it.
 * @param sceneDepth View depth of the refracted scene sample
 */
float3 ApplyWaterRefractionFog(float3 color, float sceneDepth, float3 worldPosition)
{
	if (!SharedData::PostWaterComposite) {
		float fogFactor = min(FogParam.w, pow(saturate(-sceneDepth * FogParam.y - FogParam.x), FogParam.z));
		float3 fogColor = lerp(ColorManagement::SRGBToWorking(FogNearColor.xyz), ColorManagement::SRGBToWorking(FogFarColor.xyz), fogFactor);
#			if defined(EXP_HEIGHT_FOG)
		if (SharedData::exponentialHeightFogSettings.enabled && ExponentialHeightFog::ShouldDisableVanillaFog()) {
			fogFactor = 0;
		}
#			endif
#			if defined(IBL)
		if (SharedData::iblSettings.EnableIBL) {
			fogColor = ImageBasedLighting::GetFogIBLColor(fogColor, worldPosition);
		}
#			endif
		color = lerp(color, fogColor, fogFactor);
	}
	return color;
}
#		endif

#		if defined(PHYSICAL_WATER)
#			include "PhysicalWater/WaterSurface.hlsli"
#		else
PS_OUTPUT main(PS_INPUT input)
{
	PS_OUTPUT psout;

	float2 screenPosition = FrameBuffer::DynamicResolutionParams1.xy * (FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy);

#			if defined(SIMPLE) || defined(UNDERWATER) || defined(LOD) || defined(SPECULAR)
	float3 viewDirection = normalize(input.WPosition.xyz);

	float distanceFactor = saturate(lerp(FrameBuffer::FrameParams.w, 1, (length(input.WPosition.xyz) - 8192) / (WaterParams.x - 8192)));
	float4 distanceMul = saturate(lerp(VarAmounts.z, 1, -(distanceFactor - 1))).xxxx;
	float distanceBlendFactor = useUnifiedSurface ? 1.0 : distanceFactor;

	bool isSpecular = false;

	float depth = 0;

#				if defined(DEPTH)
#					if defined(VERTEX_ALPHA_DEPTH)
#						if defined(VC)
	distanceMul = saturate(input.TexCoord3.z);
#						endif
#					else
	distanceMul = 0;

	depth = GetScreenDepthWater(screenPosition);
	float2 depthOffset =
		FrameBuffer::DynamicResolutionParams2.xy * input.HPosition.xy * VPOSOffset.xy + VPOSOffset.zw;
	float depthMul = length(float3((depthOffset * 2 - 1) * depth / ProjData.xy, depth));
	float3 depthAdjustedViewDirection = -viewDirection * depthMul;
	float viewSurfaceAngle = dot(depthAdjustedViewDirection, ReflectPlane[0].xyz);

	float planeMul = (1 - ReflectPlane[0].w / viewSurfaceAngle);
	distanceMul = saturate(
		planeMul * float4(length(depthAdjustedViewDirection).xx, abs(viewSurfaceAngle).xx) /
		FogParam.z);

#						if defined(EXTENDED_HORIZON)
	if (ExtendedHorizon::Enabled() && ExtendedHorizon::IsEmptyDepth(DepthTex.Load(float3(screenPosition, 0)).x))
		distanceMul = 1.0.xxxx;
#						endif
#					endif
#				endif

#				if defined(UNDERWATER)
	float4 depthControl = float4(0, 1, 1, 0);
#				elif defined(LOD)
	float4 depthControl = float4(1, 0, 0, 1);
#				elif defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)
	float4 depthControl = float4(0, 0, 1, 0);
#				else
	float4 depthControl = DepthControl * (distanceMul - 1) + 1;
#				endif
	float3 viewPosition = mul(FrameBuffer::CameraView, float4(input.WPosition.xyz, 1)).xyz;
	float2 screenUV = FrameBuffer::ViewToUV(viewPosition);
	const bool inWorld = (Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InWorld);

#				if defined(SKYLIGHTING)
	float wetnessOcclusion = 1.0;

	float3 positionMSSkylight = input.WPosition.xyz;

	sh2 skylightingSH = Skylighting::Sample(positionMSSkylight, float3(0, 0, 1));
	float skylighting = SphericalHarmonics::Unproject(skylightingSH, float3(0, 0, 1));

	float skylightingDiffuse = Skylighting::EvaluateDiffuse(skylightingSH, float3(0, 0, 1), Skylighting::GetFadeOutFactor(input.WPosition.xyz));

	wetnessOcclusion = inWorld ? pow(saturate(skylighting), 2) : 0;
#				endif

#				if defined(SKYLIGHTING)
	WaterNormalData waterData = GetWaterNormal(input, distanceBlendFactor, depthControl.z, viewDirection, depth, wetnessOcclusion);
#				else
	WaterNormalData waterData = GetWaterNormal(input, distanceBlendFactor, depthControl.z, viewDirection, depth, inWorld);
#				endif

	float3 normal = waterData.normal;

#				if defined(SNOW_COVER) && !(defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)) && (defined(UNDERWATER) || !defined(VC))
#					define ICE_SURFACE
#					if defined(UNDERWATER)
	const IceCover::Surface ice = IceCover::GetSurface(input.WPosition.xyz, float3(0.0, 0.0, -1.0), GetIceFlow(input), Normals01Sampler);
#					else
	const IceCover::Surface ice = IceCover::GetSurface(input.WPosition.xyz, viewDirection, GetIceFlow(input), Normals01Sampler);
#					endif
	normal = normalize(lerp(normal, float3(0.0, 0.0, 1.0), IceCover::GetAlpha(ice)));
#				endif

#				if defined(SKYLIGHTING)
	sh2 specularLobe = SphericalHarmonics::FauxSpecularLobe(normal, -viewDirection, 0.0);
	float skylightingSpecular = Skylighting::EvaluateSpecular(skylightingSH, specularLobe, Skylighting::GetFadeOutFactor(input.WPosition.xyz));
#				endif

	float fresnel = GetFresnelValue(normal, viewDirection);

#				if defined(SPECULAR) && (NUM_SPECULAR_LIGHTS != 0)
	float3 finalColor = 0.0.xxx;

#					if !defined(LIGHT_LIMIT_FIX)
	[unroll] for (int lightIndex = 0; lightIndex < NUM_SPECULAR_LIGHTS; ++lightIndex)
	{
		float3 lightVector = LightPos[lightIndex].xyz - (PosAdjust.xyz + input.WPosition.xyz);
		float3 lightDirection = normalize(normalize(lightVector) - viewDirection);
		float lightFade = saturate(length(lightVector) / LightPos[lightIndex].w);
		float lightColorMul = (1 - lightFade * lightFade);
#						if defined(ENABLE_LL)
		lightColorMul = pow(lightColorMul, TransferFunctions::GAME_GAMMA);
#						endif
		float LdotN = saturate(dot(lightDirection, normal));
		float3 lightColor = (Color::PointLight(LightColor[lightIndex].xyz) * (FresnelRI.z > 0 ? pow(LdotN, FresnelRI.z) : 1.0)) * lightColorMul;
		finalColor += lightColor;
	}
#					endif

	finalColor *= fresnel;
#					if defined(WETNESS_EFFECTS) && defined(DEBUG_WETNESS_EFFECTS)
	// DEBUG MODE: Override specular color with debug visualization
	float3 debugColor = WetnessEffects::GetDebugWetnessColorSpecular(waterData.rippleInfo, 2.5, 4.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#					endif

	isSpecular = true;
#				else

#					if defined(SKYLIGHTING)
	float3 specularColor = GetWaterSpecularColor(input, normal, viewDirection, distanceBlendFactor, skylightingSpecular, 0.0);
#					else
	float3 specularColor = GetWaterSpecularColor(input, normal, viewDirection, distanceBlendFactor, 1.0, 0.0);
#					endif

	DiffuseOutput diffuseOutput = GetWaterDiffuseColor(input, normal, viewDirection, distanceMul, depthControl.y, fresnel, viewPosition, depth);
#					if defined(PARTICLE_SIM)
	diffuseOutput.refractionColor = ApplyBloodDye(diffuseOutput.refractionColor, input.WPosition.xy + FrameBuffer::CameraPosAdjust.xy);
	diffuseOutput.refractionDiffuseColor = ApplyBloodDye(diffuseOutput.refractionDiffuseColor, input.WPosition.xy + FrameBuffer::CameraPosAdjust.xy);
#					endif

	float3 specularLighting = 0;
	float3 interiorLightIrradiance = 0;

#					if defined(LIGHT_LIMIT_FIX)
	uint lightCount = 0;

	uint clusterIndex = 0;
	if (LightLimitFix::GetClusterIndex(screenUV, viewPosition.z, clusterIndex)) {
		lightCount = LightLimitFix::lightGrid[clusterIndex].lightCount;
		uint lightOffset = LightLimitFix::lightGrid[clusterIndex].offset;
		[loop] for (uint i = 0; i < lightCount; i++)
		{
			uint clusteredLightIndex = LightLimitFix::lightList[lightOffset + i];
			LightLimitFix::Light light = LightLimitFix::lights[clusteredLightIndex];
			// Water has no engine shadow mask, so only shadow casters with a cached local shadow can light it.
			const bool localShadow = light.lightFlags & LightLimitFix::LightFlags::LocalShadow;
			const bool specularBlocked = (light.lightFlags & LightLimitFix::LightFlags::ShadowCaster) && !localShadow;
			if (LightLimitFix::IsLightIgnored(light) || (light.lightFlags & LightLimitFix::LightFlags::NoWater) || (specularBlocked && !SharedData::InInterior))
				continue;

			float3 lightDirection = light.positionWS.xyz - input.WPosition.xyz;
			float lightDist = length(lightDirection);

			float intensityMultiplier = LightLimitFix::GetAttenuation(lightDist, light);

			float3 normalizedLightDirection = normalize(lightDirection);

			float3 attenuatedLightColor = Color::PointLight(light.color.xyz) * light.fade * intensityMultiplier;

			if (SharedData::InInterior)
				interiorLightIrradiance += attenuatedLightColor * saturate(normalizedLightDirection.z);

			if (specularBlocked)
				continue;

			float3 H = normalize(normalizedLightDirection - viewDirection);
			float HdotN = saturate(dot(H, normal));

			float3 lightColor = attenuatedLightColor * (FresnelRI.z > 0 ? pow(HdotN, FresnelRI.z) : 1.0);

			// Water lights only with its narrow specular lobe, which a lamp's reflection fills on a few pixels: the local
			// shadow (a filtered cube map lookup) is only read where the lobe adds something.
			[branch] if (localShadow && max(lightColor.x, max(lightColor.y, lightColor.z)) > 1e-4)
				lightColor *= LightLimitFix::GetLocalShadowWithLightFade(DepthSampler, light.localShadowIndex, input.WPosition.xyz, FrameBuffer::CameraPosAdjust.xyz, normalizedLightDirection, false, Random::InterleavedGradientNoise(input.HPosition.xy, SharedData::FrameCount));

			specularLighting += lightColor;
		}
	}
	specularColor += specularLighting * 3;
#					endif

	float surfaceShadow;
	float dirShadow = ShadowSampling::Get3DFilteredShadow(input.WPosition.xyz, diffuseOutput.refractedViewDirection, input.HPosition.xy, surfaceShadow);

	float3 interiorWaterIrradiance = 1.0;
	[branch] if (SharedData::InInterior)
	{
		interiorWaterIrradiance = Color::Ambient(max(0, SharedData::GetAmbient(float3(0, 0, 1)))) + interiorLightIrradiance * Color::BRDFScale;
		diffuseOutput.refractionDiffuseColor *= interiorWaterIrradiance;
#					if !defined(REFRACTIONS)
		diffuseOutput.refractionColor *= interiorWaterIrradiance;
#					endif
	}
	else
	{
		float3 dirColor;
		float3 ambientColor;
		ShadowSampling::ExtractLighting(diffuseOutput.refractionDiffuseColor, input.WPosition.xyz, dirColor, ambientColor);

		dirColor *= dirShadow;

#					if defined(SKYLIGHTING)
		ambientColor = ColorManagement::SceneColor::ScaleByLinear(ambientColor, skylightingDiffuse);
#					endif

		diffuseOutput.refractionDiffuseColor = dirColor + ambientColor;
	}

#					if !defined(UNDERWATER)
	if (SharedData::enbSettings.EnableWater) {
		const float2 lightDisk = LightDisk::DirectionalSource();
		const float normalScatter = LightDisk::WrappedCosine(dot(normal.xyz, SharedData::DirLightDirection.xyz), 1.0, 0.5, lightDisk);
		const float viewScatter = LightDisk::WrappedCosine(dot(viewDirection.xyz, SharedData::DirLightDirection.xyz), 1.0, 0.5, lightDisk);
		float3 dirScatter = normalScatter * viewScatter * ShadowSampling::GetDirectionalLighting();
		diffuseOutput.refractionDiffuseColor += DeepColor.xyz * dirScatter * surfaceShadow * SharedData::enbSettings.WaterSunLightingMultiplier;
	}
#					endif

	float3 diffuseColor = lerp(diffuseOutput.refractionColor, diffuseOutput.refractionDiffuseColor, diffuseOutput.refractionMul);

	depthControl = DepthControl * (distanceMul - 1) + 1;

#					if defined(UNDERWATER)
	float3 finalSpecularColor = lerp(GetWaterColor(ShallowColor.xyz) * interiorWaterIrradiance, specularColor, 0.5);
	float transmission = GetWaterTransmissionToAir(normal, viewDirection, FresnelRI.x);
	float3 finalColor = saturate(1 - length(input.WPosition.xyz) * 0.002) * (transmission * (diffuseColor - finalSpecularColor)) + finalSpecularColor;
#						if defined(ICE_SURFACE)
	finalColor = IceCover::ApplyUnderwater(ice, finalColor);
#						endif
	// Add ripple and splash color effects for underwater
#						if defined(WETNESS_EFFECTS) && defined(DEBUG_WETNESS_EFFECTS)
	// DEBUG MODE: Override water color with debug visualization (darker for underwater)
	float3 debugColor = WetnessEffects::GetDebugWetnessColorUnderwater(waterData.rippleInfo, 1.5, 2.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#						endif
#					else

	float3 sunColor = GetSunColor(normal, viewDirection, input.WPosition.xyz) * surfaceShadow;

	float surfaceMul = diffuseOutput.refractionMul;
	float sunMul = depthControl.w;
	bool shoreFadedSurface = false;

	if (SharedData::enbSettings.EnableWater) {
		sunColor *= SharedData::enbSettings.WaterSunSpecularMultiplier;
#						if defined(DEPTH) && !defined(VERTEX_ALPHA_DEPTH) && defined(REFRACTIONS)
		surfaceMul = saturate(distanceMul.w * FogParam.z / max(min(ShoreFadeDepth, FogParam.z), 1e-4));
		sunMul = max(sunMul, surfaceMul);
		shoreFadedSurface = true;
#						endif
	}

#						if defined(VC)
	float specularFraction = lerp(1, fresnel * surfaceMul, distanceBlendFactor);
	float3 finalColorPreFog = lerp(diffuseColor, specularColor, specularFraction) + sunColor * sunMul;

	finalColorPreFog = ApplyWaterSurfaceMedium(finalColorPreFog, input);

	float3 finalColor = finalColorPreFog;

#							if defined(WETNESS_EFFECTS) && defined(DEBUG_WETNESS_EFFECTS)
	// DEBUG MODE: Override water color with debug visualization
	float3 debugColor = WetnessEffects::GetDebugWetnessColorStandard(waterData.rippleInfo, 2.0, 3.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#							endif

#						else
	float specularFraction = lerp(1, fresnel, distanceBlendFactor);
	float waterOpacity = diffuseOutput.refractionMul;
	float3 finalColorPreFog;
	if (shoreFadedSurface) {
		float reflectionWeight = specularFraction * surfaceMul;
		waterOpacity = max(lerp(diffuseOutput.refractionMul, 1.0, reflectionWeight), 1e-3);
		finalColorPreFog = (diffuseOutput.refractionDiffuseColor * (diffuseOutput.refractionMul * (1.0 - reflectionWeight)) + specularColor * reflectionWeight + sunColor * (sunMul * surfaceMul)) / waterOpacity;
	} else {
		finalColorPreFog = lerp(diffuseOutput.refractionDiffuseColor, specularColor, specularFraction) + sunColor * depthControl.w;
	}

#							if defined(ICE_SURFACE)
	float3 iceSunlight = dirShadow;
#								if defined(PHYSICAL_SKY)
	if (SharedData::physSkyData.enabled)
		iceSunlight *= PhysSky::SampleDirLightTr(DepthSampler) * PhysSky::GetDirlightTransmittance(input.WPosition.xyz + FrameBuffer::CameraPosAdjust.xyz, DepthSampler, true);
#								endif
#								if defined(EXP_HEIGHT_FOG)
	if (SharedData::exponentialHeightFogSettings.enabled)
		iceSunlight *= ExponentialHeightFog::GetSunlightFogAttenuation(input.WPosition.xyz, FrameBuffer::CameraPosAdjust.xyz);
#								endif
#								if defined(SKYLIGHTING)
	IceCover::Apply(ice, input.WPosition.xyz, viewDirection, specularColor, iceSunlight, skylightingDiffuse, Normals01Sampler, finalColorPreFog, waterOpacity);
#								else
	IceCover::Apply(ice, input.WPosition.xyz, viewDirection, specularColor, iceSunlight, 1.0, Normals01Sampler, finalColorPreFog, waterOpacity);
#								endif
#							endif

	finalColorPreFog = ApplyWaterSurfaceMedium(finalColorPreFog, input);

	float3 refractionColor = ApplyWaterRefractionFog(diffuseOutput.refractionColor, diffuseOutput.depth, input.WPosition.xyz);

	float3 finalColor = lerp(refractionColor, finalColorPreFog, waterOpacity);
#							if defined(WETNESS_EFFECTS) && defined(DEBUG_WETNESS_EFFECTS)
	// DEBUG MODE: Override water color with debug visualization
	float3 debugColor = WetnessEffects::GetDebugWetnessColorStandard(waterData.rippleInfo, 2.0, 3.0);
	if (any(debugColor)) {
		finalColor = debugColor;
	}
#							endif
#						endif

#						if defined(EXTENDED_HORIZON) && (defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG))
	if (ExtendedHorizon::Enabled() && SharedData::PostWaterComposite && inWorld && !(Permutation::ExtraShaderDescriptor & Permutation::ExtraFlags::InReflection))
		finalColor = ApplyFarWaterMedium(finalColor, input.WPosition.xyz, input.HPosition.z, screenUV);
#						endif

#					endif
#				endif
	psout.Lighting = float4(PreExposure::EncodeScene(finalColor * SharedData::waterCustomizationSettings.Brightness), isSpecular);
#			endif

#			if defined(STENCIL)
	float3 viewDirection = normalize(input.WorldPosition.xyz);
	float3 normal =
		normalize(cross(ddx_coarse(input.WorldPosition.xyz), ddy_coarse(input.WorldPosition.xyz)));
	float VdotN = dot(viewDirection, normal);
	psout.WaterMask = float4(0, 0, VdotN, 0);

	psout.MotionVector = MotionBlur::GetSSMotionVector(input.WorldPosition, input.PreviousWorldPosition);
#			endif

	return psout;
}
#		endif  // PHYSICAL_WATER

#	endif

#endif
