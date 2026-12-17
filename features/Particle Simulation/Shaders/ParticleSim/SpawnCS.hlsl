#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/GBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/Random.hlsli"
#include "Common/SharedData.hlsli"
#include "ParticleSim/Common.hlsli"

#if defined(SKYLIGHTING)
#	define SKYLIGHTING_PROBE_REGISTER t5
#	include "Skylighting/Skylighting.hlsli"
#endif

#if defined(TERRAIN_BLENDING)
Texture2D<float> SceneDepth : register(t0);
#else
Texture2D<SCENE_DEPTH_FORMAT> SceneDepth : register(t0);
#endif
Texture2D<unorm float3> AlbedoTexture : register(t1);
Texture2D<unorm float3> NormalRoughnessTexture : register(t2);
Texture2D<float> SnowMapTexture : register(t3);
StructuredBuffer<ParticleSim::SpawnEvent> Events : register(t4);
Texture2D<float> BlanketRaise : register(t6);
Texture2D<float> DeformationField : register(t7);

RWStructuredBuffer<ParticleSim::Particle> Particles : register(u0);

SamplerState LinearSampler : register(s0);

groupshared uint gsCounts[ParticleSim::TypeCount];
groupshared float3 gsGroundColor;
groupshared float3 gsSnowColor;
groupshared float3 gsWaterColor;
groupshared float gsSnowWeight;
groupshared float gsWetness;
groupshared float gsSurfaceZ;
groupshared uint gsLeafCount;
groupshared float3 gsLeafPlane;
groupshared float4 gsLeafGround;

static const uint kGroundSamples = 12;

bool ProjectToPixel(float3 positionWS, out int2 pixel, out float expectedDepth)
{
	pixel = 0;
	expectedDepth = 0.0;
	float4 clip = mul(FrameBuffer::CameraViewProj, float4(positionWS, 1.0));
	if (clip.w <= 1.0)
		return false;
	float3 ndc = clip.xyz / clip.w;
	float2 uv = ndc.xy * float2(0.5, -0.5) + 0.5;
	if (any(uv <= 0.0) || any(uv >= 1.0))
		return false;
	pixel = int2(FrameBuffer::GetDynamicResolutionAdjustedScreenPosition(uv) * SharedData::BufferDim.xy);
	expectedDepth = SharedData::GetScreenDepth(ndc.z);
	return true;
}

float SampleGround(float3 groundWS, float scale, uint seed, out float3 color, out float3 normal)
{
	float3 colorSum = 0.0;
	float3 normalSum = 0.0;
	float count = 0.0;
	float rotation = ParticleSim::Hash(seed, 101) * Math::TAU;

	[loop] for (uint i = 0; i < kGroundSamples; i++)
	{
		bool innerRing = i < kGroundSamples / 2;
		float radius = (innerRing ? 16.0 : 30.0) * scale;
		float angle = rotation + (i % (kGroundSamples / 2)) * (Math::TAU / (kGroundSamples / 2)) + (innerRing ? 0.0 : Math::PI / 6.0);
		float3 samplePosition = groundWS + float3(cos(angle), sin(angle), 0.0) * radius;

		int2 pixel;
		float expectedDepth;
		if (!ProjectToPixel(samplePosition, pixel, expectedDepth))
			continue;

		float sceneDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(pixel, 0)));
		if (abs(sceneDepth - expectedDepth) > max(6.0, expectedDepth * 0.015))
			continue;

		colorSum += AlbedoTexture.Load(int3(pixel, 0));
		float3 normalVS = GBuffer::DecodeNormal(NormalRoughnessTexture.Load(int3(pixel, 0)).xy);
		normalSum += mul(FrameBuffer::CameraViewInverse, float4(normalVS, 0.0)).xyz;
		count += 1.0;
	}

	color = count > 0.0 ? colorSum / count : 0.0;
	normal = count > 0.0 && dot(normalSum, normalSum) > 1e-6 ? normalize(normalSum) : float3(0.0, 0.0, 1.0);
	if (normal.z < 0.1)
		normal = float3(0.0, 0.0, 1.0);
	return count / kGroundSamples;
}

float GetSkyOcclusion(float3 positionWS, float3 normal)
{
#if defined(SKYLIGHTING)
	sh2 skylightingSH = Skylighting::Sample(positionWS, normal);
	return saturate(SphericalHarmonics::Unproject(skylightingSH, float3(0.0, 0.0, 1.0)));
#else
	return 1.0;
#endif
}

void EvaluateWetness(float3 absolutePosition, float3 normal, float skyOcclusion, out float wetness, out float puddle)
{
	wetness = 0.0;
	puddle = 0.0;
	if (!(ParticleSim::FrameFlags & ParticleSim::FrameFlagWetness))
		return;

	float minWetnessAngle = saturate(max(SharedData::wetnessEffectsSettings.MinRainWetness, normal.z));
	float rainWetness = SharedData::wetnessEffectsSettings.Wetness * minWetnessAngle * SharedData::wetnessEffectsSettings.MaxRainWetness;
	float puddleWetness = SharedData::wetnessEffectsSettings.PuddleWetness * minWetnessAngle;
	float occlusion = saturate(skyOcclusion * 2.0);
	wetness = saturate(rainWetness * occlusion);

	if (rainWetness > 0.0 || puddleWetness > 0.0) {
		float3 puddleCoords = (absolutePosition * 0.5 + 0.5) * 0.01 / SharedData::wetnessEffectsSettings.PuddleRadius;
		float value = Random::perlinNoise(puddleCoords) * 0.5 + 0.5;
		value = value * ((minWetnessAngle / SharedData::wetnessEffectsSettings.PuddleMaxAngle) * SharedData::wetnessEffectsSettings.MaxPuddleWetness * 0.25) + 0.5;
		value *= lerp(rainWetness, puddleWetness, saturate(value - 0.25));
		puddle = saturate(value * occlusion);
	}
}

float EvaluateSnowCover(float3 absolutePosition, float3 normal, float skyOcclusion)
{
	if (!(ParticleSim::FrameFlags & ParticleSim::FrameFlagSnowCover))
		return 0.0;

	float2 uv = absolutePosition.xy * SharedData::snowCoverSettings.mapScale + SharedData::snowCoverSettings.mapOffset;
	float heightThreshold = absolutePosition.z - SharedData::snowCoverSettings.SnowHeightOffset + (SnowMapTexture.SampleLevel(LinearSampler, uv, 0) - 0.5) * SharedData::snowCoverSettings.mapZscale;
	float environment = (heightThreshold + SharedData::snowCoverSettings.SeasonalAltitude) / max(SharedData::snowCoverSettings.BlendSmoothness, 1.0);
	float timeSnowing = SharedData::snowCoverSettings.TimeSnowing;
	float weather = timeSnowing * timeSnowing * timeSnowing * max(500.0, SharedData::snowCoverSettings.SnowingDensity) / 500.0;
	weather = clamp(weather * max(SharedData::snowCoverSettings.minAngle, normal.z), -1.0, 1.0);
	float amount = saturate(max(environment, weather));
	float skylight = smoothstep(0.0, 0.75, skyOcclusion);
	return saturate(skylight * amount * smoothstep(SharedData::snowCoverSettings.minAngle, SharedData::snowCoverSettings.maxAngle, normal.z));
}

