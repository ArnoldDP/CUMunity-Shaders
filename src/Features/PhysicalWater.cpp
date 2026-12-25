#include "PhysicalWater.h"

#include "EngineFixes/WaterReflectionCubemapFix.h"
#include "Features/SnowCover.h"
#include "Features/UnifiedWater.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "PhysicalWater/WaterTypes.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/ColorSpace.h"
#include "Utils/D3D.h"
#include "Utils/DebugSection.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	PhysicalWater::Settings,
	WindSpeedScale,
	MinWindSpeed,
	FetchKm,
	Depth,
	Swell,
	PeakSharpening,
	WaveHeight,
	Choppiness,
	NormalStrength,
	ReferenceAmplitude,
	FoamCoverage,
	FoamLifetime,
	CrestScattering,
	Caustics,
	LightShafts,
	Displacement,
	TrianglePixels,
	DisplacementDistance,
	ShoreDepth,
	ShoreFoam,
	ShoreWaves,
	Turbidity,
	WaterTint,
	RiverSpeed,
	ShallowWater,
	Whitewater,
	SimulateRapids,
	DrawWaterfalls,
	WaterTypePresets,
	ReflectionCubeSize,
	MirrorReflections,
	MirrorType,
	MirrorResolution,
	MirrorFacesPerFrame)

namespace
{
	constexpr float kPi = 3.14159265f;
	constexpr float kGravity = 9.81f;
	/** @brief Surface tension over density of clean water near 10 degrees C, m^3/s^2. Mirrors kSurfaceTension in Simulation.hlsli. */
	constexpr float kSurfaceTension = 7.4e-5f;
	/** @brief Von Karman constant of the logarithmic wind profile over the water. */
	constexpr float kVonKarman = 0.41f;
	/** @brief How far a water draw's centre may lie from the sea level and still count as the sea, game units. */
	constexpr float kSeaLevelTolerance = 16.0f;
	/** @brief How far a water draw's centre may lie from its cell's water level and still be that cell's water, game units. */
	constexpr float kCellWaterTolerance = 16.0f;
	/** @brief Peak period of a wind sea, seconds per root metre of significant wave height (Pierson and Moskowitz 1964). */
	constexpr float kPeriodPerRootHeight = 5.0f;
	/** @brief Seconds between the waves coming ashore, at least and at most. */
	constexpr float kMinShorePeriod = 2.0f;
	constexpr float kMaxShorePeriod = 12.0f;
	/** @brief Seconds over which the waves coming ashore take on a changed period, so their crests never jump. */
	constexpr double kShorePeriodSmoothing = 20.0;
	/** @brief Shore waves grow to about this many times the significant wave height before they break. Mirrors ShoreWaves.hlsli. */
	constexpr float kShoreGrowth = 2.1f;
	/** @brief Depth, in significant wave heights, where the shore waves start to grow and lean. */
	constexpr float kShoreReachDepth = 5.2f;
	/** @brief Least the shore waves compress the surface. Mirrors ShoreWaves::kMinStretch. */
	constexpr float kShoreMinStretch = 0.12f;

	/** @brief Seconds between the waves of a sea this tall, metres of significant wave height. */
	float ShorePeriod(float a_waveHeight)
	{
		return std::clamp(kPeriodPerRootHeight * std::sqrt(std::max(a_waveHeight, 0.0f)), kMinShorePeriod, kMaxShorePeriod);
	}

	using PhysicalWaterOptics::Preset;

	/** @brief Menu names of the presets, in Preset order. */
	std::array<const char*, PhysicalWaterOptics::kPresetCount> PresetNames()
	{
		return {
			T("feature.physical_water.preset_water_type", "Water Type Colours"),
			T("feature.physical_water.preset_open_sea", "Open Sea"),
			T("feature.physical_water.preset_coastal_sea", "Coastal Sea"),
			T("feature.physical_water.preset_clear_fresh", "Clear Fresh Water"),
			T("feature.physical_water.preset_lake", "Lake"),
			T("feature.physical_water.preset_marsh", "Marsh"),
			T("feature.physical_water.preset_muddy", "Muddy"),
			T("feature.physical_water.preset_glacial", "Glacial Meltwater"),
		};
	}

	/** @brief Mirrors Dispersion in Simulation.hlsli: angular frequency of gravity-capillary waves over a bed this deep. */
	float Dispersion(float k, float depth)
	{
		return std::sqrt((kGravity + kSurfaceTension * k * k) * k * std::tanh(std::min(k * depth, 20.0f)));
	}

	/** @brief Mirrors GroupVelocity in Simulation.hlsli: d(omega)/dk of the waves of wavenumber k and angular frequency omega. */
	float GroupVelocity(float k, float depth, float omega)
	{
		const float th = std::tanh(std::min(k * depth, 20.0f));
		const float restoring = kGravity + kSurfaceTension * k * k;
		return ((restoring + 2.0f * kSurfaceTension * k * k) * th + restoring * k * depth * (1.0f - th * th)) / (2.0f * omega);
	}

	/** @brief Mirrors GetSeaState in SpectrumCS.hlsl: JONSWAP alpha and peak frequency. */
	std::pair<float, float> SeaState(const PhysicalWater::SimulationCB& data)
	{
		const float u = std::max(data.WindSpeed, 0.1f);
		const float fetch = std::max(data.Fetch, 1.0f);
		const float alpha = 0.076f * std::pow(u * u / (fetch * kGravity), 0.22f);
		const float peakOmega = std::max(22.0f * std::pow(kGravity * kGravity / (u * fetch), 1.0f / 3.0f), 0.855f * kGravity / u);
		return { alpha, peakOmega };
	}

	/**
	 * @brief Friction velocity of the wind over the waves, m/s, from the wind 10 m up and the waves' peak frequency.
	 * Logarithmic wind profile over a sea whose roughness length grows as its waves are young against the wind
	 * (Donelan et al. 1993, as used by Elfouhaily et al. 1997, eq. 66).
	 */
	float FrictionVelocity(float a_windSpeed, float a_peakOmega)
	{
		const float u = std::max(a_windSpeed, 0.1f);
		const float peakSpeed = kGravity / a_peakOmega;
		const float roughness = 3.7e-5f * u * u / kGravity * std::pow(u / peakSpeed, 0.9f);
		return kVonKarman * u / std::log(10.0f / roughness);
	}

	/**
	 * @brief Slope variance, summed over both axes, of the wind's waves shorter than wavenumber a_kMin: the short-wave
	 * curvature spectrum of Elfouhaily et al., "A unified directional spectrum for long and short wind-driven waves"
	 * (JGR 1997), B(k) = alpha_m / 2 (c_m / c) exp(-(k / k_m - 1)^2 / 4), integrated as the integral of B(k) dk / k.
	 * These ripples ride on the local wind alone and reach equilibrium with it in seconds, so the fetch hardly matters;
	 * they die out below a friction velocity of c_m / e, a wind of about 3 m/s, which leaves calm water glassy.
	 * Together with the longer waves the simulation resolves, the open sea's total matches the sun glitter slopes Cox and
	 * Munk (1954) measured to within about 20%.
	 */
	float RippleSlopeVariance(float a_windSpeed, float a_peakOmega, float a_kMin)
	{
		const float capillaryK = std::sqrt(kGravity / kSurfaceTension);                        // k_m, rad/m: the slowest wave, 1.7 cm
		const float capillarySpeed = std::sqrt(std::sqrt(4.0f * kGravity * kSurfaceTension));  // c_m, its phase speed
		const float ratio = FrictionVelocity(a_windSpeed, a_peakOmega) / capillarySpeed;
		const float alpha = std::max(0.01f * (1.0f + (ratio > 1.0f ? 3.0f : 1.0f) * std::log(ratio)), 0.0f);
		if (!(alpha > 0.0f) || !(a_kMin > 0.0f))
			return 0.0f;

		// The spectrum has fallen by e^-12 by 8 k_m, waves of 2 mm that viscosity damps out anyway
		constexpr int kSteps = 32;
		const float kMax = 8.0f * capillaryK;
		if (!(kMax > a_kMin))
			return 0.0f;
		const float logStep = std::log(kMax / a_kMin) / kSteps;
		float variance = 0.0f;
		for (int i = 0; i < kSteps; ++i) {
			const float k = a_kMin * std::exp((i + 0.5f) * logStep);
			const float relative = k / capillaryK;
			const float phaseSpeed = std::sqrt(kGravity / k * (1.0f + relative * relative));
			variance += 0.5f * alpha * capillarySpeed / phaseSpeed * std::exp(-0.25f * (relative - 1.0f) * (relative - 1.0f));
		}
		return variance * logStep;
	}

	bool SpectrumInputsDiffer(const PhysicalWater::SimulationCB& a, const PhysicalWater::SimulationCB& b)
	{
		return std::abs(a.WindSpeed - b.WindSpeed) > 1e-3f || a.Fetch != b.Fetch || a.Depth != b.Depth || a.Swell != b.Swell ||
		       std::abs(a.WindDirection.x - b.WindDirection.x) > 1e-4f || std::abs(a.WindDirection.y - b.WindDirection.y) > 1e-4f ||
		       a.PeakSharpening != b.PeakSharpening || a.Amplitude != b.Amplitude;
	}
}

#define I18N_KEY_PREFIX "feature.physical_water."

void PhysicalWater::RestoreDefaultSettings()
{
	settings = {};
	ApplyMirrorSettings();
}

void PhysicalWater::ApplyMirrorSettings()
{
	mirror.enabled = settings.MirrorReflections;
	mirror.mode = settings.MirrorType == 1 ? WaterMirror::Mode::Cube : WaterMirror::Mode::Planar;
	mirror.planarScale = std::ldexp(1.0f, -std::clamp(settings.MirrorResolution, 0, 2));
	mirror.maxFacesPerFrame = static_cast<uint32_t>(settings.MirrorFacesPerFrame);
}

void PhysicalWater::LoadSettings(json& o_json)
{
	settings = o_json;
	settings.WindSpeedScale = std::clamp(settings.WindSpeedScale, 0.0f, 40.0f);
	settings.MinWindSpeed = std::clamp(settings.MinWindSpeed, 0.1f, 20.0f);
	settings.FetchKm = std::clamp(settings.FetchKm, 0.1f, 1000.0f);
	settings.Depth = std::clamp(settings.Depth, 0.5f, 500.0f);
	settings.Swell = std::clamp(settings.Swell, 0.0f, 1.0f);
	settings.PeakSharpening = std::clamp(settings.PeakSharpening, 1.0f, 7.0f);
	settings.WaveHeight = std::clamp(settings.WaveHeight, 0.0f, 4.0f);
	settings.Choppiness = std::clamp(settings.Choppiness, 0.0f, 2.0f);
	settings.NormalStrength = std::clamp(settings.NormalStrength, 0.0f, 4.0f);
	settings.ReferenceAmplitude = std::clamp(settings.ReferenceAmplitude, 0.05f, 10.0f);
	settings.FoamCoverage = std::clamp(settings.FoamCoverage, -0.5f, 1.0f);
	settings.FoamLifetime = std::clamp(settings.FoamLifetime, 0.05f, 20.0f);
	settings.CrestScattering = std::clamp(settings.CrestScattering, 0.0f, 4.0f);
	settings.TrianglePixels = std::clamp(settings.TrianglePixels, 4.0f, 64.0f);
	settings.DisplacementDistance = std::clamp(settings.DisplacementDistance, 50.0f, 1000.0f);
	settings.ShoreDepth = std::clamp(settings.ShoreDepth, 0.0f, 10.0f);
	settings.ShoreFoam = std::clamp(settings.ShoreFoam, 0.0f, 2.0f);
	settings.Turbidity = std::clamp(settings.Turbidity, 0.1f, 4.0f);
	for (float& channel : settings.WaterTint)
		channel = std::clamp(channel, 0.0f, 1.0f);
	settings.Whitewater = std::clamp(settings.Whitewater, 0.0f, 4.0f);
	settings.RiverSpeed = std::clamp(settings.RiverSpeed, 0.0f, 5.0f);
	if (std::ranges::find(kReflectionCubeSizes, settings.ReflectionCubeSize) == kReflectionCubeSizes.end())
		settings.ReflectionCubeSize = kReflectionCubeSizes[0];
	settings.MirrorFacesPerFrame = std::clamp(settings.MirrorFacesPerFrame, 1, 5);
	settings.MirrorType = std::clamp(settings.MirrorType, 0, 1);
	settings.MirrorResolution = std::clamp(settings.MirrorResolution, 0, 2);
	ApplyMirrorSettings();
	std::erase_if(settings.WaterTypePresets, [](const auto& entry) {
		return entry.first.empty() || entry.second < 0 || entry.second >= static_cast<int>(PhysicalWaterOptics::kPresetCount);
	});
}

