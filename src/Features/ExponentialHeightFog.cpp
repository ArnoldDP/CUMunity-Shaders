#include "ExponentialHeightFog.h"

#include "Deferred.h"
#include "Features/CloudShadows.h"
#include "Features/DynamicCubemaps.h"
#include "Features/IBL.h"
#include "Features/InteriorSun.h"
#include "Features/LightLimitFix.h"
#include "Features/LinearLighting.h"
#include "Features/PhysicalSky.h"
#include "Features/Skylighting.h"
#include "Features/TerrainShadows.h"
#include "Features/ViewAtmosphere.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "State.h"
#include "TerrainHeightMap.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"

#include <numbers>

#define I18N_KEY_PREFIX "feature.exp_height_fog."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ExponentialHeightFog::Settings,
	enabled,
	useDynamicCubemaps,
	startDistance,
	fogHeight,
	fogHeightFalloff,
	fogDensity,
	fogHeight2,
	fogHeightFalloff2,
	fogDensity2,
	directionalInscatteringMultiplier,
	directionalInscatteringAnisotropy,
	useSkyIBL,
	inscatteringTint,
	cubemapMipLevel,
	sunlightAttenuationAmount,
	respectVanillaFogFade,
	disableVanillaFog,
	fogInscatteringColor,
	originalFogColorAmount,
	originalFogColorOverride,
	volumetricFogEnabled,
	volumetricFogStartDistance,
	volumetricFogNearFadeInDistance,
	volumetricFogExtinctionScale,
	volumetricFogScatteringDistribution,
	volumetricFogAlbedo,
	volumetricFogEmissive,
	volumetricDirectionalScatteringIntensity,
	volumetricSkyLightingIntensity,
	volumetricFogNoiseScale,
	volumetricFogNoiseThreshold,
	volumetricFogNoiseVelocity,
	volumetricLocalLightScatteringIntensity,
	useVanillaFogSettings,
	vanillaFogStrength,
	fogLightingInfluence,
	distanceHazeMaxOpacity,
	distanceHazeStartDistance,
	distanceHazeFadeDistance,
	interiorFogStrength,
	interiorFogBrightness,
	interiorFogTint)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ExponentialHeightFog::MapFogSettings,
	enabled,
	strength,
	weatherInfluence,
	hazeHeight,
	mistHeight,
	mistAmount,
	sunScattering,
	horizonHaze,
	brightness,
	weatherDesaturation,
	weatherTint,
	weatherDarkening)

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	ExponentialHeightFog::ValleyMistSettings,
	enabled,
	amount,
	thickness,
	afterRain)

namespace
{
	constexpr float kMinimumFogRange = 1.0f;
	constexpr float kMinimumFogPower = 0.01f;
	constexpr float kMinimumFogTransmittance = 0.0001f;
	constexpr float kReferenceOpacityFraction = 0.5f;
	constexpr float kMaximumWeatherHistoryChange = 0.1f;
	constexpr float kAnalyticalExtinctionScale = 0.001f * std::numbers::ln2_v<float> * std::numbers::ln2_v<float>;
	constexpr float4 kFallbackFogColor{ 0.85f, 0.88f, 0.92f, 1.0f };

	constexpr float kMinDistanceHazeFadeDistance = 1.0f;
	constexpr float kMaxDistanceHazeDistance = 200000.0f;

	// Valley mist: peak extinction-scale density in a hollow, how deep a hollow must be for full mist, and how fast it follows the hour and weather.
	constexpr float kValleyMistDensity = 0.6f;
	constexpr float kValleyMistDepth = 1500.0f;
	constexpr float kValleyMistResponseSeconds = 60.0f;
	constexpr float kValleyMistRainHours = 3.0f;
	constexpr float kMaxValleyMistThickness = 6000.0f;

	std::vector<std::pair<const char*, const char*>> ValleyMistDefines(std::vector<std::pair<const char*, const char*>> a_defines)
	{
		if (globals::features::terrainShadows.loaded)
			a_defines.emplace_back("VALLEY_MIST", "");
		return a_defines;
	}

	constexpr float kMapHeightLimit = 60000.0f;
	constexpr float kMapHazeFalloff = 0.15f;
	constexpr float kMapHazeDensity = 0.08f;
	constexpr float kMapWeatherHazeBoost = 3.0f;
	constexpr float kMapMistFalloff = 0.6f;
	constexpr float kMapMistDensity = 0.6f;
	constexpr float kMapClearMist = 0.15f;
	constexpr float kMapSunAnisotropy = 0.3f;
	constexpr float kMapHorizonHazeStart = 60000.0f;
	constexpr float kMapHorizonHazeFade = 140000.0f;
	constexpr float kMapHorizonColorBlend = 0.35f;
	constexpr float kMapClearFogFar = 40000.0f;
	constexpr float kMapDenseFogFar = 6000.0f;

	float4 SanitizeColor(const RE::NiColor& a_color, const float4& a_fallback)
	{
		return float4{
			std::max(std::isfinite(a_color.red) ? a_color.red : a_fallback.x, 0.0f),
			std::max(std::isfinite(a_color.green) ? a_color.green : a_fallback.y, 0.0f),
			std::max(std::isfinite(a_color.blue) ? a_color.blue : a_fallback.z, 0.0f), 1.0f
		};
	}

	float ClampFinite(float a_value, float a_min, float a_max, float a_default)
	{
		return std::isfinite(a_value) ? std::clamp(a_value, a_min, a_max) : a_default;
	}

	void ClampFollowAndHazeSettings(ExponentialHeightFog::Settings& a_settings)
	{
		const ExponentialHeightFog::Settings defaults{};
		a_settings.vanillaFogStrength = ClampFinite(a_settings.vanillaFogStrength, 0.0f, 4.0f, defaults.vanillaFogStrength);
		a_settings.fogLightingInfluence = ClampFinite(a_settings.fogLightingInfluence, 0.0f, 1.0f, defaults.fogLightingInfluence);
		a_settings.distanceHazeMaxOpacity = ClampFinite(a_settings.distanceHazeMaxOpacity, 0.0f, 1.0f, defaults.distanceHazeMaxOpacity);
		a_settings.distanceHazeStartDistance = ClampFinite(a_settings.distanceHazeStartDistance, 0.0f, kMaxDistanceHazeDistance, defaults.distanceHazeStartDistance);
		a_settings.distanceHazeFadeDistance = ClampFinite(a_settings.distanceHazeFadeDistance, kMinDistanceHazeFadeDistance, kMaxDistanceHazeDistance, defaults.distanceHazeFadeDistance);
		a_settings.interiorFogStrength = ClampFinite(a_settings.interiorFogStrength, 0.0f, 4.0f, defaults.interiorFogStrength);
		a_settings.interiorFogBrightness = ClampFinite(a_settings.interiorFogBrightness, 0.0f, 4.0f, defaults.interiorFogBrightness);
		for (int i = 0; i < 4; ++i)
			(&a_settings.interiorFogTint.x)[i] = ClampFinite((&a_settings.interiorFogTint.x)[i], 0.0f, 1.0f, (&defaults.interiorFogTint.x)[i]);
	}

	void ClampMapFogSettings(ExponentialHeightFog::MapFogSettings& a_map)
	{
		const ExponentialHeightFog::MapFogSettings defaults{};
		a_map.strength = ClampFinite(a_map.strength, 0.0f, 4.0f, defaults.strength);
		a_map.weatherInfluence = ClampFinite(a_map.weatherInfluence, 0.0f, 2.0f, defaults.weatherInfluence);
		a_map.hazeHeight = ClampFinite(a_map.hazeHeight, -kMapHeightLimit, kMapHeightLimit, defaults.hazeHeight);
		a_map.mistHeight = ClampFinite(a_map.mistHeight, -kMapHeightLimit, kMapHeightLimit, defaults.mistHeight);
		a_map.mistAmount = ClampFinite(a_map.mistAmount, 0.0f, 2.0f, defaults.mistAmount);
		a_map.sunScattering = ClampFinite(a_map.sunScattering, 0.0f, 4.0f, defaults.sunScattering);
		a_map.horizonHaze = ClampFinite(a_map.horizonHaze, 0.0f, 1.0f, defaults.horizonHaze);
		a_map.brightness = ClampFinite(a_map.brightness, 0.0f, 4.0f, defaults.brightness);
		a_map.weatherDesaturation = ClampFinite(a_map.weatherDesaturation, 0.0f, 1.0f, defaults.weatherDesaturation);
		a_map.weatherTint = ClampFinite(a_map.weatherTint, 0.0f, 1.0f, defaults.weatherTint);
		a_map.weatherDarkening = ClampFinite(a_map.weatherDarkening, 0.0f, 1.0f, defaults.weatherDarkening);
	}

	float WeatherFogginess(const RE::TESWeather* a_weather)
	{
		if (!a_weather)
			return 0.0f;
		using Flag = RE::TESWeather::WeatherDataFlag;
		const auto& flags = a_weather->data.flags;
		float score = 0.0f;
		if (flags.any(Flag::kRainy))
			score = 0.65f;
		else if (flags.any(Flag::kSnow))
			score = 0.55f;
		else if (flags.any(Flag::kCloudy))
			score = 0.3f;
		const float fogFar = a_weather->fogData.dayFar;
		if (std::isfinite(fogFar) && fogFar > 0.0f)
			score = std::max(score, std::clamp(std::log2(kMapClearFogFar / fogFar) / std::log2(kMapClearFogFar / kMapDenseFogFar), 0.0f, 1.0f));
		return score;
	}

	float MapWeatherFogginess(const RE::Sky* a_sky)
	{
		if (!a_sky)
			return 0.0f;
		const float current = WeatherFogginess(a_sky->currentWeather);
		if (!a_sky->lastWeather)
			return current;
		const float pct = std::clamp(std::isfinite(a_sky->currentWeatherPct) ? a_sky->currentWeatherPct : 1.0f, 0.0f, 1.0f);
		return std::lerp(WeatherFogginess(a_sky->lastWeather), current, pct);
	}

	float4 MapFogColor(const RE::Sky* a_sky)
	{
		if (!a_sky)
			return kFallbackFogColor;
		const float4 fogFar = SanitizeColor(a_sky->skyColor[static_cast<uint32_t>(RE::TESWeather::ColorTypes::kFogFar)], kFallbackFogColor);
		const float4 horizon = SanitizeColor(a_sky->skyColor[static_cast<uint32_t>(RE::TESWeather::ColorTypes::kHorizon)], kFallbackFogColor);
		return float4{ std::lerp(fogFar.x, horizon.x, kMapHorizonColorBlend), std::lerp(fogFar.y, horizon.y, kMapHorizonColorBlend),
			std::lerp(fogFar.z, horizon.z, kMapHorizonColorBlend), 1.0f };
	}

