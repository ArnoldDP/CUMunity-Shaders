#include "Rainbows.h"

#include "Deferred.h"
#include "Features/Effects11/D3D11StateBackup.h"
#include "Features/ExponentialHeightFog.h"
#include "Features/LinearLighting.h"
#include "Features/PhysicalSky.h"
#include "Features/Rainbows/RainbowOptics.h"
#include "Features/SnowCover.h"
#include "Features/TerrainBlending.h"
#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/DebugSection.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

#define I18N_KEY_PREFIX "feature.rainbows."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	Rainbows::Settings,
	Enabled,
	Moonbows,
	Strength,
	SecondaryBow,
	InnerGlow,
	DropSize,
	Chance,
	Linger,
	FogAbsorption,
	Halos,
	HaloStrength,
	OuterHalo,
	SunDogs,
	ZenithArc,
	HaloChance,
	Pillars,
	SunPillar,
	LightPillars)

namespace
{
	constexpr float kMaxStrength = 4.0f;
	constexpr float kMinDropSize = 10.0f;
	constexpr float kMaxDropSize = 1500.0f;
	constexpr float kMaxLinger = 120.0f;

	// Peak bow radiance at Strength 1 through a full rain curtain, as the albedo of a sunlit Lambert surface.
	constexpr float kPeakAlbedo = 0.25f;
	// The shower: rain falls from a cloud base this far above the camera, out to this distance, and this much
	// rain path (1/units) scatters about 63% of what a full curtain would. Game units, 70 per meter.
	constexpr float kRainHeight = 70000.0f;
	constexpr float kRainExtent = 350000.0f;
	constexpr float kRainDensity = 1.0f / 105000.0f;
	constexpr float kDepartedRainStart = 35000.0f;

	constexpr float kShowerStart = 0.05f;
	constexpr float kShowerEnd = 0.01f;
	constexpr float kFadeSeconds = 2.0f;
	constexpr float kMaxGameHourJump = 1.0f;

	// Peak halo radiance at Halo Strength 1, as the albedo of a sunlit Lambert surface.
	constexpr float kHaloAlbedo = 0.08f;
	constexpr float kMaxHaloStrength = 4.0f;
	constexpr float kMaxHaloFeature = 3.0f;
	constexpr float kHaloFadeSeconds = 20.0f;
	constexpr float kSunPillarScale = 2.0f;
	constexpr float kLightPillarScale = 0.04f;
	constexpr float kMaxPillar = 3.0f;
	constexpr float kPillarMinDistance = 400.0f;
	constexpr float kPillarMaxDistance = 30000.0f;
	constexpr float kPillarMinRadius = 200.0f;

