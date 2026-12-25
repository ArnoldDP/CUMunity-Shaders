#include "Features/Skin.h"
#include "Features/WetnessEffects.h"
#include "Globals.h"
#include "RE/B/bhkPickData.h"
#include "State.h"
#include "Utils/Game.h"
#include <cmath>

namespace
{
	constexpr uint32_t kMaxSkyPicksPerFrame = 4;
	constexpr float kSkyPickInterval = 0.75f;
	constexpr float kSkyPickHeight = 3000.0f;
	constexpr float kRainThreshold = 0.01f;

	bool IsUnderOpenSky(RE::Actor* a_actor)
	{
		auto* tes = RE::TES::GetSingleton();
		if (!tes)
			return true;
		const float scale = RE::bhkWorld::GetWorldScale();
		RE::NiPoint3 from = a_actor->GetPosition();
		from.z += a_actor->GetHeight() + 24.0f;
		RE::bhkPickData pick{};
		pick.rayInput.from = RE::hkVector4(from.x * scale, from.y * scale, from.z * scale, 0.0f);
		pick.rayInput.to = RE::hkVector4(from.x * scale, from.y * scale, (from.z + kSkyPickHeight) * scale, 0.0f);
		pick.rayInput.filterInfo.SetCollisionLayer(RE::COL_LAYER::kLOS);
		tes->Pick(pick);
		if (!pick.rayOutput.HasHit() || !pick.rayOutput.rootCollidable)
			return !pick.rayOutput.HasHit();
		const auto layer = pick.rayOutput.rootCollidable->GetCollisionLayer();
		return layer == RE::COL_LAYER::kCharController || layer == RE::COL_LAYER::kBiped || layer == RE::COL_LAYER::kBipedNoCC || layer == RE::COL_LAYER::kDeadBip;
	}
}

// By PO3
// https://github.com/powerof3/Splashes-of-Skyrim/blob/master/src/Manager.cpp
float Skin::GetWaterHeight(const RE::TESObjectREFR* a_ref, const RE::NiPoint3& a_pos)
{
	float waterHeight = -RE::NI_INFINITY;

	if (const auto waterManager = RE::TESWaterSystem::GetSingleton()) {
		waterHeight = a_ref->GetWaterHeight();

		if (waterHeight != -RE::NI_INFINITY) {
			return waterHeight;
		}

		const auto get_nearest_water_object_height = [&]() {
			for (const auto& waterObject : waterManager->waterObjects) {
				if (waterObject) {
					for (const auto& bound : waterObject->multiBounds) {
						if (bound) {
							if (auto size{ bound->size }; size.z <= 10.0f) {  //avoid sloped water
								auto center{ bound->center };
								const auto boundMin = center - size;
								const auto boundMax = center + size;
								if (!(a_pos.x < boundMin.x || a_pos.x > boundMax.x || a_pos.y < boundMin.y || a_pos.y > boundMax.y)) {
									return center.z;
								}
							}
						}
					}
				}
			}

			return -RE::NI_INFINITY;
		};

		waterHeight = get_nearest_water_object_height();
	}

	return waterHeight;
}

