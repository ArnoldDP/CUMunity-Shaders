#ifndef __SKIN_HLSLI__
#define __SKIN_HLSLI__

#include "Common/BRDF.hlsli"
#include "Common/Color.hlsli"
#include "Common/LightDisk.hlsli"
#include "Common/LightingCommon.hlsli"
#include "Common/Math.hlsli"
#include "Common/Shading.hlsli"
#include "Common/SharedData.hlsli"

namespace Skin
{
	float CalculateCurvature(float3 N)
	{
		const float3 dNdx = ddx(N);
		const float3 dNdy = ddy(N);
		return length(float2(dot(dNdx, dNdx), dot(dNdy, dNdy)));
	}

#if defined(PSHADER)
	cbuffer SkinPerGeometry : register(b7)
	{
		float4 skinPerGeometry;
		float4 skinMaterialFlags;
		SharedData::SkinData skinPerGeometryProfile;
		// Head only, one weight per wrinkle layer: [0] brow raise left, right, brow furrow left, right;
		// [1] squint left, right, blink left, right; [2] smile, snarl, shout, sad; [3..6] the 16 lip-sync shapes
		float4 skinFaceWeights[7];
		float4 skinDebugParams;   // x: debug view (1 face weights, 2 wrinkle normal change, 3 crease amount, 4 mesh position, 5 shape correction); y: expression blood flow strength
		float4 skinCondition;     // the actor's skin condition, set by other mods: x flush, y pallor, z frostbite, each 0-1; w how exposed the shape is to frostbite (hands and feet 1), standing in for a missing subsurface map
		float4 skinWrinkleParams; // x: wrinkle strength, 0 when the head has no wrinkle map; y: crease strength; z: crease density; w: detail tiles per mesh unit and UV tile when the slot holds a body's mesh position map, else 0
		float4 skinGearParams;
	};

	// Baked per head type from its expression morphs, R10G10B10A2 holding -1..1 around 512.
	// Slices 0-27, one per face weight: how that expression turns the head's model-space normal.
	// Slices 28-39, for the first 12 weights: how it compresses the skin, as half the compression times the
	// doubled angle of the compression axis in UV space, and in z half the change in surface area.
	// Shared with Landscape Seams, which reads it on landscape only (Skin::kWrinkleSlot).
	Texture2DArray<float4> TexSkinWrinkles : register(t120);

	struct Wrinkles
	{
		float3 normalDelta;  // model space
		float2 compression;  // compression (1 = 50%) times the doubled angle of its UV axis
		float areaChange;    // change in surface area (1 = 50%): negative where skin bunches up, positive where it is pulled thin
	};

	Wrinkles SampleWrinkles(float2 uv, SamplerState samplerState)
	{
		const float2 uvDX = ddx(uv);
		const float2 uvDY = ddy(uv);
		Wrinkles result;
		result.normalDelta = 0;
		result.compression = 0;
		result.areaChange = 0;
		for (uint layer = 0; layer < 28; ++layer) {
			const float weight = skinFaceWeights[layer >> 2][layer & 3];
			[branch] if (weight > 0.004f)
			{
				const float3 encoded = TexSkinWrinkles.SampleGrad(samplerState, float3(uv, layer), uvDX, uvDY).xyz;
				result.normalDelta += weight * (encoded * (1023.0f / 511.0f) - 512.0f / 511.0f);
				[branch] if (layer < 12 && (skinWrinkleParams.y > 0.0f || skinDebugParams.y > 0.0f))
				{
					const float3 squeezed = weight * (TexSkinWrinkles.SampleGrad(samplerState, float3(uv, layer + 28), uvDX, uvDY).xyz * (1023.0f / 511.0f) - 512.0f / 511.0f);
					result.compression += squeezed.xy;
					result.areaChange += squeezed.z;
				}
			}
		}
		result.normalDelta *= skinWrinkleParams.x;
		return result;
	}

	// Blood is pushed into skin that bunches up and out of skin that is pulled thin. Expression morphs change
	// area by a few percent only, so at strength 1 the tint is full at 6% area change. Skin squeezed along one
	// axis flushes too, even where it spreads sideways and keeps its area.
	float3 ApplyBloodFlow(float3 color, float areaChange, float2 compression)
	{
		const float strength = skinDebugParams.y;
		const float flushed = saturate((max(-areaChange, 0.0f) * 8.0f + length(compression) * 1.5f) * strength);
		const float drained = saturate(max(areaChange, 0.0f) * 8.0f * strength) * (1.0f - flushed);
		color *= lerp(1.0f, float3(1.02f, 0.70f, 0.67f), flushed);
		return lerp(color, color * float3(0.94f, 1.06f, 1.09f) + 0.03f, drained * 0.8f);
	}