float3 GetSurfaceColor(uint surface)
{
	switch (surface) {
	case ParticleSim::SurfaceDirt:
		return float3(0.33, 0.26, 0.19);
	case ParticleSim::SurfaceGravel:
		return float3(0.42, 0.40, 0.37);
	case ParticleSim::SurfaceSand:
		return float3(0.62, 0.55, 0.42);
	case ParticleSim::SurfaceGrass:
		return float3(0.30, 0.29, 0.19);
	case ParticleSim::SurfaceMud:
		return float3(0.21, 0.16, 0.11);
	case ParticleSim::SurfaceSnow:
		return float3(0.88, 0.90, 0.94);
	case ParticleSim::SurfaceIce:
		return float3(0.78, 0.85, 0.92);
	case ParticleSim::SurfaceAsh:
		return float3(0.40, 0.39, 0.38);
	default:
		return float3(0.42, 0.41, 0.40);
	}
}

void GetSurfaceCounts(uint surface, out float counts[ParticleSim::TypeCount])
{
	[unroll] for (uint i = 0; i < ParticleSim::TypeCount; i++)
		counts[i] = 0.0;

	switch (surface) {
	case ParticleSim::SurfaceDirt:
		counts[ParticleSim::TypeDust] = 6.0;
		counts[ParticleSim::TypeClod] = 5.0;
		break;
	case ParticleSim::SurfaceGravel:
		counts[ParticleSim::TypeDust] = 3.0;
		counts[ParticleSim::TypeClod] = 6.0;
		break;
	case ParticleSim::SurfaceSand:
		counts[ParticleSim::TypeDust] = 7.0;
		counts[ParticleSim::TypeClod] = 7.0;
		break;
	case ParticleSim::SurfaceGrass:
		counts[ParticleSim::TypeDust] = 2.0;
		counts[ParticleSim::TypeClod] = 2.0;
		break;
	case ParticleSim::SurfaceMud:
		counts[ParticleSim::TypeClod] = 9.0;
		break;
	case ParticleSim::SurfaceSnow:
		counts[ParticleSim::TypeSnow] = 8.0;
		counts[ParticleSim::TypeClod] = 7.0;
		break;
	case ParticleSim::SurfaceIce:
		counts[ParticleSim::TypeSnow] = 2.0;
		counts[ParticleSim::TypeClod] = 3.0;
		break;
	case ParticleSim::SurfaceAsh:
		counts[ParticleSim::TypeDust] = 10.0;
		break;
	case ParticleSim::SurfaceWater:
		counts[ParticleSim::TypeDroplet] = 16.0;
		counts[ParticleSim::TypeMist] = 3.0;
		break;
	default:
		break;
	}
}

bool IsLooseSurface(uint surface)
{
	return surface == ParticleSim::SurfaceDirt || surface == ParticleSim::SurfaceSand ||
	       surface == ParticleSim::SurfaceGrass || surface == ParticleSim::SurfaceMud ||
	       surface == ParticleSim::SurfaceGravel;
}

void PlanFootstep(ParticleSim::SpawnEvent footstep)
{
	float3 groundWS = footstep.Position - FrameBuffer::CameraPosAdjust.xyz;
	float scale = max(footstep.Scale, 0.25);

	float3 sampledColor;
	float3 normal;
	float coverage = SampleGround(groundWS, scale, footstep.Seed, sampledColor, normal);

	float skyOcclusion = GetSkyOcclusion(groundWS + float3(0.0, 0.0, 8.0), normal);

	float wetness;
	float puddle;
	EvaluateWetness(footstep.Position, normal, skyOcclusion, wetness, puddle);
	float snowCover = EvaluateSnowCover(footstep.Position, normal, skyOcclusion);

	uint surface = footstep.Surface;
	float snowWeight = (surface == ParticleSim::SurfaceSnow || surface == ParticleSim::SurfaceIce) ? 1.0 : smoothstep(0.3, 0.7, snowCover);
	if (surface == ParticleSim::SurfaceWater)
		snowWeight = 0.0;

	float counts[ParticleSim::TypeCount];
	GetSurfaceCounts(surface, counts);

	float snowCounts[ParticleSim::TypeCount];
	GetSurfaceCounts(ParticleSim::SurfaceSnow, snowCounts);
	[unroll] for (uint i = 0; i < ParticleSim::TypeCount; i++)
		counts[i] = lerp(counts[i], max(counts[i], snowCounts[i]), (surface == ParticleSim::SurfaceSnow || surface == ParticleSim::SurfaceIce) ? 0.0 : snowWeight);
	if (snowWeight > 0.0 && surface != ParticleSim::SurfaceSnow && surface != ParticleSim::SurfaceIce)
		counts[ParticleSim::TypeDust] *= 1.0 - snowWeight;

	float dryness = 1.0 - smoothstep(0.1, 0.5, wetness);
	counts[ParticleSim::TypeDust] *= dryness;
	counts[ParticleSim::TypeSnow] *= 1.0 - 0.5 * smoothstep(0.3, 0.9, wetness);
	if (IsLooseSurface(surface))
		counts[ParticleSim::TypeClod] += 4.0 * wetness * (1.0 - snowWeight);

	float raining = (ParticleSim::FrameFlags & ParticleSim::FrameFlagWetness) ? saturate(SharedData::wetnessEffectsSettings.Raining) : 0.0;
	float splash = max(smoothstep(0.45, 0.85, puddle), smoothstep(0.35, 0.9, wetness) * lerp(0.2, 0.45, raining));
	splash *= 1.0 - 0.75 * snowWeight;
	counts[ParticleSim::TypeDroplet] += 16.0 * splash;
	counts[ParticleSim::TypeMist] += 3.0 * smoothstep(0.3, 1.0, splash);

	float strength = footstep.Strength * ((footstep.Flags & ParticleSim::EventFlagLanding) ? 1.6 : 1.0);
	counts[ParticleSim::TypeDust] *= ParticleSim::DustIntensity * strength;
	counts[ParticleSim::TypeClod] *= lerp(ParticleSim::DustIntensity, ParticleSim::SnowIntensity, snowWeight) * strength;
	counts[ParticleSim::TypeSnow] *= ParticleSim::SnowIntensity * strength;
	counts[ParticleSim::TypeDroplet] *= ParticleSim::SplashIntensity * strength;
	counts[ParticleSim::TypeMist] *= ParticleSim::SplashIntensity * strength;

	uint remaining = ParticleSim::SlotsPerEvent;
	[unroll] for (uint type = 0; type < ParticleSim::TypeCount; type++)
	{
		uint count = min((uint)round(max(counts[type], 0.0)), remaining);
		gsCounts[type] = count;
		remaining -= count;
	}

	float3 fallbackColor = Color::Albedo(ColorManagement::DiffuseToWorking(GetSurfaceColor(surface)));
	float sampleWeight = saturate(coverage * 3.0);
	float3 groundColor = lerp(fallbackColor, sampledColor, sampleWeight);
	float3 snowColor = Color::Albedo(ColorManagement::DiffuseToWorking(GetSurfaceColor(ParticleSim::SurfaceSnow)));
	if (surface == ParticleSim::SurfaceIce)
		snowColor = Color::Albedo(ColorManagement::DiffuseToWorking(GetSurfaceColor(ParticleSim::SurfaceIce)));
	snowColor = lerp(snowColor, max(sampledColor, snowColor * 0.8), sampleWeight * 0.35);

	gsGroundColor = groundColor;
	gsSnowColor = snowColor;
	gsWaterColor = lerp(Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.80, 0.83, 0.86))), groundColor, 0.3 * (1.0 - puddle));
	gsSnowWeight = snowWeight;
	gsWetness = wetness;

	bool chaff = (footstep.LeafKind & 0xFFu) == ParticleSim::LeafKindGrass;
	uint plannedKind = footstep.LeafKind & 0xFFu;
	bool firefly = plannedKind == ParticleSim::LeafKindFirefly || plannedKind == ParticleSim::LeafKindPollen || plannedKind == ParticleSim::LeafKindGnat ||
	               plannedKind == ParticleSim::LeafKindButterfly || plannedKind == ParticleSim::LeafKindMoth || plannedKind == ParticleSim::LeafKindDragonfly || plannedKind == ParticleSim::LeafKindBird ||
	               plannedKind == ParticleSim::LeafKindMote || plannedKind == ParticleSim::LeafKindBat || plannedKind == ParticleSim::LeafKindFish || plannedKind == ParticleSim::LeafKindEmber;
	float wetCut = chaff ? lerp(1.0, 0.0, smoothstep(0.15, 0.6, wetness)) : lerp(1.0, 0.6, smoothstep(0.3, 0.9, wetness));
	float leafScale = firefly ? 1.0 - snowWeight : (surface == ParticleSim::SurfaceWater ? 0.0 : (1.0 - snowWeight) * wetCut);
	if (plannedKind == ParticleSim::LeafKindMoth || plannedKind == ParticleSim::LeafKindBird || plannedKind == ParticleSim::LeafKindMote || plannedKind == ParticleSim::LeafKindBat ||
		plannedKind == ParticleSim::LeafKindFish || plannedKind == ParticleSim::LeafKindEmber)
		leafScale = 1.0;