	void ApplyMapFog(ExponentialHeightFog::Settings& a_data, ExponentialHeightFog::MapFogSettings a_map)
	{
		ClampMapFogSettings(a_map);
		const auto* sky = globals::game::sky;
		const float weather = MapWeatherFogginess(sky) * a_map.weatherInfluence;

		a_data.useVanillaFogSettings = 0;
		a_data.disableVanillaFog = 1;
		a_data.startDistance = 0.0f;
		a_data.volumetricFogEnabled = 0;
		a_data.useSkyIBL = 0;
		a_data.originalFogColorAmount = 0.0f;
		a_data.sunlightAttenuationAmount = 0.0f;
		a_data.vanillaFogDensity = 0.0f;

		a_data.fogHeight = a_map.hazeHeight;
		a_data.fogHeightFalloff = kMapHazeFalloff;
		a_data.fogDensity = kMapHazeDensity * a_map.strength * (1.0f + kMapWeatherHazeBoost * weather);
		a_data.fogHeight2 = a_map.mistHeight;
		a_data.fogHeightFalloff2 = kMapMistFalloff;
		a_data.fogDensity2 = kMapMistDensity * a_map.strength * a_map.mistAmount * std::lerp(kMapClearMist, 1.0f, weather);

		a_data.directionalInscatteringMultiplier = a_map.sunScattering;
		a_data.directionalInscatteringAnisotropy = kMapSunAnisotropy;
		a_data.distanceHazeMaxOpacity = a_map.horizonHaze;
		a_data.distanceHazeStartDistance = kMapHorizonHazeStart;
		a_data.distanceHazeFadeDistance = kMapHorizonHazeFade;

		float4 color = MapFogColor(sky);
		color.x *= a_map.brightness;
		color.y *= a_map.brightness;
		color.z *= a_map.brightness;
		globals::features::linearLighting.SRGBToWorking(&color.x);
		a_data.fogInscatteringColor = color;
	}

	void ApplyInteriorFog(ExponentialHeightFog::Settings& a_data)
	{
		if (!Util::IsInterior())
			return;
		a_data.vanillaFogStrength *= a_data.interiorFogStrength;
		a_data.fogDensity *= a_data.interiorFogStrength;
		a_data.fogDensity2 *= a_data.interiorFogStrength;

		const float tintAmount = a_data.interiorFogTint.w;
		float4 color{
			a_data.interiorFogBrightness * std::lerp(1.0f, a_data.interiorFogTint.x, tintAmount),
			a_data.interiorFogBrightness * std::lerp(1.0f, a_data.interiorFogTint.y, tintAmount),
			a_data.interiorFogBrightness * std::lerp(1.0f, a_data.interiorFogTint.z, tintAmount), 1.0f
		};
		for (auto* target : { &a_data.vanillaFogNearColor, &a_data.vanillaFogFarColor }) {
			target->x *= color.x;
			target->y *= color.y;
			target->z *= color.z;
		}
		globals::features::linearLighting.SRGBToWorking(&color.x);
		for (auto* target : { &a_data.inscatteringTint, &a_data.fogInscatteringColor }) {
			target->x *= color.x;
			target->y *= color.y;
			target->z *= color.z;
		}
	}

	bool CanReuseFogHistory(const ExponentialHeightFog::Settings& current, const ExponentialHeightFog::Settings& previous)
	{
		using Settings = ExponentialHeightFog::Settings;
		if (current.useVanillaFogSettings != previous.useVanillaFogSettings)
			return false;
		for (const auto field : {
				 &Settings::vanillaFogStrength, &Settings::fogLightingInfluence,
				 &Settings::fogDensity, &Settings::fogHeight, &Settings::fogHeightFalloff,
				 &Settings::fogDensity2, &Settings::fogHeight2, &Settings::fogHeightFalloff2,
				 &Settings::volumetricFogStartDistance,
				 &Settings::volumetricFogNearFadeInDistance, &Settings::volumetricFogExtinctionScale }) {
			const float value = current.*field;
			const float previousValue = previous.*field;
			if (std::abs(value - previousValue) > kMaximumWeatherHistoryChange * std::max(std::abs(value), std::abs(previousValue)))
				return false;
		}
		if (current.useVanillaFogSettings) {
			if (std::abs(current.vanillaFogDensity - previous.vanillaFogDensity) >
				kMaximumWeatherHistoryChange * std::max(current.vanillaFogDensity, previous.vanillaFogDensity))
				return false;
			auto weatherHistoryMatches = [](float value, float previousValue) {
				return std::abs(value - previousValue) <= kMaximumWeatherHistoryChange * std::max({ 1.0f, std::abs(value), std::abs(previousValue) });
			};
			for (const auto field : { &Settings::vanillaFogNear, &Settings::vanillaFogFar, &Settings::vanillaFogMaxOpacity, &Settings::vanillaFogPower }) {
				if (!weatherHistoryMatches(current.*field, previous.*field))
					return false;
			}
			for (const auto field : { &Settings::vanillaFogNearColor, &Settings::vanillaFogFarColor }) {
				const auto& color = current.*field;
				const auto& previousColor = previous.*field;
				if (!weatherHistoryMatches(color.x, previousColor.x) ||
					!weatherHistoryMatches(color.y, previousColor.y) ||
					!weatherHistoryMatches(color.z, previousColor.z))
					return false;
			}
		}
		return true;
	}

	float Halton(uint32_t a_index, uint32_t a_base)
	{
		float result = 0.0f;
		float invBase = 1.0f / static_cast<float>(a_base);
		float fraction = invBase;
		while (a_index > 0) {
			result += static_cast<float>(a_index % a_base) * fraction;
			a_index /= a_base;
			fraction *= invBase;
		}
		return result;
	}
}

void ExponentialHeightFog::RestoreDefaultSettings()
{
	settings = {};
	mapFog = {};
	valleyMist = {};
}

void ExponentialHeightFog::LoadSettings(json& o_json)
{
	settings = o_json;
	ClampFollowAndHazeSettings(settings);
	mapFog = {};
	if (const auto it = o_json.find("WorldMap"); it != o_json.end() && it->is_object())
		mapFog = *it;
	ClampMapFogSettings(mapFog);
	valleyMist = {};
	if (const auto it = o_json.find("ValleyMist"); it != o_json.end() && it->is_object())
		valleyMist = *it;
	const ValleyMistSettings defaults{};
	valleyMist.amount = ClampFinite(valleyMist.amount, 0.0f, 4.0f, defaults.amount);
	valleyMist.thickness = ClampFinite(valleyMist.thickness, 100.0f, kMaxValleyMistThickness, defaults.thickness);
	valleyMist.afterRain = ClampFinite(valleyMist.afterRain, 0.0f, 2.0f, defaults.afterRain);
}

void ExponentialHeightFog::SaveSettings(json& o_json)
{
	o_json = settings;
	o_json["WorldMap"] = mapFog;
	o_json["ValleyMist"] = valleyMist;
}

void ExponentialHeightFog::MigrateLegacySettings(json& o_json)
{
	// Community Shaders' "Disable in World Map" is World Map fog switched off here.
	const auto legacy = o_json.find("disableInWorldMap");
	if (legacy == o_json.end())
		return;
	if (legacy->is_boolean() && legacy->get<bool>()) {
		auto& worldMap = o_json["WorldMap"];
		if (!worldMap.is_object())
			worldMap = json::object();
		worldMap["enabled"] = false;
	}
	o_json.erase("disableInWorldMap");
}

ExponentialHeightFog::Settings ExponentialHeightFog::GetCommonBufferData() const
{
	Settings data = settings;
	data.volumetricDirectionalScatteringIntensity *= globals::features::interiorSun.GetVolumetricIntensity();
	ClampFollowAndHazeSettings(data);
	auto& linearLighting = globals::features::linearLighting;
	linearLighting.SRGBToWorking(&data.inscatteringTint.x);
	linearLighting.SRGBToWorking(&data.fogInscatteringColor.x);
	linearLighting.SRGBToWorking(&data.originalFogColorOverride.x);
	linearLighting.SRGBToWorking(&data.volumetricFogAlbedo.x);
	linearLighting.SRGBToWorking(&data.volumetricFogEmissive.x);
	data.vanillaFogDensity = 0.0f;

	if (IsSuppressed()) {
		data.enabled = 0;
		data.disableVanillaFog = 0;
		return data;
	}
	if (globals::state->isMapMenuOpen) {
		ApplyMapFog(data, mapFog);
		return data;
	}
	data.useVanillaFogSettings = FollowsVanillaFog();

	const auto* sky = globals::game::sky;
	const bool hasUnboundedFogRange = sky && (sky->fogNear == std::numeric_limits<float>::infinity() || sky->fogFar == std::numeric_limits<float>::infinity());
	const float fogNear = sky ? std::max(std::isfinite(sky->fogNear) ? sky->fogNear : 0.0f, 0.0f) : 0.0f;
	const float fogFar = sky ? std::max(std::isfinite(sky->fogFar) ? sky->fogFar : fogNear + kMinimumFogRange, fogNear + kMinimumFogRange) : Settings{}.vanillaFogFar;
	const float fogPower = sky ? std::max(std::isfinite(sky->fogPower) ? sky->fogPower : 1.0f, kMinimumFogPower) : 1.0f;
	const float fogClamp = sky && !hasUnboundedFogRange ? std::clamp(std::isfinite(sky->fogClamp) ? sky->fogClamp : 0.0f, 0.0f, 1.0f - kMinimumFogTransmittance) : 0.0f;

	data.vanillaFogNear = fogNear;
	data.vanillaFogFar = fogFar;
	data.vanillaFogMaxOpacity = fogClamp;
	data.vanillaFogPower = fogPower;
	data.vanillaFogNearColor = kFallbackFogColor;
	data.vanillaFogFarColor = kFallbackFogColor;
	if (sky) {
		data.vanillaFogFarColor = SanitizeColor(sky->skyColor[static_cast<uint32_t>(RE::TESWeather::ColorTypes::kFogFar)], kFallbackFogColor);
		data.vanillaFogNearColor = SanitizeColor(sky->skyColor[static_cast<uint32_t>(RE::TESWeather::ColorTypes::kFogNear)], kFallbackFogColor);
		const auto& tint = settings.originalFogColorOverride;
		const float tintLuminance = 0.2126f * tint.x + 0.7152f * tint.y + 0.0722f * tint.z;
		if (data.useVanillaFogSettings && !Util::IsInterior() && tint.w > 0.0f && tintLuminance > 0.0f) {
			for (auto* target : { &data.vanillaFogNearColor, &data.vanillaFogFarColor }) {
				const float scale = (0.2126f * target->x + 0.7152f * target->y + 0.0722f * target->z) / tintLuminance;
				target->x = std::lerp(target->x, tint.x * scale, tint.w);
				target->y = std::lerp(target->y, tint.y * scale, tint.w);
				target->z = std::lerp(target->z, tint.z * scale, tint.w);
			}
		}
	}
	ApplyInteriorFog(data);
	FillValleyMist(data);
	if (!data.useVanillaFogSettings)
		return data;

	data.disableVanillaFog = 1;
	data.startDistance = fogNear;
	const float targetOpacity = data.vanillaFogMaxOpacity * kReferenceOpacityFraction;
	const float normalizedReference = std::pow(targetOpacity, 1.0f / fogPower);
	const float referenceDistance = std::max((fogFar - fogNear) * normalizedReference, kMinimumFogRange);
	data.vanillaFogDensity = -std::log(std::max(1.0f - targetOpacity, kMinimumFogTransmittance)) / (referenceDistance * kAnalyticalExtinctionScale);
	return data;
}

