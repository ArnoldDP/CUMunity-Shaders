#include "Common/ColorManagement.hlsli"
#include "Common/FrameBuffer.hlsli"
#include "Common/Math.hlsli"
#include "Common/PreExposure.hlsli"
#include "Common/SharedData.hlsli"
#include "Rainbows/Common.hlsli"

#if defined(TERRAIN_BLENDING)
Texture2D<float> SceneDepth : register(t0);
#else
Texture2D<SCENE_DEPTH_FORMAT> SceneDepth : register(t0);
#endif
// Bow radiance by angle from the antisolar point, 0 to 64 degrees, peak luminance 1.
Texture2D<float4> BowLUT : register(t1);
SamplerState LinearSampler : register(s0);

#if defined(EXP_HEIGHT_FOG)
#	define SampColorSampler LinearSampler
#	include "ExponentialHeightFog/ExponentialHeightFog.hlsli"
#endif

#if defined(PHYSICAL_SKY)
#	include "PhysicalSky/Common.hlsli"
#endif

#if defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG)
#	include "Common/ViewMedium.hlsli"
#endif

static const uint MaxPillarLights = 16;

cbuffer RainbowFrame : register(b0)
{
	float4 FogParams;
	float2 RenderSize;
	float Intensity;
	float FogAbsorption;
	float MoonIntensity;
	float AngleToLut;
	float RainHeight;
	float RainExtent;
	float RainDensity;
	float RainStart;
	float2 Padding;
	float4 Halo;    // x 22 degree halo, y 46 degree halo, z sun dogs, w circumzenithal arc
	float4 Pillar;  // x sun or moon pillar, y light pillars, z light pillar count
	float4 PillarLights[MaxPillarLights];  // xyz camera-relative position, w column half-width in degrees
	float4 PillarColors[MaxPillarLights];  // rgb scene-space light color, w weight
};

// Moonlight reads nearly white to night-adapted eyes.
static const float NightDesaturation = 0.85;
// At night the light must come from a moon (SkySync points it at the brightest lit one, else the zenith).
static const float MoonAlignedLow = 0.990;    // cos 8 degrees
static const float MoonAlignedHigh = 0.9986;  // cos 3 degrees

static const float Degrees = 57.2957795;
// Ice at 656, 550 and 450 nm.
static const float3 IceIndex = float3(1.3069, 1.3105, 1.3150);

float GetFogFactor(float distance)
{
	float fog = 0.0;
	if (FogParams.y > 0.0) {
		float distanceFactor = saturate(distance * FogParams.y - FogParams.x);
		fog = distanceFactor > 0.0 ? min(FogParams.w, exp2(FogParams.z * log2(distanceFactor))) : 0.0;
	}
	return fog;
}

float3 BowRadiance(Rainbows::Interpolants input, float3 direction, float3 toLight, float night, float lightUp)
{
	float angle = acos(clamp(dot(direction, -toLight), -1.0, 1.0));
	float lutCoord = angle * AngleToLut;
	if (Intensity <= 0.0 || lutCoord >= 1.0 || lightUp <= 0.0)
		return 0.0;

	// Distance along this ray to the scene: clip w is view depth, w = dot(row 3, P) for P = eye + t * direction.
	float viewDepth = SharedData::GetScreenDepth(SceneDepth.Load(int3(input.Position.xy, 0)));
	float4 depthRow = FrameBuffer::CameraViewProj[3];
	float distance = (viewDepth - dot(depthRow.xyz, input.Eye) - depthRow.w) / max(dot(depthRow.xyz, direction), 1e-4);

	// Rain fills the air below the cloud base out to the far side of the shower; the bow is the light its drops
	// send back, so nearby objects with little rain in front of them hide it.
	float rainPath = RainExtent;
	if (direction.z > 1e-4)
		rainPath = min(rainPath, RainHeight / direction.z);
	float path = max(min(distance, rainPath) - RainStart, 0.0);
	float curtain = 1.0 - exp(-path * RainDensity);
	float scatterDistance = RainStart + path * 0.5;

	// The light reaches us from the rain about halfway in, through whatever haze lies in front of it.
	float3 transmittance = 1.0 - FogAbsorption * GetFogFactor(scatterDistance);
#if defined(PHYSICAL_SKY) || defined(EXP_HEIGHT_FOG)
	if (SharedData::PostWaterComposite) {
		float2 uv = input.Position.xy / RenderSize;
		float3 medium = ViewMedium::SampleViewMedium(direction * max(scatterDistance, 1.0), uv, LinearSampler).transmittance;
		transmittance = lerp(1.0, medium, FogAbsorption);
	}
#endif

	float amount = Intensity * curtain * lightUp;
	if (amount <= 0.0)
		return 0.0;

	float3 bow = BowLUT.SampleLevel(LinearSampler, float2(lutCoord, 0.5), 0).rgb;
	bow = lerp(bow, Color::RGBToLuminance(bow), night * NightDesaturation);
	return bow * transmittance * amount;
}

