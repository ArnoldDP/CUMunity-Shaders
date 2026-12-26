#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "ParticleSim/Common.hlsli"

#if defined(MOUNTAIN_CLOUD)
StructuredBuffer<ParticleSim::CloudSprite> Clouds : register(t0);
Texture2D<float4> SmokeLight : register(t1);
#else
StructuredBuffer<ParticleSim::Particle> Particles : register(t0);
StructuredBuffer<ParticleSim::SmokeOccluder> SmokeOccluders : register(t1);
#endif

/** Fades a smoke puff out as the camera nears or enters it, so smoke never veils the whole view. */
float SmokeNearFade(float radius, float range)
{
	return smoothstep(radius * 0.4, radius * 1.6, range);
}

/** Share of a glowing particle's light that crosses the smoke billboards in front of it. Mirrors the billboard cloud vertex and pixel paths. */
float SmokeTransmittance(float3 center)
{
	float transmittance = 1.0;
#if !defined(MOUNTAIN_CLOUD)
	uint count = min((uint)(ParticleSim::FireflyParams.z + 0.5), ParticleSim::MaxSmokeOccluders);
	float reach = length(center);
	float3 ray = center / max(reach, 1e-3);
	[loop] for (uint i = 0; i < count; i++)
	{
		ParticleSim::SmokeOccluder puff = SmokeOccluders[i];
		float3 offset = puff.Position - FrameBuffer::CameraPosAdjust.xyz;
		float along = dot(offset, ray);
		if (along <= 0.0)
			continue;
		float range = length(offset);
		float miss = length(offset - ray * along) * range / (along * puff.Radius);
		if (miss >= 1.0)
			continue;
		float inFront = saturate((reach - range * range / along) / puff.Radius + 0.5);
		float window = 1.0 - smoothstep(0.1, 0.9, miss);
		window *= smoothstep(0.0, puff.Radius * 0.4, puff.RoofZ - FrameBuffer::CameraPosAdjust.z - ray.z * along);
		transmittance *= exp(-puff.Opacity * SmokeNearFade(puff.Radius, range) * window * inFront * ParticleSim::SmokeCoreDensity);
	}
#endif
	return transmittance;
}

struct VS_OUTPUT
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

float4 GetFogParam(float3 positionWS)
{
	if (!(ParticleSim::FrameFlags & ParticleSim::FrameFlagFog))
		return 0.0;
	float distanceFactor = saturate(length(positionWS) * ParticleSim::FogParams.y - ParticleSim::FogParams.x);
	float fogFactor = distanceFactor > 0.0 ? min(ParticleSim::FogParams.w, exp2(ParticleSim::FogParams.z * log2(distanceFactor))) : 0.0;
	return float4(lerp(ColorManagement::SRGBToWorking(ParticleSim::FogNearColor.xyz), ColorManagement::SRGBToWorking(ParticleSim::FogFarColor.xyz), fogFactor), fogFactor);
}

