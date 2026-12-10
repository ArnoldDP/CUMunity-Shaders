#include "PhysicalWater.h"

#include "Globals.h"
#include "I18n/I18n.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/DebugSection.h"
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
	Displacement,
	TrianglePixels,
	DisplacementDistance,
	ShoreDepth,
	ShoreFoam)

namespace
{
	constexpr float kPi = 3.14159265f;
	constexpr float kGravity = 9.81f;

	/** @brief Mirrors Dispersion in Simulation.hlsli. */
	float Dispersion(float k, float depth)
	{
		return std::sqrt(kGravity * k * std::tanh(std::min(k * depth, 20.0f)));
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
		ImGui::Text("%s", T(TKEY("reference_amplitude_tooltip"), "Vanilla noise amplitude of the open sea water type.\nWater types with a lower amplitude, such as ponds and puddles, get proportionally calmer waves.\nRaise it if your water mod uses larger amplitudes."));

	ImGui::SeparatorText(T(TKEY("surface_shading"), "Shading"));

	ImGui::SliderFloat(T(TKEY("foam_coverage"), "Foam Coverage"), &settings.FoamCoverage, -0.5f, 1.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("foam_coverage_tooltip"), "How far the waves must fold over before they break into foam. Higher values give more foam."));

	ImGui::SliderFloat(T(TKEY("foam_lifetime"), "Foam Lifetime"), &settings.FoamLifetime, 0.05f, 20.0f, T(TKEY("seconds_format"), "%.1f s"), ImGuiSliderFlags_Logarithmic);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("foam_lifetime_tooltip"), "How long foam takes to fade after a wave breaks."));

	ImGui::SliderFloat(T(TKEY("shore_foam"), "Shore Foam"), &settings.ShoreFoam, 0.0f, 2.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("shore_foam_tooltip"), "Foam where waves break in shallow water. Higher values let them break in deeper water, widening the surf.\nWaves break once they are taller than about four fifths of the water depth, so calm water has little surf."));

	ImGui::SliderFloat(T(TKEY("crest_scattering"), "Crest Scattering"), &settings.CrestScattering, 0.0f, 4.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("crest_scattering_tooltip"), "Sunlight shining through thin wave crests when you look toward the sun."));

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
			ImGui::Text("%s", T(TKEY("shore_depth_tooltip"), "Water depth over which waves grow to full height, so they stay off the shore.\n0 lets them reach full height everywhere."));
	}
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
	const auto cascadeHeights = CascadeWaveHeights(data);
	ImGui::Text(T(TKEY("debug_wave_height"), "Significant wave height: %.2f m"), SignificantWaveHeight(cascadeHeights));
	ImGui::Text(T(TKEY("debug_cascade_wave_heights"), "Per cascade: %.2f, %.2f, %.2f m"), cascadeHeights[0], cascadeHeights[1], cascadeHeights[2]);
	ImGui::Text(T(TKEY("debug_status"), "Simulation: %s"), !ShadersReady() ? T(TKEY("debug_status_failed"), "shaders failed to compile") : simulated ? T(TKEY("debug_status_running"), "running") :
																																					   T(TKEY("debug_status_idle"), "idle, no water drawn"));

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
}

#undef I18N_KEY_PREFIX

