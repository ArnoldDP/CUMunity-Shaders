#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/Random.hlsli"
#include "Common/SharedData.hlsli"

#include "Common/Game.hlsli"
#include "LightLimitFix/Attenuation.hlsli"

namespace LightLimitFix
{

#include "LightLimitFix/Common.hlsli"

	cbuffer StrictLightData : register(b3)
	{
		uint NumStrictLights;
		int RoomIndex;
		uint ShadowBitMask;
		uint FirstPerson;
		float4 WorldEyePosition;
		Light StrictLights[15];
	};

	StructuredBuffer<Light> lights : register(t35);
	StructuredBuffer<uint> lightList : register(t36);       //MAX_CLUSTER_LIGHTS * 16^3
	StructuredBuffer<LightGrid> lightGrid : register(t37);  //16^3

	struct LocalShadowData
	{
		column_major float4x4 ShadowProj;
		float4 Params;   // x: 0 spot / 1 hemisphere / 2 omni, y: radius (<= 0 = no data), z: depth bias, w: fade-in
		float4 Params2;  // x: spot cone falloff exponent, y: skinned receiver offset toward the light
		float4 Origin;
	};

	StructuredBuffer<LocalShadowData> LocalShadows : register(t102);
	Texture2DArray<float> LocalShadowMaps : register(t103);

	static const uint LOCAL_SHADOW_TYPE_SPOT = 0;
	static const uint LOCAL_SHADOW_TYPE_HEMISPHERE = 1;
	static const uint LOCAL_SHADOW_TYPE_OMNI = 2;

	bool GetClusterIndex(in float2 uv, in float z, inout uint clusterIndex)
	{
		const uint3 clusterSize = SharedData::lightLimitFixSettings.ClusterSize.xyz;

		if (!FrameBuffer::FrameParams.y)  // Fix first person lights
			uv = 0.5;

		z = max(z, SharedData::CameraData.y);

		uint clusterZ = log(z / SharedData::CameraData.y) * clusterSize.z / log(SharedData::CameraData.x / SharedData::CameraData.y);
		uint3 cluster = uint3(uint2(uv * clusterSize.xy), clusterZ);

		// Bounds validation to prevent out-of-range cluster indices
		if (any(cluster >= clusterSize))
			return false;

		clusterIndex = cluster.x + (clusterSize.x * cluster.y) + (clusterSize.x * clusterSize.y * cluster.z);
		return true;
	}

	bool IsLightIgnored(Light light)
	{
		if (light.lightFlags & LightLimitFix::LightFlags::Shadow) {
			return !(ShadowBitMask & (1 << light.shadowLightIndex));
		}

		bool lightIgnored = false;
		if ((light.lightFlags & LightFlags::PortalStrict) && RoomIndex >= 0) {
			lightIgnored = true;
			int roomIndex = RoomIndex;
			[unroll] for (int flagsIndex = 0; flagsIndex < 4; ++flagsIndex)
			{
				if (roomIndex < 32) {
					if (((light.roomFlags[flagsIndex] >> roomIndex) & 1) == 1) {
						lightIgnored = false;
					}
					break;
				}
				roomIndex -= 32;
			}
		}
		return lightIgnored;
	}

	float2x2 GetShadowRotationMatrix(float noise)
	{
		float angle = noise * Math::TAU;
		float sinAngle, cosAngle;
		sincos(angle, sinAngle, cosAngle);
		return float2x2(cosAngle, sinAngle, -sinAngle, cosAngle);
	}

	/** @brief Bilinear PCF tap equivalent to SampleCmpLevelZero; the host shaders have no comparison sampler bound, so this uses Gather. */
	float SampleLocalShadowTap(Texture2DArray<float> shadowMaps, SamplerState samp, uint slice, float2 uv, float receiverDepth, float texel)
	{
		float2 texelPosition = uv / texel - 0.5;
		float2 weight = frac(texelPosition);
		float4 lit = float4(shadowMaps.GatherRed(samp, float3((floor(texelPosition) + 1.0) * texel, slice)) >= receiverDepth);
		return lerp(lerp(lit.w, lit.z, weight.x), lerp(lit.x, lit.y, weight.x), weight.y);
	}

	float2 ClampToParaboloidRim(float2 uv, bool omni, bool lowerHalf, float rimRadius)
	{
		float2 q = float2(2.0 * uv.x - 1.0, omni ? (lowerHalf ? 3.0 - 4.0 * uv.y : 4.0 * uv.y - 1.0) : 2.0 * uv.y - 1.0);
		float q2 = dot(q, q);
		float2 clamped = uv;
		[branch] if (q2 > rimRadius * rimRadius)
		{
			q *= rimRadius * rsqrt(q2);
			clamped = float2(q.x * 0.5 + 0.5, omni ? (lowerHalf ? 3.0 - q.y : q.y + 1.0) * 0.25 : q.y * 0.5 + 0.5);
		}
		return clamped;
	}