// Sharp inner edge blurred by the sun's disc, then the fall-off of randomly oriented crystals (x: degrees past minimum deviation).
float3 HaloProfile(float3 x)
{
	return x < 0.0 ? exp(-x * x * 8.0) : 0.7 * exp(-x / 1.2) + 0.3 * exp(-x / 6.0);
}

float3 HaloRadiance(float3 direction, float3 toLight)
{
	float theta = acos(clamp(dot(direction, toLight), -1.0, 1.0)) * Degrees;
	float3 minimum22 = (2.0 * asin(IceIndex * 0.5) - Math::PI / 3.0) * Degrees;
	float3 minimum46 = (2.0 * asin(IceIndex * 0.70710678) - Math::HALF_PI) * Degrees;
	float3 halo = Halo.x * HaloProfile(theta - minimum22) + Halo.y * HaloProfile(theta - minimum46);

	float sinLight = toLight.z;
	float cosLight = sqrt(saturate(1.0 - sinLight * sinLight));
	float lightElevation = asin(clamp(sinLight, -1.0, 1.0)) * Degrees;
	float cosView = sqrt(saturate(1.0 - direction.z * direction.z));
	float2 lightAzimuth = toLight.xy / max(cosLight, 1e-4);
	float2 viewAzimuth = direction.xy / max(cosView, 1e-4);
	float azimuth = acos(clamp(dot(viewAzimuth, lightAzimuth), -1.0, 1.0)) * Degrees;
	float viewElevation = asin(clamp(direction.z, -1.0, 1.0)) * Degrees;

	// Sun dogs: horizontal plate crystals refract through their side faces with Bravais' index for the inclined ray.
	[branch] if (Halo.z > 0.0 && lightElevation < 60.0)
	{
		float3 index = sqrt(IceIndex * IceIndex - sinLight * sinLight) / max(cosLight, 1e-3);
		float3 minimum = (2.0 * asin(saturate(index * 0.5)) - Math::PI / 3.0) * Degrees;
		float wobble = viewElevation - lightElevation;
		halo += Halo.z * HaloProfile(azimuth - minimum) * exp(-wobble * wobble * 1.4) * (1.0 - smoothstep(35.0, 60.0, lightElevation));
	}

	// Circumzenithal arc: in through the plates' top face, out through a side face, so sin h = sqrt(n^2 - cos^2 e).
	[branch] if (Halo.w > 0.0 && lightElevation < 32.2)
	{
		float3 sinArc = IceIndex * IceIndex - cosLight * cosLight;
		float3 arcElevation = asin(sqrt(saturate(sinArc))) * Degrees;
		float3 offset = viewElevation - arcElevation;
		float spread = pow(saturate(cos(azimuth / Degrees)), 2.0);
		float3 arc = (sinArc < 1.0) * exp(-offset * offset * 2.5) * spread;
		halo += Halo.w * arc * smoothstep(0.0, 8.0, lightElevation) * (1.0 - smoothstep(26.0, 32.2, lightElevation));
	}

	// Sun pillar: plates tilted a few degrees mirror a low sun into a column above it and a short one below.
	[branch] if (Pillar.x > 0.0 && lightElevation < 12.0)
	{
		float separation = azimuth * cosView;
		float up = viewElevation - lightElevation;
		float column = up > 0.0 ? exp(-up / 4.0) : exp(up / 1.2);
		halo += Pillar.x * exp(-separation * separation / 0.36) * column * (1.0 - smoothstep(6.0, 12.0, lightElevation));
	}

	return max(halo, 0.0) * smoothstep(-0.01, 0.05, direction.z);
}