	struct BSShaderAccumulator_RenderEffects
	{
		static void thunk(RE::BSShaderAccumulator* a_accumulator, uint32_t a_renderFlags)
		{
			globals::features::rainbows.Render(a_accumulator);
			func(a_accumulator, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	float Linearstep(float a_edge0, float a_edge1, float a_x)
	{
		if (a_edge1 <= a_edge0)
			return a_x >= a_edge1 ? 1.0f : 0.0f;
		return std::clamp((a_x - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
	}

	/** Rain falling in a weather, 0 to 1: drizzle (particle density 1) is fainter than a downpour (2 and up). */
	float WeatherRain(const RE::TESWeather* a_weather)
	{
		if (!a_weather || !a_weather->data.flags.any(RE::TESWeather::WeatherDataFlag::kRainy))
			return 0.0f;
		float density = 0.0f;
		if (a_weather->precipitationData)
			density = a_weather->precipitationData->GetSettingValue(RE::BGSShaderParticleGeometryData::DataID::kParticleDensity).f;
		if (!std::isfinite(density) || density <= 0.0f)
			return 0.6f;
		return std::clamp(density * 0.5f, 0.4f, 1.0f);
	}

	/** Thin ice cloud under a weather's sky, 0 to 1: cirrostratus in overcast-but-dry skies, diamond dust in snow. */
	float WeatherIce(const RE::TESWeather* a_weather)
	{
		using Flag = RE::TESWeather::WeatherDataFlag;
		if (!a_weather)
			return 0.0f;
		const auto& flags = a_weather->data.flags;
		if (flags.any(Flag::kRainy))
			return 0.0f;
		if (flags.any(Flag::kSnow))
			return 0.5f;
		if (flags.any(Flag::kCloudy))
			return 1.0f;
		if (flags.any(Flag::kPleasant))
			return 0.35f;
		return 0.5f;
	}

	/** How freely sunlight reaches the rain under a weather's own sky. */
	float WeatherSunshine(const RE::TESWeather* a_weather)
	{
		using Flag = RE::TESWeather::WeatherDataFlag;
		if (!a_weather)
			return 0.0f;
		const auto& flags = a_weather->data.flags;
		if (flags.any(Flag::kRainy, Flag::kSnow))
			return 0.0f;
		if (flags.any(Flag::kCloudy))
			return 0.6f;
		if (flags.any(Flag::kPleasant))
			return 1.0f;
		return 0.8f;
	}
}

namespace
{
	constexpr float kReferenceDrop = 500.0f;
	constexpr float kReferenceSecondary = 0.43f;
	constexpr float kReferenceGlow = 0.35f;

	/** Peak luminance of the default bow, so Brightness means the same whatever the drop size. */
	float ReferencePeak()
	{
		static const float peak = [] {
			std::vector<RainbowOptics::RGB> profile;
			const float value = RainbowOptics::BuildProfile(kReferenceDrop, kReferenceSecondary, kReferenceGlow, Rainbows::kLutSize, Rainbows::kLutMaxDegrees, profile);
			return std::max(value, 1e-6f);
		}();
		return peak;
	}
}

void Rainbows::SetupResources()
{
	auto device = globals::d3d::device;

	frameConstants = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<FrameData>(), "Rainbows::FrameData");

	{
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = kLutSize;
		desc.Height = 1;
		desc.MipLevels = 1;
		desc.ArraySize = 1;
		desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		desc.SampleDesc = { 1, 0 };
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{};
		srvDesc.Format = desc.Format;
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D.MipLevels = 1;

		lut = eastl::make_unique<Texture2D>(desc, "Rainbows::BowLUT");
		lut->CreateSRV(srvDesc);
	}

	{
		D3D11_SAMPLER_DESC samplerDesc{};
		samplerDesc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		samplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		samplerDesc.MaxLOD = D3D11_FLOAT32_MAX;
		DX::ThrowIfFailed(device->CreateSamplerState(&samplerDesc, linearSampler.put()));
		Util::SetResourceName(linearSampler.get(), "Rainbows::LinearSampler");
	}

	{
		D3D11_BLEND_DESC blendDesc{};
		auto& target = blendDesc.RenderTarget[0];
		target.BlendEnable = TRUE;
		target.SrcBlend = D3D11_BLEND_ONE;
		target.DestBlend = D3D11_BLEND_ONE;
		target.BlendOp = D3D11_BLEND_OP_ADD;
		target.SrcBlendAlpha = D3D11_BLEND_ZERO;
		target.DestBlendAlpha = D3D11_BLEND_ONE;
		target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
		target.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_RED | D3D11_COLOR_WRITE_ENABLE_GREEN | D3D11_COLOR_WRITE_ENABLE_BLUE;
		DX::ThrowIfFailed(device->CreateBlendState(&blendDesc, blendState.put()));
		Util::SetResourceName(blendState.get(), "Rainbows::BlendState");
	}

	{
		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_NONE;
		rasterizerDesc.DepthClipEnable = FALSE;
		DX::ThrowIfFailed(device->CreateRasterizerState(&rasterizerDesc, rasterizerState.put()));
		Util::SetResourceName(rasterizerState.get(), "Rainbows::RasterizerState");
	}

	{
		D3D11_DEPTH_STENCIL_DESC depthDesc{};
		depthDesc.DepthEnable = FALSE;
		depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ZERO;
		depthDesc.DepthFunc = D3D11_COMPARISON_ALWAYS;
		DX::ThrowIfFailed(device->CreateDepthStencilState(&depthDesc, depthStencilState.put()));
		Util::SetResourceName(depthStencilState.get(), "Rainbows::DepthStencilState");
	}
}

void Rainbows::ClearShaderCache()
{
	vertexShader = nullptr;
	pixelShader = nullptr;
	shaderCompileFailed = false;
}

ID3D11VertexShader* Rainbows::GetVS()
{
	if (!vertexShader && !shaderCompileFailed) {
		vertexShader.attach(static_cast<ID3D11VertexShader*>(Util::CompileShader(L"Data\\Shaders\\Rainbows\\RainbowsVS.hlsl", {}, "vs_5_0")));
		shaderCompileFailed = !vertexShader;
	}
	return vertexShader.get();
}

ID3D11PixelShader* Rainbows::GetPS()
{
	if (!pixelShader && !shaderCompileFailed) {
		std::vector<std::pair<const char*, const char*>> defines;
		if (globals::features::terrainBlending.loaded)
			defines.push_back({ "TERRAIN_BLENDING", nullptr });
		if (globals::features::physicalSky.loaded)
			defines.push_back({ "PHYSICAL_SKY", nullptr });
		if (globals::features::exponentialHeightFog.loaded)
			defines.push_back({ "EXP_HEIGHT_FOG", nullptr });
		pixelShader.attach(static_cast<ID3D11PixelShader*>(Util::CompileShader(L"Data\\Shaders\\Rainbows\\RainbowsPS.hlsl", defines, "ps_5_0")));
		shaderCompileFailed = !pixelShader;
	}
	return pixelShader.get();
}

void Rainbows::PostPostLoad()
{
	stl::detour_thunk<BSShaderAccumulator_RenderEffects>(REL::RelocationID(99940, 106585));
	logger::info("[Rainbows] Installed hooks");
}

void Rainbows::EndShower()
{
	showerActive = false;
	showerHasBow = false;
	showerRain = 0.0f;
}

void Rainbows::UpdateWeather(float a_deltaTime)
{
	auto* sky = globals::game::sky;
	auto* calendar = RE::Calendar::GetSingleton();
	const bool exterior = sky && sky->mode.get() == RE::Sky::Mode::kFull && !sky->flags.any(RE::Sky::Flags::kHideSky);

	float rain = 0.0f;
	float sunshine = 0.0f;
	if (exterior) {
		const float pct = std::clamp(sky->currentWeatherPct, 0.0f, 1.0f);
		if (const auto* incoming = sky->currentWeather)
			rain += WeatherRain(incoming) * Linearstep(incoming->data.precipitationBeginFadeIn / 255.0f, 1.0f, pct);
		if (const auto* outgoing = sky->lastWeather; outgoing && outgoing != sky->currentWeather)
			rain += WeatherRain(outgoing) * (1.0f - Linearstep(0.0f, outgoing->data.precipitationEndFadeOut / 255.0f, pct));
		rain = std::min(rain, 1.0f);
		sunshine = sky->lastWeather ? std::lerp(WeatherSunshine(sky->lastWeather), WeatherSunshine(sky->currentWeather), pct) : WeatherSunshine(sky->currentWeather);
	}
	debug.rain = rain;
	debug.sunshine = sunshine;
	UpdateHalos(sky, exterior, a_deltaTime);
	UpdatePillars(sky, exterior, a_deltaTime);

	// Game time drives the lingering, so it keeps pace with the timescale. A load, wait, sleep or fast travel
	// jumps the clock, and any shower from before the jump is gone.
	const float hours = calendar ? calendar->GetHoursPassed() : 0.0f;
	const float elapsedHours = lastGameHours < 0.0f ? 0.0f : hours - lastGameHours;
	lastGameHours = hours;
	if (elapsedHours < 0.0f || elapsedHours > kMaxGameHourJump || !exterior)
		EndShower();

	// Once the rain stops falling here it keeps falling where the shower moved off to, thinning over Linger.
	const float decay = settings.Linger > 0.0f ? std::exp(-std::max(elapsedHours, 0.0f) * 60.0f * 3.0f / settings.Linger) : 0.0f;
	showerRain = std::max(rain, showerRain * decay);

	if (!showerActive && rain > kShowerStart) {
		showerActive = true;
		showerHasBow = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < settings.Chance;
	}
	if (showerActive && showerRain < kShowerEnd)
		EndShower();

	const float rainHere = showerRain > 0.0f ? std::clamp(rain / showerRain, 0.0f, 1.0f) : 0.0f;
	rainStart = (1.0f - rainHere) * kDepartedRainStart;

	if (!exterior) {
		visibility = 0.0f;
		return;
	}
	if (preview) {
		visibility = 1.0f;
		return;
	}

	const float target = showerHasBow ? showerRain * sunshine : 0.0f;
	visibility += (target - visibility) * (1.0f - std::exp(-a_deltaTime / kFadeSeconds));
	if (visibility < 1e-4f && target <= 0.0f)
		visibility = 0.0f;
}

void Rainbows::UpdateHalos(const RE::Sky* a_sky, bool a_exterior, float a_deltaTime)
{
	if (!a_exterior || !settings.Halos) {
		haloVisibility = 0.0f;
		haloWeather = nullptr;
		debug.ice = 0.0f;
		return;
	}

	// A new weather brings its own cloud: roll once whether it carries halo-forming ice.
	if (a_sky->currentWeather != haloWeather) {
		haloWeather = a_sky->currentWeather;
		haloRolled = std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < settings.HaloChance;
	}

	const float pct = std::clamp(a_sky->currentWeatherPct, 0.0f, 1.0f);
	const float ice = a_sky->lastWeather ? std::lerp(WeatherIce(a_sky->lastWeather), WeatherIce(a_sky->currentWeather), pct) : WeatherIce(a_sky->currentWeather);
	debug.ice = ice;

	if (previewHalos) {
		haloVisibility = 1.0f;
		return;
	}
	auto* calendar = RE::Calendar::GetSingleton();
	const float hour = calendar ? calendar->GetHour() : 12.0f;
	const float night = std::max(std::clamp((hour - 18.5f) / 1.5f, 0.0f, 1.0f), 1.0f - std::clamp((hour - 5.0f) / 1.5f, 0.0f, 1.0f));
	const float target = haloRolled ? ice * night : 0.0f;
	haloVisibility += (target - haloVisibility) * (1.0f - std::exp(-a_deltaTime / kHaloFadeSeconds));
	if (haloVisibility < 1e-4f && target <= 0.0f)
		haloVisibility = 0.0f;
}

void Rainbows::UpdatePillars(const RE::Sky* a_sky, bool a_exterior, float a_deltaTime)
{
	auto* calendar = RE::Calendar::GetSingleton();
	auto* player = globals::game::player;
	if (!a_exterior || !settings.Pillars || settings.LightPillars <= 0.0f || !calendar || !player) {
		pillarVisibility = 0.0f;
		debug.cold = 0.0f;
		return;
	}

	using Flag = RE::TESWeather::WeatherDataFlag;
	const auto* weather = a_sky->currentWeather;
	const bool snowing = weather && weather->data.flags.any(Flag::kSnow);
	const bool raining = weather && weather->data.flags.any(Flag::kRainy);
	auto& snowCover = globals::features::snowCover;
	const bool snowyGround = snowCover.loaded && snowCover.SeasonalSnowAt(player->GetPosition()).value_or(0.0f) > 0.15f;
	debug.cold = snowing ? 1.0f : (snowyGround ? 0.7f : 0.0f);

	auto smoothstep = [](float a_edge0, float a_edge1, float a_value) {
		const float t = std::clamp((a_value - a_edge0) / (a_edge1 - a_edge0), 0.0f, 1.0f);
		return t * t * (3.0f - 2.0f * t);
	};
	const float hour = calendar->GetHour();
	const float night = std::max(smoothstep(18.5f, 20.0f, hour), 1.0f - smoothstep(5.0f, 6.5f, hour));
	const float still = 1.0f - smoothstep(0.3f, 0.6f, std::clamp(a_sky->windSpeed, 0.0f, 1.0f));
	const float target = previewHalos ? 1.0f : (raining ? 0.0f : debug.cold * night * still);
	pillarVisibility += (target - pillarVisibility) * (previewHalos ? 1.0f : 1.0f - std::exp(-a_deltaTime / kHaloFadeSeconds));
	if (pillarVisibility < 1e-4f && target <= 0.0f)
		pillarVisibility = 0.0f;
}

uint32_t Rainbows::GatherPillarLights(FrameData& a_frameData) const
{
	auto* shadowSceneNode = globals::game::smState ? globals::game::smState->shadowSceneNode[0] : nullptr;
	if (!shadowSceneNode)
		return 0;

	struct Candidate
	{
		RE::NiPoint3 offset;
		RE::NiColor color;
		float weight;
		float score;
	};
	std::vector<Candidate> candidates;
	const RE::NiPoint3 eye = Util::GetEyePosition();
	auto& linearLighting = globals::features::linearLighting;
	auto consider = [&](RE::BSLight* a_light) {
		auto* niLight = a_light ? a_light->light.get() : nullptr;
		if (!niLight || niLight->GetFlags().any(RE::NiAVObject::Flag::kHidden))
			return;
		const auto& runtime = niLight->GetLightRuntimeData();
		const float brightness = (runtime.diffuse.red + runtime.diffuse.green + runtime.diffuse.blue) * runtime.fade;
		if (runtime.radius.x < kPillarMinRadius || brightness < 0.3f)
			return;
		const RE::NiPoint3 offset = niLight->world.translate - eye;
		const float distance = offset.Length();
		if (distance < kPillarMinDistance || distance > kPillarMaxDistance)
			return;
		const auto color = linearLighting.LightColorToWorking(niLight) * runtime.fade;
		const float weight = std::min(runtime.radius.x / 600.0f, 2.0f) / (1.0f + distance / 4000.0f);
		candidates.push_back({ offset, color, weight, brightness * weight });
	};
	auto& runtimeData = shadowSceneNode->GetRuntimeData();
	for (auto& entry : runtimeData.activeLights)
		consider(entry.get());
	for (auto& entry : runtimeData.activeShadowLights)
		consider(entry.get());

	const size_t count = std::min<size_t>(candidates.size(), kMaxPillarLights);
	std::partial_sort(candidates.begin(), candidates.begin() + count, candidates.end(), [](const Candidate& a_left, const Candidate& a_right) { return a_left.score > a_right.score; });
	for (size_t i = 0; i < count; ++i) {
		const auto& candidate = candidates[i];
		const float distance = candidate.offset.Length();
		const float weight = candidate.weight;
		a_frameData.PillarLights[i] = { candidate.offset.x, candidate.offset.y, candidate.offset.z, 0.35f + std::atan(20.0f / distance) * 57.2957795f };
		a_frameData.PillarColors[i] = { candidate.color.red, candidate.color.green, candidate.color.blue, weight };
	}
	return static_cast<uint32_t>(count);
}

void Rainbows::Prepass()
{
	if (!settings.Enabled || globals::state->isLoadingMenuOpen) {
		visibility = 0.0f;
		haloVisibility = 0.0f;
		haloWeather = nullptr;
		pillarVisibility = 0.0f;
		lastGameHours = -1.0f;
		EndShower();
		return;
	}
	// Built here rather than on the first frame that draws a bow, where the 5-20 ms would show as a hitch.
	BuildLut();
	UpdateWeather(std::clamp(RE::GetSecondsSinceLastFrame(), 0.0f, 0.1f));
}

void Rainbows::BuildLut()
{
	const LutKey key{ settings.DropSize, settings.SecondaryBow, settings.InnerGlow };
	if (key == lutKey || !lut)
		return;

	std::vector<RainbowOptics::RGB> profile;
	RainbowOptics::BuildProfile(settings.DropSize, settings.SecondaryBow, settings.InnerGlow, kLutSize, kLutMaxDegrees, profile);
	const float scale = 1.0f / ReferencePeak();
	std::vector<float4> texels(profile.size());
	for (size_t i = 0; i < profile.size(); ++i)
		texels[i] = float4{ profile[i].r * scale, profile[i].g * scale, profile[i].b * scale, 0.0f };

	globals::d3d::context->UpdateSubresource(lut->resource.get(), 0, nullptr, texels.data(), static_cast<UINT>(texels.size() * sizeof(float4)), 0);
	lutKey = key;
}

void Rainbows::Render(RE::BSShaderAccumulator* a_accumulator)
{
	if (!loaded || !a_accumulator || !settings.Enabled)
		return;
	const bool bow = settings.Strength > 0.0f && visibility > 0.0f;
	const bool halos = settings.Halos && settings.HaloStrength > 0.0f && haloVisibility > 0.0f;
	const bool pillars = settings.Pillars && settings.LightPillars > 0.0f && pillarVisibility > 0.0f;
	if (!bow && !halos && !pillars)
		return;

	auto state = globals::state;
	if (!state || !state->inWorld || state->isMapMenuOpen || !globals::shaderCache->IsEnabled())
		return;
	if (auto water = RE::TESWaterSystem::GetSingleton(); water && water->playerUnderwater)
		return;
	if (state->permutationData.ExtraShaderDescriptor & static_cast<uint32_t>(State::ExtraShaderDescriptors::IsReflections))
		return;

	auto smState = globals::game::smState;
	if (a_accumulator->GetRuntimeFlags().firstPerson || !smState || a_accumulator->GetRuntimeData().activeShadowSceneNode != smState->shadowSceneNode[0])
		return;

	if (lastRenderedFrame == state->frameCount)
		return;
	lastRenderedFrame = state->frameCount;

	Draw();
}

void Rainbows::Draw()
{
	auto context = globals::d3d::context;
	auto renderer = globals::game::renderer;
	if (!context || !renderer || !frameConstants || !lut || lutKey.dropSize < 0.0f)
		return;

	auto vs = GetVS();
	auto ps = GetPS();
	if (!vs || !ps)
		return;

	auto mainTarget = renderer->GetRuntimeData().renderTargets[globals::deferred->forwardRenderTargets[0]];
	auto sceneDepth = Util::GetCurrentSceneDepthSRV(false);
	if (!mainTarget.RTV || !mainTarget.texture || !sceneDepth)
		return;

	D3D11_TEXTURE2D_DESC textureDesc{};
	REX::W32::AsReal(mainTarget.texture)->GetDesc(&textureDesc);
	const float2 resolution = Util::ConvertToDynamic(float2{ static_cast<float>(textureDesc.Width), static_cast<float>(textureDesc.Height) });

	FrameData frameData{};
	if (auto smState = globals::game::smState) {
		if (auto sceneNode = smState->shadowSceneNode[0]) {
			if (auto& fog = sceneNode->GetRuntimeData().fogProperty) {
				const float range = fog->farDistance - fog->nearDistance;
				if (range > 1.0f && std::isfinite(range))
					frameData.FogParams = { fog->nearDistance / range, 1.0f / range, std::max(fog->power, 0.0f), std::clamp(fog->clamp, 0.0f, 1.0f) };
			}
		}
	}
	frameData.RenderSize = resolution;
	frameData.Intensity = settings.Strength * kPeakAlbedo * visibility;
	frameData.FogAbsorption = settings.FogAbsorption;
	frameData.MoonIntensity = settings.Moonbows ? 1.0f : 0.0f;
	frameData.AngleToLut = 180.0f / (kLutMaxDegrees * std::numbers::pi_v<float>);
	frameData.RainHeight = kRainHeight;
	frameData.RainExtent = kRainExtent;
	frameData.RainDensity = kRainDensity;
	frameData.RainStart = rainStart;
	const float halo = settings.Halos ? settings.HaloStrength * kHaloAlbedo * haloVisibility : 0.0f;
	frameData.Halo = { halo, halo * settings.OuterHalo, halo * settings.SunDogs, halo * settings.ZenithArc };
	const uint32_t pillarLights = settings.Pillars && pillarVisibility > 0.0f ? GatherPillarLights(frameData) : 0;
	debug.pillarLights = pillarLights;
	frameData.Pillar = { settings.Pillars ? halo * settings.SunPillar * kSunPillarScale : 0.0f, settings.LightPillars * kLightPillarScale * pillarVisibility, static_cast<float>(pillarLights), 0.0f };
	frameConstants->Update(frameData);

	Effects11Util::D3D11FullStateBackup backup;
	backup.Save(context);

	auto profiler = globals::profiler;
	profiler->BeginPass("Rainbows");

	const D3D11_VIEWPORT viewport{ 0.0f, 0.0f, resolution.x, resolution.y, 0.0f, 1.0f };
	context->RSSetViewports(1, &viewport);

	ID3D11RenderTargetView* renderTarget = REX::W32::AsReal(mainTarget.RTV);
	context->OMSetRenderTargets(1, &renderTarget, nullptr);
	context->OMSetBlendState(blendState.get(), nullptr, 0xFFFFFFFF);
	context->OMSetDepthStencilState(depthStencilState.get(), 0);
	context->RSSetState(rasterizerState.get());
	context->IASetInputLayout(nullptr);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);

	ID3D11Buffer* frameBuffer = frameConstants->CB();
	ID3D11Buffer* perFrame = *globals::game::perFrame.get();
	ID3D11Buffer* sharedBuffers[2] = { globals::state->sharedDataCB->CB(), globals::state->featureDataCB->CB() };
	ID3D11ShaderResourceView* resources[2] = { sceneDepth, lut->srv.get() };
	ID3D11SamplerState* sampler = linearSampler.get();

	context->VSSetShader(vs, nullptr, 0);
	context->VSSetConstantBuffers(12, 1, &perFrame);
	context->PSSetConstantBuffers(0, 1, &frameBuffer);
	context->PSSetConstantBuffers(5, 2, sharedBuffers);
	context->PSSetConstantBuffers(12, 1, &perFrame);
	context->PSSetShaderResources(0, 2, resources);
	context->PSSetSamplers(0, 1, &sampler);
	context->PSSetShader(ps, nullptr, 0);

	context->Draw(3, 0);

	profiler->EndPass();
	backup.Restore(context);

	debug.renderedFrames++;
}

void Rainbows::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enabled"), &settings.Enabled);
	Util::HoverTip(T(TKEY("enabled_tooltip"), "Rainbows form when sunlight falls on rain: as a shower passes, opposite the sun, and only outdoors."));

	ImGui::SliderFloat(T(TKEY("strength"), "Brightness"), &settings.Strength, 0.0f, kMaxStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	Util::HoverTip(T(TKEY("strength_tooltip"), "How bright the bow is against the rain behind it."));

	ImGui::Checkbox(T(TKEY("moonbows"), "Moonbows"), &settings.Moonbows);
	Util::HoverTip(T(TKEY("moonbows_tooltip"), "At night, bright moonlight on rain makes a faint, nearly white bow, opposite the moon that lights the scene. Needs Sky Sync's moonlight to come from a moon."));

	if (ImGui::TreeNodeEx(T(TKEY("appearance"), "Appearance"), ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::SliderFloat(T(TKEY("drop_size"), "Drop Size"), &settings.DropSize, kMinDropSize, kMaxDropSize, "%.0f um", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
		Util::HoverTip(T(TKEY("drop_size_tooltip"), "Raindrop radius in micrometers. Large drops give a narrow, vivid bow. Small drops add pastel fringes inside it, and mist-sized drops below about 30 fade it to a broad, white fogbow."));

		ImGui::SliderFloat(T(TKEY("secondary_bow"), "Secondary Bow"), &settings.SecondaryBow, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("secondary_bow_tooltip"), "Brightness of the outer bow, whose colors run in reverse, relative to the main bow. Real ones are a little under half as bright. 0 turns it off."));

		ImGui::SliderFloat(T(TKEY("inner_glow"), "Inner Glow"), &settings.InnerGlow, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("inner_glow_tooltip"), "The sky inside a rainbow is brighter than outside it, leaving a dark band between the two bows. 1 is physically correct."));

		ImGui::SliderFloat(T(TKEY("fog_absorption"), "Fog Absorption"), &settings.FogAbsorption, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("fog_absorption_tooltip"), "How much weather fog dims the bow."));
		ImGui::TreePop();
	}

	if (ImGui::TreeNodeEx(T(TKEY("showers"), "Showers"), ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::SliderFloat(T(TKEY("chance"), "Chance per Shower"), &settings.Chance, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("chance_tooltip"), "Chance that a shower leaves a rainbow once the sun comes out. Rolled when the rain starts."));

		ImGui::SliderFloat(T(TKEY("linger"), "Linger"), &settings.Linger, 0.0f, kMaxLinger, "%.0f min", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("linger_tooltip"), "Game minutes the bow stays in the departing rain after it stops falling where you are. It fades out over this time."));
		ImGui::TreePop();
	}