	float SampleLocalShadowPCF(Texture2DArray<float> shadowMaps, SamplerState samp, uint slice, float2 uv, float receiverDepth, float noise, float2 clampMin, float2 clampMax, float texel, uint sampleCount, float radiusUV,
		bool paraboloid = false, bool omni = false, bool lowerHalf = false)
	{
		float shadow = 0.0;
		const float rimRadius = 1.0 - (omni ? 4.0 : 2.0) * texel;
		[branch] if (sampleCount <= 1)
		{
			float2 tapUV = paraboloid ? ClampToParaboloidRim(uv, omni, lowerHalf, rimRadius) : uv;
			shadow = SampleLocalShadowTap(shadowMaps, samp, slice, clamp(tapUV, clampMin, clampMax), receiverDepth, texel);
		}
		else
		{
			const float2x2 rotationMatrix = GetShadowRotationMatrix(noise);
			const uint stride = sampleCount >= 8 ? 1 : 2;
			float sum = 0.0;
			[loop] for (uint i = 0; i < 8; i += stride)
			{
				float2 tapUV = uv + mul(Random::SpiralSampleOffsets8[i], rotationMatrix) * radiusUV;
				if (paraboloid)
					tapUV = ClampToParaboloidRim(tapUV, omni, lowerHalf, rimRadius);
				sum += SampleLocalShadowTap(shadowMaps, samp, slice, clamp(tapUV, clampMin, clampMax), receiverDepth, texel);
			}
			shadow = sum * (stride == 1 ? 0.125 : 0.25);
		}
		return shadow;
	}

	// position is relative to eyePosition; each cached projection is relative to its own Origin.
	// Shadow behind a hemisphere light; Skyrim's vanilla mask leaves it lit.
	float GetLocalShadow(Texture2DArray<float> shadowMaps, SamplerState samp, LocalShadowData data, uint slice, float3 position, float3 eyePosition, float3 towardLight, bool skinnedReceiver, float noise, float texel, uint sampleCount, float radiusUV, float backHalfShadow = 1.0)
	{
		float rawShadow = 1.0;
		float fade = 0.0;

		[branch] if (data.Params.y > 0.0)
		{
			fade = data.Params.w;
			const uint shadowType = (uint)data.Params.x;
			float3 shadowPosition = position + (eyePosition - data.Origin.xyz) + towardLight * (skinnedReceiver ? data.Params2.y : 0.0);
			float4 positionLS = mul(data.ShadowProj, float4(shadowPosition, 1.0));

			[branch] if (shadowType == LOCAL_SHADOW_TYPE_SPOT)
			{
				// The vanilla mask only draws the frustum volume: behind the light and outside the cone is dark.
				rawShadow = 0.0;
				[branch] if (positionLS.w > 1e-4)
				{
					positionLS.xyz /= positionLS.w;
					[branch] if (all(abs(positionLS.xy) < 1.0) && positionLS.z >= 0.0)
					{
						float2 uv = positionLS.xy * 0.5 + 0.5;
						float receiverDepth = positionLS.z - data.Params.z;
						float spotFalloff = saturate(1.0 - pow(length(positionLS.xy), data.Params2.x));
						rawShadow = SampleLocalShadowPCF(shadowMaps, samp, slice, uv, receiverDepth, noise, texel, 1.0 - texel, texel, sampleCount, radiusUV) * spotFalloff;
					}
				}
			}
			else
			{
				const bool omni = shadowType == LOCAL_SHADOW_TYPE_OMNI;
				const bool lowerHalf = positionLS.z < -1.0;
				[branch] if (omni || !lowerHalf)
				{
					float3 lightDirection = normalize(normalize(positionLS.xyz) + float3(0.0, 0.0, lowerHalf ? -1.0 : 1.0));
					// Must keep the sign: the lower paraboloid half has a negative axis term, and the
					// flip it produces is what maps that hemisphere. Clamping to a positive epsilon
					// collapses the whole lower half onto one edge texel. Matches vanilla Utility.hlsl.
					float axialTerm = lightDirection.z;
					axialTerm = abs(axialTerm) < 1e-4 ? (axialTerm < 0.0 ? -1e-4 : 1e-4) : axialTerm;
					float2 uv = lightDirection.xy / axialTerm * 0.5 + 0.5;
					float2 clampMin = texel;
					float2 clampMax = 1.0 - texel;
					if (omni) {
						uv.y = lowerHalf ? 1.0 - 0.5 * uv.y : 0.5 * uv.y;
						clampMin.y = lowerHalf ? 0.5 + texel : texel;
						clampMax.y = lowerHalf ? 1.0 - texel : 0.5 - texel;
					}

					float receiverDepth = saturate(length(positionLS.xyz) / data.Params.y) - data.Params.z;
					rawShadow = SampleLocalShadowPCF(shadowMaps, samp, slice, uv, receiverDepth, noise, clampMin, clampMax, texel, sampleCount, radiusUV, true, omni, lowerHalf);
				}
				else
				{
					rawShadow = backHalfShadow;
				}
			}
		}

		return lerp(1.0, rawShadow, fade);
	}