VS_OUTPUT LeafVertex(ParticleSim::Particle particle, uint vertexID, uint instanceID)
{
	VS_OUTPUT output = (VS_OUTPUT)0;
	output.Position = float4(2.0, 2.0, 2.0, 1.0);

	bool needle = (particle.Type & ParticleSim::FlagNeedle) != 0;
	bool fluff = (particle.Type & ParticleSim::FlagFluff) != 0;
	bool firefly = (particle.Type & ParticleSim::FlagFirefly) != 0;
	bool gnat = (particle.Type & ParticleSim::FlagGnat) != 0;
	bool pollen = (particle.Type & ParticleSim::FlagPollen) != 0;
	bool winged = (particle.Type & ParticleSim::FlagWinged) != 0;
	bool dragonfly = (particle.Type & ParticleSim::FlagDragonfly) != 0;
	bool insect = winged || dragonfly;
	bool bird = (particle.Type & ParticleSim::FlagBird) != 0;
	bool bat = (particle.Type & ParticleSim::FlagBat) != 0;
	bool ember = (particle.Type & ParticleSim::FlagEmber) != 0;
	bool resting = (particle.Type & ParticleSim::FlagResting) != 0;
	bool floating = (particle.Type & ParticleSim::FlagFloating) != 0;

	float seed = ParticleSim::Hash(instanceID, asuint(particle.GroundZ));
	float yawSeed = ParticleSim::Hash(instanceID, asuint(particle.GroundZ) ^ 0x5bd1e995u);
	float yaw = ParticleSim::LeafYaw(particle, yawSeed);
	float tiltAge = ParticleSim::LeafOrientationAge(particle);
	bool tumbler = !needle && frac(yawSeed * 7.31) > 0.8;
	float flutter = abs(particle.Growth);
	float tilt = tumbler ? tiltAge * particle.Growth : sin(tiltAge * flutter + seed * Math::TAU) * lerp(0.35, 0.9, frac(yawSeed * 3.17));
	float settle = resting ? smoothstep(0.0, 0.25, particle.Age - particle.Velocity.z) : 0.0;
	tilt = lerp(tilt, Math::PI * round(tilt / Math::PI), settle);
	if (floating)
		tilt += sin(particle.Age * 1.3 + seed * Math::TAU) * 0.08 * settle;

	float3 up = float3(0.0, 0.0, 1.0);
	float3 planeNormal = floating ? up : normalize(float3(-particle.Extra.xy, 1.0));
	float3 baseNormal = normalize(lerp(up, planeNormal, settle));
	float3 heading = float3(cos(yaw), sin(yaw), 0.0);
	float3 lengthAxis = normalize(heading - baseNormal * dot(heading, baseNormal));
	float3 sideAxis = cross(baseNormal, lengthAxis);
	float tiltSin, tiltCos;
	sincos(tilt, tiltSin, tiltCos);
	float3 normal = baseNormal * tiltCos + sideAxis * tiltSin;
	float3 widthAxis = sideAxis * tiltCos - baseNormal * tiltSin;

	float2 corner = float2(vertexID & 1u, vertexID >> 1u) * 2.0 - 1.0;
	float3 center = particle.Position - FrameBuffer::CameraPosAdjust.xyz;
	float centerDepth = max(mul(FrameBuffer::CameraViewProj, float4(center, 1.0)).w, 1.0);
	float pixelWorld = 2.0 * centerDepth / max(abs(FrameBuffer::CameraProj[1][1]) * ParticleSim::RenderHeight, 1.0);
	float minHalfSize = pixelWorld * 0.6;
	float halfLength = particle.Size;
	float halfWidth = particle.Size * (needle ? 0.3 : ((fluff || firefly || gnat || insect) ? 1.0 : 0.62));
	if (firefly) {
		halfLength *= 6.0;
		halfWidth *= 6.0;
	}
	if (bird) {
		halfLength = particle.Size * 0.6;
		halfWidth = particle.Size;
	}
	if (winged) {
		uint species = ParticleSim::WingSpecies(particle.Type, seed);
		halfWidth = particle.Size * (species == ParticleSim::WingBrownMoth ? 0.65 : 1.0);
		halfLength = halfWidth * ParticleSim::WingBodyAxis(species).x;
	}
	float footprint = saturate(halfLength / minHalfSize) * saturate(halfWidth / minHalfSize);
	bool highlight = (ParticleSim::LeafFlags & ParticleSim::LeafFlagHighlight) != 0;
	if (highlight) {
		halfLength *= 4.0;
		halfWidth = max(halfWidth * 4.0, halfLength * 0.35);
		footprint = 1.0;
	}
	halfLength = max(halfLength, minHalfSize);
	halfWidth = max(halfWidth, minHalfSize);
	float2 puff = corner;
	if (fluff || firefly || gnat || insect) {
		lengthAxis = FrameBuffer::ViewToWorld(float3(1.0, 0.0, 0.0), false);
		widthAxis = FrameBuffer::ViewToWorld(float3(0.0, 1.0, 0.0), false);
		normal = -normalize(center);
		if (fluff && !pollen) {
			float2 lean = resting ? 0.0 : particle.Velocity.xy * 0.006;
			lean *= min(1.0, 0.6 / max(length(lean), 1e-4));
			float swayPhase = particle.Age * lerp(1.1, 1.9, seed) + yawSeed * Math::TAU;
			float3 hanging = float3(lean + float2(sin(swayPhase), cos(swayPhase * 0.83)) * 0.22, 1.0);
			float3 lying = float3(cos(yaw), sin(yaw), 0.3);
			float3 axis = normalize(lerp(hanging, lying, settle));
			float2 planar = float2(dot(axis, lengthAxis), dot(axis, widthAxis));
			float planarLength = length(planar);
			planar = planarLength > 1e-3 ? planar / planarLength : float2(0.0, 1.0);
			float3 across = lengthAxis * planar.y - widthAxis * planar.x;
			widthAxis = lengthAxis * planar.x + widthAxis * planar.y;
			lengthAxis = across;
			center.z += settle * halfWidth * 0.5;
			puff = float2(dot(axis, normal), yawSeed * Math::TAU + tiltAge * particle.Growth * 0.08);
		}
	}
	uint fireflyKind = 0u;
	float fireflyFlash = 0.0;
	if (firefly && !highlight) {
		if (ember) {
			float heat = exp(-particle.Age * particle.Extra.y);
			float twinkle = 0.72 + 0.28 * sin(particle.Age * 17.0 + seed * 50.0) * sin(particle.Age * 29.3 + yawSeed * 40.0);
			fireflyFlash = heat * twinkle;
		} else {
			fireflyFlash = ParticleSim::FireflyFlash(seed, ParticleSim::Hash(asuint(particle.GroundZ)), ParticleSim::Time, fireflyKind);
		}
		float3 motion = particle.Velocity - normal * dot(particle.Velocity, normal);
		float speed = length(motion);
		float streak = 0.0;
		if (speed > 1.0) {
			lengthAxis = motion / speed;
			widthAxis = cross(normal, lengthAxis);
			streak = min(speed * 0.045 / halfLength, ember ? 3.0 : 1.2);
			halfLength *= 1.0 + streak;
		}
		puff = float2(streak, fireflyFlash);
	}
	if (insect && !highlight) {
		float3 travel = dragonfly ? float3(cos(particle.Growth), sin(particle.Growth), 0.0) : particle.Velocity;
		float3 motion = travel - normal * dot(travel, normal);
		float speed = length(motion);
		if (speed > (dragonfly ? 0.05 : 1.0)) {
			lengthAxis = motion / speed;
			widthAxis = cross(normal, lengthAxis);
		}
		puff = float2(winged ? ParticleSim::WingOpen(particle, seed) : 1.0, 0.0);
	}
	if (bird && !highlight) {
		float planarSpeed = length(particle.Velocity.xy);
		lengthAxis = planarSpeed > 1e-3 ? float3(particle.Velocity.xy / planarSpeed, 0.0) : float3(1.0, 0.0, 0.0);
		widthAxis = cross(up, lengthAxis);
		float3 viewDirection = normalize(center);
		float3 facingAxis = cross(viewDirection, lengthAxis);
		float facingLength = length(facingAxis);
		if (facingLength > 0.2) {
			facingAxis *= (dot(facingAxis, widthAxis) < 0.0 ? -1.0 : 1.0) / facingLength;
			widthAxis = normalize(lerp(widthAxis, facingAxis, (1.0 - saturate(abs(viewDirection.z) * 3.0)) * 0.55));
		}
		normal = normalize(cross(lengthAxis, widthAxis));
		float beat = 0.5 + 0.5 * sin(particle.Age * (bat ? lerp(34.0, 40.0, seed) : lerp(20.0, 26.0, seed)) + seed * 40.0);
		float flapping = (particle.Extra.w > 0.0 && !bat) ? smoothstep(0.6, 0.9, sin(particle.Age * 0.45 + seed * 17.0)) : 1.0;
		puff = float2(lerp(1.0, lerp(0.55, 1.0, beat), flapping), 0.0);
	}
	float3 positionWS = center + lengthAxis * corner.x * halfLength + widthAxis * corner.y * halfWidth;

	float fade = (1.0 - smoothstep(particle.Lifetime - 1.5, particle.Lifetime, particle.Age)) * ((pollen || gnat || insect) ? smoothstep(0.0, 1.0, particle.Age) : 1.0);
	float distance = length(center);
	float farFade = 1.0 - smoothstep(3500.0, 5000.0, distance);
	if (bird) {
		fade = smoothstep(0.0, 3.0, particle.Age) * (1.0 - smoothstep(particle.Lifetime - 3.0, particle.Lifetime, particle.Age));
		farFade = bat ? 1.0 - smoothstep(2500.0, 4000.0, distance) : 1.0 - smoothstep(9000.0, 12000.0, distance);
	}

	output.Position = mul(FrameBuffer::CameraViewProj, float4(positionWS, 1.0));
	output.ViewDepth = output.Position.w;
	output.TexCoord = corner;
	output.SphereCoord = puff;
	output.Color = float4(particle.Color, highlight ? 1.0 : particle.Opacity * fade * footprint * smoothstep(8.0, 48.0, output.Position.w) * farFade);
	if (firefly && !highlight) {
		float3 tint = fireflyKind == 2u ? float3(0.35, 1.0, 0.6) * 2.4 : particle.Color;
		float fadeInOut = smoothstep(0.0, 1.5, particle.Age) * (1.0 - smoothstep(particle.Lifetime - 1.5, particle.Lifetime, particle.Age));
		output.Color = float4(tint * (0.02 + fireflyFlash) * ParticleSim::FireflyParams.x, fadeInOut * footprint * (1.0 - smoothstep(3500.0, 5000.0, distance)));
		if (ember) {
			float heat = exp(-particle.Age * particle.Extra.y);
			float3 blackbody = heat > 0.5 ? lerp(float3(1.0, 0.38, 0.07), float3(1.0, 0.7, 0.34), heat * 2.0 - 1.0) : lerp(float3(0.9, 0.1, 0.01), float3(1.0, 0.38, 0.07), heat * 2.0);
			float burnOut = 1.0 - smoothstep(particle.Lifetime - 0.3, particle.Lifetime, particle.Age);
			output.Color = float4(particle.Color.x * blackbody * heat * fireflyFlash * ParticleSim::FireflyParams.y, smoothstep(0.0, 0.1, particle.Age) * burnOut * footprint * (1.0 - smoothstep(2500.0, 4000.0, distance)));
		}
		output.Color.rgb *= SmokeTransmittance(center);
	}
	output.WorldPosition = positionWS;
	output.Type = particle.Type;
	output.Seed = seed;
	output.Softness = (firefly && !highlight) ? 2.0 : (bird ? 40.0 : 0.4);
	output.Normal = normal;
	output.FogParam = GetFogParam(positionWS);
	return output;
}