	if (ImGui::TreeNodeEx(T(TKEY("halos"), "Halos"), ImGuiTreeNodeFlags_DefaultOpen)) {
		ImGui::Checkbox(T(TKEY("halos_enabled"), "Ice Halos"), &settings.Halos);
		Util::HoverTip(T(TKEY("halos_enabled_tooltip"), "Ice crystals in high thin cloud and light snow bend moonlight into rings and bright spots around the moon at night. Shown only against open sky."));

		ImGui::SliderFloat(T(TKEY("halo_strength"), "Halo Brightness"), &settings.HaloStrength, 0.0f, kMaxHaloStrength, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("halo_strength_tooltip"), "How bright the 22 degree ring around the moon is. The other shapes scale with it."));

		ImGui::SliderFloat(T(TKEY("outer_halo"), "46 Degree Halo"), &settings.OuterHalo, 0.0f, kMaxHaloFeature, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("outer_halo_tooltip"), "The faint, wider ring twice as far out, relative to the 22 degree halo. Real ones are rare and dim."));

		ImGui::SliderFloat(T(TKEY("sun_dogs"), "Moon Dogs"), &settings.SunDogs, 0.0f, kMaxHaloFeature, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("sun_dogs_tooltip"), "Bright spots level with a low moon on either side of it, moving outward as it climbs and fading out above 60 degrees."));

		ImGui::SliderFloat(T(TKEY("zenith_arc"), "Circumzenithal Arc"), &settings.ZenithArc, 0.0f, kMaxHaloFeature, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("zenith_arc_tooltip"), "A faint, upside-down rainbow arc high overhead, only while the moon is below 32 degrees."));

		ImGui::SliderFloat(T(TKEY("halo_chance"), "Chance per Weather"), &settings.HaloChance, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		Util::HoverTip(T(TKEY("halo_chance_tooltip"), "Chance that a dry overcast, fair or light snow weather carries halo-forming ice. Rolled when the weather changes."));

		ImGui::Checkbox(T(TKEY("pillars_enabled"), "Light Pillars"), &settings.Pillars);
		Util::HoverTip(T(TKEY("pillars_enabled_tooltip"), "Flat ice crystals drifting in still, cold air reflect light into tall columns: above the moon when it is low, and above town lights and fires on cold nights."));
		{
			Util::DisableGuard disable(!settings.Pillars);
			ImGui::SliderFloat(T(TKEY("sun_pillar"), "Moon Pillar"), &settings.SunPillar, 0.0f, kMaxPillar, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::HoverTip(T(TKEY("sun_pillar_tooltip"), "A column of light straight up from the moon near the horizon, in the same icy weather as the halos."));
			ImGui::SliderFloat(T(TKEY("light_pillars"), "Pillars Above Lights"), &settings.LightPillars, 0.0f, kMaxPillar, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::HoverTip(T(TKEY("light_pillars_tooltip"), "Glowing columns rising above bright lights and fires on cold, still nights, in snowy weather or over snowy land."));
		}
		ImGui::TreePop();
	}
}

void Rainbows::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	ImGui::Checkbox(T(TKEY("preview"), "Preview"), &preview);
	Util::HoverTip(T(TKEY("preview_tooltip"), "Shows the bow now, in any weather, while checked. Outdoors only, and only where the sun or moon is low enough for it to be in view."));

	if (Util::Button(T(TKEY("roll_again"), "Roll Shower Again")))
		showerHasBow = showerActive && std::uniform_real_distribution<float>(0.0f, 1.0f)(rng) < settings.Chance;

	ImGui::Checkbox(T(TKEY("preview_halos"), "Preview Halos"), &previewHalos);
	Util::HoverTip(T(TKEY("preview_halos_tooltip"), "Shows the halos now, in any weather, while checked. Outdoors only, against open sky."));

	ImGui::Text("%s: %.2f", T(TKEY("debug_rain"), "Rain here"), debug.rain);
	ImGui::Text("%s: %.2f", T(TKEY("debug_shower"), "Shower rain"), showerRain);
	ImGui::Text("%s: %.2f", T(TKEY("debug_sunshine"), "Sunshine"), debug.sunshine);
	ImGui::Text("%s: %s", T(TKEY("debug_has_bow"), "Shower has a bow"), showerActive ? (showerHasBow ? T(TKEY("yes"), "Yes") : T(TKEY("no"), "No")) : "-");
	ImGui::Text("%s: %.3f", T(TKEY("debug_visibility"), "Visibility"), visibility);
	ImGui::Text("%s: %.2f", T(TKEY("debug_ice"), "Ice cloud"), debug.ice);
	ImGui::Text("%s: %s", T(TKEY("debug_halo_rolled"), "Weather has halos"), haloRolled ? T(TKEY("yes"), "Yes") : T(TKEY("no"), "No"));
	ImGui::Text("%s: %.3f", T(TKEY("debug_halo_visibility"), "Halo visibility"), haloVisibility);
	ImGui::Text("%s: %.2f", T(TKEY("debug_cold"), "Cold air"), debug.cold);
	ImGui::Text("%s: %.3f", T(TKEY("debug_pillar_visibility"), "Light pillar visibility"), pillarVisibility);
	ImGui::Text("%s: %u", T(TKEY("debug_pillar_lights"), "Lights with pillars"), debug.pillarLights);
	ImGui::Text("%s: %llu", T(TKEY("rendered_frames"), "Rendered frames"), debug.renderedFrames);
}