	// Tints skin by the actor's condition. `thin` is how thin the skin is, 0-1, from the subsurface map: ears, nose,
	// lips and fingers, which is where blood shows most and frostbite starts. `face` is 1 on a head, 0 elsewhere.
	float3 ApplyCondition(float3 color, float thin, float face)
	{
		// Everything that can show across a seam (head to neck, hand to wrist) is the same on every shape:
		// only the subsurface map, which fades out before the mesh edges, varies it. Per-shape weights
		// (face, skinCondition.w) would draw a line where two shapes meet.
		const float luminance = dot(color, float3(0.30f, 0.59f, 0.11f));
		// Flush: stronger wherever skin is thin.
		const float flushed = saturate(skinCondition.x * (0.4f + 0.5f * thin));
		color *= lerp(1.0f, float3(1.03f, 0.74f, 0.72f), flushed);
		// Pallor: the red goes, leaving skin lighter and slightly sallow.
		const float pale = saturate(skinCondition.y * 0.45f);
		color = lerp(color, luminance * float3(1.10f, 1.08f, 1.0f), pale);
		// Frostbite: thin skin turns waxy blue-grey first and the area grows with the amount; skin around it
		// reddens, as cold skin does before it is damaged. Hands and feet have no subsurface map but are where
		// cold bites first, so skinCondition.w stands in for it there, for the blue only.
		const float bitThin = max(thin, skinCondition.w);
		const float bitten = smoothstep(0.0f, 0.35f, bitThin - (0.85f - 0.75f * skinCondition.z)) * saturate(skinCondition.z * 4.0f);
		const float nipped = saturate(skinCondition.z * (0.45f + 0.5f * thin)) * (1.0f - bitten);
		color *= lerp(1.0f, float3(1.04f, 0.78f, 0.78f), nipped * 0.6f);
		return lerp(color, luminance * float3(0.70f, 0.76f, 0.90f) + float3(0.010f, 0.015f, 0.030f), bitten * 0.75f);
	}

	// How strongly the skin creases, 0-1, from the summed compression: nothing below 3%, full at 20%.
	float CreaseAmount(float2 compression)
	{
		return smoothstep(0.06f, 0.4f, length(compression));
	}

	float CreaseNoise(float2 p)
	{
		const float2 cell = floor(p);
		const float2 t = p - cell;
		const float2 s = t * t * (3.0f - 2.0f * t);
		const float4 corners = frac(sin(float4(
									   dot(cell, float2(127.1f, 311.7f)), dot(cell + float2(1, 0), float2(127.1f, 311.7f)),
									   dot(cell + float2(0, 1), float2(127.1f, 311.7f)), dot(cell + float2(1, 1), float2(127.1f, 311.7f)))) *
								   43758.5453f);
		return lerp(lerp(corners.x, corners.y, s.x), lerp(corners.z, corners.w, s.x), s.y);
	}