	float GetLocalShadow(SamplerState samp, uint slice, float3 position, float3 eyePosition, float3 towardLight, bool skinnedReceiver, float noise, float backHalfShadow = 1.0)
	{
		return GetLocalShadow(LocalShadowMaps, samp, LocalShadows[slice], slice, position, eyePosition, towardLight, skinnedReceiver, noise,
			SharedData::lightLimitFixSettings.LocalShadowTexelSize, SharedData::lightLimitFixSettings.LocalShadowSamples, SharedData::lightLimitFixSettings.LocalShadowFilterRadius, backHalfShadow);
	}

	// The first-person viewmodel renders in a compressed depth range below this linearized
	// value; occluders there are not part of the world.
	static const float CONTACT_SHADOW_FIRST_PERSON_MAX_DEPTH = 16.5;

	static const float CONTACT_SHADOW_REFERENCE_DEPTH = 100.0;

	static const float CONTACT_SHADOW_START_PIXELS = 1.0;

	static const float CONTACT_SHADOW_FADE_PIXELS = 2.0;

	static const float CONTACT_SHADOW_MIN_RAY_DEPTH = 1.0;

	static const float CONTACT_SHADOW_MARCH_EXPONENT = 2.0;

	static const float CONTACT_SHADOW_RAY_END_FADE = 4.0;

	static const float CONTACT_SHADOW_DEPTH_BIAS = 2.0 / 65536.0;

	static const float CONTACT_SHADOW_MAX_MEASURED_THICKNESS = 4096.0;

	// Share of the sun and sky light on a pixel below which a local light's shadow cannot be seen, and the share it reaches full strength at.
	static const float CONTACT_SHADOW_MIN_LIGHT_SHARE = 0.005;
	static const float CONTACT_SHADOW_FULL_LIGHT_SHARE = 0.02;

	Texture2D<float> ContactShadowBackDepth : register(t29);

	// Rotated-grid sub-pixel offsets in pixels; 2x uses entries 0 and 2, 4x adds 1 and 3 where those two disagree.
	static const float2 CONTACT_SHADOW_SUBSAMPLE_OFFSETS[4] = {
		float2(-0.375, -0.125),
		float2(0.125, -0.375),
		float2(0.375, 0.125),
		float2(-0.125, 0.375)
	};

	struct ContactShadowRay
	{
		float2 uvOrigin;
		float2 uvDelta;
		float2 inverseDepth;
		float tMax;
	};

	float2 ClipToUV(float4 clipPosition)
	{
		return (clipPosition.xy / clipPosition.w) * float2(0.5, -0.5) + 0.5;
	}

	ContactShadowRay GetContactShadowRay(float3 viewPosition, float3 endPosition)
	{
		ContactShadowRay ray;
		ray.uvOrigin = ClipToUV(mul(FrameBuffer::CameraProj, float4(viewPosition, 1.0)));
		ray.uvDelta = ClipToUV(mul(FrameBuffer::CameraProj, float4(endPosition, 1.0))) - ray.uvOrigin;
		ray.inverseDepth.x = rcp(viewPosition.z);
		ray.inverseDepth.y = rcp(endPosition.z) - ray.inverseDepth.x;

		const float2 room = saturate(ray.uvDelta >= 0.0 ? 1.0 - ray.uvOrigin : ray.uvOrigin);
		const float2 axisT = room / max(abs(ray.uvDelta), 1e-7);
		ray.tMax = min(1.0, min(axisT.x, axisT.y));
		return ray;
	}

	float GetContactShadowRayT(ContactShadowRay ray, float u)
	{
		return ray.tMax * pow(u, CONTACT_SHADOW_MARCH_EXPONENT);
	}

	float GetContactShadowRayDepth(ContactShadowRay ray, float t)
	{
		return rcp(ray.inverseDepth.x + ray.inverseDepth.y * t);
	}