float3 LightPillarRadiance(Rainbows::Interpolants input, float3 direction)
{
	float rawDepth = SceneDepth.Load(int3(input.Position.xy, 0));
	float sceneDistance = 1e9;
	if (abs(rawDepth - FrameBuffer::FarPlaneDepth()) >= 1e-6) {
		float4 depthRow = FrameBuffer::CameraViewProj[3];
		sceneDistance = (SharedData::GetScreenDepth(rawDepth) - dot(depthRow.xyz, input.Eye) - depthRow.w) / max(dot(depthRow.xyz, direction), 1e-4);
	}

	float cosView = sqrt(saturate(1.0 - direction.z * direction.z));
	float2 viewAzimuth = direction.xy / max(cosView, 1e-4);
	float viewElevation = asin(clamp(direction.z, -1.0, 1.0)) * Degrees;
	float3 pillars = 0.0;
	uint count = min((uint)Pillar.z, MaxPillarLights);
	[loop] for (uint i = 0; i < count; ++i)
	{
		float3 toLight = PillarLights[i].xyz - input.Eye;
		float distance = length(toLight);
		// The crystals hang in the near air, so only what stands closer than them hides the column.
		if (sceneDistance < min(distance, 1500.0) * 0.8)
			continue;
		toLight /= max(distance, 1e-3);
		float cosLight = sqrt(saturate(1.0 - toLight.z * toLight.z));
		float separation = acos(clamp(dot(viewAzimuth, toLight.xy / max(cosLight, 1e-4)), -1.0, 1.0)) * Degrees * cosView;
		float up = viewElevation - asin(clamp(toLight.z, -1.0, 1.0)) * Degrees;
		float width = PillarLights[i].w;
		float column = exp(-max(up, 0.0) / 7.0) * smoothstep(-1.0, 0.0, up);
		pillars += ColorManagement::SceneToLinear(PillarColors[i].rgb) * PillarColors[i].w * exp(-separation * separation / (width * width)) * column;
	}
	return pillars * Pillar.y;
}

float4 main(Rainbows::Interpolants input) :
	SV_Target
{
	float3 direction = normalize(input.ViewPoint.xyz / input.ViewPoint.w - input.Eye);
	float3 toLight = normalize(SharedData::DirLightDirection.xyz);

	float night = saturate((0.03 - SharedData::SunDirection.z) / 0.08);
	float moonAligned = max(dot(toLight, SharedData::MasserDirection.xyz), dot(toLight, SharedData::SecundaDirection.xyz));
	float moonLight = smoothstep(MoonAlignedLow, MoonAlignedHigh, moonAligned);
	float above = smoothstep(-0.02, 0.04, toLight.z);

	float3 radiance = BowRadiance(input, direction, toLight, night, above * lerp(1.0, MoonIntensity * moonLight, night));

	float haloUp = above * moonLight * night;
	[branch] if (any(Halo > 0.0) && haloUp > 0.0)
	{
		// Halos form in cirrus far above the haze: anything in front of the sky hides them.
		float depth = SceneDepth.Load(int3(input.Position.xy, 0));
		if (abs(depth - FrameBuffer::FarPlaneDepth()) < 1e-6) {
			float3 halo = HaloRadiance(direction, toLight) * haloUp;
			radiance += lerp(halo, Color::RGBToLuminance(halo), night * NightDesaturation);
		}
	}

	float3 pillars = 0.0;
	[branch] if (Pillar.y > 0.0 && Pillar.z > 0.5)
		pillars = LightPillarRadiance(input, direction);

	if (all(radiance <= 0.0) && all(pillars <= 0.0))
		discard;

	// The profiles are linear light, so the light's color must be too (a no-op under Linear Lighting).
	float3 light = ColorManagement::SceneToLinear(Color::DirectionalLight(SharedData::DirLightColor.xyz)) * Color::BRDFScale;
	return float4(PreExposure::Encode(radiance * light + pillars), 0.0);
}