void PhysicalWater::SaveSettings(json& o_json)
{
	o_json = settings;
}

uint32_t PhysicalWater::CollapsePixelLookup(uint32_t a_descriptor)
{
	using Flags = SIE::ShaderCache::WaterShaderFlags;
	constexpr auto runtimeFlags = static_cast<uint32_t>(Flags::Vc) | static_cast<uint32_t>(Flags::NormalTexCoord) |
	                              static_cast<uint32_t>(Flags::Refractions) | static_cast<uint32_t>(Flags::Depth) |
	                              static_cast<uint32_t>(Flags::Wading) | static_cast<uint32_t>(Flags::VertexAlphaDepth) |
	                              static_cast<uint32_t>(Flags::Flowmap) | static_cast<uint32_t>(Flags::BlendNormals);
	a_descriptor &= ~runtimeFlags;

	const uint32_t technique = (a_descriptor & kWaterTechniqueMask) >> kWaterTechniqueShift;
	if (technique >= 1 && technique <= 7)
		a_descriptor = (a_descriptor & ~kWaterTechniqueMask) | (1u << kWaterTechniqueShift);
	return a_descriptor;
}

void PhysicalWater::DrawSettings()
{
	ImGui::SeparatorText(T(TKEY("wind"), "Wind"));

	ImGui::SliderFloat(T(TKEY("wind_speed_scale"), "Wind Speed Scale"), &settings.WindSpeedScale, 0.0f, 40.0f, T(TKEY("metres_per_second_format"), "%.1f m/s"));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("wind_speed_scale_tooltip"), "Wind speed over the water when the weather's wind is at its strongest.\nThe weather's wind speed scales it down from there."));

	ImGui::SliderFloat(T(TKEY("min_wind_speed"), "Minimum Wind Speed"), &settings.MinWindSpeed, 0.1f, 20.0f, T(TKEY("metres_per_second_format"), "%.1f m/s"));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("min_wind_speed_tooltip"), "Wind speed used in calm weather and interiors, so water is never a perfect mirror."));

	ImGui::SliderFloat(T(TKEY("fetch"), "Fetch"), &settings.FetchKm, 0.1f, 1000.0f, T(TKEY("kilometres_format"), "%.1f km"), ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("fetch_tooltip"), "Distance of open water the wind has blown over.\nLonger fetch builds longer, taller waves from the same wind."));

	ImGui::SliderFloat(T(TKEY("swell"), "Swell"), &settings.Swell, 0.0f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("swell_tooltip"), "How closely the waves line up with the wind.\nHigher values give long parallel swells, lower values a confused sea."));

	ImGui::SliderFloat(T(TKEY("depth"), "Water Depth"), &settings.Depth, 0.5f, 500.0f, T(TKEY("metres_format"), "%.1f m"), ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("depth_tooltip"), "Typical water depth. Shallow water slows and flattens the longest waves."));

	ImGui::SliderFloat(T(TKEY("peak_sharpening"), "Peak Sharpening"), &settings.PeakSharpening, 1.0f, 7.0f, "%.1f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("peak_sharpening_tooltip"), "How much of the wave energy concentrates at the dominant wavelength (JONSWAP gamma; 3.3 for a typical sea)."));

	ImGui::SeparatorText(T(TKEY("waves"), "Waves"));

	ImGui::SliderFloat(T(TKEY("wave_height"), "Wave Height"), &settings.WaveHeight, 0.0f, 4.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("wave_height_tooltip"), "Multiplier on the height of every simulated wave."));

	ImGui::SliderFloat(T(TKEY("choppiness"), "Choppiness"), &settings.Choppiness, 0.0f, 2.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("choppiness_tooltip"), "Sharpens wave crests and flattens troughs, as wind-driven waves do."));

	ImGui::SliderFloat(T(TKEY("normal_strength"), "Normal Strength"), &settings.NormalStrength, 0.0f, 4.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("normal_strength_tooltip"), "Multiplier on the wave slopes used for lighting."));

	ImGui::SliderFloat(T(TKEY("reference_amplitude"), "Open Sea Amplitude"), &settings.ReferenceAmplitude, 0.05f, 10.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("reference_amplitude_tooltip"), "Vanilla noise amplitude of the open sea water type.\nWater types without a preset get waves in proportion to their amplitude, so their ponds and puddles stay calmer.\nRaise it if your water mod uses larger amplitudes."));

	ImGui::SeparatorText(T(TKEY("surface_shading"), "Shading"));

	ImGui::SliderFloat(T(TKEY("foam_coverage"), "Foam Coverage"), &settings.FoamCoverage, -0.5f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("foam_coverage_tooltip"), "How far the waves must fold over before they break into foam. Higher values give more foam."));

	ImGui::SliderFloat(T(TKEY("foam_lifetime"), "Foam Lifetime"), &settings.FoamLifetime, 0.05f, 20.0f, T(TKEY("seconds_format"), "%.1f s"), ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("foam_lifetime_tooltip"), "How long foam takes to fade after a wave breaks."));

	ImGui::Checkbox(T(TKEY("shore_waves"), "Shore Waves"), &settings.ShoreWaves);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("shore_waves_tooltip"), "Waves turn to meet the shore, crowd together, grow taller and break as the water shallows, from the terrain within about 200 m of you.\nThey follow the ground only: rocks, docks and other objects in the water do not bend them."));

	ImGui::SliderFloat(T(TKEY("shore_foam"), "Shore Foam"), &settings.ShoreFoam, 0.0f, 2.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("shore_foam_tooltip"), "Foam where waves break in shallow water. Higher values let them break in deeper water, widening the surf.\nWaves break once they are taller than about four fifths of the water depth, so calm water has little surf.\nRivers have no surf: the foam their current carries gathers along the banks, and higher values spread it further out."));

	ImGui::SliderFloat(T(TKEY("crest_scattering"), "Crest Scattering"), &settings.CrestScattering, 0.0f, 4.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("crest_scattering_tooltip"), "Sunlight shining through thin wave crests when you look toward the sun."));

	ImGui::Checkbox(T(TKEY("caustics"), "Caustics"), &settings.Caustics);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("caustics_tooltip"), "The waves focus sunlight into bright lines on the bed under clear water.\nThey spread and fade with depth and in murky water. Costs a few texture reads per pixel of water."));

	ImGui::Checkbox(T(TKEY("light_shafts"), "Light Shafts"), &settings.LightShafts);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("light_shafts_tooltip"), "Shadows of cliffs, trees and docks fall through the water itself, not only onto the bed, so clear water shows shafts of light between them.\nCosts eight shadow lookups per pixel of water."));

	DrawReflectionSettings();

	DrawWaterTypeSettings();

	ImGui::SeparatorText(T(TKEY("displacement_section"), "Displacement"));

	ImGui::Checkbox(T(TKEY("displacement"), "Wave Displacement"), &settings.Displacement);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("displacement_tooltip"), "Tessellates the water near you and moves it with the simulated waves, so they have real height.\nCosts GPU time in proportion to the water on screen."));

	{
		Util::DisableGuard disable(!settings.Displacement);

		ImGui::SliderFloat(T(TKEY("triangle_pixels"), "Triangle Size"), &settings.TrianglePixels, 4.0f, 64.0f, T(TKEY("pixels_format"), "%.0f px"), ImGuiSliderFlags_Logarithmic);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("triangle_pixels_tooltip"), "On-screen size of the triangles the water is divided into.\nSmaller triangles show shorter waves in the geometry and cost more."));

		ImGui::SliderFloat(T(TKEY("displacement_distance"), "Displacement Distance"), &settings.DisplacementDistance, 50.0f, 1000.0f, T(TKEY("metres_format"), "%.1f m"), ImGuiSliderFlags_Logarithmic);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("displacement_distance_tooltip"), "Distance at which the waves have flattened out. Water further away stays flat and keeps its wave lighting."));

		ImGui::SliderFloat(T(TKEY("shore_depth"), "Shore Depth"), &settings.ShoreDepth, 0.0f, 10.0f, T(TKEY("metres_format"), "%.1f m"));
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("shore_depth_tooltip"), "Water depth over which waves grow to full height, so they stay off the shore, beyond the reach of the shore waves.\n0 lets them reach full height everywhere."));
	}

	ImGui::SeparatorText(T(TKEY("shallow_water_section"), "Flowing Water"));

	ImGui::SliderFloat(T(TKEY("river_speed"), "River Speed"), &settings.RiverSpeed, 0.0f, 5.0f, T(TKEY("metres_per_second_format"), "%.1f m/s"));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("river_speed_tooltip"), "How fast rivers carry their waves downstream. The game's flowmap gives each river's direction but not its speed.\nA lowland river runs at about 0.5 m/s, a mountain stream at 1 to 3 m/s."));

	ImGui::Checkbox(T(TKEY("shallow_water"), "Simulate Flow Nearby"), &settings.ShallowWater);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("shallow_water_tooltip"), "Simulates the water within about 25 m of you, so rivers flow around rocks and the people in them, water piles up against them,\nand fast water breaks into whitewater. Outdoors only. Costs a fraction of a millisecond of GPU time."));

	{
		Util::DisableGuard disable(!settings.ShallowWater);
		ImGui::SliderFloat(T(TKEY("whitewater"), "Whitewater"), &settings.Whitewater, 0.0f, 4.0f, "%.2f");
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("whitewater_tooltip"), "How much whitewater the simulated flow breaks into where it runs fast, piles up, or shears past rocks and bodies."));

		ImGui::Checkbox(T(TKEY("simulate_rapids"), "Simulate Rapids"), &settings.SimulateRapids);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("simulate_rapids_tooltip"), "Hands the game's rapids, waterfall pools and creek riffles near you to the simulated flow: the river breaks over\nboulders beneath them and churns white, and their foam meshes fade out where the simulated water takes over."));
	}

	ImGui::Checkbox(T(TKEY("draw_waterfalls"), "Draw Waterfalls"), &settings.DrawWaterfalls);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("draw_waterfalls_tooltip"), "Draws falling water along the game's waterfall meshes instead of their own look: clear and glassy where it leaves\nthe lip, faster and whiter the further it falls, fraying into streaks at its edges, and churning white where it lands."));
}