bool ExponentialHeightFog::IsValleyMistReady() const
{
	return valleyMist.enabled && globals::features::terrainShadows.loaded && globals::terrainHeightMap && globals::terrainHeightMap->IsReady() &&
	       globals::terrainHeightMap->GetSRV() && !Util::IsInterior();
}

void ExponentialHeightFog::FillValleyMist(Settings& a_data) const
{
	a_data.valleyMistDensity = 0.0f;
	if (valleyMistLevel <= 0.0f || !IsValleyMistReady())
		return;
	a_data.valleyMistDensity = kValleyMistDensity * valleyMistLevel;
	a_data.valleyMistThickness = valleyMist.thickness;
	a_data.valleyMistDepth = kValleyMistDepth;
	a_data.valleyMistHeightRange = globals::terrainHeightMap->GetPosRange();
}

void ExponentialHeightFog::UpdateValleyMist()
{
	auto* sky = globals::game::sky;
	auto* calendar = RE::Calendar::GetSingleton();
	if (!settings.enabled || !settings.volumetricFogEnabled || !IsValleyMistReady() || !sky || !calendar || sky->mode.get() != RE::Sky::Mode::kFull) {
		valleyMistLevel = 0.0f;
		valleyMistRecentRain = 0.0f;
		valleyMistLastHours = -1.0f;
		valleyMistTarget = 0.0f;
		return;
	}

	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	using Flag = RE::TESWeather::WeatherDataFlag;
	const bool raining = sky->currentWeather && sky->currentWeather->data.flags.any(Flag::kRainy);
	const float rainNow = raining ? std::clamp(sky->currentWeatherPct, 0.0f, 1.0f) : 0.0f;

	// Game time drives the drying, so a wait or fast travel jumps it; a clock jump of over a day starts dry.
	const float hours = calendar->GetHoursPassed();
	const float elapsed = valleyMistLastHours < 0.0f ? 0.0f : hours - valleyMistLastHours;
	valleyMistLastHours = hours;
	if (elapsed < 0.0f || elapsed > 24.0f)
		valleyMistRecentRain = 0.0f;
	valleyMistRecentRain = std::max(rainNow, valleyMistRecentRain * std::exp(-std::max(elapsed, 0.0f) / kValleyMistRainHours));

	// Cold still air pools in hollows overnight and lingers past sunrise; wet ground after rain feeds it.
	const float hour = calendar->GetHour();
	const float dawn = smoothstep(3.0f, 5.0f, hour) * (1.0f - smoothstep(8.0f, 10.5f, hour));
	const float night = 0.4f * std::max(smoothstep(21.0f, 24.0f, hour), 1.0f - smoothstep(0.0f, 3.0f, hour));
	const float afterRain = valleyMist.afterRain * 0.6f * valleyMistRecentRain * (1.0f - rainNow);
	const float calm = 1.0f - smoothstep(0.3f, 0.8f, std::clamp(sky->windSpeed, 0.0f, 1.0f));
	const float target = valleyMist.amount * std::min(std::max(dawn, night) + afterRain, 1.5f) * calm;
	valleyMistTarget = target;

	const float deltaTime = std::clamp(RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f);
	valleyMistLevel += (target - valleyMistLevel) * (elapsed > 1.0f ? 1.0f : 1.0f - std::exp(-deltaTime / kValleyMistResponseSeconds));
	if (valleyMistLevel < 1e-4f && target <= 0.0f)
		valleyMistLevel = 0.0f;
}

bool ExponentialHeightFog::IsSuppressed() const
{
	return globals::state->isMapMenuOpen && (!mapFog.enabled || globals::state->IsFlatWorldMapOpen());
}

bool ExponentialHeightFog::FollowsVanillaFog() const
{
	return settings.useVanillaFogSettings && !Util::IsInterior();
}

void ExponentialHeightFog::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enable_exp_height_fog"), "Enable Exponential Height Fog"), (bool*)&settings.enabled);
	if (!ImGui::BeginTabBar("##ExponentialHeightFogTabs"))
		return;

	if (ImGui::BeginTabItem(T(TKEY("tab_general"), "General"))) {
		ImGui::BeginDisabled(settings.enabled == 0);
		DrawHeightFogSettings();
		ImGui::EndDisabled();
		ImGui::EndTabItem();
	}
	if (ImGui::BeginTabItem(T(TKEY("volumetric_fog"), "Volumetric Fog"))) {
		ImGui::BeginDisabled(settings.enabled == 0);
		DrawVolumetricSettings();
		ImGui::EndDisabled();
		ImGui::EndTabItem();
	}
	if (ImGui::BeginTabItem(T(TKEY("tab_world_map"), "World Map"))) {
		ImGui::BeginDisabled(settings.enabled == 0);
		DrawMapFogSettings();
		ImGui::EndDisabled();
		ImGui::EndTabItem();
	}
	ImGui::EndTabBar();
}

void ExponentialHeightFog::DrawMapFogSettings()
{
	ImGui::Checkbox(T(TKEY("map_fog_enabled"), "Enable World Map Fog"), &mapFog.enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("map_fog_enabled_tooltip"), "Replaces the map's vanilla fog with low ground haze and valley mist that follow the current weather."));
	}
	auto _ = Util::DisableGuard(!mapFog.enabled);
	ImGui::SliderFloat(T(TKEY("map_fog_strength"), "Fog Strength"), &mapFog.strength, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat(T(TKEY("map_fog_weather_influence"), "Weather Influence"), &mapFog.weatherInfluence, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("map_fog_weather_influence_tooltip"), "How much cloudy, rainy, snowy and foggy weather thickens the haze and mist."));
	}
	ImGui::SliderFloat(T(TKEY("map_fog_haze_height"), "Ground Haze Height"), &mapFog.hazeHeight, -kMapHeightLimit, kMapHeightLimit, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat(T(TKEY("map_fog_mist_height"), "Valley Mist Height"), &mapFog.mistHeight, -kMapHeightLimit, kMapHeightLimit, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("map_fog_mist_height_tooltip"), "World height the mist fills up to. Sea level is about -14000."));
	}
	ImGui::SliderFloat(T(TKEY("map_fog_mist_amount"), "Valley Mist Amount"), &mapFog.mistAmount, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat(T(TKEY("map_fog_sun_scattering"), "Sun Scattering"), &mapFog.sunScattering, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat(T(TKEY("map_fog_horizon_haze"), "Horizon Haze"), &mapFog.horizonHaze, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat(T(TKEY("map_fog_brightness"), "Fog Brightness"), &mapFog.brightness, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);

	ImGui::SeparatorText(T(TKEY("map_weather_colour"), "Weather Colour"));
	ImGui::SliderFloat(T(TKEY("map_weather_desaturation"), "Desaturation"), &mapFog.weatherDesaturation, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("map_weather_desaturation_tooltip"), "Drains colour from the map in overcast, rainy, snowy and foggy weather. Clear weather is untouched."));
	}
	ImGui::SliderFloat(T(TKEY("map_weather_tint"), "Fog Tint"), &mapFog.weatherTint, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("map_weather_tint_tooltip"), "Shifts the map toward the weather's fog colour in bad weather."));
	}
	ImGui::SliderFloat(T(TKEY("map_weather_darkening"), "Darkening"), &mapFog.weatherDarkening, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
}