	float GetContactShadowRayPixels(ContactShadowRay ray)
	{
		const float2 pixelScale = FrameBuffer::DynamicResolutionParams1.xy * SharedData::BufferDim.xy;
		return length(ray.uvDelta * ray.tMax * pixelScale);
	}

	float2 GetContactShadowSceneDepths(SamplerState samp, float2 uv, out float2 gatherUV, out uint nearestIndex)
	{
		const float2 texel = FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv) * SharedData::BufferDim.xy - 0.5;
		const float2 maxBase = floor(FrameBuffer::DynamicResolutionParams1.xy * SharedData::BufferDim.xy) - 2.0;
		const float2 base = clamp(floor(texel), 0.0, maxBase);
		const float2 weight = saturate(texel - base);
		gatherUV = (base + 1.0) * SharedData::BufferDim.zw;

		const float4 depths = SharedData::DepthTexture.GatherRed(samp, gatherUV);
		const float filtered = lerp(lerp(depths.w, depths.z, weight.x), lerp(depths.x, depths.y, weight.x), weight.y);
		nearestIndex = weight.x < 0.5 ? (weight.y < 0.5 ? 3 : 0) : (weight.y < 0.5 ? 2 : 1);
		const float nearest = depths[nearestIndex];

		const float2 linearDepths = SharedData::GetScreenDepths(float4(filtered, nearest, 0, 0)).xy;
		return float2(max(linearDepths.x, linearDepths.y), min(linearDepths.x, linearDepths.y));
	}

	float GetContactShadowBackDepth(SamplerState samp, float2 gatherUV, uint nearestIndex)
	{
		return SharedData::GetScreenDepth(ContactShadowBackDepth.GatherRed(samp, gatherUV)[nearestIndex]);
	}

	// Screen-space contact shadow for a local light: marches the depth buffer from the shaded
	// point toward the light and returns a visibility multiplier in [0, 1].
	float ContactShadows(SamplerState samp, float3 viewPosition, float noise, float3 lightVectorVS, float lightDistance, uint contactShadowSteps, float strengthScale)
	{
		float occlusion = 0.0;

		[branch] if (contactShadowSteps > 0)
		{
			const float thickness = SharedData::lightLimitFixSettings.ContactShadowDepthThickness;
			const float depthBias = CONTACT_SHADOW_DEPTH_BIAS * SharedData::CameraData.z / SharedData::CameraData.w;

			const float3 lightDirectionVS = lightVectorVS * rcp(max(lightDistance, 1e-3));
			const float perspectiveScale = max(viewPosition.z, CONTACT_SHADOW_REFERENCE_DEPTH) / CONTACT_SHADOW_REFERENCE_DEPTH;
			float rayLength = min(SharedData::lightLimitFixSettings.ContactShadowLength * perspectiveScale, lightDistance);
			rayLength = min(rayLength, (viewPosition.z - CONTACT_SHADOW_MIN_RAY_DEPTH) / max(-lightDirectionVS.z, 1e-6));

			const ContactShadowRay ray = GetContactShadowRay(viewPosition, viewPosition + lightDirectionVS * max(rayLength, 0.0));
			const float rayPixels = GetContactShadowRayPixels(ray);
			const float footprintFade = saturate((rayPixels - CONTACT_SHADOW_START_PIXELS) / CONTACT_SHADOW_FADE_PIXELS);

			[branch] if (footprintFade > 0.0)
			{
				const uint marchSteps = clamp((uint)ceil(rayPixels - CONTACT_SHADOW_START_PIXELS), 1u, contactShadowSteps);
				const uint subSamples = clamp(SharedData::lightLimitFixSettings.ContactShadowSubSamples, 1u, 4u);
				const bool backFaces = SharedData::lightLimitFixSettings.ContactShadowBackFaces != 0;
				const float uStart = sqrt(CONTACT_SHADOW_START_PIXELS / rayPixels);
				const float uScale = (1.0 - uStart) / float(marchSteps);
				const float originDepth = rcp(ray.inverseDepth.x);
				const float2 pixelUV = rcp(FrameBuffer::DynamicResolutionParams1.xy * SharedData::BufferDim.xy);
				const float2x2 subSampleRotation = GetShadowRotationMatrix(noise);
				float occlusionSum = 0.0;
				uint hits = 0;
				uint traced = 0;
				[loop] for (uint s = 0; s < subSamples; s++)
				{
					if (s == 2 && hits != 1)
						break;
					float2 uvOrigin = ray.uvOrigin;
					[branch] if (subSamples > 1)
						uvOrigin += mul(CONTACT_SHADOW_SUBSAMPLE_OFFSETS[(subSamples == 2 ? s * 2 : (s << 1 | s >> 1)) & 3], subSampleRotation) * pixelUV;
					traced++;
					const float jitter = 1.0 - frac(noise + float(s) * 0.3819660113);
					float previousRayDepth = originDepth;
					[loop] for (uint i = 0; i < marchSteps; i++)
					{
						const float t = GetContactShadowRayT(ray, uStart + (float(i) + jitter) * uScale);
						const float rayDepth = GetContactShadowRayDepth(ray, t);
						float2 gatherUV;
						uint nearestIndex;
						const float2 sceneDepths = GetContactShadowSceneDepths(samp, uvOrigin + ray.uvDelta * t, gatherUV, nearestIndex);
						const float stepDepth = abs(rayDepth - previousRayDepth);
						previousRayDepth = rayDepth;

						// The back-face depth only decides a ray that is already behind a surface, so open rays never fetch it.
						[branch] if (sceneDepths.y > CONTACT_SHADOW_FIRST_PERSON_MAX_DEPTH && rayDepth > sceneDepths.x * (1.0 + sceneDepths.x * depthBias))
						{
							float tolerance = thickness;
							[branch] if (backFaces)
							{
								const float back = GetContactShadowBackDepth(samp, gatherUV, nearestIndex);
								const float backSlack = back * back * depthBias;
								const float backThickness = back - sceneDepths.y;
								if (backThickness > -backSlack && backThickness < CONTACT_SHADOW_MAX_MEASURED_THICKNESS)
									tolerance = max(backThickness, 0.0) + backSlack;
							}
							if (rayDepth - sceneDepths.y < max(tolerance, stepDepth)) {
								occlusionSum += saturate((1.0 - t) * CONTACT_SHADOW_RAY_END_FADE);
								hits++;
								break;
							}
						}
					}
				}
				occlusion = footprintFade * occlusionSum / float(traced);
			}
		}

		return 1.0 - occlusion * SharedData::lightLimitFixSettings.ContactShadowStrength * strengthScale;
	}

	float3 GetVisibleSurfacePositionFromDepth(float3 viewPosition, float visibleDepth)
	{
		[flatten] if (visibleDepth > CONTACT_SHADOW_FIRST_PERSON_MAX_DEPTH && visibleDepth < viewPosition.z)
			viewPosition *= visibleDepth / viewPosition.z;
		return viewPosition;
	}

	float3 GetVisibleSurfacePosition(float3 viewPosition, float2 pixelPosition)
	{
		return GetVisibleSurfacePositionFromDepth(viewPosition, SharedData::GetScreenDepth(SharedData::DepthTexture.Load(int3(pixelPosition, 0)).x));
	}

	float GetContactShadowLightWeight(float lightLuminance, float backgroundLuminance)
	{
		const float share = lightLuminance / max(backgroundLuminance, 1e-6);
		return saturate((share - CONTACT_SHADOW_MIN_LIGHT_SHARE) / (CONTACT_SHADOW_FULL_LIGHT_SHARE - CONTACT_SHADOW_MIN_LIGHT_SHARE));
	}

	uint GetContactShadowSteps(float viewDepth, out float strengthScale)
	{
		uint steps = 0;
		strengthScale = 0.0;
		[branch] if (SharedData::lightLimitFixSettings.EnableContactShadows)
		{
			const float requestedSteps = SharedData::lightLimitFixSettings.ContactShadowMaxSteps * (1.0 - saturate(viewDepth / SharedData::lightLimitFixSettings.ContactShadowMaxDistance));
			steps = (uint)round(requestedSteps);
			strengthScale = saturate(2.0 * requestedSteps - 1.0);
		}
		return steps;
	}

	// For receivers that skip a caster until it is cached: fades in the whole light, not just its shadow.
	float GetLocalShadowWithLightFade(SamplerState samp, uint slice, float3 position, float3 eyePosition, float3 towardLight, bool skinnedReceiver, float noise, float backHalfShadow = 1.0)
	{
		LocalShadowData data = LocalShadows[slice];
		const float fadeIn = data.Params.w;
		data.Params.w = 1.0;
		return fadeIn * GetLocalShadow(LocalShadowMaps, samp, data, slice, position, eyePosition, towardLight, skinnedReceiver, noise,
							SharedData::lightLimitFixSettings.LocalShadowTexelSize, SharedData::lightLimitFixSettings.LocalShadowSamples, SharedData::lightLimitFixSettings.LocalShadowFilterRadius, backHalfShadow);
	}
}