	// Tangent-space normal of fine creases running across the compression axis, which they follow from pixel
	// to pixel, so they curve where it turns. `uvFootprint` is the UV length one pixel covers; lines finer than that fade out.
	// `cavity` receives how deep in a groove the pixel sits, 0-1, for shading the groove.
	float3 CreaseNormal(float2 uv, float2 compression, float uvFootprint, out float cavity)
	{
		cavity = 0;
		const float density = skinWrinkleParams.z;
		const float resolved = saturate(1.5f - uvFootprint * density * 3.0f);
		const float amount = CreaseAmount(compression) * skinWrinkleParams.y * resolved;
		if (amount <= 0.001f)
			return float3(0, 0, 1);

		const float2 axis = compression / max(length(compression), 1e-6f);
		// Break the lines up: shift them by up to half a spacing and let them come and go along their length.
		const float2 shifted = uv + (float2(CreaseNoise(uv * density * 0.17f), CreaseNoise(uv * density * 0.17f + 47.0f)) - 0.5f) / density;
		const float presence = lerp(0.35f, 1.0f, CreaseNoise(uv * density * 0.06f + 19.0f));

		// The direction across the lines, straight from the axis. Its sign is arbitrary, which the rest allows for.
		float2 across;
		sincos(0.5f * atan2(axis.y, axis.x), across.y, across.x);

		// Counting lines from the UV origin would crowd them wherever the direction turns, more so the further
		// from the origin. They are counted from the nearest points of a grid instead, a few lines apart.
		const float cellLines = 4.0f;
		const float2 cell = shifted * density / cellLines - 0.5f;
		const float2 corner = floor(cell);
		const float2 blend = smoothstep(0.0f, 1.0f, cell - corner);
		const float fromCorner = dot(shifted - (corner + 0.5f) * cellLines / density, across) * density;
		// The neighbouring grid points count the same lines a whole number of lines off, plus a remainder that
		// depends only on the direction. Easing that remainder in across the cell joins the counts into one set
		// of lines. Where the remainder is half a line it could go either way, and the lines fade out there.
		const float2 remainder = frac(-cellLines * across + 0.5f) - 0.5f;
		const float2 undecided = smoothstep(0.5f, 0.38f, abs(remainder));
		const float2 between = saturate(min(blend, 1.0f - blend) * 8.0f);
		const float2 joined = lerp(1.0f, undecided, between);
		const float phase = (fromCorner + dot(blend, remainder)) * Math::TAU;

		// Height is a row of rounded grooves, -(0.5 + 0.5 cos)^3; this is its slope across the lines.
		const float ridge = 0.5f + 0.5f * cos(phase);
		const float depth = amount * presence * joined.x * joined.y;
		cavity = saturate(ridge * ridge * ridge * depth);
		const float2 slope = across * (1.5f * ridge * ridge * sin(phase)) * depth;
		return normalize(float3(-slope, 1.0f));
	}

	// Debug tint: red = brows, green = mouth, blue = eyes, over a dim grey so an idle face stays visible.
	float3 FaceWeightsDebugColor()
	{
		const float4 browWeights = skinFaceWeights[0];
		const float4 eyeWeights = skinFaceWeights[1];
		const float4 mouthWeights = max(max(skinFaceWeights[2], skinFaceWeights[3]), max(max(skinFaceWeights[4], skinFaceWeights[5]), skinFaceWeights[6]));
		const float brows = max(max(browWeights.x, browWeights.y), max(browWeights.z, browWeights.w));
		const float mouth = max(max(mouthWeights.x, mouthWeights.y), max(mouthWeights.z, mouthWeights.w));
		const float eyes = max(max(eyeWeights.x, eyeWeights.y), max(eyeWeights.z, eyeWeights.w));
		return 0.05 + 0.95 * saturate(float3(brows, mouth, eyes));
	}

	SharedData::SkinData GetSkinData()
	{
		return skinPerGeometryProfile;
	}
#else
	SharedData::SkinData GetSkinData()
	{
		return SharedData::skinData;
	}
#endif
#if defined(CS_SKIN_SHADING)
	Texture2D<float4> TexSkinDetailNormal : register(t72);
	SamplerState DetailSampler : register(s15);

	// xyz: where a pixel of a body shape sits on its unposed mesh, from its baked map; see SkinFrames in the plugin.
	// w: 0 where the texture layout is too squeezed for the map to hold a usable position, 1 elsewhere.
	float4 SampleMeshPosition(float2 uv, SamplerState samplerState)
	{
		const float4 texel = TexSkinWrinkles.SampleLevel(samplerState, float3(uv, 0), 0);
		return float4(texel.xyz * 256.0f - 128.0f, texel.w);
	}

	// The change to a body's model-space normal that fits its normal map to the shape of its mesh.
	float3 SampleShapeCorrection(float2 uv, SamplerState samplerState)
	{
		return TexSkinWrinkles.SampleLevel(samplerState, float3(uv, 1), 0).xyz * 4.0f - 2.0f;
	}

	float3 UnpackDetailNormal(float2 coords, float weight, bool normalOnly, float footprint)
	{
		float3 detail = TexSkinDetailNormal.SampleGrad(DetailSampler, coords, float2(footprint, 0), float2(0, footprint)).rgb * 2.0f - 1.0f;
		if (normalOnly)
			detail.z = sqrt(saturate(1.0f - dot(detail.xy, detail.xy)));
		return normalize(float3(detail.xy * weight, max(detail.z, 1e-4f)));
	}