void ExponentialHeightFog::DrawHeightFogSettings()
{
	ImGui::Checkbox(T(TKEY("use_vanilla_fog_settings"), "Follow Vanilla Fog"), (bool*)&settings.useVanillaFogSettings);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("use_vanilla_fog_settings_tooltip"), "Derives fog density, start distance, and colors from the active weather while keeping exponential height falloff. Weather Fog Strength scales density. Replaces vanilla distance fog. Exteriors only: interiors always use the manual height fog."));
	}
	ImGui::BeginDisabled(settings.useVanillaFogSettings == 0);
	ImGui::SliderFloat(T(TKEY("vanilla_strength"), "Weather Fog Strength"), &settings.vanillaFogStrength, 0.0f, 4.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("lighting_influence"), "Weather Lighting Influence"), &settings.fogLightingInfluence, 0.0f, 1.0f, "%.2f");
	ImGui::EndDisabled();

	ImGui::SeparatorText(T(TKEY("interiors"), "Interiors"));
	ImGui::SliderFloat(T(TKEY("interior_fog_strength"), "Interior Fog Strength"), &settings.interiorFogStrength, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("interior_fog_strength_tooltip"), "Scales fog density inside interiors only. Below 1 thins the fog a cell's lighting template asks for."));
	}
	ImGui::SliderFloat(T(TKEY("interior_fog_brightness"), "Interior Fog Brightness"), &settings.interiorFogBrightness, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("interior_fog_brightness_tooltip"), "Scales the fog color inside interiors only. Below 1 darkens fog that washes out dim rooms."));
	}
	ImGui::ColorEdit4(T(TKEY("interior_fog_tint"), "Interior Fog Tint"), (float*)&settings.interiorFogTint);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("interior_fog_tint_tooltip"), "Tints the fog color inside interiors. Alpha is how much of the tint applies."));
	}

	ImGui::SeparatorText(T(TKEY("density_height"), "Density and Height"));
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0);
	ImGui::SliderFloat(T(TKEY("fog_density"), "Fog Density"), &settings.fogDensity, 0.0f, 1.0f, "%.3f");
	ImGui::SliderFloat(T(TKEY("start_distance"), "Start Distance"), &settings.startDistance, 0.0f, 100000.0f, "%.1f");
	ImGui::EndDisabled();
	ImGui::SliderFloat(T(TKEY("fog_height"), "Fog Height"), &settings.fogHeight, -22000.0f, 22000.0f, "%.1f");
	Util::HoverTip(T(TKEY("fog_height_tooltip"), "World height, in game units, where the fog has its full Fog Density. It thins out above this height and stays at full density below it."));
	ImGui::SliderFloat(T(TKEY("fog_height_falloff"), "Fog Height Falloff"), &settings.fogHeightFalloff, 0.001f, 2.0f, "%.3f");
	if (ImGui::TreeNode(T(TKEY("second_fog_layer"), "Second Fog Layer"))) {
		const auto secondLayerTip = [] {
			Util::HoverTip(T(TKEY("second_fog_layer_tooltip"),
				"Adds a second stacked exponential height fog layer with its own base height, density and height falloff.\n"
				"The two line integrals are summed.\n"
				"Use it for high-altitude haze above the ground layer or a distinct low-lying ground fog."));
		};
		ImGui::SliderFloat(T(TKEY("fog_height_2"), "Fog Height 2"), &settings.fogHeight2, -22000.0f, 22000.0f, "%.1f");
		secondLayerTip();
		ImGui::SliderFloat(T(TKEY("fog_height_falloff_2"), "Fog Height Falloff 2"), &settings.fogHeightFalloff2, 0.001f, 2.0f, "%.3f");
		secondLayerTip();
		ImGui::SliderFloat(T(TKEY("fog_density_2"), "Fog Density 2"), &settings.fogDensity2, 0.0f, 1.0f, "%.3f");
		secondLayerTip();
		ImGui::TreePop();
	}
	ImGui::BeginDisabled(settings.useVanillaFogSettings == 0 && settings.volumetricFogEnabled == 0);
	ImGui::SliderFloat(T(TKEY("volumetric_extinction_scale"), "Extinction Scale"), &settings.volumetricFogExtinctionScale, 0.0f, 10.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("volumetric_extinction_scale_tooltip"), "Scales fog density when following vanilla fog, including when volumetric fog is off. In manual mode, affects only volumetric fog."));
	}
	ImGui::EndDisabled();

	ImGui::SeparatorText(T(TKEY("color_lighting"), "Color and Lighting"));
	ImGui::ColorEdit4(T(TKEY("fog_inscattering_color"), "Fog Inscattering Color"), (float*)&settings.fogInscatteringColor);
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0);
	ImGui::SliderFloat(T(TKEY("original_fog_color_amount"), "Original Fog Color Amount"), &settings.originalFogColorAmount, 0.0f, 1.0f, "%.2f");
	ImGui::EndDisabled();
	ImGui::ColorEdit4(T(TKEY("original_fog_color_override"), "Original Fog Color Override"), (float*)&settings.originalFogColorOverride);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("original_fog_color_override_tooltip"),
							  "Replaces the weather's fog colour. Alpha blends from the weather colour (0) to this colour (1).\n"
							  "With weather fog settings, outdoors, only the hue changes: the weather fog keeps its brightness."));
	}
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0 && settings.fogLightingInfluence <= 0.0f);
	ImGui::SliderFloat(T(TKEY("dir_inscattering_mul"), "Directional Light Inscattering Multiplier"), &settings.directionalInscatteringMultiplier, 0.0f, 10.0f, "%.2f");
	ImGui::BeginDisabled(settings.directionalInscatteringMultiplier <= 0.0f);
	ImGui::SliderFloat(T(TKEY("dir_inscattering_anisotropy"), "Directional Light Inscattering Anisotropy"), &settings.directionalInscatteringAnisotropy, -0.99f, 0.99f, "%.3f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("dir_inscattering_anisotropy_tooltip"),
							  "Controls the asymmetry of inscattering via the Henyey-Greenstein phase function.\n"
							  "Positive values produce forward scattering (glow around sun).\n"
							  "Zero is isotropic. Negative values produce back scattering."));
	}
	ImGui::EndDisabled();
	ImGui::SliderFloat(T(TKEY("sunlight_attenuation"), "Sunlight Attenuation Amount"), &settings.sunlightAttenuationAmount, 0.0f, 1.0f, "%.2f");
	ImGui::EndDisabled();

	ImGui::SeparatorText(T(TKEY("vanilla_fog"), "Vanilla Fog"));
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0);
	ImGui::Checkbox(T(TKEY("disable_vanilla_fog"), "Disable Vanilla Fog"), (bool*)&settings.disableVanillaFog);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("disable_vanilla_fog_tooltip"), "Disables the vanilla fog entirely. Only exponential height fog will be applied."));
	}
	ImGui::EndDisabled();
	ImGui::Checkbox(T(TKEY("apply_vanilla_fade"), "Apply Vanilla Fade"), (bool*)&settings.respectVanillaFogFade);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("apply_vanilla_fade_tooltip"), "Applies vanilla fade brightness to exponential height fog."));
	}

	ImGui::SeparatorText(T(TKEY("inscattering_cubemap"), "Inscattering Cubemap"));
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0);
	ImGui::BeginDisabled(!globals::features::ibl.loaded);
	ImGui::Checkbox(T(TKEY("use_sky_ibl"), "Use Sky IBL for Exterior Inscattering"), (bool*)&settings.useSkyIBL);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("use_sky_ibl_tooltip"), "Adds the sky IBL color to the fog inscattering in exteriors. Requires the Image Based Lighting feature."));
	}
	ImGui::EndDisabled();
	ImGui::BeginDisabled(!globals::features::dynamicCubemaps.loaded);
	ImGui::Checkbox(T(TKEY("use_dynamic_cubemaps"), "Use Dynamic Cubemaps for Interior Inscattering"), (bool*)&settings.useDynamicCubemaps);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("use_dynamic_cubemaps_tooltip"), "Adds the dynamic environment cubemap color to the fog inscattering in interiors."));
	}
	ImGui::EndDisabled();
	const bool hasCubemapInscattering = (settings.useSkyIBL != 0 && globals::features::ibl.loaded) ||
	                                    (settings.useDynamicCubemaps != 0 && globals::features::dynamicCubemaps.loaded);
	ImGui::BeginDisabled(!hasCubemapInscattering);
	ImGui::ColorEdit4(T(TKEY("inscattering_cubemap_tint"), "Inscattering Cubemap Tint"), (float*)&settings.inscatteringTint);
	ImGui::BeginDisabled(settings.inscatteringTint.w <= 0.0f);
	ImGui::SliderFloat(T(TKEY("cubemap_mip_level"), "Cubemap Mip Level"), &settings.cubemapMipLevel, 1.0f, 8.0f, "%.1f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::EndDisabled();
	ImGui::EndDisabled();
	ImGui::EndDisabled();

	ImGui::SeparatorText(T(TKEY("distance_haze"), "Distance Haze"));
	ImGui::SliderFloat(T(TKEY("distance_haze_max_opacity"), "Haze Maximum Opacity"), &settings.distanceHazeMaxOpacity, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("distance_haze_max_opacity_tooltip"), "Adds haze at all heights using the fog colors above, while preserving dense height fog. Zero disables distance haze."));
	}
	ImGui::SliderFloat(T(TKEY("distance_haze_start_distance"), "Haze Start Distance"), &settings.distanceHazeStartDistance, 0.0f, kMaxDistanceHazeDistance, "%.0f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("distance_haze_start_distance_tooltip"), "Horizontal distance from the camera where haze begins, in game units. Independent of height fog Start Distance."));
	}
	ImGui::SliderFloat(T(TKEY("distance_haze_fade_distance"), "Haze Fade Distance"), &settings.distanceHazeFadeDistance, kMinDistanceHazeFadeDistance, kMaxDistanceHazeDistance, "%.0f");
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("distance_haze_fade_distance_tooltip"), "Horizontal distance beyond Haze Start Distance over which haze smoothly reaches its maximum opacity, in game units."));
	}
}

void ExponentialHeightFog::DrawVolumetricSettings()
{
	ImGui::Checkbox(T(TKEY("enable_volumetric_fog"), "Enable Volumetric Fog"), (bool*)&settings.volumetricFogEnabled);
	ImGui::BeginDisabled(settings.volumetricFogEnabled == 0);
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0);
	ImGui::SliderFloat(T(TKEY("volumetric_start_distance"), "Volumetric Start Distance"), &settings.volumetricFogStartDistance, 0.0f, 20000.0f, "%.0f");
	ImGui::SliderFloat(T(TKEY("near_fade_in_distance"), "Near Fade In Distance"), &settings.volumetricFogNearFadeInDistance, 0.0f, 20000.0f, "%.0f");
	ImGui::EndDisabled();
	if (ImGui::TreeNode(T(TKEY("volumetric_noise"), "Volumetric Noise"))) {
		ImGui::SliderFloat(T(TKEY("volumetric_noise_scale"), "Noise Scale"), &settings.volumetricFogNoiseScale, 0.0f, 0.01f, "%.6f");
		ImGui::SliderFloat(T(TKEY("volumetric_noise_threshold"), "Noise Threshold"), &settings.volumetricFogNoiseThreshold, 0.0f, 1.0f, "%.2f");
		ImGui::SliderFloat3(T(TKEY("volumetric_noise_velocity"), "Noise Velocity"), &settings.volumetricFogNoiseVelocity.x, -1.0f, 1.0f, "%.3f");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("volumetric_noise_tooltip"),
								  "Modulates the volumetric fog density with a 3D value noise field.\n"
								  "Noise Scale: spatial frequency of the fog clumps (0 = disabled).\n"
								  "Noise Threshold: soft cutoff that carves clumps out of the noise.\n"
								  "Noise Velocity: animation drift of the noise field, scaled by time."));
		}
		ImGui::TreePop();
	}

	ImGui::SeparatorText(T(TKEY("color_lighting"), "Color and Lighting"));
	ImGui::ColorEdit4(T(TKEY("volumetric_albedo"), "Volumetric Albedo"), (float*)&settings.volumetricFogAlbedo);
	ImGui::ColorEdit4(T(TKEY("volumetric_emissive"), "Volumetric Emissive"), (float*)&settings.volumetricFogEmissive);
	ImGui::BeginDisabled(settings.useVanillaFogSettings != 0 && settings.fogLightingInfluence <= 0.0f);
	ImGui::SliderFloat(T(TKEY("directional_scattering_intensity"), "Directional Scattering Intensity"), &settings.volumetricDirectionalScatteringIntensity, 0.0f, 10.0f, "%.2f");
	ImGui::SliderFloat(T(TKEY("sky_lighting_scattering_intensity"), "Sky Lighting Scattering Intensity"), &settings.volumetricSkyLightingIntensity, 0.0f, 10.0f, "%.2f");
	ImGui::BeginDisabled(!globals::features::lightLimitFix.loaded);
	ImGui::SliderFloat(T(TKEY("local_light_scattering_intensity"), "Local Light Scattering Intensity"), &settings.volumetricLocalLightScatteringIntensity, 0.0f, 10.0f, "%.2f");
	ImGui::EndDisabled();
	const bool hasScattering = settings.volumetricDirectionalScatteringIntensity > 0.0f || settings.volumetricSkyLightingIntensity > 0.0f ||
	                           (globals::features::lightLimitFix.loaded && settings.volumetricLocalLightScatteringIntensity > 0.0f);
	ImGui::BeginDisabled(!hasScattering);
	ImGui::SliderFloat(T(TKEY("volumetric_scattering_distribution"), "Volumetric Scattering Distribution"), &settings.volumetricFogScatteringDistribution, -0.9f, 0.9f, "%.2f");
	ImGui::EndDisabled();
	ImGui::EndDisabled();

	DrawValleyMistSettings();

	ImGui::TextWrapped("%s", T("feature.view_atmosphere.quality_location", "Grid quality and temporal sampling are configured in Atmosphere and Fog."));
	ImGui::EndDisabled();
}