void PhysicalWater::DrawWaterTypeSettings()
{
	ImGui::SeparatorText(T(TKEY("water_types_section"), "Water Types"));

	ImGui::SliderFloat(T(TKEY("turbidity"), "Turbidity"), &settings.Turbidity, 0.1f, 4.0f, "%.2f", ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("turbidity_tooltip"), "How much every preset's water holds besides the water itself: plankton, dissolved organic matter and silt.\nHigher values make the water murkier and deepen the colour those give it; 1 is the preset as measured."));

	ImGui::ColorEdit3(T(TKEY("water_tint"), "Water Tint"), settings.WaterTint.data());
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("water_tint_tooltip"), "Tints all the water as a dye would: deep water takes on this colour, and so does what you see through the water,\nthe more the deeper it lies. Darker colours make the water darker and less clear. White leaves the water as its preset makes it."));

	if (nearbyWaterTypes.empty()) {
		ImGui::TextDisabled("%s", T(TKEY("no_water_nearby"), "No water is loaded nearby."));
		return;
	}
	ImGui::TextWrapped("%s", T(TKEY("water_types_help"), "Presets of the water types loaded around you. A preset sets the water's colour and clarity, and the size of the water body, which limits how large the wind's waves grow on it. Water types added by other mods keep their own colours and waves until you pick a preset."));

	const auto names = PresetNames();
	if (!ImGui::BeginTable("##PhysicalWaterTypes", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingStretchProp))
		return;
	ImGui::TableSetupColumn(T(TKEY("water_type"), "Water Type"));
	ImGui::TableSetupColumn(T(TKEY("water_preset"), "Preset"));
	ImGui::TableHeadersRow();
	for (const auto* form : nearbyWaterTypes) {
		const std::string key = PhysicalWaterTypes::GetKey(form);
		ImGui::PushID(key.c_str());
		ImGui::TableNextRow();

		ImGui::TableNextColumn();
		ImGui::TextUnformatted(PhysicalWaterTypes::GetDisplayName(form).c_str());
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted(key.c_str());

		ImGui::TableNextColumn();
		const auto inland = static_cast<size_t>(PhysicalWaterTypes::GetAutomaticPreset(form, false));
		const auto sea = static_cast<size_t>(PhysicalWaterTypes::GetAutomaticPreset(form, true));
		const std::string automatic = inland == sea ?
		                                  I18n::GetSingleton()->Format(TKEY("automatic_preset"), { { "preset", names[inland] } }, "Automatic: {preset}") :
		                                  I18n::GetSingleton()->Format(TKEY("automatic_preset_sea"), { { "sea", names[sea] }, { "inland", names[inland] } }, "Automatic: {sea} at sea level, {inland} inland");
		const auto chosen = settings.WaterTypePresets.find(key);
		const int current = chosen != settings.WaterTypePresets.end() ? chosen->second : -1;
		ImGui::SetNextItemWidth(-FLT_MIN);
		if (ImGui::BeginCombo("##preset", current >= 0 ? names[current] : automatic.c_str())) {
			if (ImGui::Selectable(automatic.c_str(), current < 0))
				settings.WaterTypePresets.erase(key);
			for (int index = 0; index < static_cast<int>(names.size()); ++index) {
				if (ImGui::Selectable(names[index], current == index))
					settings.WaterTypePresets[key] = index;
			}
			ImGui::EndCombo();
		}
		ImGui::PopID();
	}
	ImGui::EndTable();
}

void PhysicalWater::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;

	const SimulationCB data = BuildSimulationData(0.0f);
	const auto [alpha, peakOmega] = SeaState(data);
	const float windDegrees = std::atan2(data.WindDirection.y, data.WindDirection.x) * 180.0f / kPi;
	ImGui::Text(T(TKEY("debug_wind"), "Wind: %.1f m/s toward %.0f degrees"), data.WindSpeed, windDegrees);
	ImGui::Text(T(TKEY("debug_peak_wavelength"), "Peak wavelength: %.1f m"), 2.0f * kPi * kGravity / (peakOmega * peakOmega));
	static_assert(kCascades == 3, "the per-cascade wave height line prints three cascades");
	const CascadeWaves measured = MeasureCascades(data);
	const auto& cascadeHeights = measured.height;
	ImGui::Text(T(TKEY("debug_wave_height"), "Significant wave height: %.2f m"), SignificantWaveHeight(cascadeHeights));
	ImGui::Text(T(TKEY("debug_cascade_wave_heights"), "Per cascade: %.2f, %.2f, %.2f m"), cascadeHeights[0], cascadeHeights[1], cascadeHeights[2]);
	ImGui::Text(T(TKEY("debug_ripples"), "Ripples finer than the simulation: slope variance %.4f, friction velocity %.2f m/s"), measured.ripples, FrictionVelocity(data.WindSpeed, peakOmega));
	ImGui::Text(T(TKEY("debug_status"), "Simulation: %s"), !ShadersReady() ? T(TKEY("debug_status_failed"), "shaders failed to compile") : simulated ? T(TKEY("debug_status_running"), "running") :
																																					   T(TKEY("debug_status_idle"), "idle, no water drawn"));

	ImGui::Text(T(TKEY("debug_waterfalls"), "Waterfall shapes drawn: %u"), waterfalls.GetDrawnCount());

	ImGui::Checkbox(T(TKEY("show_vanilla_normals"), "Show Vanilla Normals"), &showVanillaNormals);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("show_vanilla_normals_tooltip"), "Shades water with its vanilla noise normals instead of the simulation, for comparison."));

	ImGui::SeparatorText(T(TKEY("displacement_section"), "Displacement"));
	const bool stagesCompiled = std::ranges::all_of(hullShaders, [](const auto& shader) { return shader != nullptr; }) &&
	                            std::ranges::all_of(domainShaders, [](const auto& shader) { return shader != nullptr; });
	if (!stagesCompiled)
		ImGui::TextUnformatted(T(TKEY("debug_displacement_failed"), "Displacement shaders failed to compile; water stays flat."));
	ImGui::Text(T(TKEY("debug_displaced_draws"), "Draws displaced: %u, left flat: %u"), lastDrawStats.displaced, lastDrawStats.rejected);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("debug_displaced_draws_tooltip"), "Water draws last frame. Draws are left flat when their shaders are still compiling or their geometry is not a triangle list."));
	ImGui::Checkbox(T(TKEY("show_wireframe"), "Show Wireframe"), &showWireframe);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("show_wireframe_tooltip"), "Draws the displaced water as wireframe to show its tessellation."));
	const char* passNames[] = {
		T(TKEY("displaced_passes_both"), "Surface and motion"),
		T(TKEY("displaced_passes_surface"), "Surface only"),
		T(TKEY("displaced_passes_stencil"), "Motion only"),
	};
	ImGui::Combo(T(TKEY("displaced_passes"), "Displaced Passes"), &displacedPasses, passNames, IM_ARRAYSIZE(passNames));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("displaced_passes_tooltip"), "Which water passes the waves move. The surface pass draws the water you see; the motion pass writes the water's motion vectors and the mask the temporal blend reads. Leaving one flat shows which of them an artifact comes from."));

	ImGui::SeparatorText(T(TKEY("water_types_section"), "Water Types"));
	const auto& sources = lastDrawStats.sources;
	ImGui::Text(T(TKEY("debug_water_sources"), "Water types from loaded cells: %u, other loaded water: %u, Unified Water tiles: %u, distant fallback: %u"), sources[static_cast<size_t>(WaterSource::Cell)], sources[static_cast<size_t>(WaterSource::Loaded)], sources[static_cast<size_t>(WaterSource::Tile)], sources[static_cast<size_t>(WaterSource::Distant)]);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("debug_water_sources_tooltip"), "Where last frame's water draws found their water type: the loaded cell a draw lies in, at that cell's water level; the loaded\nwater object it belongs to; the tile Unified Water built for the distant cells; or the worldspace's LOD water when none applies."));
	const auto names = PresetNames();
	for (size_t index = 0; index < PhysicalWaterOptics::kPresetCount; ++index) {
		const uint32_t draws = lastDrawStats.presets[index];
		if (!draws)
			continue;
		const auto preset = static_cast<Preset>(index);
		if (preset == Preset::WaterType) {
			ImGui::BulletText(T(TKEY("debug_preset_draws"), "%s: %u draws"), names[index], draws);
			continue;
		}
		const float fetchKm = std::min(PhysicalWaterTypes::GetFetch(preset), data.Fetch) / 1000.0f;
		ImGui::BulletText(T(TKEY("debug_preset_sea_state"), "%s: %u draws, %.1f km fetch, %.2f m significant wave height"), names[index], draws, fetchKm, BodyWaveHeight(PresetWaves(preset)));
	}

	ImGui::SeparatorText(T(TKEY("surface"), "Surface"));
	const char* viewNames[] = {
		T(TKEY("view_normals"), "Normals"),
		T(TKEY("view_height"), "Height"),
		T(TKEY("view_jacobian"), "Folding (Jacobian)"),
		T(TKEY("view_foam"), "Foam"),
	};
	ImGui::Combo(T(TKEY("debug_view"), "View"), &debugMode, viewNames, IM_ARRAYSIZE(viewNames));
	ImGui::SliderInt(T(TKEY("debug_cascade"), "Cascade"), &debugCascade, 0, static_cast<int>(kCascades) - 1, "%d", ImGuiSliderFlags_AlwaysClamp);
	ImGui::SameLine();
	ImGui::Text(T(TKEY("debug_cascade_size"), "(%.1f m tile)"), kCascadeLengths[std::clamp(debugCascade, 0, static_cast<int>(kCascades) - 1)]);
	if (debugMode == 1)
		ImGui::SliderFloat(T(TKEY("debug_height_scale"), "Height Range"), &debugHeightScale, 0.01f, 10.0f, T(TKEY("metres_format"), "%.1f m"), ImGuiSliderFlags_Logarithmic);

	RenderDebugView();
	if (texDebug)
		ImGui::Image(texDebug->srv.get(), { 256.0f, 256.0f });

	ImGui::SeparatorText(T(TKEY("shallow_water_section"), "Flowing Water"));
	shallowWater.DrawDebug();

	ImGui::SeparatorText(T(TKEY("shore_waves"), "Shore Waves"));
	shoreWaves.DrawDebug();

	ImGui::SeparatorText(T(TKEY("reflections_section"), "Reflections"));
	DrawReflectionDebug();
}