std::array<float, PhysicalWater::kCascades> PhysicalWater::CascadeWaveHeights(const SimulationCB& data)
{
	const auto [alpha, peakOmega] = SeaState(data);
	const float gamma = std::max(data.PeakSharpening, 1.0f);

	std::array<float, kCascades> heights{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade) {
		// The cascade's band of wavenumbers, from its longest representable wave
		const auto& band = data.Cascades[cascade];
		const float kMin = std::max(band.KMin, 2.0f * kPi / band.Length);
		const float omegaMin = Dispersion(kMin, data.Depth);
		const float omegaMax = Dispersion(band.KMax, data.Depth);
		if (!(omegaMax > omegaMin))
			continue;

		// Integrate S(w) Phi(w) on a logarithmic grid; directional spreading integrates to one
		constexpr int kSteps = 1024;
		const float logStep = std::log(omegaMax / omegaMin) / kSteps;
		double variance = 0.0;
		for (int i = 0; i < kSteps; ++i) {
			const float omega = omegaMin * std::exp((i + 0.5f) * logStep);
			const float sigma = omega <= peakOmega ? 0.07f : 0.09f;
			const float offset = omega - peakOmega;
			const float r = std::exp(-offset * offset / (2.0f * sigma * sigma * peakOmega * peakOmega));
			const float ratio = peakOmega / omega;
			const float jonswap = alpha * kGravity * kGravity / std::pow(omega, 5.0f) * std::exp(-1.25f * std::pow(ratio, 4.0f)) * std::pow(gamma, r);
			const float omegaH = omega * std::sqrt(data.Depth / kGravity);
			const float attenuation = omegaH <= 1.0f ? 0.5f * omegaH * omegaH : omegaH < 2.0f ? 1.0f - 0.5f * (2.0f - omegaH) * (2.0f - omegaH) :
			                                                                                    1.0f;
			variance += jonswap * attenuation * omega * logStep;
		}
		heights[cascade] = 4.0f * std::sqrt(static_cast<float>(variance)) * data.Amplitude;
	}
	return heights;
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
	cascadeWaveHeights = CascadeWaveHeights(lastData);
	significantWaveHeight = SignificantWaveHeight(cascadeWaveHeights);
	waveHeightData = lastData;
	waveHeightValid = true;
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
	texDisplacement = createArray(DXGI_FORMAT_R16G16B16A16_FLOAT, kMipLevels, kCascades, true, "PhysicalWater::Displacement");
	texDisplacementPrevious = createArray(DXGI_FORMAT_R16G16B16A16_FLOAT, kMipLevels, kCascades, true, "PhysicalWater::DisplacementPrevious");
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

	CompileShaders();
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
	if (!ShadersReady())
		return;

	const float timer = globals::state->timer;
	const float deltaTime = std::clamp(timer - lastTimer, 0.0f, 0.25f);
	lastTimer = timer;
	simulationTime += deltaTime;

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
	displacementActive = settings.Displacement && !showVanillaNormals && !REL::Module::IsVR() && texDisplacementPrevious && tessellationCB && drawCB;
	// The stencil pass's motion vectors read where last frame's waves put the surface
	if (displacementActive && simulated)
		globals::d3d::context->CopyResource(texDisplacementPrevious->resource.get(), texDisplacement->resource.get());
	RunSimulation();
	if (displacementActive)
		UpdateTessellationData(previousValid);

	WaterCB water{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade)
		water.CascadeScale[cascade] = { 1.0f / (kCascadeLengths[cascade] * kUnitsPerMetre), 1.0f, kCalmnessExponents[cascade], cascadeWaveHeights[cascade] };
	water.NormalStrength = settings.NormalStrength;
	water.ReferenceAmplitude = settings.ReferenceAmplitude;
	water.Active = showVanillaNormals ? 0u : 1u;
	water.CrestScattering = settings.CrestScattering;
	water.ShoreFoam = settings.ShoreFoam;
	waterCB->Update(water);
}