void ExponentialHeightFog::DrawValleyMistSettings()
{
	ImGui::SeparatorText(T(TKEY("valley_mist"), "Valley Mist"));
	ImGui::Checkbox(T(TKEY("valley_mist_enabled"), "Enable Valley Mist"), &valleyMist.enabled);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("valley_mist_enabled_tooltip"), "Mist pools in valleys, hollows and over lakes overnight and at dawn, and after rain, thinning as the day warms or the wind rises. Follows the land from Terrain Shadows' heightmap."));
	Util::DisableGuard disable(!valleyMist.enabled);
	ImGui::SliderFloat(T(TKEY("valley_mist_amount"), "Valley Mist Amount"), &valleyMist.amount, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SliderFloat(T(TKEY("valley_mist_thickness"), "Valley Mist Thickness"), &valleyMist.thickness, 100.0f, kMaxValleyMistThickness, "%.0f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("valley_mist_thickness_tooltip"), "How high above the ground the mist reaches before thinning out, in game units (about 70 to a meter)."));
	ImGui::SliderFloat(T(TKEY("valley_mist_after_rain"), "Mist After Rain"), &valleyMist.afterRain, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("valley_mist_after_rain_tooltip"), "Extra mist rising from wet ground in the hours after rain stops."));
	if (!IsValleyMistReady() && valleyMist.enabled)
		ImGui::TextWrapped("%s", T(TKEY("valley_mist_needs_heightmap"), "Valley mist needs Terrain Shadows and a heightmap for this worldspace."));
	ImGui::Text("%s: %.2f / %.2f", T(TKEY("valley_mist_level"), "Mist now / building toward"), valleyMistLevel, valleyMistTarget);
}

void ExponentialHeightFog::SetupResources()
{
	D3D11_SAMPLER_DESC samplerDesc = {};
	samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	samplerDesc.MaxAnisotropy = 1;
	samplerDesc.MinLOD = 0;
	samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&samplerDesc, linearSampler.put()));
	Util::SetResourceName(linearSampler.get(), "ExponentialHeightFog::LinearSampler");

	samplerDesc.Filter = D3D11_FILTER_COMPARISON_MIN_MAG_MIP_LINEAR;
	samplerDesc.ComparisonFunc = D3D11_COMPARISON_LESS_EQUAL;
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&samplerDesc, shadowSampler.put()));
	Util::SetResourceName(shadowSampler.get(), "ExponentialHeightFog::ShadowSampler");

	volumetricFogCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<VolumetricFogCB>(), "ExponentialHeightFog::VolumetricFogCB");
	mapGradeCB = std::make_unique<ConstantBuffer>(ConstantBufferDesc<MapGradeCB>(), "ExponentialHeightFog::MapGradeCB");
}

void ExponentialHeightFog::ClearShaderCache()
{
	if (mapGradeCS) {
		mapGradeCS->Release();
		mapGradeCS = nullptr;
	}
	if (materialSetupCS) {
		materialSetupCS->Release();
		materialSetupCS = nullptr;
	}
	if (farMaterialSetupCS) {
		farMaterialSetupCS->Release();
		farMaterialSetupCS = nullptr;
	}
	if (conservativeDepthCS) {
		conservativeDepthCS->Release();
		conservativeDepthCS = nullptr;
	}
	if (farConservativeDepthCS) {
		farConservativeDepthCS->Release();
		farConservativeDepthCS = nullptr;
	}
	if (conservativeDepthGroupCS) {
		conservativeDepthGroupCS->Release();
		conservativeDepthGroupCS = nullptr;
	}
	if (farConservativeDepthGroupCS) {
		farConservativeDepthGroupCS->Release();
		farConservativeDepthGroupCS = nullptr;
	}
	if (lightScatteringCS) {
		lightScatteringCS->Release();
		lightScatteringCS = nullptr;
	}
	if (farLightScatteringCS) {
		farLightScatteringCS->Release();
		farLightScatteringCS = nullptr;
	}
	if (integrationCS) {
		integrationCS->Release();
		integrationCS = nullptr;
	}
	if (farIntegrationCS) {
		farIntegrationCS->Release();
		farIntegrationCS = nullptr;
	}
	if (fogIBLColorCS) {
		fogIBLColorCS->Release();
		fogIBLColorCS = nullptr;
	}
}

void ExponentialHeightFog::EnsureVolumetricResources()
{
	const auto& quality = globals::features::viewAtmosphere.settings;
	uint32_t pixelSize = std::clamp(quality.nearPixelSize, 4u, 64u);
	const uint32_t gridZ = std::clamp(quality.nearSlices, 16u, 160u);
	uint32_t farPixelSize = std::clamp(quality.middlePixelSize, 4u, 64u);
	const uint32_t farGridZ = std::clamp(quality.middleSlices, 16u, 160u);
	float2 screenSz{ (float)globals::game::graphicsState->screenWidth, (float)globals::game::graphicsState->screenHeight };
	auto renderSize = Util::ConvertToDynamic(screenSz);

	auto getGridSize = [&renderSize](uint32_t a_pixelSize, uint32_t a_gridZ) {
		return DirectX::XMUINT4{
			std::max(1u, static_cast<uint32_t>(std::ceil(renderSize.x / static_cast<float>(a_pixelSize)))),
			std::max(1u, static_cast<uint32_t>(std::ceil(renderSize.y / static_cast<float>(a_pixelSize)))),
			a_gridZ,
			0u
		};
	};
	DirectX::XMUINT4 gridSize = getGridSize(pixelSize, gridZ);

	constexpr uint64_t maxVolumeVoxels = 16ull * 1024ull * 1024ull;
	while (pixelSize < 64u &&
		   static_cast<uint64_t>(gridSize.x) * gridSize.y * gridSize.z > maxVolumeVoxels) {
		pixelSize++;
		gridSize = getGridSize(pixelSize, gridZ);
	}

	// The far volume must be coarser than the near volume.
	farPixelSize = std::max(farPixelSize, pixelSize);
	DirectX::XMUINT4 farGridSize = getGridSize(farPixelSize, farGridZ);
	while (farPixelSize < 64u &&
		   static_cast<uint64_t>(farGridSize.x) * farGridSize.y * farGridSize.z > maxVolumeVoxels / 4ull) {
		farPixelSize++;
		farGridSize = getGridSize(farPixelSize, farGridZ);
	}

	if (vBufferA &&
		currentGridSize.x == gridSize.x && currentGridSize.y == gridSize.y && currentGridSize.z == gridSize.z &&
		currentFarGridSize.x == farGridSize.x && currentFarGridSize.y == farGridSize.y && currentFarGridSize.z == farGridSize.z)
		return;

	currentGridSize = gridSize;
	currentFarGridSize = farGridSize;

	auto make3D = [this](const DirectX::XMUINT4& a_size, const char* a_name, DXGI_FORMAT a_format = DXGI_FORMAT_R16G16B16A16_FLOAT) {
		D3D11_TEXTURE3D_DESC texDesc{};
		texDesc.Width = a_size.x;
		texDesc.Height = a_size.y;
		texDesc.Depth = a_size.z;
		texDesc.MipLevels = 1;
		texDesc.Format = a_format;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = texDesc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE3D;
		srvDesc.Texture3D.MipLevels = 1;

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = texDesc.Format;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE3D;
		uavDesc.Texture3D.MipSlice = 0;
		uavDesc.Texture3D.FirstWSlice = 0;
		uavDesc.Texture3D.WSize = a_size.z;

		auto tex = std::make_unique<Texture3D>(texDesc, a_name);
		tex->CreateSRV(srvDesc);
		tex->CreateUAV(uavDesc);
		return tex;
	};

	auto make2D = [this](const DirectX::XMUINT4& a_size, const char* a_name) {
		D3D11_TEXTURE2D_DESC texDesc{};
		texDesc.Width = a_size.x;
		texDesc.Height = a_size.y;
		texDesc.MipLevels = 1;
		texDesc.ArraySize = 1;
		texDesc.Format = DXGI_FORMAT_R32_FLOAT;
		texDesc.SampleDesc.Count = 1;
		texDesc.Usage = D3D11_USAGE_DEFAULT;
		texDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = texDesc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;

		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = texDesc.Format;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;

		auto tex = std::make_unique<Texture2D>(texDesc, a_name);
		tex->CreateSRV(srvDesc);
		tex->CreateUAV(uavDesc);
		return tex;
	};

	vBufferA = make3D(gridSize, "ExponentialHeightFog::VBufferA");
	conservativeDepth = make2D(gridSize, "ExponentialHeightFog::ConservativeDepth");
	lightScattering = make3D(gridSize, "ExponentialHeightFog::LightScattering", DXGI_FORMAT_R32G32B32A32_FLOAT);
	integratedLightScattering = make3D(gridSize, "ExponentialHeightFog::IntegratedLightScattering");

	conservativeDepthHistory = make2D(gridSize, "ExponentialHeightFog::ConservativeDepthHistory");
	lightScatteringHistory = make3D(gridSize, "ExponentialHeightFog::LightScatteringHistory", DXGI_FORMAT_R32G32B32A32_FLOAT);

	vBufferAFar = make3D(farGridSize, "ExponentialHeightFog::VBufferAFar");
	conservativeDepthFar = make2D(farGridSize, "ExponentialHeightFog::ConservativeDepthFar");
	lightScatteringFar = make3D(farGridSize, "ExponentialHeightFog::LightScatteringFar", DXGI_FORMAT_R32G32B32A32_FLOAT);
	integratedLightScatteringFar = make3D(farGridSize, "ExponentialHeightFog::IntegratedLightScatteringFar");

	conservativeDepthFarHistory = make2D(farGridSize, "ExponentialHeightFog::ConservativeDepthFarHistory");
	lightScatteringFarHistory = make3D(farGridSize, "ExponentialHeightFog::LightScatteringFarHistory", DXGI_FORMAT_R32G32B32A32_FLOAT);

	hasLightScatteringHistory = false;
	hasConservativeDepthHistory = false;
	hasLightScatteringFarHistory = false;
	hasConservativeDepthFarHistory = false;
	lastPrepassFrame = UINT32_MAX;
}