void PhysicalWater::DrawReflectionSettings()
{
	ImGui::SeparatorText(T(TKEY("reflections_section"), "Reflections"));

	ImGui::Checkbox(T(TKEY("mirror_reflections"), "Mirror Reflections"), &settings.MirrorReflections);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("mirror_reflections_tooltip"), "Reflects what lies off screen from a render at the camera mirrored below the water, so calm water and ice\nkeep a sharp reflection of the shore, trees and mountains where the screen-space reflections run out.\nOutdoors only. Costs a render of the scene each frame."));

	{
		Util::DisableGuard disable(!settings.MirrorReflections);
		const char* typeNames[] = {
			T(TKEY("mirror_type_planar"), "Planar"),
			T(TKEY("mirror_type_cube"), "Cubemap"),
		};
		ImGui::Combo(T(TKEY("mirror_type"), "Mirror Type"), &settings.MirrorType, typeNames, IM_ARRAYSIZE(typeNames));
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("mirror_type_tooltip"), "Planar: your view mirrored through the water, one render a frame of the part the water shows. Sharpest and cheapest.\nCubemap: a cubemap at the mirrored camera, a render for each face the reflections reach. Holds what waves bend in\nfrom off screen, at more cost."));
	}
	{
		Util::DisableGuard disable(!settings.MirrorReflections || settings.MirrorType != 0);
		const char* resolutionNames[] = {
			T(TKEY("mirror_resolution_full"), "Full"),
			T(TKEY("mirror_resolution_half"), "Half"),
			T(TKEY("mirror_resolution_quarter"), "Quarter"),
		};
		ImGui::Combo(T(TKEY("mirror_resolution"), "Mirror Resolution"), &settings.MirrorResolution, resolutionNames, IM_ARRAYSIZE(resolutionNames));
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("mirror_resolution_tooltip"), "Resolution of the planar mirror, a share of the screen's on each side. Half shades a quarter of the pixels\nthe screen has, and only the rows the water can reflect; waves and screen-space reflections hide most of the difference."));
	}
	{
		Util::DisableGuard disable(!settings.MirrorReflections || settings.MirrorType != 1);
		ImGui::SliderInt(T(TKEY("mirror_faces"), "Mirror Faces per Frame"), &settings.MirrorFacesPerFrame, 1, 5, "%d", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("mirror_faces_tooltip"), "Most faces of the mirror rendered each frame, those the view's reflections reach most first.\nLooking across the water usually needs one or two; looking down at it, the face above too."));
	}

	const auto sizeIndex = std::ranges::find(kReflectionCubeSizes, settings.ReflectionCubeSize) - kReflectionCubeSizes.begin();
	int selected = static_cast<int>(sizeIndex);
	const char* sizeNames[] = { "256", "512", "1024" };  // i18n-ignore: texel counts
	static_assert(std::size(sizeNames) == kReflectionCubeSizes.size());
	if (ImGui::Combo(T(TKEY("reflection_cube_size"), "Cubemap Size"), &selected, sizeNames, IM_ARRAYSIZE(sizeNames)))
		settings.ReflectionCubeSize = kReflectionCubeSizes[std::clamp(selected, 0, static_cast<int>(kReflectionCubeSizes.size()) - 1)];
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("reflection_cube_size_tooltip"), "Texels on a side of each face of the game's reflection cubemap and of the cube mirror. Larger faces give sharper\nreflections from them and cost more to render; the planar mirror's resolution is its own. Takes effect the next time the game starts; save the settings first."));
	ApplyMirrorSettings();
}

void PhysicalWater::DrawReflectionDebug()
{
	const char* viewNames[] = {
		T(TKEY("reflection_view_normal"), "Normal"),
		T(TKEY("reflection_view_game_cube"), "Mirror and cubemap only"),
		T(TKEY("reflection_view_game_cube_screen"), "Mirror and cubemap under screen-space"),
	};
	ImGui::Combo(T(TKEY("reflection_view"), "Reflection Source"), &reflectionView, viewNames, IM_ARRAYSIZE(viewNames));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("reflection_view_tooltip"), "What the water reflects. Normal: the mirror where it holds the reflection, else the dynamic cubemaps, with\nscreen-space and traced reflections over them. Mirror and cubemap only: the mirror where it holds the reflection,\nelse the game's reflection cubemap, alone, to judge what they hold. Mirror and cubemap under screen-space: those,\nwith the screen-space and traced reflections still over them."));

	mirror.DrawDebug();

	auto& experiment = WaterReflectionCubemapFix::experiment;
	using Flags = RE::TESWaterReflections::Flags;
	const struct
	{
		Flags flag;
		const char* label;
		const char* tooltip;
	} flagOptions[] = {
		{ Flags::kFullScene, T(TKEY("reflect_full_scene"), "Reflect Loaded Scene"), T(TKEY("reflect_full_scene_tooltip"), "Adds the loaded cells' objects, actors and trees to the game's reflection cubemap.") },
		{ Flags::kLODScene, T(TKEY("reflect_lod_scene"), "Reflect Distant Objects"), T(TKEY("reflect_lod_scene_tooltip"), "Adds the distant objects and trees (LOD) to the game's reflection cubemap.") },
		{ Flags::kLand, T(TKEY("reflect_land"), "Reflect Terrain"), T(TKEY("reflect_land_tooltip"), "Adds the terrain to the game's reflection cubemap.") },
		{ Flags::kSky, T(TKEY("reflect_sky"), "Reflect Sky"), T(TKEY("reflect_sky_tooltip"), "Adds the sky to the game's reflection cubemap.") },
	};
	for (const auto& option : flagOptions) {
		const auto bit = static_cast<std::uint16_t>(option.flag);
		bool forced = (experiment.forcedFlags & bit) != 0;
		if (ImGui::Checkbox(option.label, &forced))
			experiment.forcedFlags = static_cast<std::uint16_t>(forced ? experiment.forcedFlags | bit : experiment.forcedFlags & ~bit);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s\n%s", option.tooltip, T(TKEY("reflect_forced_tooltip"), "Added to every water reflection on top of what the game already gives it; unticking takes back only what was added."));
	}
	ImGui::Checkbox(T(TKEY("reflection_continuous"), "Refresh Continuously"), &experiment.continuousRefresh);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("reflection_continuous_tooltip"), "Renders one face of the outdoor reflection cubemap every frame, instead of all six then a pause of a second,\nso its steady cost shows below."));

	if (auto* texture = REX::W32::AsReal(globals::game::renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS].texture)) {
		D3D11_TEXTURE2D_DESC desc{};
		texture->GetDesc(&desc);
		ImGui::Text(T(TKEY("debug_reflection_cube_now"), "Game cubemap now: %u texels a face"), desc.Width);
	}
	const auto cost = WaterReflectionCubemapFix::GetCost();
	ImGui::Text(T(TKEY("debug_reflection_renders"), "Cubemap renders: %.0f a second, CPU %.2f ms a frame"), cost.rendersPerSecond, cost.cpuMsPerFrame);
	if (cost.gpuMeasured)
		ImGui::Text(T(TKEY("debug_reflection_gpu"), "GPU %.2f ms a frame, at most %.2f ms in one frame"), cost.gpuMsPerFrame, cost.gpuMsPeak);
	else
		ImGui::TextUnformatted(T(TKEY("debug_reflection_gpu_pending"), "GPU time: no cubemap render measured in the last second"));
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("debug_reflection_cost_tooltip"), "Every reflection cubemap render, the game's water and CS's own, averaged over the last second."));
}

#undef I18N_KEY_PREFIX

PhysicalWater::CascadeWaves PhysicalWater::MeasureCascades(const SimulationCB& data)
{
	const auto [alpha, peakOmega] = SeaState(data);
	const float gamma = std::max(data.PeakSharpening, 1.0f);

	CascadeWaves waves{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade) {
		// The cascade's band of wavenumbers, from its longest representable wave
		const auto& band = data.Cascades[cascade];
		const float kMin = std::max(band.KMin, 2.0f * kPi / band.Length);
		if (!(band.KMax > kMin))
			continue;

		// Integrate E(k) = S(w) dw/dk over the band on a logarithmic grid, and its k^2 moment for the slopes;
		// directional spreading integrates to one
		constexpr int kSteps = 512;
		const float logStep = std::log(band.KMax / kMin) / kSteps;
		double variance = 0.0;
		double slopeVariance = 0.0;
		for (int i = 0; i < kSteps; ++i) {
			const float k = kMin * std::exp((i + 0.5f) * logStep);
			const float omega = Dispersion(k, data.Depth);
			const float omegaSlope = GroupVelocity(k, data.Depth, omega);
			const float sigma = omega <= peakOmega ? 0.07f : 0.09f;
			const float offset = omega - peakOmega;
			const float r = std::exp(-offset * offset / (2.0f * sigma * sigma * peakOmega * peakOmega));
			const float ratio = peakOmega / omega;
			const float jonswap = alpha * kGravity * kGravity / std::pow(omega, 5.0f) * std::exp(-1.25f * std::pow(ratio, 4.0f)) * std::pow(gamma, r);
			const float omegaH = omega * std::sqrt(data.Depth / kGravity);
			const float attenuation = omegaH <= 1.0f ? 0.5f * omegaH * omegaH : omegaH < 2.0f ? 1.0f - 0.5f * (2.0f - omegaH) * (2.0f - omegaH) :
			                                                                                    1.0f;
			const double energy = static_cast<double>(jonswap) * attenuation * omegaSlope * k * logStep;
			variance += energy;
			slopeVariance += energy * k * k;
		}
		waves.height[cascade] = 4.0f * std::sqrt(static_cast<float>(variance)) * data.Amplitude;
		waves.slope[cascade] = std::sqrt(static_cast<float>(slopeVariance)) * data.Amplitude;
	}
	waves.ripples = RippleSlopeVariance(data.WindSpeed, peakOmega, data.Cascades[kCascades - 1].KMax) * data.Amplitude * data.Amplitude;
	return waves;
}

float PhysicalWater::SignificantWaveHeight(const std::array<float, kCascades>& a_cascadeHeights)
{
	float sum = 0.0f;
	for (float height : a_cascadeHeights)
		sum += height * height;
	return std::sqrt(sum);
}

void PhysicalWater::UpdateWaveHeights()
{
	if (waveHeightValid && !SpectrumInputsDiffer(lastData, waveHeightData))
		return;
	cascadeWaves = MeasureCascades(lastData);
	significantWaveHeight = SignificantWaveHeight(cascadeWaves.height);
	seaWaves.ripples = cascadeWaves.ripples;
	waveHeightData = lastData;
	waveHeightValid = true;
	presetWavesValid.fill(false);
}

const PhysicalWater::WaveScales& PhysicalWater::PresetWaves(Preset a_preset)
{
	const auto index = static_cast<size_t>(a_preset);
	const float fetch = PhysicalWaterTypes::GetFetch(a_preset);
	if (!waveHeightValid || !(fetch < waveHeightData.Fetch))
		return seaWaves;
	if (presetWavesValid[index])
		return presetWaves[index];

	SimulationCB data = waveHeightData;
	data.Fetch = fetch;
	const CascadeWaves body = MeasureCascades(data);
	WaveScales& waves = presetWaves[index];
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade) {
		const float seaSlope = cascadeWaves.slope[cascade];
		const float seaHeight = cascadeWaves.height[cascade];
		waves.slope[cascade] = seaSlope > 0.0f ? std::min(body.slope[cascade] / seaSlope, kMaxSlopeScale) : 0.0f;
		waves.height[cascade] = seaHeight > 0.0f ? std::min(body.height[cascade] / seaHeight, 1.0f) : 0.0f;
	}
	waves.ripples = body.ripples;
	presetWavesValid[index] = true;
	return waves;
}

PhysicalWater::WaveScales PhysicalWater::CalmnessWaves(float a_calmness, float a_seaRipples)
{
	const float calmness = std::clamp(a_calmness, 0.0f, 1.0f);
	WaveScales waves{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade) {
		waves.slope[cascade] = std::pow(calmness, kCalmnessExponents[cascade]);
		waves.height[cascade] = waves.slope[cascade];
	}
	// Water sheltered from the wind is calm; its ripples weaken with its shortest waves
	const float finestSlope = waves.slope[kCascades - 1];
	waves.ripples = a_seaRipples * finestSlope * finestSlope;
	return waves;
}

float PhysicalWater::BodyWaveHeight(const WaveScales& a_waves) const
{
	std::array<float, kCascades> heights{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade)
		heights[cascade] = cascadeWaves.height[cascade] * a_waves.height[cascade];
	return SignificantWaveHeight(heights);
}