	// The detail normal projected along the three mesh axes and blended by facing, so it needs no tangents and
	// does not follow the texture layout. Returns the detailed normal in mesh space.
	// [Ben Golus 2017, "Normal Mapping for a Triplanar Shader"]
	float3 ProjectedDetailNormal(float3 coords, float3 normal, float weight, bool normalOnly, float footprint)
	{
		float3 blend = abs(normal);
		blend *= blend;
		blend *= blend;
		blend /= blend.x + blend.y + blend.z;
		float3 result = 0;
		[branch] if (blend.x > 0.01f)
		{
			const float3 detail = UnpackDetailNormal(coords.zy, weight, normalOnly, footprint);
			result += float3(detail.z * normal.x, detail.y + normal.y, detail.x + normal.z) * blend.x;
		}
		[branch] if (blend.y > 0.01f)
		{
			const float3 detail = UnpackDetailNormal(coords.xz, weight, normalOnly, footprint);
			result += float3(detail.x + normal.x, detail.z * normal.y, detail.y + normal.z) * blend.y;
		}
		[branch] if (blend.z > 0.01f)
		{
			const float3 detail = UnpackDetailNormal(coords.xy, weight, normalOnly, footprint);
			result += float3(detail.x + normal.x, detail.y + normal.y, detail.z * normal.z) * blend.z;
		}
		return normalize(result);
	}

	float3x3 SurfaceBasis(float3 position, float3 normal, float2 uv)
	{
		float3 dx = ddx(position), dy = ddy(position);
		float2 du = ddx(uv), dv = ddy(uv);
		float determinant = du.x * dv.y - du.y * dv.x;
		float signUV = determinant < 0 ? -1.0f : 1.0f;
		float3 tangent = (dx * dv.y - dy * du.y) * signUV;
		tangent -= normal * dot(normal, tangent);
		float3 fallbackAxis = abs(normal.z) < 0.999f ? float3(0, 0, 1) : float3(0, 1, 0);
		if (abs(determinant) < 1e-12f || dot(tangent, tangent) < 1e-12f)
			tangent = cross(fallbackAxis, normal);
		tangent = normalize(tangent);
		float3 bitangent = (dy * du.x - dx * dv.x) * signUV;
		float handedness = dot(cross(normal, tangent), bitangent) < 0 ? -1.0f : 1.0f;
		return float3x3(tangent, cross(normal, tangent) * handedness, normal);
	}

	// [Jorge Jimenez, Diego Gutierrez 2015, "Separable Subsurface Scattering"]
	// https://www.iryoku.com/separable-sss/
	float3 SSSSTransmittance(float translucency, float sssWidth, float NdotL, float d, float2 disk)
	{
		/**
		* Calculate the scale of the effect.
		*/
		float scale = 8.25 * (1.0 - translucency) / sssWidth;

		/**
		* First we shrink the position inwards the surface to avoid artifacts:
		* (Note that this can be done once for all the lights)
		*/
		// float4 shrinkedPos = float4(worldPosition - 0.005 * worldNormal, 1.0);

		/**
		* Now we calculate the thickness from the light point of view:
		*/
		// float4 shadowPosition = mul(shrinkedPos, lightViewProjection);
		// float d1 = SSSSSampleShadowmap(shadowPosition.xy / shadowPosition.w).r; // 'd1' has a range of 0..1
		// float d2 = shadowPosition.z; // 'd2' has a range of 0..'lightFarPlane'
		// d1 *= lightFarPlane; // So we scale 'd1' accordingly:
		// float d = scale * abs(d1 - d2);
		d = scale * abs(d);  // Use the passed 'd' value instead of calculating it here.

		/**
		* Armed with the thickness, we can now calculate the color by means of the
		* precalculated transmittance profile.
		* (It can be precomputed into a texture, for maximum performance):
		*/
		float dd = -d * d;
		float3 profile = float3(0.233, 0.455, 0.649) * exp(dd / 0.0064) +
		                 float3(0.1, 0.336, 0.344) * exp(dd / 0.0484) +
		                 float3(0.118, 0.198, 0.0) * exp(dd / 0.187) +
		                 float3(0.113, 0.007, 0.007) * exp(dd / 0.567) +
		                 float3(0.358, 0.004, 0.0) * exp(dd / 1.99) +
		                 float3(0.078, 0.0, 0.0) * exp(dd / 7.41);

		/**
		* Using the profile, we finally approximate the transmitted lighting from
		* the back of the object:
		*/
		return profile * LightDisk::WrappedCosine(-NdotL, 0.3, 1.0, disk);
	}