void Rainbows::LoadSettings(json& o_json)
{
	settings = o_json;
	const Settings defaults{};
	auto sanitize = [](float& a_value, float a_default, float a_min, float a_max) {
		a_value = std::clamp(std::isfinite(a_value) ? a_value : a_default, a_min, a_max);
	};
	sanitize(settings.Strength, defaults.Strength, 0.0f, kMaxStrength);
	sanitize(settings.SecondaryBow, defaults.SecondaryBow, 0.0f, 1.0f);
	sanitize(settings.InnerGlow, defaults.InnerGlow, 0.0f, 1.0f);
	sanitize(settings.DropSize, defaults.DropSize, kMinDropSize, kMaxDropSize);
	sanitize(settings.Chance, defaults.Chance, 0.0f, 1.0f);
	sanitize(settings.Linger, defaults.Linger, 0.0f, kMaxLinger);
	sanitize(settings.FogAbsorption, defaults.FogAbsorption, 0.0f, 1.0f);
	sanitize(settings.HaloStrength, defaults.HaloStrength, 0.0f, kMaxHaloStrength);
	sanitize(settings.OuterHalo, defaults.OuterHalo, 0.0f, kMaxHaloFeature);
	sanitize(settings.SunDogs, defaults.SunDogs, 0.0f, kMaxHaloFeature);
	sanitize(settings.ZenithArc, defaults.ZenithArc, 0.0f, kMaxHaloFeature);
	sanitize(settings.HaloChance, defaults.HaloChance, 0.0f, 1.0f);
	sanitize(settings.SunPillar, defaults.SunPillar, 0.0f, kMaxPillar);
	sanitize(settings.LightPillars, defaults.LightPillars, 0.0f, kMaxPillar);
}

void Rainbows::SaveSettings(json& o_json)
{
	o_json = settings;
}

void Rainbows::RestoreDefaultSettings()
{
	settings = {};
}

#undef I18N_KEY_PREFIX