void PhysicalWater::SetupResources()
{
	auto createArray = [](DXGI_FORMAT format, uint32_t mips, uint32_t arraySize, bool renderTarget, const char* name) {
		D3D11_TEXTURE2D_DESC desc{
			.Width = kSize,
			.Height = kSize,
			.MipLevels = mips,
			.ArraySize = arraySize,
			.Format = format,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_UNORDERED_ACCESS | (renderTarget ? D3D11_BIND_RENDER_TARGET : 0u),
			.CPUAccessFlags = 0,
			.MiscFlags = mips > 1 ? static_cast<UINT>(D3D11_RESOURCE_MISC_GENERATE_MIPS) : 0u
		};
		auto texture = eastl::make_unique<Texture2D>(desc, name);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{ .Format = format };
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{ .Format = format };
		if (arraySize > 1) {
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
			srvDesc.Texture2DArray = { .MostDetailedMip = 0, .MipLevels = mips, .FirstArraySlice = 0, .ArraySize = arraySize };
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2DARRAY;
			uavDesc.Texture2DArray = { .MipSlice = 0, .FirstArraySlice = 0, .ArraySize = arraySize };
		} else {
			srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			srvDesc.Texture2D = { .MostDetailedMip = 0, .MipLevels = mips };
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D = { .MipSlice = 0 };
		}
		texture->CreateSRV(srvDesc);
		texture->CreateUAV(uavDesc);
		return texture;
	};

	texSpectrum = createArray(DXGI_FORMAT_R32G32B32A32_FLOAT, 1, kCascades, false, "PhysicalWater::Spectrum");
	texRowsAB = createArray(DXGI_FORMAT_R32G32B32A32_FLOAT, 1, kCascades, false, "PhysicalWater::RowsAB");
	texRowsCD = createArray(DXGI_FORMAT_R32G32B32A32_FLOAT, 1, kCascades, false, "PhysicalWater::RowsCD");
	texDisplacement = createArray(DXGI_FORMAT_R16G16B16A16_FLOAT, kMipLevels, kCascades, true, "PhysicalWater::Displacement0");
	texDisplacementPrevious = createArray(DXGI_FORMAT_R16G16B16A16_FLOAT, kMipLevels, kCascades, true, "PhysicalWater::Displacement1");
	texSlope = createArray(DXGI_FORMAT_R16G16B16A16_FLOAT, kMipLevels, kCascades, true, "PhysicalWater::Slope");
	texFoam = createArray(DXGI_FORMAT_R32_FLOAT, 1, kCascades, false, "PhysicalWater::Foam");
	texDebug = createArray(DXGI_FORMAT_R8G8B8A8_UNORM, 1, 1, false, "PhysicalWater::Debug");

	// Foam accumulates from its previous value, so it starts clear
	const float zero[4] = {};
	globals::d3d::context->ClearUnorderedAccessViewFloat(texFoam->uav.get(), zero);

	simulationCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<SimulationCB>(), "PhysicalWater::SimulationCB");
	waterCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<WaterCB>(), "PhysicalWater::WaterCB");
	// Water drawn before the first simulated frame keeps its vanilla normals
	waterCB->Update(WaterCB{});
	tessellationCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<TessellationCB>(), "PhysicalWater::TessellationCB");
	drawCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<DrawCB>(), "PhysicalWater::DrawCB");
	waterBodyCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<WaterBodyCB>(), "PhysicalWater::WaterBodyCB");
	// Until a draw names its water type, water keeps the water type's colours
	uploadedWaterBody = WaterBodyCB{};
	waterBodyCB->Update(*uploadedWaterBody);

	const D3D11_SAMPLER_DESC samplerDesc{
		.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR,
		.AddressU = D3D11_TEXTURE_ADDRESS_WRAP,
		.AddressV = D3D11_TEXTURE_ADDRESS_WRAP,
		.AddressW = D3D11_TEXTURE_ADDRESS_WRAP,
		.MipLODBias = 0.0f,
		.MaxAnisotropy = 1,
		.ComparisonFunc = D3D11_COMPARISON_NEVER,
		.BorderColor = { 0.0f, 0.0f, 0.0f, 0.0f },
		.MinLOD = 0.0f,
		.MaxLOD = D3D11_FLOAT32_MAX
	};
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&samplerDesc, displacementSampler.put()));
	Util::SetResourceName(displacementSampler.get(), "PhysicalWater::DisplacementSampler");

	D3D11_SAMPLER_DESC mirrorSamplerDesc = samplerDesc;
	mirrorSamplerDesc.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	mirrorSamplerDesc.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	mirrorSamplerDesc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	DX::ThrowIfFailed(globals::d3d::device->CreateSamplerState(&mirrorSamplerDesc, mirrorSampler.put()));
	Util::SetResourceName(mirrorSampler.get(), "PhysicalWater::MirrorSampler");

	CompileShaders();
	shallowWater.SetupResources();
	shoreWaves.SetupResources();
}

void PhysicalWater::ClearShaderCache()
{
	spectrumCS = nullptr;
	rowsCS = nullptr;
	columnsCS = nullptr;
	debugCS = nullptr;
	for (auto& shader : hullShaders)
		shader = nullptr;
	for (auto& shader : domainShaders)
		shader = nullptr;
	spectrumValid = false;
	CompileShaders();
	shallowWater.ClearShaderCache();
	shoreWaves.ClearShaderCache();
}

void PhysicalWater::CompileShaders()
{
	struct ShaderInfo
	{
		winrt::com_ptr<ID3D11ComputeShader>* shader;
		const wchar_t* path;
		std::vector<std::pair<const char*, const char*>> defines;
	};
	const ShaderInfo shaders[] = {
		{ &spectrumCS, L"Data\\Shaders\\PhysicalWater\\SpectrumCS.hlsl", {} },
		{ &rowsCS, L"Data\\Shaders\\PhysicalWater\\FFTCS.hlsl", { { "ROWS", "" } } },
		{ &columnsCS, L"Data\\Shaders\\PhysicalWater\\FFTCS.hlsl", { { "COLUMNS", "" } } },
		{ &debugCS, L"Data\\Shaders\\PhysicalWater\\DebugCS.hlsl", {} },
	};
	for (const auto& info : shaders) {
		if (auto shader = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(info.path, info.defines, "cs_5_0")))
			info.shader->attach(shader);
		else
			logger::error("[Physical Water] Failed to compile {}; water keeps its vanilla normals", stl::utf16_to_utf8(info.path).value_or(""));
	}
	mirror.CompileShaders();

	// The tessellation stages take the water vertex output, whose layout follows the water shaders' feature defines
	std::vector<std::string> featureDefines;
	for (auto* feature : Feature::GetFeatureList()) {
		if (!feature->loaded || !feature->HasShaderDefine(RE::BSShader::Type::Water))
			continue;
		featureDefines.emplace_back(feature->GetShaderDefineName());
		featureDefines.emplace_back();
		for (const auto& [name, value] : feature->GetShaderDefineOptions()) {
			featureDefines.emplace_back(name);
			featureDefines.emplace_back(value);
		}
	}
	for (size_t variant = 0; variant < static_cast<size_t>(TessellationVariant::Count); ++variant) {
		std::vector<std::pair<const char*, const char*>> defines;
		for (size_t i = 0; i + 1 < featureDefines.size(); i += 2)
			defines.emplace_back(featureDefines[i].c_str(), featureDefines[i + 1].empty() ? nullptr : featureDefines[i + 1].c_str());
		if (variant == static_cast<size_t>(TessellationVariant::Stencil))
			defines.emplace_back("STENCIL", nullptr);

		constexpr auto path = L"Data\\Shaders\\PhysicalWater\\Tessellation.hlsl";
		hullShaders[variant].attach(static_cast<ID3D11HullShader*>(Util::CompileShader(path, defines, "hs_5_0")));
		domainShaders[variant].attach(static_cast<ID3D11DomainShader*>(Util::CompileShader(path, defines, "ds_5_0")));
		if (!hullShaders[variant] || !domainShaders[variant]) {
			logger::error("[Physical Water] Failed to compile the {} displacement stages; that water stays flat", variant == static_cast<size_t>(TessellationVariant::Stencil) ? "stencil" : "surface");
			hullShaders[variant] = nullptr;
			domainShaders[variant] = nullptr;
		}
	}
}

bool PhysicalWater::ShadersReady() const
{
	return spectrumCS && rowsCS && columnsCS && texSlope;
}

PhysicalWater::SimulationCB PhysicalWater::BuildSimulationData(float deltaTime) const
{
	SimulationCB data{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade) {
		const float length = kCascadeLengths[cascade];
		// Each cascade hands the next one every wave with at least four crests across the next tile
		data.Cascades[cascade] = {
			.Length = length,
			.KMin = cascade == 0 ? 0.0f : 4.0f * 2.0f * kPi / length,
			.KMax = cascade + 1 < kCascades ? 4.0f * 2.0f * kPi / kCascadeLengths[cascade + 1] : kPi * kSize / length,
		};
	}

	float windStrength = 0.0f;
	float windAngle = 0.0f;
	if (auto sky = globals::game::sky; sky && sky->mode.get() == RE::Sky::Mode::kFull) {
		windStrength = std::clamp(sky->windSpeed, 0.0f, 1.0f);
		windAngle = sky->windAngle;
	}

	data.WindSpeed = std::max(settings.MinWindSpeed, windStrength * settings.WindSpeedScale);
	data.Fetch = settings.FetchKm * 1000.0f;
	data.Depth = settings.Depth;
	data.Swell = settings.Swell;
	data.WindDirection = { std::cos(windAngle), std::sin(windAngle) };
	data.PeakSharpening = settings.PeakSharpening;
	data.Amplitude = settings.WaveHeight;
	data.Time = static_cast<float>(std::fmod(simulationTime, static_cast<double>(kLoopPeriod)));
	data.LoopPeriod = kLoopPeriod;
	data.Choppiness = settings.Choppiness;
	data.FoamBias = settings.FoamCoverage;
	data.FoamDecay = std::exp(-deltaTime / std::max(settings.FoamLifetime, 0.01f));
	data.FoamGain = std::min(1.0f, deltaTime * 8.0f);
	data.DebugCascade = static_cast<uint>(std::clamp(debugCascade, 0, static_cast<int>(kCascades) - 1));
	data.DebugMode = static_cast<uint>(debugMode);
	data.DebugScale = debugHeightScale;
	return data;
}