	float3 DualSpecularGGX(float AverageRoughness, float Lobe0Roughness, float Lobe1Roughness, float LobeMix, float3 SpecularColor, float NdotL, float NdotV, float NdotH, float VdotH, float2 disk, out float3 F)
	{
		const float lobe0 = BRDF::D_GGX(max(Lobe0Roughness, 0.04), NdotH) * LightDisk::GGXNormalization(max(Lobe0Roughness, 0.04), disk);
		const float lobe1 = BRDF::D_GGX(max(Lobe1Roughness, 0.04), NdotH) * LightDisk::GGXNormalization(max(Lobe1Roughness, 0.04), disk);
		float D = lerp(lobe0, lobe1, LobeMix);
		float G = BRDF::Vis_SmithJointApprox(AverageRoughness, NdotV, NdotL);
		F = BRDF::F_Schlick(SpecularColor, VdotH);

		return D * G * F;
	}

	float3 CharlieSpecular(float3 N, float3 V, float3 L, float NdotV, MaterialProperties material)
	{
		const float3 H = normalize(V + L);
		const float NdotL = clamp(dot(N, L), 1e-5, 1.0);
		return BRDF::D_Charlie(material.FuzzRoughness, saturate(dot(N, H))) * BRDF::Vis_Neubelt(NdotV, NdotL) *
		       BRDF::F_Schlick(material.FuzzColor, saturate(dot(V, H))) * NdotL;
	}

	float FilterRoughness(float roughness, float3 normalDx, float3 normalDy)
	{
		const float variance = 0.25 * (dot(normalDx, normalDx) + dot(normalDy, normalDy));
		const float alpha = roughness * roughness;
		return sqrt(sqrt(saturate(alpha * alpha + min(2.0 * variance, 0.18))));
	}

	float NormalMapShadow(Texture2D<float4> normalTexture, SamplerState normalSampler, float2 uv, float3x3 decode, float3x3 frame, float3 lightDir, float worldPerUV, float footprint, float4 shadowParams)
	{
		const float maxSlope = 2.7;
		const float3 localLight = mul(frame, lightDir);
		const float lengthXY = length(localLight.xy);
		if (lengthXY < 1e-3)
			return 1.0;
		const float tanElevation = max(localLight.z, 0.0) / lengthXY;
		if (tanElevation >= maxSlope)
			return 1.0;

		const float2 dir = localLight.xy / lengthXY;
		const float uvPerWorld = rcp(max(worldPerUV, 1e-4));
		const float traceLength = shadowParams.y;
		const float hardness = shadowParams.z;
		float2 dimensions;
		normalTexture.GetDimensions(dimensions.x, dimensions.y);
		const float texDim = max(dimensions.x, dimensions.y);

		const uint stepCount = 8;
		float height = 0.0;
		float occlusion = 0.0;
		float previousEnd = 0.0;
		[loop] for (uint i = 1; i <= stepCount; i++)
		{
			const float t = (float)i / (float)stepCount;
			const float end = traceLength * t * t;
			const float stepLength = end - previousEnd;
			const float2 sampleUV = uv + dir * ((previousEnd + stepLength * 0.5) * uvPerWorld);
			const float mipLevel = log2(max(max(footprint, stepLength * uvPerWorld) * texDim, 1.0));
			const float3 encoded = normalTexture.SampleLevel(normalSampler, sampleUV, mipLevel).xyz;
#	if defined(MODELSPACENORMALS)
			const float3 n = mul(frame, normalize(mul(decode, encoded.xzy * 2.0 - 1.0)));
#	else
			const float3 n = mul(frame, normalize(mul(decode, encoded * 2.0 - 1.0)));
#	endif
			const float slope = -dot(n.xy, dir) / max(n.z, 0.35);
			height += stepLength * (slope - tanElevation);
			occlusion = max(occlusion, height / end * (1.0 - t * t));
			if (occlusion * hardness >= 1.0 || height + (maxSlope - tanElevation) * (traceLength - end) <= 0.0)
				break;
			previousEnd = end;
		}
		return 1.0 - saturate(occlusion * hardness) * shadowParams.x;
	}