void ExponentialHeightFog::ReleaseVolumetricResources()
{
	vBufferA.reset();
	vBufferAFar.reset();
	conservativeDepth.reset();
	conservativeDepthHistory.reset();
	conservativeDepthFar.reset();
	conservativeDepthFarHistory.reset();
	lightScattering.reset();
	lightScatteringHistory.reset();
	lightScatteringFar.reset();
	lightScatteringFarHistory.reset();
	integratedLightScattering.reset();
	integratedLightScatteringFar.reset();
	currentGridSize = {};
	currentFarGridSize = {};
	hasLightScatteringHistory = false;
	hasConservativeDepthHistory = false;
	hasLightScatteringFarHistory = false;
	hasConservativeDepthFarHistory = false;
	lastPrepassFrame = UINT32_MAX;
	ID3D11ShaderResourceView* nullSRV = nullptr;
	globals::d3d::context->PSSetShaderResources(19, 1, &nullSRV);
	globals::d3d::context->PSSetShaderResources(22, 1, &nullSRV);
}

void ExponentialHeightFog::BindIntegratedLightScattering()
{
	ID3D11ShaderResourceView* srv = integratedLightScattering ? integratedLightScattering->srv.get() : nullptr;
	globals::d3d::context->PSSetShaderResources(19, 1, &srv);
	ID3D11ShaderResourceView* farSrv = integratedLightScatteringFar ? integratedLightScatteringFar->srv.get() : nullptr;
	globals::d3d::context->PSSetShaderResources(22, 1, &farSrv);
}