#if defined(SKYLIGHTING)
	if ((footstep.LeafEventFlags & ParticleSim::LeafEventAmbient) && !chaff && !firefly)
		leafScale *= lerp(0.7, 1.0, saturate((1.0 - skyOcclusion) * 2.0));
#endif
	gsLeafCount = min((uint)round(footstep.LeafCount * leafScale), footstep.LeafCount);
	float2 slope = (footstep.LeafEventFlags & ParticleSim::LeafEventLandSlope) ? footstep.LandSlope : -normal.xy / max(normal.z, 0.35);
	float slopeLength = length(slope);
	if (slopeLength > 1.2)
		slope *= 1.2 / slopeLength;
	gsLeafPlane = float3(slope, footstep.Position.z - dot(slope, footstep.Position.xy));
	gsLeafGround = float4(sampledColor, sampleWeight);
}

float BlanketRaiseAt(float2 positionXY)
{
	if (!(ParticleSim::FrameFlags & ParticleSim::FrameFlagBlanket))
		return 0.0;
	int mask = (int)ParticleSim::SurfaceMasks.x;
	float2 cell = positionXY / ParticleSim::SurfaceParams.x;
	int2 base = (int2)floor(cell);
	int2 inside = base - ParticleSim::BlanketCell;
	if (any(inside < 0) || any(inside >= mask))
		return 0.0;
	float2 t = cell - base;
	float r00 = BlanketRaise.Load(int3(base & mask, 0));
	float r10 = BlanketRaise.Load(int3((base + int2(1, 0)) & mask, 0));
	float r01 = BlanketRaise.Load(int3((base + int2(0, 1)) & mask, 0));
	float r11 = BlanketRaise.Load(int3((base + int2(1, 1)) & mask, 0));
	return lerp(lerp(r00, r10, t.x), lerp(r01, r11, t.x), t.y);
}

float FieldAt(float2 positionXY)
{
	if (!(ParticleSim::FrameFlags & ParticleSim::FrameFlagField))
		return 0.0;
	int2 cell = (int2)round(positionXY / ParticleSim::SurfaceParams.y);
	int2 tile = (int2)floor(float2(cell) / ParticleSim::SurfaceParams.z);
	if (any(abs(tile - ParticleSim::FieldTile) > (int)ParticleSim::SurfaceParams.w))
		return 0.0;
	return DeformationField.Load(int3(cell & (int)ParticleSim::SurfaceMasks.y, 0));
}