	float3 PenumbraScattering(float shadow)
	{
		const float3 bleed = float3(0.6, 0.15, 0.1);
		const float s = saturate(shadow);
		return s + bleed * s * (1.0 - s);
	}

	void SkinDirectLightInput(
		out DirectLightingOutput lightingOutput,
		DirectContext context,
		MaterialProperties material)
	{
		lightingOutput = (DirectLightingOutput)0;
		context.lightColor *= Color::PBRLightingCompensation * PenumbraScattering(context.detailedShadow);

		const float3 N = context.worldNormal;
		const float3 V = context.viewDir;
		const float3 L = context.lightDir;
		const float3 specularLight = LightDisk::SpecularDirection(N, V, L, context.lightDisk);
		const float3 H = context.lightDisk.x > 0.0 ? normalize(V + specularLight) : context.halfVector;

		const float oNdotL = dot(N, L);
		const float diffuseCosine = max(LightDisk::DiffuseCosine(oNdotL, context.lightDisk), 1e-5);
		const float NdotL = clamp(dot(N, specularLight), 1e-5, 1.0);
		float NdotV = saturate(abs(dot(N, V)) + EPSILON_DOT_CLAMP);
		float NdotH = saturate(dot(N, H));
		float VdotH = saturate(dot(V, H));

		float averageRoughness = lerp(material.Roughness, material.RoughnessSecondary, material.SecondarySpecIntensity);
		SharedData::SkinData skinData = GetSkinData();

#	if defined(DEFERRED)
		const float3 scatteredCosine = diffuseCosine;
#	else
		const float3 wrap = float3(0.4, 0.15, 0.1) * saturate(skinData.sssParams.z);
		const float3 scatteredCosine = max(float3(
											   LightDisk::WrappedCosine(oNdotL, wrap.x, rcp(1.0 + wrap.x), context.lightDisk),
											   LightDisk::WrappedCosine(oNdotL, wrap.y, rcp(1.0 + wrap.y), context.lightDisk),
											   LightDisk::WrappedCosine(oNdotL, wrap.z, rcp(1.0 + wrap.z), context.lightDisk)),
			1e-5);
#	endif

		lightingOutput.diffuse += context.lightColor * scatteredCosine * BRDF::Diffuse_Burley(averageRoughness, NdotV, diffuseCosine, saturate(dot(V, context.halfVector)));
		float3 F;
		float3 F0 = material.F0;

		lightingOutput.specular += DualSpecularGGX(averageRoughness, material.Roughness, material.RoughnessSecondary, material.SecondarySpecIntensity, F0, NdotL, NdotV, NdotH, VdotH, context.lightDisk, F) * context.lightColor * NdotL;

		lightingOutput.specular *= material.DirectSpecularEnergyCompensation;
		lightingOutput.diffuse *= 1 - F;

		if (material.FuzzWeight > 0.0) {
			float3 fuzzF = BRDF::F_Schlick(material.FuzzColor, saturate(dot(V, context.halfVector)));
			float3 fuzzSpecular = CharlieSpecular(N, V, L, NdotV, material);
			if (context.lightDisk.x > 0.0) {
				float3 center, x, y;
				LightDisk::QuadratureAxes(L, context.lightDisk, center, x, y);
				fuzzSpecular = 0.25 * (CharlieSpecular(N, V, center + x, NdotV, material) + CharlieSpecular(N, V, center - x, NdotV, material) +
										  CharlieSpecular(N, V, center + y, NdotV, material) + CharlieSpecular(N, V, center - y, NdotV, material));
			}
			fuzzSpecular *= context.lightColor;
			float2 fuzzSpecularBRDF = BRDF::EnvBRDFApproxLazarov(material.FuzzRoughness, NdotV);
			fuzzSpecular *= 1 + material.FuzzColor * (1 / (fuzzSpecularBRDF.x + fuzzSpecularBRDF.y) - 1);

			float3 retainedEnergy = 1.0f - saturate(fuzzF * material.FuzzWeight);
			lightingOutput.diffuse *= retainedEnergy;
			lightingOutput.specular *= retainedEnergy;
			lightingOutput.specular += fuzzSpecular * material.FuzzWeight;
		}

		float3 sssTransmittance = SSSSTransmittance(
									  0.0f,
									  max(skinData.sssParams.y, 1e-4f),
									  oNdotL,
									  material.Thickness,
									  context.lightDisk) *
		                          skinData.sssParams.x * skinData.sssParams.w;
		lightingOutput.transmission = min(sssTransmittance * context.lightColor * context.softShadow * material.BaseColor, context.lightColor);
	}