ID3D11ComputeShader* ExponentialHeightFog::GetMaterialSetupCS()
{
	if (!materialSetupCS)
		materialSetupCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogMaterialCS.hlsl", ValleyMistDefines({}), "cs_5_0"));
	return materialSetupCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetConservativeDepthCS(bool a_groupReduce)
{
	if (a_groupReduce) {
		if (!conservativeDepthGroupCS)
			conservativeDepthGroupCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogConservativeDepthCS.hlsl", { { "GROUP_REDUCE", "" } }, "cs_5_0"));
		return conservativeDepthGroupCS;
	}
	if (!conservativeDepthCS)
		conservativeDepthCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogConservativeDepthCS.hlsl", {}, "cs_5_0"));
	return conservativeDepthCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetLightScatteringCS()
{
	if (!lightScatteringCS) {
		std::vector<std::pair<const char*, const char*>> defines;
		if (globals::features::lightLimitFix.loaded) {
			defines.emplace_back("LIGHT_LIMIT_FIX", "");
		}
		if (globals::features::terrainShadows.loaded) {
			defines.emplace_back("TERRAIN_SHADOWS", "");
		}
		if (globals::features::cloudShadows.loaded) {
			defines.emplace_back("CLOUD_SHADOWS", "");
		}
		if (globals::features::physicalSky.loaded) {
			defines.emplace_back("PHYSICAL_SKY", "");
		}
		lightScatteringCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogLightScatteringCS.hlsl", defines, "cs_5_0"));
	}
	return lightScatteringCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetFarLightScatteringCS()
{
	if (!farLightScatteringCS) {
		std::vector<std::pair<const char*, const char*>> defines;
		defines.emplace_back("VOLUMETRIC_FOG_FAR_GRID", "");
		if (globals::features::lightLimitFix.loaded) {
			defines.emplace_back("LIGHT_LIMIT_FIX", "");
		}
		if (globals::features::terrainShadows.loaded) {
			defines.emplace_back("TERRAIN_SHADOWS", "");
		}
		if (globals::features::cloudShadows.loaded) {
			defines.emplace_back("CLOUD_SHADOWS", "");
		}
		if (globals::features::physicalSky.loaded) {
			defines.emplace_back("PHYSICAL_SKY", "");
		}
		farLightScatteringCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogLightScatteringCS.hlsl", defines, "cs_5_0"));
	}
	return farLightScatteringCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetFarMaterialSetupCS()
{
	if (!farMaterialSetupCS)
		farMaterialSetupCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogMaterialCS.hlsl", ValleyMistDefines({ { "VOLUMETRIC_FOG_FAR_GRID", "" } }), "cs_5_0"));
	return farMaterialSetupCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetFarConservativeDepthCS(bool a_groupReduce)
{
	if (a_groupReduce) {
		if (!farConservativeDepthGroupCS)
			farConservativeDepthGroupCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogConservativeDepthCS.hlsl", { { "VOLUMETRIC_FOG_FAR_GRID", "" }, { "GROUP_REDUCE", "" } }, "cs_5_0"));
		return farConservativeDepthGroupCS;
	}
	if (!farConservativeDepthCS)
		farConservativeDepthCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogConservativeDepthCS.hlsl", { { "VOLUMETRIC_FOG_FAR_GRID", "" } }, "cs_5_0"));
	return farConservativeDepthCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetIntegrationCS()
{
	if (!integrationCS)
		integrationCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogIntegrationCS.hlsl", {}, "cs_5_0"));
	return integrationCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetFarIntegrationCS()
{
	if (!farIntegrationCS)
		farIntegrationCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\VolumetricFogIntegrationCS.hlsl", { { "VOLUMETRIC_FOG_FAR_GRID", "" } }, "cs_5_0"));
	return farIntegrationCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetFogIBLColorCS()
{
	if (!fogIBLColorCS)
		fogIBLColorCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\FogIBLColorCS.hlsl", {}, "cs_5_0"));
	return fogIBLColorCS;
}

ID3D11ComputeShader* ExponentialHeightFog::GetMapGradeCS()
{
	if (!mapGradeCS)
		mapGradeCS = static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\ExponentialHeightFog\\MapWeatherGradeCS.hlsl", {}, "cs_5_0"));
	return mapGradeCS;
}

void ExponentialHeightFog::GradeMapWeather(RE::RENDER_TARGET a_target)
{
	auto* state = globals::state;
	if (!loaded || !settings.enabled || !mapFog.enabled || !state || !state->isMapMenuOpen || state->IsFlatWorldMapOpen() || !mapGradeCB || lastMapGradeFrame == state->frameCount)
		return;

	auto map = mapFog;
	ClampMapFogSettings(map);
	const auto* sky = globals::game::sky;
	const float weather = MapWeatherFogginess(sky) * map.weatherInfluence;
	const float saturation = std::max(1.0f - map.weatherDesaturation * weather, 0.0f);
	const float tintAmount = std::clamp(map.weatherTint * weather, 0.0f, 1.0f);
	const float brightness = std::max(1.0f - map.weatherDarkening * weather, 0.0f);
	if (saturation > 0.999f && tintAmount < 0.001f && brightness > 0.999f)
		return;

	auto& target = globals::game::renderer->GetRuntimeData().renderTargets[a_target];
	if (!target.texture || !target.UAV)
		return;
	auto* shader = GetMapGradeCS();
	if (!shader)
		return;

	D3D11_TEXTURE2D_DESC desc{};
	REX::W32::AsReal(target.texture)->GetDesc(&desc);
	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	REX::W32::AsReal(target.UAV)->GetDesc(&uavDesc);
	if (desc.SampleDesc.Count != 1 || desc.ArraySize != 1 || uavDesc.ViewDimension != D3D11_UAV_DIMENSION_TEXTURE2D || uavDesc.Texture2D.MipSlice != 0)
		return;

	D3D11_TEXTURE2D_DESC copyDesc{};
	if (mapGradeCopy)
		mapGradeCopy->resource->GetDesc(&copyDesc);
	if (!mapGradeCopy || copyDesc.Width != desc.Width || copyDesc.Height != desc.Height || copyDesc.Format != desc.Format || copyDesc.MipLevels != desc.MipLevels) {
		copyDesc = desc;
		copyDesc.Usage = D3D11_USAGE_DEFAULT;
		copyDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		copyDesc.CPUAccessFlags = 0;
		copyDesc.MiscFlags = 0;
		mapGradeCopy = std::make_unique<Texture2D>(copyDesc, "ExponentialHeightFog::MapGradeSceneCopy");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = uavDesc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		mapGradeCopy->CreateSRV(srvDesc);
	}
	lastMapGradeFrame = state->frameCount;

	float4 tint = MapFogColor(sky);
	globals::features::linearLighting.SRGBToWorking(&tint.x);
	tint.w = tintAmount;
	mapGradeCB->Update(MapGradeCB{ tint, { saturation, brightness, static_cast<float>(desc.Width), static_cast<float>(desc.Height) } });

	auto* context = globals::d3d::context;
	state->BeginPerfEvent("ExponentialHeightFog::MapWeatherGrade");
	context->CopyResource(mapGradeCopy->resource.get(), REX::W32::AsReal(target.texture));

	ID3D11ShaderResourceView* srv = mapGradeCopy->srv.get();
	ID3D11UnorderedAccessView* uav = REX::W32::AsReal(target.UAV);
	ID3D11Buffer* cb = mapGradeCB->CB();
	context->CSSetShaderResources(0, 1, &srv);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetShader(shader, nullptr, 0);
	context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);

	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	ID3D11Buffer* nullCB = nullptr;
	context->CSSetShaderResources(0, 1, &nullSRV);
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	context->CSSetConstantBuffers(0, 1, &nullCB);
	context->CSSetShader(nullptr, nullptr, 0);
	state->EndPerfEvent();
}

void ExponentialHeightFog::UpdateFogIBLColor()
{
	auto* shader = GetFogIBLColorCS();
	if (!shader)
		return;

	auto context = globals::d3d::context;
	if (!fogIBLColor) {
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = 1;
		desc.Height = 1;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		desc.SampleDesc.Count = 1;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS;
		fogIBLColor = std::make_unique<Texture2D>(desc, "ExponentialHeightFog::FogIBLColor");
		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;
		fogIBLColor->CreateSRV(srvDesc);
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = desc.Format;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
		fogIBLColor->CreateUAV(uavDesc);
	}

	ID3D11ShaderResourceView* nullView = nullptr;
	context->PSSetShaderResources(21, 1, &nullView);

	ID3D11ShaderResourceView* iblViews[2]{};
	context->PSGetShaderResources(76, 2, iblViews);
	context->CSSetShaderResources(76, 2, iblViews);
	for (auto* view : iblViews) {
		if (view)
			view->Release();
	}

	ID3D11Buffer* sharedBuffers[2]{ globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	context->CSSetConstantBuffers(5, 2, sharedBuffers);
	ID3D11Buffer* frameBuffers[1]{ *globals::game::perFrame.get() };
	context->CSSetConstantBuffers(12, 1, frameBuffers);

	ID3D11UnorderedAccessView* uav = fogIBLColor->uav.get();
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetShader(shader, nullptr, 0);
	context->Dispatch(1, 1, 1);

	ID3D11UnorderedAccessView* nullUAV = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	ID3D11ShaderResourceView* nullViews[2]{};
	context->CSSetShaderResources(76, 2, nullViews);
	context->CSSetShader(nullptr, nullptr, 0);

	ID3D11ShaderResourceView* view = fogIBLColor->srv.get();
	context->PSSetShaderResources(21, 1, &view);
}

void ExponentialHeightFog::Prepass()
{
	UpdateValleyMist();
	if (mapGradeCopy && !globals::state->isMapMenuOpen)
		mapGradeCopy.reset();
	if (settings.enabled && !FollowsVanillaFog() && settings.originalFogColorAmount > 0.0f && globals::features::ibl.loaded && !globals::state->isMapMenuOpen)
		UpdateFogIBLColor();

	const auto& quality = globals::features::viewAtmosphere.settings;
	if (globals::features::viewAtmosphere.IsPrepared()) {
		if (vBufferA || vBufferAFar)
			ReleaseVolumetricResources();
		return;
	}
	if (!settings.enabled || !settings.volumetricFogEnabled || settings.volumetricFogExtinctionScale <= 0.0f) {
		ReleaseVolumetricResources();
		return;
	}

	if (globals::state->isMapMenuOpen)
		return;

	// The shared volume usually takes over, so don't hold up the frame for seconds to compile this one's shaders.
	if (globals::features::viewAtmosphere.IsCompiling() && !lightScatteringCS) {
		ReleaseVolumetricResources();
		return;
	}

	const auto cameraData = Util::GetCameraData();
	const float volumeStart = FollowsVanillaFog() ? 0.0f : std::max(settings.volumetricFogStartDistance, 0.0f);
	if (quality.localRange <= std::max(cameraData.y, volumeStart) + 10.0f) {
		ReleaseVolumetricResources();
		return;
	}
	const Settings frameSettings = GetCommonBufferData();
	const float fogDensity = frameSettings.useVanillaFogSettings ? frameSettings.vanillaFogDensity * frameSettings.vanillaFogStrength : frameSettings.fogDensity;
	if (fogDensity <= 0.0f && frameSettings.fogDensity2 <= 0.0f && frameSettings.valleyMistDensity <= 0.0f) {
		hasLightScatteringHistory = false;
		hasConservativeDepthHistory = false;
		hasLightScatteringFarHistory = false;
		hasConservativeDepthFarHistory = false;
		lastPrepassFrame = UINT32_MAX;
		ID3D11ShaderResourceView* nullViews[1] = { nullptr };
		globals::d3d::context->PSSetShaderResources(19, 1, nullViews);
		globals::d3d::context->PSSetShaderResources(22, 1, nullViews);
		return;
	}

	const double nearPlane = std::max(static_cast<double>(cameraData.y), static_cast<double>(volumeStart));
	const double totalFarPlane = std::max(nearPlane + 1.0, static_cast<double>(quality.localRange));
	const double nearEndDepth = std::min(
		std::max(static_cast<double>(std::max(quality.nearRange, 0.0f)), nearPlane + 1.0),
		totalFarPlane);
	const bool farGridEnabled = nearEndDepth + 1.0 < totalFarPlane;

	// From 8-pixel cells up, one thread group per cell reduces the cell's depth footprint in parallel.
	const bool nearGroupReduce = std::clamp(quality.nearPixelSize, 4u, 64u) >= 8;
	const bool farGroupReduce = std::clamp(quality.middlePixelSize, 4u, 64u) >= 8;
	auto* conservativeDepthShader = GetConservativeDepthCS(nearGroupReduce);
	auto* materialSetupShader = GetMaterialSetupCS();
	auto* lightScatteringShader = GetLightScatteringCS();
	auto* integrationShader = GetIntegrationCS();
	if (!conservativeDepthShader || !materialSetupShader || !lightScatteringShader || !integrationShader) {
		ReleaseVolumetricResources();
		return;
	}
	if (farGridEnabled && (!GetFarConservativeDepthCS(farGroupReduce) || !GetFarMaterialSetupCS() || !GetFarLightScatteringCS() || !GetFarIntegrationCS())) {
		ReleaseVolumetricResources();
		return;
	}
	EnsureVolumetricResources();
	if (lastPrepassFrame == UINT32_MAX || !CanReuseFogHistory(frameSettings, previousFogSettings)) {
		hasLightScatteringHistory = false;
		hasLightScatteringFarHistory = false;
	}
	previousFogSettings = frameSettings;

	ID3D11ShaderResourceView* directionalShadowLightData = globals::deferred && globals::deferred->directionalShadowLights ? globals::deferred->directionalShadowLights->srv.get() : nullptr;
	auto* directionalShadowMap = globals::deferred ? globals::deferred->GetDirectionalShadowMap() : nullptr;
	auto& lightLimitFix = globals::features::lightLimitFix;
	const bool hasLocalLightData =
		lightLimitFix.loaded &&
		lightLimitFix.lights &&
		lightLimitFix.lightIndexList &&
		lightLimitFix.lightGrid;
	const bool hasLocalShadowData = hasLocalLightData && lightLimitFix.IsLocalShadowCacheActive() && lightLimitFix.localShadowBuffer;
	auto [engineLocalShadowMap, localShadowBuffer] = globals::features::viewAtmosphere.PrepareLocalShadows(hasLocalLightData);
	auto* depthSrv = Util::GetCurrentSceneDepthSRV(true);
	auto& ibl = globals::features::ibl;
	auto& physicalSky = globals::features::physicalSky;
	auto& skylighting = globals::features::skylighting;
	const bool hasIBL = ibl.loaded &&
	                    ibl.settings.EnableIBL != 0 &&
	                    !ibl.IsDisabledForCurrentScene() &&
	                    ibl.envIBLTexture &&
	                    ibl.skyIBLTexture;
	const bool hasPhysicalSky = physicalSky.loaded && physicalSky.texTrLut;
	const bool hasSkylighting = skylighting.loaded && skylighting.texProbeArray;

	const bool temporalReprojection = Util::GetTemporal();
	const bool temporalHistoryValid =
		temporalReprojection &&
		hasLightScatteringHistory &&
		lastPrepassFrame != UINT32_MAX &&
		globals::state->frameCount == lastPrepassFrame + 1u;
	const bool temporalHistoryValidFar =
		temporalReprojection &&
		hasLightScatteringFarHistory &&
		lastPrepassFrame != UINT32_MAX &&
		globals::state->frameCount == lastPrepassFrame + 1u;

	auto computeGridZParams = [](double a_nearPlane, double a_farPlane, uint32_t a_gridZ, float a_distributionScale) {
		constexpr double kNearOffset = 0.095 * 100.0;
		// The offset must stay inside the slab: a fog start at or past Near Grid End leaves a 1-unit near slab.
		const double nearWithOffset = a_nearPlane + std::min(kNearOffset, 0.5 * (a_farPlane - a_nearPlane));
		const double depthDistributionScale = std::max(static_cast<double>(a_distributionScale), static_cast<double>(a_gridZ) / 120.0);
		const double farExp = std::exp2(std::min(static_cast<double>(a_gridZ) / depthDistributionScale, 120.0));
		const double gridZOffset = (a_farPlane - nearWithOffset * farExp) / (a_farPlane - nearWithOffset);
		const double gridZScale = (1.0 - gridZOffset) / nearWithOffset;
		return DirectX::XMFLOAT4{
			static_cast<float>(gridZScale),
			static_cast<float>(gridZOffset),
			static_cast<float>(depthDistributionScale),
			0.0f
		};
	};

	const float nearFadeInDistanceInv = !FollowsVanillaFog() && settings.volumetricFogNearFadeInDistance > 0.0f ? 1.0f / settings.volumetricFogNearFadeInDistance : 100000000.0f;

	VolumetricFogCB cb{};
	cb.gridSizeAndFlags = {
		currentGridSize.x,
		currentGridSize.y,
		currentGridSize.z,
		(directionalShadowMap && directionalShadowLightData ? 1u : 0u) |
			(depthSrv ? 2u : 0u) |
			(hasIBL ? 4u : 0u) |
			(hasSkylighting ? 8u : 0u) |
			(depthSrv && temporalHistoryValid && hasConservativeDepthHistory ? 16u : 0u) |
			(hasLocalLightData ? 32u : 0u) |
			(hasLocalShadowData ? 64u : 0u) |
			(engineLocalShadowMap ? 128u : 0u)
	};
	cb.invGridSizeAndNearFade = {
		1.0f / static_cast<float>(currentGridSize.x),
		1.0f / static_cast<float>(currentGridSize.y),
		1.0f / static_cast<float>(currentGridSize.z),
		nearFadeInDistanceInv
	};
	cb.gridZParams = computeGridZParams(nearPlane, nearEndDepth, currentGridSize.z, quality.depthDistribution);

	cb.farGridSizeAndFlags = {
		currentFarGridSize.x,
		currentFarGridSize.y,
		currentFarGridSize.z,
		(directionalShadowMap && directionalShadowLightData ? 1u : 0u) |
			(depthSrv ? 2u : 0u) |
			(hasIBL ? 4u : 0u) |
			(hasSkylighting ? 8u : 0u) |
			(depthSrv && temporalHistoryValidFar && hasConservativeDepthFarHistory ? 16u : 0u)
	};
	cb.farInvGridSizeAndNearFade = {
		1.0f / static_cast<float>(currentFarGridSize.x),
		1.0f / static_cast<float>(currentFarGridSize.y),
		1.0f / static_cast<float>(currentFarGridSize.z),
		nearFadeInDistanceInv
	};
	cb.farGridZParams = computeGridZParams(nearEndDepth, totalFarPlane, currentFarGridSize.z, quality.depthDistribution);
	cb.farRange = { static_cast<float>(nearEndDepth), static_cast<float>(totalFarPlane), 0.0f, 0.0f };

	cb.clipToWorld = globals::game::frameBufferCached.GetCameraViewProjUnjittered().Invert();

	for (uint32_t i = 0; i < std::size(cb.frameJitterOffsets); i++) {
		const uint32_t temporalFrame = (globals::state->frameCount - i) & 1023u;
		cb.frameJitterOffsets[i] = {
			temporalReprojection ? Halton(temporalFrame, 2) : 0.5f,
			temporalReprojection ? Halton(temporalFrame, 3) : 0.5f,
			temporalReprojection ? Halton(temporalFrame, 5) : 0.5f,
			0.0f
		};
	}
	cb.historyParameters = {
		temporalHistoryValid ? std::clamp(quality.historyWeight, 0.0f, 0.99f) : 0.0f,
		static_cast<float>(std::clamp(quality.historyMissSamples, 1u, 16u)),
		temporalHistoryValidFar ? std::clamp(quality.historyWeight, 0.0f, 0.99f) : 0.0f,
		0.0f
	};
	cb.jitterParameters = {
		temporalReprojection ? std::max(quality.sampleJitter, 0.0f) : 0.0f,
		static_cast<float>(globals::state->frameCount % 8u),
		0.0f,
		0.0f
	};
	volumetricFogCB->Update(cb);

	auto context = globals::d3d::context;
	ID3D11Buffer* cbuffers[1]{ volumetricFogCB->CB() };
	context->CSSetConstantBuffers(0, 1, cbuffers);
	context->CSSetConstantBuffers(1, 1, &localShadowBuffer);

	ID3D11Buffer* sharedBuffers[2]{ globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	context->CSSetConstantBuffers(5, 2, sharedBuffers);

	ID3D11Buffer* frameBuffers[1]{ *globals::game::perFrame.get() };
	context->CSSetConstantBuffers(12, 1, frameBuffers);

	ID3D11SamplerState* samplers[2]{ linearSampler.get(), shadowSampler.get() };
	context->CSSetSamplers(0, 2, samplers);

	context->CSSetShaderResources(17, 1, &depthSrv);
	ID3D11ShaderResourceView* skylightingSrv = hasSkylighting ? skylighting.texProbeArray->srv.get() : nullptr;
	ID3D11ShaderResourceView* iblSrvs[2]{
		hasIBL ? ibl.envIBLTexture->srv.get() : nullptr,
		hasIBL ? ibl.skyIBLTexture->srv.get() : nullptr
	};
	context->CSSetShaderResources(50, 1, &skylightingSrv);
	ID3D11ShaderResourceView* physicalSkySrvs[4]{
		hasPhysicalSky ? physicalSky.texTrLut->srv.get() : nullptr,
		physicalSky.loaded && physicalSky.texSvLut ? physicalSky.texSvLut->srv.get() : nullptr,
		physicalSky.loaded && physicalSky.texApLut ? physicalSky.texApLut->srv.get() : nullptr,
		physicalSky.loaded && physicalSky.texApShadow ? physicalSky.texApShadow->srv.get() : nullptr
	};
	ID3D11ShaderResourceView* physicalSkyShadowVolumeSrv = physicalSky.loaded && physicalSky.texShadowVolume ? physicalSky.texShadowVolume->srv.get() : nullptr;
	context->CSSetShaderResources(61, 4, physicalSkySrvs);
	context->CSSetShaderResources(76, 2, iblSrvs);
	context->CSSetShaderResources(112, 1, &physicalSkyShadowVolumeSrv);
	ID3D11ShaderResourceView* physicalSkyShadowMeanSrv = physicalSky.loaded && physicalSky.texCloudShadowMean ? physicalSky.texCloudShadowMean->srv.get() : nullptr;
	context->CSSetShaderResources(69, 1, &physicalSkyShadowMeanSrv);
	ID3D11ShaderResourceView* localShadowSrvs[2]{
		hasLocalShadowData ? lightLimitFix.localShadowBuffer->srv.get() : nullptr,
		hasLocalShadowData ? lightLimitFix.localShadowCache->srv.get() : nullptr
	};
	context->CSSetShaderResources(5, 1, &engineLocalShadowMap);
	context->CSSetShaderResources(102, 2, localShadowSrvs);
	ID3D11ShaderResourceView* valleyMistSrv = frameSettings.valleyMistDensity > 0.0f ? globals::terrainHeightMap->GetSRV() : nullptr;
	context->CSSetShaderResources(74, 1, &valleyMistSrv);

	struct VolumetricPassDesc
	{
		DirectX::XMUINT4 gridSize;
		Texture3D* vBuffer;
		Texture2D* conservativeDepth;
		Texture2D* conservativeDepthHistory;  // may be null
		Texture3D* scattering;
		Texture3D* scatteringHistory;  // may be null
		Texture3D* integrated;
		ID3D11ComputeShader* materialSetupCS;
		ID3D11ComputeShader* conservativeDepthCS;
		bool groupReduce;
		ID3D11ComputeShader* lightScatteringCS;
		ID3D11ComputeShader* integrationCS;
		bool hasPrevConservativeDepth;
		const char* name;
	};

	auto runVolumetricPass = [&](const VolumetricPassDesc& p) {
		const uint32_t groupX = (p.gridSize.x + 7) / 8;
		const uint32_t groupY = (p.gridSize.y + 7) / 8;
		const uint32_t groupZ = (p.gridSize.z + 3) / 4;

		if (depthSrv) {
			ID3D11UnorderedAccessView* uavs[1]{ p.conservativeDepth->uav.get() };
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
			context->CSSetShader(p.conservativeDepthCS, nullptr, 0);
			globals::profiler->BeginPass(p.name);
			if (p.groupReduce)
				context->Dispatch(p.gridSize.x, p.gridSize.y, 1);
			else
				context->Dispatch(groupX, groupY, 1);
			globals::profiler->EndPass();
			uavs[0] = nullptr;
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		}

		{
			ID3D11UnorderedAccessView* uavs[1]{ p.vBuffer->uav.get() };
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
			context->CSSetShader(p.materialSetupCS, nullptr, 0);
			globals::profiler->BeginPass(p.name);
			context->Dispatch(groupX, groupY, groupZ);
			globals::profiler->EndPass();
			uavs[0] = nullptr;
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		}

		{
			ID3D11ShaderResourceView* srvs[5]{
				p.vBuffer->srv.get(),
				directionalShadowMap,
				p.scatteringHistory ? p.scatteringHistory->srv.get() : nullptr,
				p.conservativeDepth->srv.get(),
				p.hasPrevConservativeDepth && p.conservativeDepthHistory ? p.conservativeDepthHistory->srv.get() : nullptr
			};
			ID3D11ShaderResourceView* localLightSrvs[3]{
				hasLocalLightData ? lightLimitFix.lights->srv.get() : nullptr,
				hasLocalLightData ? lightLimitFix.lightIndexList->srv.get() : nullptr,
				hasLocalLightData ? lightLimitFix.lightGrid->srv.get() : nullptr
			};
			ID3D11UnorderedAccessView* uavs[1]{ p.scattering->uav.get() };
			context->CSSetShaderResources(0, 5, srvs);
			context->CSSetShaderResources(35, 3, localLightSrvs);
			context->CSSetShaderResources(98, 1, &directionalShadowLightData);
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
			context->CSSetShader(p.lightScatteringCS, nullptr, 0);
			globals::profiler->BeginPass(p.name);
			context->Dispatch(groupX, groupY, groupZ);
			globals::profiler->EndPass();
			uavs[0] = nullptr;
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
		}

		{
			ID3D11ShaderResourceView* srvs[1]{ p.scattering->srv.get() };
			ID3D11UnorderedAccessView* uavs[1]{ p.integrated->uav.get() };
			context->CSSetShaderResources(0, 1, srvs);
			context->CSSetUnorderedAccessViews(0, 1, uavs, nullptr);
			context->CSSetShader(p.integrationCS, nullptr, 0);
			globals::profiler->BeginPass(p.name);
			context->Dispatch(groupX, groupY, 1);
			globals::profiler->EndPass();
		}
	};

	runVolumetricPass({ currentGridSize,
		vBufferA.get(),
		conservativeDepth.get(),
		temporalHistoryValid && hasConservativeDepthHistory ? conservativeDepthHistory.get() : nullptr,
		lightScattering.get(),
		temporalHistoryValid ? lightScatteringHistory.get() : nullptr,
		integratedLightScattering.get(),
		materialSetupShader,
		conservativeDepthShader,
		nearGroupReduce,
		lightScatteringShader,
		integrationShader,
		temporalHistoryValid && hasConservativeDepthHistory,
		"ExponentialHeightFog::NearVolume" });

	if (farGridEnabled) {
		runVolumetricPass({ currentFarGridSize,
			vBufferAFar.get(),
			conservativeDepthFar.get(),
			temporalHistoryValidFar && hasConservativeDepthFarHistory ? conservativeDepthFarHistory.get() : nullptr,
			lightScatteringFar.get(),
			temporalHistoryValidFar ? lightScatteringFarHistory.get() : nullptr,
			integratedLightScatteringFar.get(),
			GetFarMaterialSetupCS(),
			GetFarConservativeDepthCS(farGroupReduce),
			farGroupReduce,
			GetFarLightScatteringCS(),
			GetFarIntegrationCS(),
			temporalHistoryValidFar && hasConservativeDepthFarHistory,
			"ExponentialHeightFog::FarVolume" });
	} else {
		const float clearValue[4]{ 0.0f, 0.0f, 0.0f, 1.0f };
		context->ClearUnorderedAccessViewFloat(integratedLightScatteringFar->uav.get(), clearValue);
		hasLightScatteringFarHistory = false;
		hasConservativeDepthFarHistory = false;
	}

	ID3D11ShaderResourceView* nullSrvs[5]{ nullptr, nullptr, nullptr, nullptr, nullptr };
	ID3D11ShaderResourceView* nullDepthSrv[1]{ nullptr };
	ID3D11UnorderedAccessView* nullUav[1]{ nullptr };
	ID3D11SamplerState* nullSamplers[2]{ nullptr, nullptr };
	ID3D11Buffer* nullCb[1]{ nullptr };
	context->CSSetShaderResources(0, 5, nullSrvs);
	context->CSSetShaderResources(5, 1, nullSrvs);
	context->CSSetShaderResources(17, 1, nullDepthSrv);
	context->CSSetShaderResources(35, 3, nullSrvs);
	context->CSSetShaderResources(50, 1, nullDepthSrv);
	context->CSSetShaderResources(76, 2, nullSrvs);
	context->CSSetShaderResources(98, 1, nullSrvs);
	context->CSSetShaderResources(102, 2, nullSrvs);
	context->CSSetShaderResources(112, 1, nullSrvs);
	context->CSSetShaderResources(69, 1, nullSrvs);
	context->CSSetShaderResources(74, 1, nullSrvs);
	context->CSSetUnorderedAccessViews(0, 1, nullUav, nullptr);
	context->CSSetSamplers(0, 2, nullSamplers);
	context->CSSetConstantBuffers(0, 1, nullCb);
	context->CSSetConstantBuffers(1, 1, nullCb);
	context->CSSetShader(nullptr, nullptr, 0);

	if (temporalReprojection) {
		std::swap(lightScattering, lightScatteringHistory);
		hasLightScatteringHistory = true;
		if (depthSrv) {
			std::swap(conservativeDepth, conservativeDepthHistory);
			hasConservativeDepthHistory = true;
		} else {
			hasConservativeDepthHistory = false;
		}
		if (farGridEnabled) {
			std::swap(lightScatteringFar, lightScatteringFarHistory);
			hasLightScatteringFarHistory = true;
			if (depthSrv) {
				std::swap(conservativeDepthFar, conservativeDepthFarHistory);
				hasConservativeDepthFarHistory = true;
			} else {
				hasConservativeDepthFarHistory = false;
			}
		} else {
			hasLightScatteringFarHistory = false;
			hasConservativeDepthFarHistory = false;
		}
	} else {
		hasLightScatteringHistory = false;
		hasConservativeDepthHistory = false;
		hasLightScatteringFarHistory = false;
		hasConservativeDepthFarHistory = false;
	}

	lastPrepassFrame = globals::state->frameCount;
	BindIntegratedLightScattering();
}
#undef I18N_KEY_PREFIX