void PlanWade(ParticleSim::SpawnEvent footstep)
{
	float snow = max(BlanketRaiseAt(footstep.Position.xy) + FieldAt(footstep.Position.xy), 0.0);
	float surfaceZ = footstep.Position.z + snow;
	float3 surfaceWS = float3(footstep.Position.xy, surfaceZ) - FrameBuffer::CameraPosAdjust.xyz;
	float scale = max(footstep.Scale, 0.25);

	float3 sampledColor;
	float3 normal;
	float coverage = SampleGround(surfaceWS, scale, footstep.Seed, sampledColor, normal);
	float skyOcclusion = GetSkyOcclusion(surfaceWS + float3(0.0, 0.0, 8.0), normal);

	float wetness;
	float puddle;
	EvaluateWetness(float3(footstep.Position.xy, surfaceZ), normal, skyOcclusion, wetness, puddle);

	float amount = smoothstep(1.0, 8.0, snow - footstep.Clearance) * footstep.Strength * ParticleSim::WadeIntensity * ParticleSim::SnowIntensity;
	float counts[ParticleSim::TypeCount];
	[unroll] for (uint i = 0; i < ParticleSim::TypeCount; i++)
		counts[i] = 0.0;
	counts[ParticleSim::TypeSnow] = ParticleSim::WadeCounts.x * amount * (1.0 - 0.5 * smoothstep(0.3, 0.9, wetness));
	counts[ParticleSim::TypeClod] = ParticleSim::WadeCounts.y * amount;

	uint remaining = min(footstep.SlotCount, ParticleSim::SlotsPerEvent);
	float capacity = (float)remaining;
	float total = counts[ParticleSim::TypeSnow] + counts[ParticleSim::TypeClod];
	if (total > capacity) {
		counts[ParticleSim::TypeSnow] *= capacity / total;
		counts[ParticleSim::TypeClod] *= capacity / total;
	}
	[unroll] for (uint type = 0; type < ParticleSim::TypeCount; type++)
	{
		uint count = min((uint)round(max(counts[type], 0.0)), remaining);
		gsCounts[type] = count;
		remaining -= count;
	}

	float3 snowColor = Color::Albedo(ColorManagement::DiffuseToWorking(GetSurfaceColor(ParticleSim::SurfaceSnow)));
	snowColor = lerp(snowColor, max(sampledColor, snowColor * 0.8), saturate(coverage * 3.0) * 0.35);

	gsGroundColor = snowColor;
	gsSnowColor = snowColor;
	gsWaterColor = snowColor;
	gsSnowWeight = 1.0;
	gsWetness = wetness;
	gsSurfaceZ = surfaceZ;
	gsLeafCount = 0;
}

void PlanBreath(ParticleSim::SpawnEvent footstep)
{
	[unroll] for (uint i = 0; i < ParticleSim::TypeCount; i++)
		gsCounts[i] = 0;
	gsCounts[ParticleSim::TypeBreath] = min(footstep.SlotCount, ParticleSim::SlotsPerEvent);

	float3 vapor = Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.86, 0.88, 0.9)));
	gsGroundColor = vapor;
	gsSnowColor = vapor;
	gsWaterColor = vapor;
	gsSnowWeight = 0.0;
	gsWetness = 0.0;
	gsSurfaceZ = footstep.Position.z;
	gsLeafCount = 0;
}

float3 PickLeafColor(uint kind, bool needle, float pick, float shade)
{
	float3 srgb;
	if (kind == ParticleSim::LeafKindAutumn) {
		if (pick < 0.34)
			srgb = float3(0.78, 0.36, 0.07);
		else if (pick < 0.64)
			srgb = float3(0.82, 0.60, 0.13);
		else if (pick < 0.80)
			srgb = float3(0.58, 0.11, 0.05);
		else
			srgb = float3(0.36, 0.21, 0.09);
	} else if (needle) {
		srgb = pick < 0.7 ? float3(0.33, 0.23, 0.11) : float3(0.24, 0.28, 0.11);
	} else {
		if (pick < 0.45)
			srgb = float3(0.23, 0.34, 0.09);
		else if (pick < 0.75)
			srgb = float3(0.37, 0.40, 0.13);
		else
			srgb = float3(0.40, 0.29, 0.13);
	}
	return Color::Albedo(ColorManagement::DiffuseToWorking(srgb)) * lerp(0.8, 1.1, shade);
}