void Skin::UpdateGearWetness(RE::Actor* a_actor, ActorWetnessCacheEntry& a_entry, bool a_inWater, float a_depth, float a_positionZ)
{
	const uint32_t frame = globals::state->frameCount;
	if (gearWeather.frame != frame) {
		gearWeather.frame = frame;
		gearWeather.picks = 0;
		gearWeather.clock += std::max(*globals::game::deltaTime, 0.0f);
		gearWeather.rain = 0.0f;
		gearWeather.wetness = 0.0f;
		if (auto& wetnessEffects = globals::features::wetnessEffects; wetnessEffects.loaded && !Util::IsInterior()) {
			const auto weather = wetnessEffects.GetCommonBufferData();
			gearWeather.rain = std::clamp(weather.Raining, 0.0f, 1.0f);
			gearWeather.wetness = std::clamp(weather.Wetness, 0.0f, 1.0f);
		}
	}

	const bool fresh = a_entry.clock == 0.0;
	const float elapsed = fresh ? 0.0f : static_cast<float>(std::clamp(gearWeather.clock - a_entry.clock, 0.0, 600.0));
	a_entry.clock = gearWeather.clock;

	const bool raining = gearWeather.rain > kRainThreshold;
	if (!raining) {
		a_entry.skyKnown = false;
		a_entry.skyTimer = 0.0f;
	} else {
		a_entry.skyTimer -= elapsed;
		if (a_entry.skyTimer <= 0.0f && gearWeather.picks < kMaxSkyPicksPerFrame) {
			gearWeather.picks++;
			const bool first = !a_entry.skyKnown;
			a_entry.openSky = IsUnderOpenSky(a_actor);
			a_entry.skyKnown = true;
			a_entry.skyTimer = kSkyPickInterval;
			if (first && a_entry.openSky)
				a_entry.soak = std::max(a_entry.soak, gearWeather.wetness);
		}
	}

	const float dry = elapsed / std::max(settings.GearDryTime, 1.0f);
	if (raining && a_entry.skyKnown && a_entry.openSky)
		a_entry.soak = std::min(1.0f, a_entry.soak + elapsed * std::lerp(0.4f, 1.0f, gearWeather.rain) / std::max(settings.GearSoakTime, 1.0f));
	else
		a_entry.soak = std::max(0.0f, a_entry.soak - dry);

	if (a_inWater) {
		a_entry.gearWater = 2.0f;
		a_entry.gearDepth = std::max(a_entry.gearDepth, a_depth);
	} else {
		a_entry.gearWater = std::max(0.0f, a_entry.gearWater - 2.0f * dry);
		if (a_entry.gearWater == 0.0f)
			a_entry.gearDepth = 0.0f;
	}

	const float waterLine = a_entry.gearWater > 0.0f ? a_positionZ + a_entry.gearDepth : 0.0f;
	a_entry.gearOutput = float4(a_entry.output.x, a_entry.gearWater, waterLine, std::max(a_entry.output.w, a_entry.soak));
}