void PhysicalWater::Prepass()
{
	if (!loaded)
		return;
	lastDrawStats = drawStats;
	drawStats = {};
	UpdateOptics();
	UpdateWaterTypes();

	const float timer = globals::state->timer;
	const float deltaTime = std::clamp(timer - lastTimer, 0.0f, 0.25f);
	lastTimer = timer;
	simulationTime += deltaTime;
	// Waterfalls are drawn by the Lighting shader, with or without the water's own shaders
	if (settings.DrawWaterfalls)
		waterfalls.Update(static_cast<float>(simulationTime));
	else
		waterfalls.Clear();
	if (!ShadersReady())
		return;

	// Only simulate while water is being drawn; the waves are a function of time, so
	// nothing is lost while they are off screen
	const uint32_t frame = globals::state->frameCount;
	if (frame - lastWaterFrame > 2u)
		return;
	if (lastSimulatedFrame == frame)
		return;
	// The previous displacement is last frame's only when the simulation ran then too
	const bool previousValid = displacementActive && simulated && lastSimulatedFrame == frame - 1;
	lastSimulatedFrame = frame;

	lastData = BuildSimulationData(deltaTime);
	UpdateWaveHeights();
	// The shore waves' travel times are measured at the open sea's period, which follows the sea slowly
	const float seaPeriod = ShorePeriod(significantWaveHeight);
	shorePeriod = shorePeriod > 0.0f ? shorePeriod + (seaPeriod - shorePeriod) * static_cast<float>(1.0 - std::exp(-deltaTime / kShorePeriodSmoothing)) : seaPeriod;
	if (settings.ShoreWaves && !showVanillaNormals)
		shoreWaves.Update(shorePeriod);
	else
		shoreWaves.Deactivate();
	displacementActive = settings.Displacement && !showVanillaNormals && !REL::Module::IsVR() && texDisplacementPrevious && tessellationCB && drawCB;
	// The stencil pass's motion vectors read where last frame's waves put the surface, so the two textures trade places
	// and this frame's waves overwrite the older one
	if (displacementActive && simulated)
		std::swap(texDisplacementPrevious, texDisplacement);
	RunSimulation();
	if (displacementActive)
		UpdateTessellationData(previousValid);
	// The last rapids draw left the cover bound (SetupGeometry); unbound while the simulation writes it
	auto context = globals::d3d::context;
	ID3D11ShaderResourceView* meshCover = nullptr;
	context->PSSetShaderResources(kMeshCoverSlot, 1, &meshCover);
	if (settings.ShallowWater && !showVanillaNormals)
		shallowWater.Update(deltaTime, settings.Whitewater, settings.RiverSpeed, settings.SimulateRapids);
	else
		shallowWater.Deactivate();

	WaterCB water{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade)
		water.CascadeScale[cascade] = { 1.0f / (kCascadeLengths[cascade] * kUnitsPerMetre), cascadeWaves.height[cascade], 0.0f, 0.0f };
	water.NormalStrength = settings.NormalStrength;
	water.Active = showVanillaNormals ? 0u : 1u;
	water.CrestScattering = settings.CrestScattering;
	water.ShoreFoam = settings.ShoreFoam;
	water.ShallowWindow = shallowWater.GetWindow();
	// Rivers drift their waves in seconds of game time, at the simulated current near the camera and at the flowmap's
	// direction and RiverSpeed beyond it, both per second, so the two meet without a seam. The clock loops after a
	// whole number of flow cycles.
	water.FlowClock = static_cast<float>(std::fmod(simulationTime, static_cast<double>(kLoopPeriod)));
	water.ShallowLevelBase = shallowWater.GetLevelBase();
	water.RiverSpeed = settings.RiverSpeed * kUnitsPerMetre;
	water.LightFlags = (settings.Caustics ? kLightCaustics : 0u) | (settings.LightShafts ? kLightShafts : 0u);
	water.ReflectionView = static_cast<uint32_t>(reflectionView);
	water.ShoreWindow = shoreWaves.GetWindow();
	waterCB->Update(water);
}

void PhysicalWater::UpdateTessellationData(uint32_t a_previousValid)
{
	const float fadeEnd = settings.DisplacementDistance * kUnitsPerMetre;
	const float waveBound = significantWaveHeight * kUnitsPerMetre * kDisplacementBound;
	// The shore waves grow to about twice the significant wave height before they break, and lean forward by up to a
	// share of their length where they start to grow
	float shoreHorizontal = 0.0f;
	float shoreVertical = 0.0f;
	if (shoreWaves.IsActive()) {
		const float length = std::max(shorePeriod, kMinShorePeriod) * std::sqrt(kGravity * kShoreReachDepth * significantWaveHeight);
		shoreHorizontal = (1.0f - kShoreMinStretch) * length / (2.0f * kPi) * kUnitsPerMetre;
		shoreVertical = kShoreGrowth * significantWaveHeight * kUnitsPerMetre;
	}
	const TessellationCB data{
		.TrianglePixels = settings.TrianglePixels,
		.MinSpacing = kMinVertexSpacing,
		.RenderHeight = Util::ConvertToDynamic({ 0.0f, static_cast<float>(globals::game::graphicsState->screenHeight) }).y,
		.FadeStart = fadeEnd * kFadeStartFraction,
		.FadeEnd = fadeEnd,
		.ShoreDepth = settings.ShoreDepth * kUnitsPerMetre,
		.MaxHorizontal = waveBound * std::max(settings.Choppiness, 0.0f) + shoreHorizontal,
		.MaxVertical = waveBound + shoreVertical,
		.PreviousValid = a_previousValid,
	};
	tessellationCB->Update(data);
}

void PhysicalWater::UpdateSpectrum(const SimulationCB& data)
{
	if (spectrumValid && !SpectrumInputsDiffer(data, builtSpectrum))
		return;

	auto context = globals::d3d::context;
	ID3D11UnorderedAccessView* uav = texSpectrum->uav.get();
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetShader(spectrumCS.get(), nullptr, 0);
	context->Dispatch(kSize / 8, kSize / 8, kCascades);

	uav = nullptr;
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	builtSpectrum = data;
	spectrumValid = true;
}

void PhysicalWater::RunSimulation()
{
	auto context = globals::d3d::context;
	globals::profiler->BeginPass("PhysicalWater::Simulate");

	simulationCB->Update(lastData);
	ID3D11Buffer* cb = simulationCB->CB();
	context->CSSetConstantBuffers(0, 1, &cb);

	UpdateSpectrum(lastData);

	{
		ID3D11ShaderResourceView* srvs[1] = { texSpectrum->srv.get() };
		ID3D11UnorderedAccessView* uavs[2] = { texRowsAB->uav.get(), texRowsCD->uav.get() };
		context->CSSetShaderResources(0, 1, srvs);
		context->CSSetUnorderedAccessViews(0, 2, uavs, nullptr);
		context->CSSetShader(rowsCS.get(), nullptr, 0);
		context->Dispatch(1, kSize, kCascades);
	}
	{
		ID3D11UnorderedAccessView* nullUavs[3] = {};
		context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
		ID3D11ShaderResourceView* srvs[2] = { texRowsAB->srv.get(), texRowsCD->srv.get() };
		ID3D11UnorderedAccessView* uavs[3] = { texDisplacement->uav.get(), texSlope->uav.get(), texFoam->uav.get() };
		context->CSSetShaderResources(0, 2, srvs);
		context->CSSetUnorderedAccessViews(0, 3, uavs, nullptr);
		context->CSSetShader(columnsCS.get(), nullptr, 0);
		context->Dispatch(1, kSize, kCascades);
	}
	{
		ID3D11ShaderResourceView* nullSrvs[2] = {};
		ID3D11UnorderedAccessView* nullUavs[3] = {};
		ID3D11Buffer* nullCb = nullptr;
		context->CSSetShaderResources(0, 2, nullSrvs);
		context->CSSetUnorderedAccessViews(0, 3, nullUavs, nullptr);
		context->CSSetConstantBuffers(0, 1, &nullCb);
		context->CSSetShader(nullptr, nullptr, 0);
	}

	// Mips average the slopes and their squares, so coarser mips carry the slope variance
	context->GenerateMips(texDisplacement->srv.get());
	context->GenerateMips(texSlope->srv.get());

	globals::profiler->EndPass();
	simulated = true;
}

void PhysicalWater::RenderDebugView()
{
	if (!debugCS || !texDebug || !simulated)
		return;

	auto context = globals::d3d::context;
	SimulationCB data = lastData;
	data.DebugCascade = static_cast<uint>(std::clamp(debugCascade, 0, static_cast<int>(kCascades) - 1));
	data.DebugMode = static_cast<uint>(debugMode);
	data.DebugScale = debugHeightScale;
	simulationCB->Update(data);

	ID3D11Buffer* cb = simulationCB->CB();
	ID3D11ShaderResourceView* srvs[2] = { texDisplacement->srv.get(), texSlope->srv.get() };
	ID3D11UnorderedAccessView* uav = texDebug->uav.get();
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetShaderResources(0, 2, srvs);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetShader(debugCS.get(), nullptr, 0);
	context->Dispatch(kSize / 8, kSize / 8, 1);

	ID3D11ShaderResourceView* nullSrvs[2] = {};
	ID3D11Buffer* nullCb = nullptr;
	uav = nullptr;
	context->CSSetShaderResources(0, 2, nullSrvs);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetConstantBuffers(0, 1, &nullCb);
	context->CSSetShader(nullptr, nullptr, 0);
}

void PhysicalWater::BindWaterResources()
{
	if (!loaded || !waterCB || !waterBodyCB)
		return;
	lastWaterFrame = globals::state->frameCount;

	auto context = globals::d3d::context;
	context->PSGetShaderResources(kSlopeSlot, 1, &savedSlope);
	context->PSGetShaderResources(kDisplacementSlot, 1, &savedDisplacement);
	context->PSGetConstantBuffers(kConstantBufferSlot, 1, &savedConstantBuffer);
	context->PSGetConstantBuffers(kWaterBodySlot, 1, &savedWaterBodyBuffer);
	context->PSGetShaderResources(kShallowSurfaceSlot, 1, &savedShallowSurface);
	context->PSGetShaderResources(kShallowCoverSlot, 1, &savedShallowCover);
	context->PSGetShaderResources(kShoreFieldSlot, 1, &savedShoreField);

	ID3D11ShaderResourceView* slope = texSlope->srv.get();
	ID3D11ShaderResourceView* displacement = texDisplacement->srv.get();
	ID3D11Buffer* cb = waterCB->CB();
	ID3D11Buffer* body = waterBodyCB->CB();
	context->PSSetShaderResources(kSlopeSlot, 1, &slope);
	context->PSSetShaderResources(kDisplacementSlot, 1, &displacement);
	context->PSSetConstantBuffers(kConstantBufferSlot, 1, &cb);
	context->PSSetConstantBuffers(kWaterBodySlot, 1, &body);
	ID3D11ShaderResourceView* shallow[2] = { shallowWater.GetSurfaceSRV(), shallowWater.GetCoverSRV() };
	static_assert(kShallowCoverSlot == kShallowSurfaceSlot + 1);
	context->PSSetShaderResources(kShallowSurfaceSlot, 2, shallow);
	ID3D11ShaderResourceView* shore = shoreWaves.GetFieldSRV();
	context->PSSetShaderResources(kShoreFieldSlot, 1, &shore);
	waterResourcesBound = true;
}

void PhysicalWater::RestoreWaterResources()
{
	if (!waterResourcesBound)
		return;

	auto context = globals::d3d::context;
	context->PSSetShaderResources(kSlopeSlot, 1, &savedSlope);
	context->PSSetShaderResources(kDisplacementSlot, 1, &savedDisplacement);
	context->PSSetConstantBuffers(kConstantBufferSlot, 1, &savedConstantBuffer);
	context->PSSetConstantBuffers(kWaterBodySlot, 1, &savedWaterBodyBuffer);
	context->PSSetShaderResources(kShallowSurfaceSlot, 1, &savedShallowSurface);
	context->PSSetShaderResources(kShallowCoverSlot, 1, &savedShallowCover);
	context->PSSetShaderResources(kShoreFieldSlot, 1, &savedShoreField);
	if (savedSlope)
		savedSlope->Release();
	if (savedDisplacement)
		savedDisplacement->Release();
	if (savedConstantBuffer)
		savedConstantBuffer->Release();
	if (savedWaterBodyBuffer)
		savedWaterBodyBuffer->Release();
	if (savedShallowSurface)
		savedShallowSurface->Release();
	if (savedShallowCover)
		savedShallowCover->Release();
	if (savedShoreField)
		savedShoreField->Release();
	savedSlope = nullptr;
	savedDisplacement = nullptr;
	savedConstantBuffer = nullptr;
	savedWaterBodyBuffer = nullptr;
	savedShallowSurface = nullptr;
	savedShallowCover = nullptr;
	savedShoreField = nullptr;
	waterResourcesBound = false;
}

PhysicalWater::CommonBufferData PhysicalWater::GetCommonBufferData() const
{
	CommonBufferData data{};
	data.FlowClock = static_cast<float>(std::fmod(simulationTime, static_cast<double>(kLoopPeriod)));
	if (loaded && shallowWater.IsActive() && settings.SimulateRapids) {
		data.ShallowWindow = shallowWater.GetWindow();
		data.ShallowLevelBase = shallowWater.GetLevelBase();
	}
	return data;
}