	// Ambient diffuse occlusion from the skin AO map; direct light does not get it.
	float3 DiffuseAO(MaterialProperties material)
	{
		return MultiBounceAO(material.BaseColor, material.AO);
	}

	void SkinIndirectLobeWeights(
		out IndirectLobeWeights lobeWeights,
		MaterialProperties material,
		IndirectContext context)
	{
		lobeWeights = (IndirectLobeWeights)0;

		const float3 N = context.worldNormal;
		const float3 V = context.viewDir;
		const float3 VN = context.vertexNormal;

		float NdotV = saturate(dot(N, V));

		float averageRoughness = lerp(material.Roughness, material.RoughnessSecondary, material.SecondarySpecIntensity);

		float2 specularBRDF = BRDF::EnvBRDF(averageRoughness, NdotV);

		lobeWeights.specular = material.F0 * specularBRDF.x + specularBRDF.y;

		lobeWeights.diffuse = material.BaseColor * (1.0 - saturate(lobeWeights.specular));
		lobeWeights.specular *= 1 + material.F0 * (1 / (specularBRDF.x + specularBRDF.y) - 1);

		float3 R = reflect(-V, N);
		float horizon = min(1.0 + dot(R, VN), 1.0);
		horizon *= horizon;
		lobeWeights.specular *= horizon;

		float3 diffuseAO = DiffuseAO(material);
		float3 specularAO = MultiBounceAO(material.F0, SpecularAOLagarde(NdotV, material.AO, averageRoughness));

		lobeWeights.diffuse *= diffuseAO;
		lobeWeights.specular *= specularAO;
	}

	float FBM(float2 uv, float base_scale, int octaves, float lacunarity, float persistence, float z_offset_multiplier)
	{
		float total = 0.0;
		float frequency = base_scale;
		float amplitude = 1.0;
		float max_amplitude = 0.0;
		for (int i = 0; i < octaves; i++) {
			total += amplitude * (Random::perlinNoise(float3(uv * frequency, (float)i * z_offset_multiplier)) + 1.0) * 0.5;

			max_amplitude += amplitude;
			amplitude *= persistence;
			frequency *= lacunarity;
		}
		if (max_amplitude > 0.0) {
			return total / max_amplitude;
		}
		return 0.0;
	}

	float PerlinNoise(float2 uv, float scale, float lacunarity, float persistence, float strength)
	{
		if (strength <= 0.001f) {
			return 0.0f;
		}
		if (strength >= 0.999f) {
			return 1.0f;
		}
		int octaves = 5;
		float z_offset_multiplier = 7.375f;

		float noise_value = FBM(uv, scale, octaves, lacunarity, persistence, z_offset_multiplier);

		float dynamic_threshold = 1.0f - strength;

		float sweat_intensity = saturate((noise_value - dynamic_threshold) / strength);

		sweat_intensity = pow(sweat_intensity, 1.5f);

		if (strength > 0.8f) {
			sweat_intensity = sweat_intensity * saturate(0.99f - (strength - 0.8f) * 5.0f) + (strength - 0.8f) * 5.0f;
		}
		return pow(sweat_intensity, 0.1f);
	}
#endif

	float2 GetWetness(float z, float3 modelNormal)
	{
		if (!any(skinPerGeometry.xyw))
			return 0.f;

		float waterWet = 0.0f;
		float waterLevel = skinPerGeometry.z;

		waterWet = skinPerGeometry.y * (1 - smoothstep(waterLevel - 2.5f, waterLevel + 2.5f, z));
		waterWet = max(waterWet, skinPerGeometry.w);

		float sweatWet = skinPerGeometry.x;
#if !defined(SKIN)
		sweatWet *= 1.0f - saturate(dot(modelNormal, float3(0, 0, 1)));
#endif
		return float2(sweatWet, waterWet);
	}
}

#endif  // __SKIN_HLSLI__