float4 Skin::GetWetness(RE::BSGeometry* a_geometry, bool a_gear)
{
	float4 wetness = float4(0.0f, 0.0f, 0.0f, 0.0f);
	auto userData = a_geometry->GetUserData();
	if (userData && userData->IsActor()) {
		auto actor = static_cast<RE::Character*>(userData);
		const uint32_t actorFormID = userData->formID;
		const uint currentFrame = globals::state->frameCount;

		// Drop actors not seen since the last frame; clearing everything would reset the wetness fade of actors still in view.
		if (actorWetnessMap.size() > 1024) {
			std::erase_if(actorWetnessMap, [currentFrame](const auto& entry) {
				return currentFrame - entry.second.frameCount > 1;
			});
		}

		auto [it, inserted] = actorWetnessMap.try_emplace(actorFormID);
		auto& cached = it->second;
		if (!inserted && cached.frameCount == currentFrame) {
			return a_gear ? cached.gearOutput : cached.output;
		}
		cached.frameCount = currentFrame;

		const float positionZ = actor->GetPositionZ();
		wetness.z = positionZ;
		const float stamina = actor->AsActorValueOwner()->GetActorValue(RE::ActorValue::kStamina);
		const float permanentStamina = actor->AsActorValueOwner()->GetPermanentActorValue(RE::ActorValue::kStamina);
		const float temporaryStamina = actor->GetActorValueModifier(RE::ACTOR_VALUE_MODIFIER::kTemporary, RE::ActorValue::kStamina);
		const float maxStamina = std::max(permanentStamina + temporaryStamina, 1.0f);
		const float staminaPercentage = actor->IsDead() ? 1.0f : (stamina / maxStamina);
		// The two sliders are independent, so order them before building the ramp.
		const float sweatStart = std::max(settings.StartSweat, settings.FullSweat);
		const float sweatFull = std::min(settings.StartSweat, settings.FullSweat);
		const float sweatRange = sweatStart - sweatFull;
		wetness.x = (sweatRange < 1e-5f)              ? 0.0f :
		            (staminaPercentage >= sweatStart) ? 0.0f :
		            (staminaPercentage <= sweatFull)  ? 1.0f :
		                                                (sweatStart - staminaPercentage) / sweatRange;
		if (actor->IsInWater()) {
			wetness.y = 2.0f;
			const float waterHeight = GetWaterHeight(userData, actor->GetPosition());
			wetness.w = std::max(0.0f, waterHeight - positionZ);
		} else {
			wetness.y = 0.0f;
			wetness.w = 0.0f;
		}
		const bool inWater = wetness.y > 0.0f;
		const float waterDepth = wetness.w;

		ExternalWetness external;
		{
			std::scoped_lock lock(externalWetnessLock);
			if (auto ext = externalWetnessMap.find(actorFormID); ext != externalWetnessMap.end())
				external = ext->second;
		}
		const float externalWet = external.wet * 2.0f;

		if (inserted) {
			cached.wetness = wetness;
			cached.externalSweat = external.sweat;
			cached.externalWet = externalWet;
		} else {
			const float fadeTime = std::max(settings.WetFadeTime, 0.001f);
			if (cached.wetness.x < wetness.x) {
				cached.wetness.x = wetness.x;
			} else if (cached.wetness.x > wetness.x) {
				cached.wetness.x -= *globals::game::deltaTime / fadeTime;
				cached.wetness.x = std::max(cached.wetness.x, wetness.x);
			}
			wetness.x = cached.wetness.x;

			if (cached.wetness.y < wetness.y) {
				cached.wetness.y = wetness.y;
				if (cached.wetness.w < wetness.w) {
					cached.wetness.w = wetness.w;
				} else {
					wetness.w = cached.wetness.w;
				}
			} else if (cached.wetness.y > wetness.y) {
				cached.wetness.y -= *globals::game::deltaTime / fadeTime;
				cached.wetness.y = std::max(cached.wetness.y, wetness.y);
				wetness.y = cached.wetness.y;
				if (wetness.y == 0.0f) {
					wetness.w = 0.0f;
					cached.wetness.w = 0.0f;
				} else if (cached.wetness.w < wetness.w) {
					cached.wetness.w = wetness.w;
				} else {
					wetness.w = cached.wetness.w;
				}
			} else if (cached.wetness.w < wetness.w) {
				cached.wetness.w = wetness.w;
			} else {
				wetness.w = cached.wetness.w;
			}
			cached.wetness = wetness;

			const float fadeStep = std::max(*globals::game::deltaTime, 0.0f) / fadeTime;
			cached.externalSweat += std::clamp(external.sweat - cached.externalSweat, -fadeStep, fadeStep);
			cached.externalWet += std::clamp(externalWet - cached.externalWet, -fadeStep, fadeStep);
		}

		const float waterLine = wetness.y > 0.0f ? wetness.z + wetness.w : 0.0f;
		cached.output = float4(std::max(wetness.x, cached.externalSweat), wetness.y, waterLine, cached.externalWet);
		if (settings.GearWetness)
			UpdateGearWetness(actor, cached, inWater, waterDepth, positionZ);
		else
			cached.gearOutput = cached.output;
		return a_gear ? cached.gearOutput : cached.output;
	}
	return wetness;
}

void Skin::SetExternalWetness(uint32_t a_formID, float a_sweat, float a_wet)
{
	const float sweat = std::isnan(a_sweat) ? 0.0f : std::clamp(a_sweat, 0.0f, 1.0f);
	const float wet = std::isnan(a_wet) ? 0.0f : std::clamp(a_wet, 0.0f, 1.0f);

	std::scoped_lock lock(externalWetnessLock);
	if (sweat == 0.0f && wet == 0.0f) {
		externalWetnessMap.erase(a_formID);
		return;
	}
	if (externalWetnessMap.size() > 1024 && !externalWetnessMap.contains(a_formID))
		externalWetnessMap.clear();
	externalWetnessMap[a_formID] = { sweat, wet };
}

void Skin::ClearExternalWetness(uint32_t a_formID)
{
	std::scoped_lock lock(externalWetnessLock);
	externalWetnessMap.erase(a_formID);
}

extern "C" __declspec(dllexport) uint32_t BottledShaders_WetnessAPIVersion()
{
	return 1;
}

extern "C" __declspec(dllexport) void BottledShaders_SetActorWetness(uint32_t a_formID, float a_sweat, float a_wet)
{
	globals::features::skin.SetExternalWetness(a_formID, a_sweat, a_wet);
}

extern "C" __declspec(dllexport) void BottledShaders_ClearActorWetness(uint32_t a_formID)
{
	globals::features::skin.ClearExternalWetness(a_formID);
}