void PhysicalWater::SetupGeometry(RE::BSRenderPass* a_pass, bool a_effectShader)
{
	constexpr auto meshFlag = static_cast<uint32_t>(State::ExtraShaderDescriptors::ShallowWaterMesh);
	constexpr auto waterfallFlag = static_cast<uint32_t>(State::ExtraShaderDescriptors::Waterfall);
	auto& permutation = globals::state->permutationData;
	permutation.ExtraShaderDescriptor &= ~(meshFlag | waterfallFlag);
	if (!a_pass)
		return;
	if (shallowWater.ReplacesMesh(a_pass->geometry, a_pass->shaderProperty, a_effectShader)) {
		permutation.ExtraShaderDescriptor |= meshFlag;
		// The cover's slot is shared with landscape draws (kMeshCoverSlot), so it is bound for each rapids draw
		auto* meshCover = shallowWater.GetCoverSRV();
		globals::d3d::context->PSSetShaderResources(kMeshCoverSlot, 1, &meshCover);
	}
	if (!a_effectShader && settings.DrawWaterfalls) {
		const auto waterfall = waterfalls.Describe(a_pass);
		if (waterfall.kind != Waterfalls::Kind::None) {
			permutation.ExtraShaderDescriptor |= waterfallFlag;
			permutation.WaterfallData = { waterfall.lip, waterfall.kind == Waterfalls::Kind::Churn ? 1.0f : 0.0f, 0.0f, 0.0f };
		}
	}
}

void PhysicalWater::UpdateOptics()
{
	for (size_t channel = 0; channel < waterTint.size(); ++channel)
		waterTint[channel] = Util::ColorSpace::SRGBToLinear(settings.WaterTint[channel]);
	if (settings.Turbidity == opticsTurbidity)
		return;
	opticsTurbidity = settings.Turbidity;
	for (size_t index = 0; index < PhysicalWaterOptics::kPresetCount; ++index)
		presetOptics[index] = PhysicalWaterOptics::Compute(static_cast<Preset>(index), opticsTurbidity);
}

PhysicalWater::PresetPair PhysicalWater::GetPresets(const RE::TESWaterForm* a_form) const
{
	if (!settings.WaterTypePresets.empty()) {
		if (const auto chosen = settings.WaterTypePresets.find(PhysicalWaterTypes::GetKey(a_form)); chosen != settings.WaterTypePresets.end()) {
			const auto preset = static_cast<Preset>(chosen->second);
			return { preset, preset };
		}
	}
	return { PhysicalWaterTypes::GetAutomaticPreset(a_form, false), PhysicalWaterTypes::GetAutomaticPreset(a_form, true) };
}

void PhysicalWater::UpdateWaterTypes()
{
	formPresets.clear();
	drawPresets.clear();
	drawWater.clear();
	cellWater.clear();
	nearbyWaterTypes.clear();
	distantPresets = { Preset::WaterType, Preset::WaterType };
	hasSeaLevel = false;

	auto* waterSystem = RE::TESWaterSystem::GetSingleton();
	if (!waterSystem)
		return;

	// The player's worldspace, which TESWaterSystem::worldSpace does not always hold
	const RE::TESWorldSpace* worldSpace = nullptr;
	if (!Util::IsInterior()) {
		const auto* player = RE::PlayerCharacter::GetSingleton();
		worldSpace = player ? player->GetWorldspace() : nullptr;
		if (!worldSpace)
			worldSpace = waterSystem->worldSpace;
	}

	RE::BSSpinLockGuard guard(waterSystem->lock);
	for (const auto& object : waterSystem->waterObjects) {
		if (!object || !object->shape || !object->waterType)
			continue;
		if (const auto* property = object->shape->GetGeometryRuntimeData().shaderProperty.get())
			drawPresets[property] = PresetsOf(object->waterType);
	}
	if (worldSpace) {
		seaLevel = worldSpace->GetDefaultWaterHeight();
		hasSeaLevel = true;
		if (auto* distantWater = worldSpace->lodWater ? worldSpace->lodWater : worldSpace->worldWater)
			distantPresets = PresetsOf(distantWater);

		// Each loaded cell's water, of its own water type or else the worldspace's
		const auto* tes = globals::game::tes;
		if (const auto* grid = tes ? tes->gridCells : nullptr) {
			for (uint32_t x = 0; x < grid->length; ++x) {
				for (uint32_t y = 0; y < grid->length; ++y) {
					auto* cell = grid->GetCell(x, y);
					if (!cell || !cell->IsAttached() || cell->cellFlags.none(RE::TESObjectCELL::Flag::kHasWater))
						continue;
					const auto* coordinates = cell->GetCoordinates();
					const auto* extraWater = cell->extraList.GetByType<RE::ExtraCellWaterType>();
					auto* waterType = extraWater && extraWater->water ? extraWater->water : worldSpace->worldWater;
					if (!coordinates || !waterType)
						continue;
					cellWater.push_back({ coordinates->cellX, coordinates->cellY, cell->GetExteriorWaterHeight(), PresetsOf(waterType) });
				}
			}
		}
	}
}

const PhysicalWater::PresetPair& PhysicalWater::PresetsOf(RE::TESWaterForm* a_form)
{
	const auto [entry, added] = formPresets.try_emplace(a_form);
	if (added) {
		entry->second = GetPresets(a_form);
		nearbyWaterTypes.push_back(a_form);
	}
	return entry->second;
}

const PhysicalWater::PresetPair& PhysicalWater::GetDrawPresets(const RE::BSRenderPass* a_pass)
{
	const auto [entry, added] = drawWater.try_emplace(a_pass->geometry);
	if (added) {
		DrawWater& water = entry->second;
		const RE::NiPoint3 center = a_pass->geometry ? a_pass->geometry->worldBound.center : RE::NiPoint3{};
		int32_t cellX = 0;
		int32_t cellY = 0;
		Util::WorldToCell(center, cellX, cellY);
		const auto cell = std::find_if(cellWater.begin(), cellWater.end(), [&](const CellWater& a_cell) {
			return a_cell.x == cellX && a_cell.y == cellY && std::abs(center.z - a_cell.level) < kCellWaterTolerance;
		});
		// A loaded cell's water plane draws its cell's water type. A water object names a single mesh while every loaded
		// cell draws its own plane, so the cell is asked first.
		if (a_pass->geometry && cell != cellWater.end())
			water = { cell->presets, WaterSource::Cell };
		else if (const auto found = drawPresets.find(a_pass->shaderProperty); found != drawPresets.end())
			water = { found->second, WaterSource::Loaded };
		// Unified Water's tiles replace the distant water, each with the water type of the cells it covers
		else if (auto* waterType = UnifiedWater::GetTileWaterType(a_pass->geometry))
			water = { PresetsOf(waterType), WaterSource::Tile };
		else
			water = { distantPresets, WaterSource::Distant };
	}
	drawStats.sources[static_cast<size_t>(entry->second.source)]++;
	return entry->second.presets;
}

void PhysicalWater::SetDrawWaterBody(const RE::BSRenderPass* a_pass)
{
	drawWaves = {};
	drawShore = {};
	mirrorDraw = false;
	if (!waterResourcesBound || !waterBodyCB || !a_pass)
		return;
	if (a_pass->geometry) {
		const auto& bound = a_pass->geometry->worldBound;
		mirror.NoteWaterDraw(bound);
		mirrorDraw = mirror.Covers(bound) && mirror.GetSRV();
	}
	const PresetPair& presets = GetDrawPresets(a_pass);
	const bool atSeaLevel = hasSeaLevel && a_pass->geometry && std::abs(a_pass->geometry->worldBound.center.z - seaLevel) < kSeaLevelTolerance;
	const Preset preset = presets[atSeaLevel ? 1 : 0];
	const auto index = static_cast<size_t>(preset);
	drawStats.presets[index]++;

	WaterBodyCB data{};
	// Each water body keeps its own shore clock: the presets by preset, the water types without one by their waves
	uint64_t shoreKey = index;
	if (preset == Preset::WaterType) {
		// The water type's first noise amplitude, which the vanilla pixel shader reads as NormalsAmplitude.x
		const auto* material = a_pass->shaderProperty ? static_cast<const RE::BSWaterShaderMaterial*>(a_pass->shaderProperty->material) : nullptr;
		const float calmness = material ? material->amplitudeA[0] / settings.ReferenceAmplitude : 1.0f;
		drawWaves = CalmnessWaves(calmness, cascadeWaves.ripples);
		shoreKey = (uint64_t{ 1 } << 32) | std::bit_cast<uint32_t>(calmness);
	} else {
		const auto optics = PhysicalWaterOptics::Dye(presetOptics[index], waterTint);
		data.DeepAlbedo = float4(optics.deepAlbedo[0], optics.deepAlbedo[1], optics.deepAlbedo[2], 1.0f);
		data.Beam = float4(optics.beam[0], optics.beam[1], optics.beam[2], 0.0f);
		data.Diffuse = float4(optics.diffuse[0], optics.diffuse[1], optics.diffuse[2], 0.0f);
		drawWaves = PresetWaves(preset);
	}
	static_assert(kCascades == 3, "the water body's waves fill three components");
	data.WaveSlope = float4(drawWaves.slope[0], drawWaves.slope[1], drawWaves.slope[2], drawWaves.ripples);
	data.WaveHeight = float4(drawWaves.height[0], drawWaves.height[1], drawWaves.height[2], 0.0f);
	data.WaterTint = float4(waterTint[0], waterTint[1], waterTint[2], 0.0f);
	drawShore = AdvanceShoreClock(shoreKey, BodyWaveHeight(drawWaves));
	data.Shore = float4(drawShore.x, drawShore.y, drawShore.z, 0.0f);
	data.Mirror = mirrorDraw ? float4(1.0f, static_cast<float>(mirror.GetValidFaces()), mirror.GetLodOffset(), mirror.IsPlanar() ? 1.0f : 0.0f) : float4{};
	if (mirrorDraw && mirror.IsPlanar()) {
		// The draw's positions are relative to its camera origin, the planar view's to its own
		const float4& drawOrigin = globals::game::frameBufferCached.data.CameraPosAdjust;
		const float4& planarOrigin = mirror.GetPlanarOrigin();
		data.MirrorOrigin = float4(drawOrigin.x - planarOrigin.x, drawOrigin.y - planarOrigin.y, drawOrigin.z - planarOrigin.z, mirror.GetPlanarRowScale());
		data.MirrorViewProj = mirror.GetPlanarViewProj();
	}

	if (uploadedWaterBody && std::memcmp(&*uploadedWaterBody, &data, sizeof(data)) == 0)
		return;
	uploadedWaterBody = data;
	waterBodyCB->Update(data);
}

float4 PhysicalWater::AdvanceShoreClock(uint64_t a_key, float a_waveHeight)
{
	const float period = ShorePeriod(a_waveHeight);
	const uint32_t frame = globals::state->frameCount;
	auto [entry, added] = shoreClocks.try_emplace(a_key);
	ShoreClock& clock = entry->second;
	if (added) {
		clock.time = simulationTime;
		clock.period = period;
		clock.frame = frame;
	} else if (clock.frame != frame) {
		// The waves come ashore once a period, a period that follows the body's waves slowly, so each crest moves on
		// smoothly when the wind changes
		const double elapsed = std::max(simulationTime - clock.time, 0.0);
		clock.period += (period - clock.period) * static_cast<float>(1.0 - std::exp(-elapsed / kShorePeriodSmoothing));
		const double advance = elapsed / clock.period;
		clock.phase = std::fmod(clock.phase + advance, kShorePhaseLoop);
		// Motion vectors follow the crests from last frame, if the body was drawn then
		clock.previousPhase = clock.frame + 1 == frame ? clock.phase - advance : clock.phase;
		clock.time = simulationTime;
		clock.frame = frame;
	}
	return float4(static_cast<float>(clock.phase), clock.period, a_waveHeight, static_cast<float>(clock.previousPhase));
}