void PhysicalWater::UpdateTessellationData(uint32_t a_previousValid)
{
	const float fadeEnd = settings.DisplacementDistance * kUnitsPerMetre;
	const float waveBound = significantWaveHeight * kUnitsPerMetre * kDisplacementBound;
	const TessellationCB data{
		.TrianglePixels = settings.TrianglePixels,
		.MinSpacing = kMinVertexSpacing,
		.RenderHeight = Util::ConvertToDynamic({ 0.0f, static_cast<float>(globals::game::graphicsState->screenHeight) }).y,
		.FadeStart = fadeEnd * kFadeStartFraction,
		.FadeEnd = fadeEnd,
		.ShoreDepth = settings.ShoreDepth * kUnitsPerMetre,
		.MaxHorizontal = waveBound * std::max(settings.Choppiness, 0.0f),
		.MaxVertical = waveBound,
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
	if (!loaded || !waterCB)
		return;
	lastWaterFrame = globals::state->frameCount;

	auto context = globals::d3d::context;
	context->PSGetShaderResources(kSlopeSlot, 1, &savedSlope);
	context->PSGetShaderResources(kDisplacementSlot, 1, &savedDisplacement);
	context->PSGetConstantBuffers(kConstantBufferSlot, 1, &savedConstantBuffer);

	ID3D11ShaderResourceView* slope = texSlope->srv.get();
	ID3D11ShaderResourceView* displacement = texDisplacement->srv.get();
	ID3D11Buffer* cb = waterCB->CB();
	context->PSSetShaderResources(kSlopeSlot, 1, &slope);
	context->PSSetShaderResources(kDisplacementSlot, 1, &displacement);
	context->PSSetConstantBuffers(kConstantBufferSlot, 1, &cb);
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
	if (savedSlope)
		savedSlope->Release();
	if (savedDisplacement)
		savedDisplacement->Release();
	if (savedConstantBuffer)
		savedConstantBuffer->Release();
	savedSlope = nullptr;
	savedDisplacement = nullptr;
	savedConstantBuffer = nullptr;
	waterResourcesBound = false;
}

PhysicalWater::TessellationVariant PhysicalWater::GetTessellationVariant(uint32_t a_pixelDescriptor)
{
	// Flowmapped water keeps its flow normals, so it stays flat until rivers have their own simulation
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

	// The water type's first noise amplitude is the pixel shader's NormalsAmplitude.x; the stencil pass's pixel shader
	// has no material buffer, so both passes read it here and displace alike. Mirrors PhysicalWater::GetSurface.
	const auto* material = static_cast<const RE::BSWaterShaderMaterial*>(a_pass->shaderProperty->material);
	if (!material)
		return;
	const float calmness = std::clamp(material->amplitudeA[0] / settings.ReferenceAmplitude, 0.0f, 1.0f);
	if (calmness <= 0.0f)
		return;
	drawCB->Update(DrawCB{ .Calmness = calmness });
	drawActive = true;
}

void PhysicalWater::ApplyDrawState()
{
	if (!drawActive || stagesBound)
		return;
	auto context = globals::d3d::context;
	if (globals::game::shadowState->GetRuntimeData().topology != D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST || !IsDrawShaderValid()) {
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
	ID3D11ShaderResourceView* domainResources[3] = { texDisplacement->srv.get(), texDisplacementPrevious->srv.get(), Util::GetCurrentSceneDepthSRV() };
	ID3D11SamplerState* sampler = displacementSampler.get();

	context->HSSetConstantBuffers(0, 1, &tessellation);
	context->HSSetConstantBuffers(12, 1, &frame12);
	context->DSSetConstantBuffers(0, 3, domainBuffers);
	context->DSSetConstantBuffers(kConstantBufferSlot, 1, &water);
	context->DSSetConstantBuffers(12, 1, &frame12);
	context->DSSetShaderResources(0, 3, domainResources);
	context->DSSetSamplers(0, 1, &sampler);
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
	if (!stagesBound)
		return;
	stagesBound = false;

	auto context = globals::d3d::context;
	ID3D11Buffer* nullBuffers[3] = {};
	ID3D11ShaderResourceView* nullViews[3] = {};
	ID3D11SamplerState* nullSampler = nullptr;
	context->HSSetShader(nullptr, nullptr, 0);
	context->DSSetShader(nullptr, nullptr, 0);
	context->HSSetConstantBuffers(0, 1, nullBuffers);
	context->HSSetConstantBuffers(12, 1, nullBuffers);
	context->DSSetConstantBuffers(0, 3, nullBuffers);
	context->DSSetConstantBuffers(kConstantBufferSlot, 1, nullBuffers);
	context->DSSetConstantBuffers(12, 1, nullBuffers);
	context->DSSetShaderResources(0, 3, nullViews);
	context->DSSetSamplers(0, 1, &nullSampler);
	context->IASetPrimitiveTopology(globals::game::shadowState->GetRuntimeData().topology);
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
	singleton.techniqueVariant = TessellationVariant::None;
	singleton.RestoreWaterResources();
	func(This, Technique);
}

void PhysicalWater::Hooks::BSWaterShader_SetupGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	func(This, Pass, RenderFlags);
	globals::features::physicalWater.BeginWaterDraw(Pass);
}

void PhysicalWater::Hooks::BSWaterShader_RestoreGeometry::thunk(RE::BSShader* This, RE::BSRenderPass* Pass, uint32_t RenderFlags)
{
	globals::features::physicalWater.EndWaterDraw();
	func(This, Pass, RenderFlags);
}