void SpawnLeaf(ParticleSim::SpawnEvent footstep, uint localIndex)
{
	uint slot = ParticleSim::LeafBase + (footstep.LeafSlot + localIndex) % ParticleSim::LeafMax;
	uint seed = footstep.Seed * 0x2C1B3C6Du + localIndex * 0x297A2D39u + 0x51u;
	float r0 = ParticleSim::Hash(seed, 0);
	float r1 = ParticleSim::Hash(seed, 1);
	float r2 = ParticleSim::Hash(seed, 2);
	float r3 = ParticleSim::Hash(seed, 3);
	float r4 = ParticleSim::Hash(seed, 4);
	float r5 = ParticleSim::Hash(seed, 5);
	float r6 = ParticleSim::Hash(seed, 6);
	float r7 = ParticleSim::Hash(seed, 7);
	float r8 = ParticleSim::Hash(seed, 8);
	float r9 = ParticleSim::Hash(seed, 9);

	float scale = clamp(footstep.Scale, 0.25, 4.0);
	float strength = clamp(footstep.Strength, 0.2, 3.0);
	float angle = r0 * Math::TAU;
	float2 radial = float2(cos(angle), sin(angle));
	float speed = length(footstep.Velocity.xy);
	float2 moveDirection = speed > 5.0 ? footstep.Velocity.xy / speed : footstep.Forward;
	float speedFactor = saturate(speed / 350.0);

	uint kind = footstep.LeafKind & 0xFFu;
	if (kind == ParticleSim::LeafKindBat) {
		float radius = lerp(120.0, 380.0, r2);
		float turn = r5 < 0.5 ? -1.0 : 1.0;
		float3 centre = footstep.Position + float3((float2(r3, r4) - 0.5) * 300.0, lerp(-80.0, 80.0, r6));
		ParticleSim::Particle bat = (ParticleSim::Particle)0;
		bat.Position = centre + float3(radial * radius, 0.0);
		bat.Growth = turn * lerp(1.2, 2.0, r7);
		bat.Velocity = float3(float2(-radial.y, radial.x) * bat.Growth * radius, 0.0);
		bat.Lifetime = lerp(22.0, 32.0, ParticleSim::Hash(footstep.Seed, 91u));
		bat.Color = Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.07, 0.055, 0.045) * lerp(0.8, 1.2, r8)));
		bat.Size = lerp(8.0, 11.0, r9);
		bat.Type = ParticleSim::TypeLeaf | ParticleSim::FlagBird | ParticleSim::FlagBat;
		bat.GroundZ = gsLeafPlane.z;
		bat.Opacity = 1.0;
		bat.Extra = float4(centre, radius);
		Particles[slot] = bat;
		return;
	}
	if (kind == ParticleSim::LeafKindFish) {
		ParticleSim::Particle fish = (ParticleSim::Particle)0;
		fish.Position = float3(footstep.Position.xy, footstep.WaterZ - 2.0);
		fish.Velocity = footstep.Velocity;
		fish.Lifetime = 2.0 * max(footstep.Velocity.z, 1.0) / ParticleSim::Gravity + 0.3;
		fish.Color = Color::Albedo(ColorManagement::DiffuseToWorking(lerp(float3(0.5, 0.53, 0.55), float3(0.62, 0.6, 0.55), r7)));
		fish.Size = footstep.Scale * lerp(9.0, 14.0, r8);
		fish.Type = ParticleSim::TypeLeaf | ParticleSim::FlagFish;
		fish.GroundZ = footstep.Position.z;
		fish.Growth = r9 * Math::TAU;
		fish.Opacity = 1.0;
		fish.Extra = float4(0.0, 0.0, footstep.WaterZ, 0.0);
		Particles[slot] = fish;
		return;
	}
	if (kind == ParticleSim::LeafKindEmber) {
		float spread = max(footstep.Clearance, 4.0);
		bool spark = ParticleSim::Hash(seed, 10) < footstep.Strength;
		ParticleSim::Particle ember = (ParticleSim::Particle)0;
		ember.Position = footstep.Position + float3(radial * sqrt(r2) * spread, lerp(-0.2, 0.3, r3) * spread);
		ember.Velocity = spark ? float3(radial * lerp(40.0, 110.0, r4), lerp(170.0, 330.0, r5)) : float3(radial * lerp(5.0, 25.0, r4), lerp(50.0, 130.0, r5));
		ember.Lifetime = spark ? lerp(0.5, 1.2, r6) : lerp(1.8, 4.2, r6);
		ember.Color = lerp(2.5, 5.0, r8) * (spark ? 1.4 : 1.0);
		ember.Size = spark ? lerp(0.2, 0.32, r9) : lerp(0.35, 0.65, r9);
		ember.Type = ParticleSim::TypeLeaf | ParticleSim::FlagFirefly | ParticleSim::FlagEmber;
		ember.GroundZ = footstep.Position.z;
		ember.Opacity = 1.0;
		ember.Extra = float4(spark ? 0.0 : lerp(0.6, 1.2, r7), spark ? lerp(1.2, 2.0, r7) : lerp(0.35, 0.8, ParticleSim::Hash(seed, 11)), footstep.WaterZ, 0.0);
		Particles[slot] = ember;
		return;
	}
	if (kind == ParticleSim::LeafKindMote) {
		float hover = lerp(15.0, footstep.Clearance, r3);
		ParticleSim::Particle mote = (ParticleSim::Particle)0;
		mote.Position = footstep.Position + float3(radial * sqrt(r2) * 220.0, hover);
		mote.Velocity = float3(radial * lerp(0.3, 1.2, r4), lerp(-0.4, 0.4, r5));
		mote.Lifetime = min(lerp(10.0, 18.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		mote.Color = Color::Albedo(ColorManagement::DiffuseToWorking(lerp(float3(0.85, 0.8, 0.72), float3(0.95, 0.93, 0.88), r7)));
		mote.Size = lerp(0.1, 0.2, r8);
		mote.Type = ParticleSim::TypeLeaf | ParticleSim::FlagPollen | ParticleSim::FlagFluff | ParticleSim::FlagMote;
		mote.GroundZ = footstep.Position.z;
		mote.Growth = hover;
		mote.Opacity = 0.8;
		mote.Extra = float4(0.0, 0.0, footstep.WaterZ, 0.0);
		Particles[slot] = mote;
		return;
	}
	if (kind == ParticleSim::LeafKindPollen) {
		float3 pollenPosition = footstep.Position + float3(radial * sqrt(r2) * 160.0, 0.0);
		float pollenGround = max(gsLeafPlane.z + dot(gsLeafPlane.xy, pollenPosition.xy), footstep.WaterZ);
		float hover = lerp(10.0, footstep.Clearance, r3 * r3);
		pollenPosition.z = pollenGround + hover;

		ParticleSim::Particle pollen = (ParticleSim::Particle)0;
		pollen.Position = pollenPosition;
		pollen.Velocity = float3(ParticleSim::Wind * ParticleSim::LeafWind * 0.3 + radial * lerp(1.0, 4.0, r4), lerp(-1.0, 1.0, r5));
		pollen.Lifetime = min(lerp(8.0, 14.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		pollen.Color = Color::Albedo(ColorManagement::DiffuseToWorking(lerp(float3(0.95, 0.9, 0.62), float3(1.0, 0.96, 0.8), r7)));
		pollen.Size = lerp(0.25, 0.45, r8);
		pollen.Type = ParticleSim::TypeLeaf | ParticleSim::FlagPollen | ParticleSim::FlagFluff;
		pollen.GroundZ = gsLeafPlane.z;
		pollen.Growth = hover;
		pollen.Opacity = 0.9;
		pollen.Extra = float4(gsLeafPlane.xy, footstep.WaterZ, 0.0);
		Particles[slot] = pollen;
		return;
	}
	if (kind == ParticleSim::LeafKindGnat) {
		float3 centre = footstep.Position;
		centre.z = max(gsLeafPlane.z + dot(gsLeafPlane.xy, centre.xy), footstep.WaterZ) + footstep.Clearance;
		float swarmRadius = lerp(8.0, 20.0, ParticleSim::Hash(footstep.Seed, 77u));
		float lift = lerp(-0.5, 0.5, r3);

		ParticleSim::Particle gnat = (ParticleSim::Particle)0;
		gnat.Position = centre + float3(radial * sqrt(r2), lift) * swarmRadius;
		gnat.Velocity = float3(float2(-radial.y, radial.x) * lerp(20.0, 40.0, r4), lerp(-10.0, 10.0, r5));
		gnat.Lifetime = min(lerp(14.0, 24.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		gnat.Color = Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.06, 0.055, 0.05) * lerp(0.8, 1.2, r7)));
		gnat.Size = lerp(0.3, 0.5, r8);
		gnat.Type = ParticleSim::TypeLeaf | ParticleSim::FlagGnat;
		gnat.GroundZ = gsLeafPlane.z;
		gnat.Growth = 0.0;
		gnat.Opacity = 1.0;
		gnat.Extra = float4(centre, swarmRadius);
		Particles[slot] = gnat;
		return;
	}
	if (kind == ParticleSim::LeafKindBird) {
		float2 heading = footstep.Forward;
		float2 side = float2(-heading.y, heading.x);

		ParticleSim::Particle bird = (ParticleSim::Particle)0;
		bird.Lifetime = lerp(36.0, 48.0, ParticleSim::Hash(footstep.Seed, 91u));
		bird.Color = Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.05, 0.045, 0.04) * lerp(0.7, 1.3, r7)));
		bird.Size = lerp(26.0, 34.0, r8) * (ParticleSim::Hash(footstep.Seed, 92u) < 0.3 ? 1.5 : 1.0);
		bird.Type = ParticleSim::TypeLeaf | ParticleSim::FlagBird;
		bird.GroundZ = gsLeafPlane.z;
		bird.Opacity = 1.0;
		if (footstep.Clearance > 0.5) {
			float radius = lerp(250.0, 700.0, r2);
			float turn = ParticleSim::Hash(footstep.Seed, 93u) < 0.5 ? -1.0 : 1.0;
			float3 centre = footstep.Position + float3(0.0, 0.0, lerp(-200.0, 200.0, r3));
			bird.Position = centre + float3(radial * radius, 0.0);
			bird.Growth = turn * lerp(300.0, 420.0, r4) / radius;
			bird.Velocity = float3(float2(-radial.y, radial.x) * bird.Growth * radius, 0.0);
			bird.Extra = float4(centre, radius);
		} else {
			float row = float((localIndex + 1u) / 2u);
			float wing = (localIndex & 1u) ? 1.0 : -1.0;
			float spacing = lerp(70.0, 110.0, ParticleSim::Hash(footstep.Seed, 94u));
			float2 offset = (side * wing * 0.75 - heading) * row * spacing + (float2(r2, r3) - 0.5) * spacing * 0.6;
			bird.Position = footstep.Position + float3(offset, (r5 - 0.5) * 60.0);
			bird.Velocity = float3(heading * lerp(420.0, 560.0, ParticleSim::Hash(footstep.Seed, 95u)), 0.0);
		}
		Particles[slot] = bird;
		return;
	}
	if (kind == ParticleSim::LeafKindButterfly) {
		float3 butterflyPosition = footstep.Position + float3(radial * sqrt(r2) * 70.0, 0.0);
		float butterflyGround = max(gsLeafPlane.z + dot(gsLeafPlane.xy, butterflyPosition.xy), footstep.WaterZ);
		float hover = lerp(12.0, max(footstep.Clearance, 12.0), r3);
		butterflyPosition.z = butterflyGround + hover;

		ParticleSim::Particle butterfly = (ParticleSim::Particle)0;
		butterfly.Position = butterflyPosition;
		butterfly.Velocity = float3(radial * lerp(15.0, 35.0, r4), 0.0);
		butterfly.Lifetime = min(lerp(16.0, 28.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		butterfly.Color = lerp(0.85, 1.1, r5);
		butterfly.Size = lerp(3.5, 5.0, r8);
		butterfly.Type = ParticleSim::TypeLeaf | ParticleSim::FlagWinged;
		butterfly.GroundZ = gsLeafPlane.z;
		butterfly.Growth = hover;
		butterfly.Opacity = 1.0;
		butterfly.Extra = float4(gsLeafPlane.xy, footstep.WaterZ, 0.0);
		Particles[slot] = butterfly;
		return;
	}
	if (kind == ParticleSim::LeafKindMoth) {
		float orbit = lerp(14.0, 40.0, r2);
		float spin = r5 < 0.5 ? -1.0 : 1.0;

		ParticleSim::Particle moth = (ParticleSim::Particle)0;
		moth.Position = footstep.Position + float3(radial * orbit, lerp(-10.0, 14.0, r3));
		moth.Velocity = float3(float2(-radial.y, radial.x) * lerp(25.0, 45.0, r4) * spin, 0.0);
		moth.Lifetime = min(lerp(14.0, 24.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		moth.Color = lerp(0.55, 0.8, r7);
		moth.Size = lerp(1.7, 2.5, r8);
		moth.Type = ParticleSim::TypeLeaf | ParticleSim::FlagWinged | ParticleSim::FlagMoth;
		moth.GroundZ = gsLeafPlane.z;
		moth.Growth = spin;
		moth.Opacity = 1.0;
		moth.Extra = float4(footstep.Position, orbit);
		Particles[slot] = moth;
		return;
	}
	if (kind == ParticleSim::LeafKindDragonfly) {
		float3 centre = footstep.Position;
		centre.z = max(gsLeafPlane.z + dot(gsLeafPlane.xy, centre.xy), footstep.WaterZ) + footstep.Clearance;
		float range = lerp(40.0, 100.0, ParticleSim::Hash(footstep.Seed, 77u));
		float3 bodyColor = r7 < 0.55 ? float3(0.1, 0.35, 0.75) : float3(0.85, 0.4, 0.08);

		ParticleSim::Particle dragonfly = (ParticleSim::Particle)0;
		dragonfly.Position = centre + float3(radial * sqrt(r2) * range * 0.5, lerp(-6.0, 6.0, r3));
		dragonfly.Velocity = float3(radial * 20.0, 0.0);
		dragonfly.Lifetime = min(lerp(18.0, 30.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		dragonfly.Color = Color::Albedo(ColorManagement::DiffuseToWorking(bodyColor * lerp(0.85, 1.15, r5)));
		dragonfly.Size = lerp(3.0, 3.8, r8);
		dragonfly.Type = ParticleSim::TypeLeaf | ParticleSim::FlagDragonfly;
		dragonfly.GroundZ = gsLeafPlane.z;
		dragonfly.Growth = angle;
		dragonfly.Opacity = 1.0;
		dragonfly.Extra = float4(centre, range);
		Particles[slot] = dragonfly;
		return;
	}
	if (kind == ParticleSim::LeafKindFirefly) {
		float3 fireflyPosition = footstep.Position + float3(radial * sqrt(r2) * 90.0, 0.0);
		float fireflyGround = max(gsLeafPlane.z + dot(gsLeafPlane.xy, fireflyPosition.xy), footstep.WaterZ);
		float hover = lerp(8.0, footstep.Clearance, r3 * r3);
		fireflyPosition.z = fireflyGround + hover;

		ParticleSim::Particle firefly = (ParticleSim::Particle)0;
		firefly.Position = fireflyPosition;
		firefly.Velocity = float3(radial * lerp(5.0, 15.0, r4), lerp(-3.0, 3.0, r5));
		firefly.Lifetime = min(lerp(10.0, 18.0, r6), ParticleSim::LeafMaxAge() - 0.5);
		firefly.Color = lerp(float3(0.62, 1.0, 0.18), float3(1.0, 0.72, 0.2), r7 * r7) * 2.4;
		firefly.Size = lerp(0.7, 1.1, r8);
		firefly.Type = ParticleSim::TypeLeaf | ParticleSim::FlagFirefly;
		firefly.GroundZ = gsLeafPlane.z;
		firefly.Growth = hover;
		firefly.Opacity = 1.0;
		firefly.Extra = float4(gsLeafPlane.xy, footstep.WaterZ, 0.0);
		Particles[slot] = firefly;
		return;
	}

	float needleShare = float((footstep.LeafKind >> 8) & 0xFFu) / 255.0;
	bool chaff = kind == ParticleSim::LeafKindGrass;
	bool needle = !chaff && kind == ParticleSim::LeafKindGreen && r1 < needleShare;
	bool fluff = chaff;
	bool ambient = (footstep.LeafEventFlags & ParticleSim::LeafEventAmbient) != 0;

	float3 position;
	float3 velocity;
	if (ambient) {
		float2 wind = ParticleSim::Wind * ParticleSim::LeafWind;
		position = footstep.Position + float3(radial * sqrt(r2) * 120.0, 0.0);
		float groundZ = gsLeafPlane.z + dot(gsLeafPlane.xy, position.xy);
		if (fluff) {
			position.z = groundZ + lerp(15.0, 110.0, r3);
			velocity = float3(wind * lerp(0.6, 1.0, r4) + radial * lerp(0.0, 8.0, r5), lerp(-4.0, 6.0, r6));
		} else {
			position.z = groundZ + lerp(footstep.Clearance * 0.25, footstep.Clearance, r3);
			velocity = float3(wind * lerp(0.6, 1.0, r4) + radial * lerp(0.0, 15.0, r5), lerp(-20.0, 40.0, r6));
		}
	} else {
		position = footstep.Position + float3(radial * lerp(3.0, 20.0, sqrt(r2)) * scale, 0.0);
		position.z = gsLeafPlane.z + dot(gsLeafPlane.xy, position.xy) + 1.0 * scale;
		float lift = lerp(60.0, 170.0, r3) * strength * lerp(0.7, 1.0, speedFactor) * (needle ? 0.7 : 1.0);
		velocity = float3(footstep.Velocity.xy * lerp(0.2, 0.5, r4) + radial * lerp(15.0, 55.0, r5) * strength - moveDirection * speedFactor * lerp(10.0, 40.0, r6), lift);
	}

	float3 color;
	if (fluff) {
		color = Color::Albedo(ColorManagement::DiffuseToWorking(lerp(float3(0.86, 0.84, 0.76), float3(0.92, 0.90, 0.86), r7)));
	} else {
		color = PickLeafColor(kind, needle, r7, r8);
		float groundLuminance = Color::RGBToLuminance(gsLeafGround.rgb);
		if (groundLuminance > 1e-3) {
			float3 groundHue = gsLeafGround.rgb / groundLuminance * Color::RGBToLuminance(color);
			color = lerp(color, groundHue, 0.2 * gsLeafGround.w);
		}
	}

	ParticleSim::Particle particle = (ParticleSim::Particle)0;
	particle.Position = position;
	particle.Velocity = velocity;
	particle.Lifetime = ParticleSim::LeafMaxAge();
	particle.Color = max(color, 0.0);
	particle.Size = (fluff ? lerp(1.1, 1.9, r9) : (needle ? lerp(1.8, 2.8, r9) : lerp(2.2, 3.4, r9))) * ParticleSim::LeafSizeScale;
	particle.Type = ParticleSim::TypeLeaf | (needle ? ParticleSim::FlagNeedle : 0u) | (chaff ? ParticleSim::FlagChaff : 0u) | (fluff ? ParticleSim::FlagFluff : 0u);
	particle.GroundZ = gsLeafPlane.z;
	particle.Growth = lerp(4.5, 10.0, r6) * (r4 < 0.5 ? -1.0 : 1.0);
	particle.Opacity = 1.0;
	particle.Extra = float4(gsLeafPlane.xy, footstep.WaterZ, 0.0);
	Particles[slot] = particle;
}

void PlanDrift(ParticleSim::SpawnEvent drift)
{
	[unroll] for (uint i = 0; i < ParticleSim::TypeCount; i++)
		gsCounts[i] = 0;
	gsCounts[ParticleSim::TypeSnow] = min(drift.SlotCount, ParticleSim::SlotsPerEvent);

	float3 snow = Color::Albedo(ColorManagement::DiffuseToWorking(float3(0.74, 0.76, 0.8)));
	gsGroundColor = snow;
	gsSnowColor = snow;
	gsWaterColor = snow;
	gsSnowWeight = 1.0;
	gsWetness = 0.0;
	gsSurfaceZ = drift.Position.z;
	gsLeafCount = 0;
}

uint ResolveType(uint localIndex, out bool alive)
{
	uint start = 0;
	[unroll] for (uint type = 0; type < ParticleSim::TypeCount; type++)
	{
		uint end = start + gsCounts[type];
		if (localIndex < end) {
			alive = true;
			return type;
		}
		start = end;
	}
	alive = false;
	return 0;
}

[numthreads(64, 1, 1)] void main(uint3 groupID : SV_GroupID, uint3 threadID : SV_GroupThreadID) {
	uint eventIndex = groupID.x;
	uint localIndex = threadID.x;
	if (eventIndex >= ParticleSim::EventCount)
		return;

	ParticleSim::SpawnEvent footstep = Events[eventIndex];

	bool wade = (footstep.Flags & ParticleSim::EventFlagWade) != 0;
	bool breath = (footstep.Flags & ParticleSim::EventFlagBreath) != 0;
	bool drift = (footstep.Flags & ParticleSim::EventFlagDrift) != 0;

	if (localIndex == 0) {
		if (drift)
			PlanDrift(footstep);
		else if (wade)
			PlanWade(footstep);
		else if (breath)
			PlanBreath(footstep);
		else
			PlanFootstep(footstep);
	}

	GroupMemoryBarrierWithGroupSync();

	if (localIndex < gsLeafCount && ParticleSim::LeafMax > 0)
		SpawnLeaf(footstep, localIndex);

	if (localIndex >= footstep.SlotCount)
		return;

	uint slot = (footstep.FirstSlot + localIndex) % ParticleSim::MaxParticles;
	ParticleSim::Particle particle = (ParticleSim::Particle)0;

	bool alive;
	uint type = ResolveType(localIndex, alive);
	if (!alive) {
		if (!wade && !breath && !drift)
			Particles[slot] = particle;
		return;
	}

	uint seed = footstep.Seed * 0x9E3779B9u + localIndex * 0x632BE5ABu;
	float r0 = ParticleSim::Hash(seed, 0);
	float r1 = ParticleSim::Hash(seed, 1);
	float r2 = ParticleSim::Hash(seed, 2);
	float r3 = ParticleSim::Hash(seed, 3);
	float r4 = ParticleSim::Hash(seed, 4);
	float r5 = ParticleSim::Hash(seed, 5);
	float r6 = ParticleSim::Hash(seed, 6);
	float r7 = ParticleSim::Hash(seed, 7);

	float scale = clamp(footstep.Scale, 0.25, 4.0);
	float strength = clamp(footstep.Strength, 0.2, 3.0);
	float angle = r0 * Math::TAU;
	float2 radial = float2(cos(angle), sin(angle));
	float speed = length(footstep.Velocity.xy);
	float2 moveDirection = speed > 5.0 ? footstep.Velocity.xy / speed : footstep.Forward;
	float speedFactor = saturate(speed / 350.0);
	float2 kick = -moveDirection * speedFactor;

	float3 position = footstep.Position + float3(radial * r1 * 5.0 * scale, 1.5 * scale);
	float3 velocity = float3(footstep.Velocity.xy * 0.15, 0.0);
	float3 color = gsGroundColor;
	float size = 1.0;
	float growth = 1.0;
	float lifetime = 1.0;
	float opacity = 1.0;
	float groundZ = footstep.Position.z;
	float4 extra = 0.0;
	uint flags = 0;

	if (drift) {
		float2 slope = (footstep.LeafEventFlags & ParticleSim::LeafEventLandSlope) ? footstep.LandSlope : 0.0;
		float plane = footstep.Position.z - dot(slope, footstep.Position.xy);
		float2 windDirection = footstep.Forward;
		float2 across = float2(-windDirection.y, windDirection.x);
		float windStrength = saturate(length(ParticleSim::Wind) / 60.0);
		float hover = lerp(1.5, 22.0, r2 * r2);
		position.xy = footstep.Position.xy + windDirection * lerp(-90.0, 90.0, r1) + across * lerp(-140.0, 140.0, r3);
		position.z = plane + dot(slope, position.xy) + hover;
		velocity = float3(windDirection * (100.0 + 260.0 * windStrength) * lerp(0.6, 1.0, r4), 0.0);
		size = lerp(7.0, 15.0, r5);
		growth = lerp(1.3, 1.8, r6);
		lifetime = min(lerp(1.4, 2.2, r7), 420.0 / max(length(velocity.xy), 1.0));
		opacity = lerp(0.1, 0.22, r0) * clamp(footstep.Strength, 0.0, 3.0);
		color = gsSnowColor * lerp(0.94, 1.0, r1);
		flags = ParticleSim::FlagDrift;
		groundZ = plane;
		extra = float4(slope, hover, r6);
	} else if (breath) {
		position = footstep.Position + float3(radial * r1 * 0.8, r2 - 0.5) * scale;
		velocity = float3(footstep.Velocity.xy * 0.6 + footstep.Forward * lerp(18.0, 46.0, r3) + radial * lerp(2.0, 8.0, r4), lerp(-8.0, 2.0, r5));
		size = lerp(1.0, 1.8, r6) * scale;
		growth = lerp(2.6, 3.8, r7);
		lifetime = lerp(0.9, 1.6, r1);
		opacity = lerp(0.08, 0.14, r2) * strength;
		groundZ = footstep.Position.z - 64.0 * scale;
	} else if (wade) {
		position = float3(footstep.Position.xy + radial * r1 * 4.0 * scale, gsSurfaceZ + lerp(0.0, 3.0, r7) * scale);
		velocity = float3(footstep.Velocity.xy * 0.12, 0.0);
		color = gsSnowColor;
		flags = 0x100u;
		groundZ = gsSurfaceZ;
		if (type == ParticleSim::TypeSnow) {
			velocity += float3(radial * lerp(15.0, 45.0, r2) * strength + moveDirection * lerp(15.0, 50.0, r3) * strength, lerp(25.0, 70.0, r4) * strength);
			size = lerp(4.5, 8.0, r5) * scale;
			growth = lerp(2.0, 3.0, r6);
			lifetime = lerp(1.0, 1.8, r1);
			opacity = lerp(0.35, 0.55, r3);
		} else {
			velocity += float3(radial * lerp(10.0, 40.0, r2) + moveDirection * lerp(25.0, 80.0, r3), lerp(60.0, 150.0, r4) * strength);
			size = lerp(0.7, 1.8, r6) * scale;
			lifetime = lerp(0.8, 1.4, r1);
			color = gsSnowColor * lerp(0.9, 1.0, r2);
		}
	} else if (type == ParticleSim::TypeDust) {
		velocity += float3(radial * lerp(15.0, 45.0, r2) * strength + kick * 25.0, lerp(8.0, 30.0, r3) * strength);
		size = lerp(4.0, 7.0, r4) * scale;
		growth = lerp(2.2, 3.4, r5);
		lifetime = lerp(1.1, 2.0, r6);
		opacity = lerp(0.18, 0.32, r3);
		float luminance = Color::RGBToLuminance(gsGroundColor);
		color = lerp(gsGroundColor, luminance.xxx, 0.25) * lerp(1.0, 1.2, r2);
		position.z += 2.0 * scale;
	} else if (type == ParticleSim::TypeSnow) {
		velocity += float3(radial * lerp(20.0, 55.0, r2) * strength + kick * 30.0, lerp(20.0, 60.0, r3) * strength);
		size = lerp(3.5, 6.0, r4) * scale;
		growth = lerp(1.8, 2.6, r5);
		lifetime = lerp(0.9, 1.6, r6);
		opacity = lerp(0.35, 0.55, r3);
		color = gsSnowColor;
		flags = 0x100u;
		position.z += 2.0 * scale;
	} else if (type == ParticleSim::TypeClod) {
		bool snowy = r5 < gsSnowWeight;
		velocity += float3(radial * lerp(15.0, 55.0, r2) + kick * lerp(30.0, 90.0, r3), lerp(50.0, 140.0, r4) * strength);
		size = (snowy ? lerp(0.7, 1.8, r6) : lerp(0.5, 1.3, r6)) * scale;
		lifetime = lerp(0.9, 1.6, r1);
		opacity = 1.0;
		color = snowy ? gsSnowColor * lerp(0.9, 1.0, r2) : gsGroundColor * lerp(0.5, 0.8, r2) * lerp(1.0, 0.75, gsWetness);
		flags = snowy ? 0x100u : 0u;
	} else if (type == ParticleSim::TypeDroplet) {
		velocity += float3(radial * lerp(40.0, 130.0, r2) + kick * 40.0, lerp(90.0, 220.0, r3) * strength);
		position.xy = footstep.Position.xy + radial * lerp(2.0, 8.0, r1) * scale;
		size = lerp(0.35, 0.7, r4) * scale;
		lifetime = lerp(0.35, 0.7, r6);
		opacity = lerp(0.5, 0.8, r5);
		color = gsWaterColor;
	} else {
		velocity += float3(radial * lerp(15.0, 40.0, r2), lerp(15.0, 35.0, r3));
		size = lerp(3.0, 5.0, r4) * scale;
		growth = lerp(1.8, 2.6, r5);
		lifetime = lerp(0.45, 0.8, r6);
		opacity = lerp(0.12, 0.2, r1);
		color = gsWaterColor * 1.1;
	}

	particle.Position = position;
	particle.Age = 0.0;
	particle.Velocity = velocity;
	particle.Lifetime = lifetime * ParticleSim::LifetimeScale;
	particle.Color = max(color, 0.0);
	particle.Size = size * ParticleSim::SizeScale;
	particle.Type = type | flags;
	particle.GroundZ = groundZ;
	particle.Growth = growth;
	particle.Opacity = saturate(opacity * ParticleSim::Opacity);
	particle.Extra = extra;

	Particles[slot] = particle;
}