PhysicalWater::TessellationVariant PhysicalWater::GetTessellationVariant(uint32_t a_pixelDescriptor)
{
	// Flowmapped water stays flat: its waves drift with the current in the pixel shader, which the displacement does not follow
	if ((a_pixelDescriptor & static_cast<uint32_t>(SIE::ShaderCache::WaterShaderFlags::Flowmap)) != 0)
		return TessellationVariant::None;
	const uint32_t technique = (a_pixelDescriptor & kWaterTechniqueMask) >> kWaterTechniqueShift;
	if (technique <= kUnderwaterTechnique)
		return TessellationVariant::Surface;
	if (technique == kStencilTechnique)
		return TessellationVariant::Stencil;
	return TessellationVariant::None;
}

bool PhysicalWater::DisplacementReady() const
{
	return loaded && displacementActive && simulated;
}

bool PhysicalWater::IsDrawShaderValid() const
{
	auto state = globals::state;
	if (!state->currentShader)
		return false;
	auto shaderCache = globals::shaderCache;
	const auto* vertexShader = shaderCache->GetVertexShader(*state->currentShader, state->modifiedVertexDescriptor);
	const auto* pixelShader = shaderCache->GetPixelShader(*state->currentShader, state->modifiedPixelDescriptor);
	if (!vertexShader || !pixelShader)
		return false;

	auto context = globals::d3d::context;
	winrt::com_ptr<ID3D11VertexShader> boundVertex;
	winrt::com_ptr<ID3D11PixelShader> boundPixel;
	context->VSGetShader(boundVertex.put(), nullptr, nullptr);
	context->PSGetShader(boundPixel.put(), nullptr, nullptr);
	return boundVertex.get() == reinterpret_cast<ID3D11VertexShader*>(vertexShader->shader) &&
	       boundPixel.get() == reinterpret_cast<ID3D11PixelShader*>(pixelShader->shader);
}

void PhysicalWater::BeginWaterDraw(const RE::BSRenderPass* a_pass)
{
	EndWaterDraw();
	if (techniqueVariant == TessellationVariant::None || !DisplacementReady() || !a_pass || !a_pass->shaderProperty)
		return;
	const auto passes = static_cast<DisplacedPasses>(displacedPasses);
	if ((passes == DisplacedPasses::SurfaceOnly && techniqueVariant == TessellationVariant::Stencil) ||
		(passes == DisplacedPasses::StencilOnly && techniqueVariant == TessellationVariant::Surface))
		return;
	const auto variant = static_cast<size_t>(techniqueVariant);
	if (!hullShaders[variant] || !domainShaders[variant])
		return;

	// The waves SetDrawWaterBody found for this draw, so the surface and stencil passes displace alike and match the
	// shading. Mirrors PhysicalWater::GetSurface.
	const auto& heights = drawWaves.height;
	if (std::ranges::all_of(heights, [](float a_height) { return a_height <= 0.0f; }))
		return;
	drawCB->Update(DrawCB{ .WaveHeight = float4(heights[0], heights[1], heights[2], 0.0f), .Shore = drawShore });
	drawActive = true;
}

void PhysicalWater::ApplyDrawState()
{
	if (mirrorDraw && !mirrorBound) {
		// The mirror takes its slot for this draw only, and what the slot held goes back after it
		auto context = globals::d3d::context;
		mirrorSlot = mirror.IsPlanar() ? kReflectionTexSlot : kCubeMapSlot;
		context->PSGetShaderResources(mirrorSlot, 1, savedMirrorSlot.put());
		context->PSGetSamplers(kMirrorSamplerSlot, 1, savedMirrorSampler.put());
		ID3D11ShaderResourceView* view = mirror.GetSRV();
		context->PSSetShaderResources(mirrorSlot, 1, &view);
		ID3D11SamplerState* sampler = mirrorSampler.get();
		context->PSSetSamplers(kMirrorSamplerSlot, 1, &sampler);
		mirrorBound = true;
	}
	if (!drawActive || stagesBound)
		return;
	auto context = globals::d3d::context;
	if (globals::game::shadowState->GetRuntimeData().topology != REX::W32::D3D_PRIMITIVE_TOPOLOGY_TRIANGLELIST || !IsDrawShaderValid()) {
		drawStats.rejected++;
		drawActive = false;
		return;
	}
	drawStats.displaced++;

	// The domain stage projects the waves through the draw's own transforms (the vertex shader's PerGeometry at
	// b2), so they move with the rest point it projected; the per-frame buffer at b12 supplies the camera position
	// and projection
	winrt::com_ptr<ID3D11Buffer> geometryBuffer;
	winrt::com_ptr<ID3D11Buffer> frameBuffer;
	context->VSGetConstantBuffers(kPerGeometrySlot, 1, geometryBuffer.put());
	context->VSGetConstantBuffers(12, 1, frameBuffer.put());

	const auto variant = static_cast<size_t>(techniqueVariant);
	ID3D11Buffer* tessellation = tessellationCB->CB();
	ID3D11Buffer* frame12 = frameBuffer.get();
	ID3D11Buffer* domainBuffers[3] = { tessellation, drawCB->CB(), geometryBuffer.get() };
	ID3D11Buffer* water = waterCB->CB();
	ID3D11ShaderResourceView* domainResources[4] = { texDisplacement->srv.get(), texDisplacementPrevious->srv.get(), Util::GetCurrentSceneDepthSRV(), shoreWaves.GetFieldSRV() };
	static_assert(kDomainShoreFieldSlot == 3, "the shore field follows the domain stage's other resources");
	ID3D11SamplerState* sampler = displacementSampler.get();

	context->HSSetConstantBuffers(0, 1, &tessellation);
	context->HSSetConstantBuffers(12, 1, &frame12);
	context->DSSetConstantBuffers(0, 3, domainBuffers);
	context->DSSetConstantBuffers(kConstantBufferSlot, 1, &water);
	context->DSSetConstantBuffers(12, 1, &frame12);
	context->DSSetShaderResources(0, 4, domainResources);
	context->DSSetSamplers(0, 1, &sampler);
	// Ice Cover's frozen lakes and the snow line that freezes them, so the waves stop on frozen water
	// (PhysicalWater/IceCalm.hlsli): the feature data, and the snow map the pixel stage reads (SnowCover::BindSnow)
	if (globals::features::snowCover.loaded) {
		ID3D11Buffer* featureData = globals::state->featureDataCB->CB();
		context->DSSetConstantBuffers(kDomainFeatureDataSlot, 1, &featureData);
		winrt::com_ptr<ID3D11ShaderResourceView> snowMap;
		context->PSGetShaderResources(kDomainSnowMapSlot, 1, snowMap.put());
		ID3D11ShaderResourceView* snowView = snowMap.get();
		context->DSSetShaderResources(kDomainSnowMapSlot, 1, &snowView);
	}
	context->HSSetShader(hullShaders[variant].get(), nullptr, 0);
	context->DSSetShader(domainShaders[variant].get(), nullptr, 0);
	context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_3_CONTROL_POINT_PATCHLIST);

	if (showWireframe) {
		context->RSGetState(savedRasterizer.put());
		D3D11_RASTERIZER_DESC desc{ .FillMode = D3D11_FILL_SOLID, .CullMode = D3D11_CULL_BACK, .DepthClipEnable = TRUE };
		if (savedRasterizer)
			savedRasterizer->GetDesc(&desc);
		desc.FillMode = D3D11_FILL_WIREFRAME;
		wireframeRasterizer = nullptr;
		if (SUCCEEDED(globals::d3d::device->CreateRasterizerState(&desc, wireframeRasterizer.put())))
			context->RSSetState(wireframeRasterizer.get());
	}
	stagesBound = true;
}

void PhysicalWater::EndWaterDraw()
{
	drawActive = false;
	if (mirrorBound) {
		ID3D11ShaderResourceView* view = savedMirrorSlot.get();
		globals::d3d::context->PSSetShaderResources(mirrorSlot, 1, &view);
		ID3D11SamplerState* sampler = savedMirrorSampler.get();
		globals::d3d::context->PSSetSamplers(kMirrorSamplerSlot, 1, &sampler);
		savedMirrorSlot = nullptr;
		savedMirrorSampler = nullptr;
		mirrorBound = false;
	}
	if (!stagesBound)
		return;
	stagesBound = false;

	auto context = globals::d3d::context;
	ID3D11Buffer* nullBuffers[3] = {};
	ID3D11ShaderResourceView* nullViews[4] = {};
	ID3D11SamplerState* nullSampler = nullptr;
	context->HSSetShader(nullptr, nullptr, 0);
	context->DSSetShader(nullptr, nullptr, 0);
	context->HSSetConstantBuffers(0, 1, nullBuffers);
	context->HSSetConstantBuffers(12, 1, nullBuffers);
	context->DSSetConstantBuffers(0, 3, nullBuffers);
	context->DSSetConstantBuffers(kConstantBufferSlot, 1, nullBuffers);
	context->DSSetConstantBuffers(12, 1, nullBuffers);
	context->DSSetShaderResources(0, 4, nullViews);
	context->DSSetConstantBuffers(kDomainFeatureDataSlot, 1, nullBuffers);
	context->DSSetShaderResources(kDomainSnowMapSlot, 1, nullViews);
	context->DSSetSamplers(0, 1, &nullSampler);
	context->IASetPrimitiveTopology(static_cast<D3D11_PRIMITIVE_TOPOLOGY>(globals::game::shadowState->GetRuntimeData().topology));
	if (wireframeRasterizer) {
		context->RSSetState(savedRasterizer.get());
		savedRasterizer = nullptr;
		wireframeRasterizer = nullptr;
	}
}

void PhysicalWater::PostPostLoad()
{
	stl::write_vfunc<0x2, Hooks::BSWaterShader_SetupTechnique>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x3, Hooks::BSWaterShader_RestoreTechnique>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x6, Hooks::BSWaterShader_SetupGeometry>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x7, Hooks::BSWaterShader_RestoreGeometry>(RE::VTABLE_BSWaterShader[0]);
	WaterMirror::InstallHooks();
	logger::info("[Physical Water] Installed hooks");
}

bool PhysicalWater::Hooks::BSWaterShader_SetupTechnique::thunk(RE::BSShader* This, uint32_t Technique)
{
	const bool ok = func(This, Technique);
	auto& singleton = globals::features::physicalWater;
	singleton.techniqueVariant = ok ? GetTessellationVariant(globals::state->currentPixelDescriptor) : TessellationVariant::None;
	if (ok)
		singleton.BindWaterResources();
	return ok;
}

void PhysicalWater::Hooks::BSWaterShader_RestoreTechnique::thunk(RE::BSShader* This, uint32_t Technique)
{
	auto& singleton = globals::features::physicalWater;
	singleton.EndWaterDraw();
	singleton.mirrorDraw = false;
	singleton.techniqueVariant = TessellationVariant::None;
	singleton.RestoreWaterResources();
	func(This, Technique);
}

void PhysicalWater::Hooks::BSWaterShader_SetupGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	func(This, Pass, RenderFlags);
	auto& singleton = globals::features::physicalWater;
	singleton.SetDrawWaterBody(Pass);
	singleton.BeginWaterDraw(Pass);
}

void PhysicalWater::Hooks::BSWaterShader_RestoreGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	auto& singleton = globals::features::physicalWater;
	singleton.EndWaterDraw();
	singleton.mirrorDraw = false;
	func(This, Pass, RenderFlags);
}