#if defined(MOUNTAIN_CLOUD)
VS_OUTPUT main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	VS_OUTPUT output = (VS_OUTPUT)0;
	output.Position = float4(2.0, 2.0, 2.0, 1.0);
	uint plane = instanceID % 3u;
	ParticleSim::CloudSprite cloud = Clouds[instanceID / 3u];
	bool billboard = cloud.Kind == ParticleSim::CloudKindBillboard;
	if ((cloud.Kind == ParticleSim::CloudKindMist || billboard) && plane != 0u)
		return output;
	// A smoke puff is thin: as the front it would take over the colour of the dense cloud behind it.
	if (billboard && (ParticleSim::FrameFlags & ParticleSim::FrameFlagFrontPass))
		return output;
	const bool lightPass = (ParticleSim::FrameFlags & ParticleSim::FrameFlagSmokeLightPass) != 0;
	if (lightPass && !billboard)
		return output;

	float2 corner = float2(vertexID & 1u, vertexID >> 1u) * 2.0 - 1.0;
	if (cloud.Kind == ParticleSim::CloudKindMist) {
		float3 base = cloud.Position - FrameBuffer::CameraPosAdjust.xyz;
		float3 sphereCenter = base + float3(0.0, 0.0, cloud.HalfHeight);
		float sphereRadius = length(float2(cloud.HalfWidth, cloud.HalfHeight));
		float sphereDistance = length(sphereCenter);
		float3 positionWS;
		if (sphereDistance < sphereRadius * 1.05) {
			float4 farPoint = mul(FrameBuffer::CameraViewProjInverse, float4(corner, 0.5, 1.0));
			positionWS = farPoint.xyz / farPoint.w;
			output.Position = float4(corner, 0.5, 1.0);
		} else {
			float3 toCenter = sphereCenter / sphereDistance;
			float3 right = cross(float3(0.0, 0.0, 1.0), toCenter);
			right = dot(right, right) > 1e-6 ? normalize(right) : float3(1.0, 0.0, 0.0);
			float3 screenUp = cross(toCenter, right);
			float spread = sphereRadius * sphereDistance * rsqrt(sphereDistance * sphereDistance - sphereRadius * sphereRadius);
			positionWS = sphereCenter + (right * corner.x + screenUp * corner.y) * spread;
			output.Position = mul(FrameBuffer::CameraViewProj, float4(positionWS, 1.0));
		}
		output.ViewDepth = mul(FrameBuffer::CameraViewProj, float4(positionWS, 1.0)).w;
		output.WorldPosition = positionWS;
		output.Volume = float4(base, cloud.HalfWidth);
		output.Softness = cloud.HalfHeight * 2.0;
		output.Color = float4(1.0, 1.0, 1.0, cloud.Opacity);
		output.Type = ParticleSim::TypeRiverMist;
		output.Seed = cloud.Seed;
		return output;
	}
	float3 center = cloud.Position - FrameBuffer::CameraPosAdjust.xyz;
	float3 viewDirection = center * rsqrt(max(dot(center, center), 1e-4));
	float3 along = float3(cloud.Along, 0.0);
	float3 across = float3(-cloud.Along.y, cloud.Along.x, 0.0);
	float3 up = float3(0.0, 0.0, 1.0);

	float3 axisU = plane == 1u ? across : along;
	float3 axisV = plane == 2u ? across : up;
	float3 normal = plane == 0u ? across : (plane == 1u ? along : up);
	float2 extent = float2(plane == 1u ? cloud.HalfDepth : cloud.HalfWidth, plane == 2u ? cloud.HalfDepth : cloud.HalfHeight);
	float facing = dot(viewDirection, normal);
	float weight = saturate(facing * facing * 1.5);
	if (billboard) {
		float3 right = cross(up, viewDirection);
		right = dot(right, right) > 1e-6 ? normalize(right) : along;
		float3 screenUp = cross(viewDirection, right);
		axisU = right * cloud.Along.x + screenUp * cloud.Along.y;
		axisV = screenUp * cloud.Along.x - right * cloud.Along.y;
		weight = 1.0;
	}

	float nearFade = billboard ? SmokeNearFade(cloud.HalfHeight, length(center)) : smoothstep(cloud.HalfHeight * 0.15, cloud.HalfHeight * 0.6, length(center));
	if (cloud.Opacity * nearFade * weight <= 0.002)
		return output;
	float roof = cloud.RoofZ - FrameBuffer::CameraPosAdjust.z;
	if (lightPass) {
		output.Position = float4(corner.x, 1.0 - 2.0 * (cloud.LightRow + 0.5 - corner.y * 0.5) / ParticleSim::MaxSmokeOccluders, 0.5, 1.0);
		output.WorldPosition = center;
		output.Volume = float4(axisU * extent.x, roof - cloud.HalfHeight * 0.2);
		output.Normal = axisV * extent.y;
		output.Type = ParticleSim::TypeFireSmoke;
		return output;
	}
	if (billboard) {
		output.Volume.w = roof;
		output.ThinLight = SmokeLight.Load(int3(vertexID, cloud.LightRow, 0)).rgb;
		output.DenseLight = SmokeLight.Load(int3(vertexID + 4u, cloud.LightRow, 0)).rgb;
	}
	float3 positionWS = center + axisU * corner.x * extent.x + axisV * corner.y * extent.y;
	output.Position = mul(FrameBuffer::CameraViewProj, float4(positionWS, 1.0));
	output.ViewDepth = output.Position.w;

	float drift = ParticleSim::Time * ParticleSim::CloudDrift * (cloud.Seed > 0.5 ? 1.0 : -1.0);
	float uWidth = cloud.UWidth * extent.x / cloud.HalfWidth;
	output.TexCoord = float2(cloud.UStart + (float)plane * 0.37 + drift + (corner.x * 0.5 + 0.5) * uWidth, cloud.BandTop + (0.5 - corner.y * 0.5) * cloud.BandHeight);
	output.SphereCoord = corner;
	output.Color = float4(cloud.Shade.xxx, cloud.Opacity * nearFade * weight);
	output.WorldPosition = positionWS;
	output.Type = billboard ? ParticleSim::TypeFireSmoke : ParticleSim::TypeCloud;
	output.Seed = cloud.Seed;
	output.Softness = cloud.Softness;
	output.Normal = -normalize(center);
	output.FogParam = GetFogParam(positionWS);
	return output;
}
#else
VS_OUTPUT main(uint vertexID : SV_VertexID, uint instanceID : SV_InstanceID)
{
	VS_OUTPUT output = (VS_OUTPUT)0;
	output.Position = float4(2.0, 2.0, 2.0, 1.0);

	ParticleSim::Particle particle = Particles[instanceID];
	if (particle.Lifetime <= 0.0)
		return output;
	// Clods, leaves and wings are near-opaque: under order-independent blending whatever lies behind them would bleed through, so they draw sorted-over after the composite.
	if (ParticleSim::FrameFlags & (ParticleSim::FrameFlagWBOIT | ParticleSim::FrameFlagSolidPass)) {
		bool solid = (particle.Type & 0xFFu) == ParticleSim::TypeClod ||
		             ((particle.Type & 0xFFu) == ParticleSim::TypeLeaf && !(particle.Type & (ParticleSim::FlagFirefly | ParticleSim::FlagPollen | ParticleSim::FlagMote | ParticleSim::FlagEmber | ParticleSim::FlagFluff)));
		if (solid != ((ParticleSim::FrameFlags & ParticleSim::FrameFlagSolidPass) != 0))
			return output;
	}

	uint type = particle.Type & 0xFFu;
	if (type == ParticleSim::TypeLeaf)
		return LeafVertex(particle, vertexID, instanceID);

	float life = saturate(particle.Age / particle.Lifetime);
	float eased = 1.0 - (1.0 - life) * (1.0 - life);
	float size = particle.Size * lerp(1.0, particle.Growth, eased);

	bool drift = type == ParticleSim::TypeSnow && (particle.Type & ParticleSim::FlagDrift) != 0;
	float fade;
	if (drift)
		fade = smoothstep(0.0, 0.25, life) * (1.0 - smoothstep(0.55, 1.0, life));
	else if (type == ParticleSim::TypeClod || type == ParticleSim::TypeDroplet)
		fade = 1.0 - smoothstep(0.7, 1.0, life);
	else
		fade = smoothstep(0.0, 0.08, life) * (1.0 - smoothstep(0.3, 1.0, life));

	float seed = ParticleSim::Hash(instanceID, asuint(particle.GroundZ));
	float2 corner = float2(vertexID & 1u, vertexID >> 1u) * 2.0 - 1.0;
	float3 center = particle.Position - FrameBuffer::CameraPosAdjust.xyz;
	float3 right = FrameBuffer::ViewToWorld(float3(1.0, 0.0, 0.0), false);
	float3 up = FrameBuffer::ViewToWorld(float3(0.0, 1.0, 0.0), false);

	float footprint = 1.0;
	if (type == ParticleSim::TypeDroplet) {
		float centerDepth = max(mul(FrameBuffer::CameraViewProj, float4(center, 1.0)).w, 1.0);
		float minHalfSize = centerDepth / max(abs(FrameBuffer::CameraProj[1][1]) * ParticleSim::RenderHeight, 1.0) * 1.2;
		footprint = saturate(size / minHalfSize);
		footprint *= footprint;
		size = max(size, minHalfSize);
	}

	float3 offset = (right * corner.x + up * corner.y) * size;
	float2 sphereCoord = corner;
	if (type == ParticleSim::TypeDroplet || drift) {
		float3 viewDirection = normalize(center);
		float3 axis = particle.Velocity - dot(particle.Velocity, viewDirection) * viewDirection;
		float axisLength = length(axis);
		if (axisLength > 1e-3) {
			axis /= axisLength;
			float3 side = normalize(cross(axis, viewDirection));
			float stretch = drift ? 1.0 + min(axisLength * 0.009, 2.8) : 1.0 + min(axisLength * 0.015, 5.0);
			offset = side * corner.x * size + axis * corner.y * size * stretch;
		}
	} else {
		float spin = type == ParticleSim::TypeClod ? 6.0 : 0.6;
		float angle = seed * Math::TAU + particle.Age * spin * (seed > 0.5 ? 1.0 : -1.0);
		float s, c;
		sincos(angle, s, c);
		float2 rotated = float2(corner.x * c - corner.y * s, corner.x * s + corner.y * c);
		offset = (right * rotated.x + up * rotated.y) * size;
		sphereCoord = rotated;
	}

	float3 positionWS = center + offset;
	output.Position = mul(FrameBuffer::CameraViewProj, float4(positionWS, 1.0));
	output.ViewDepth = output.Position.w;
	output.TexCoord = corner;
	output.SphereCoord = sphereCoord;
	output.Color = float4(particle.Color, particle.Opacity * fade * footprint * smoothstep(drift ? 16.0 : 8.0, drift ? 64.0 : 48.0, output.Position.w));
	output.WorldPosition = positionWS;
	output.Type = particle.Type;
	output.Seed = seed;
	output.Softness = (type == ParticleSim::TypeClod || type == ParticleSim::TypeDroplet) ? max(size, 1.0) : (drift ? max(size * 1.5, 6.0) : ParticleSim::SoftDistance * max(size / 6.0, 0.5));

	output.FogParam = GetFogParam(positionWS);

	return output;
}
#endif
