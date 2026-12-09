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
	CrestScattering)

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

	ImGui::SliderFloat(T(TKEY("crest_scattering"), "Crest Scattering"), &settings.CrestScattering, 0.0f, 4.0f, "%.2f");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("crest_scattering_tooltip"), "Sunlight shining through thin wave crests when you look toward the sun."));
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
	ImGui::Text(T(TKEY("debug_wave_height"), "Significant wave height: %.2f m"), SignificantWaveHeight(data));
	ImGui::Text(T(TKEY("debug_status"), "Simulation: %s"), !ShadersReady() ? T(TKEY("debug_status_failed"), "shaders failed to compile") : simulated ? T(TKEY("debug_status_running"), "running") :
																																					   T(TKEY("debug_status_idle"), "idle, no water drawn"));

	ImGui::Checkbox(T(TKEY("show_vanilla_normals"), "Show Vanilla Normals"), &showVanillaNormals);
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("show_vanilla_normals_tooltip"), "Shades water with its vanilla noise normals instead of the simulation, for comparison."));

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

float PhysicalWater::SignificantWaveHeight(const SimulationCB& data)
{
	const auto [alpha, peakOmega] = SeaState(data);
	const float gamma = std::max(data.PeakSharpening, 1.0f);
	const float omegaMin = Dispersion(2.0f * kPi / kCascadeLengths[0], data.Depth);
	const float omegaMax = Dispersion(kPi * kSize / kCascadeLengths[kCascades - 1], data.Depth);

	// Integrate S(w) Phi(w) on a logarithmic grid; directional spreading integrates to one
	constexpr int kSteps = 2048;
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
	return 4.0f * std::sqrt(static_cast<float>(variance)) * data.Amplitude;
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

	CompileShaders();
}

void PhysicalWater::ClearShaderCache()
{
	spectrumCS = nullptr;
	rowsCS = nullptr;
	columnsCS = nullptr;
	debugCS = nullptr;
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
	if (!loaded || !ShadersReady())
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
	lastSimulatedFrame = frame;

	lastData = BuildSimulationData(deltaTime);
	RunSimulation();

	WaterCB water{};
	for (uint32_t cascade = 0; cascade < kCascades; ++cascade)
		water.CascadeScale[cascade] = { 1.0f / (kCascadeLengths[cascade] * kUnitsPerMetre), 1.0f, kCalmnessExponents[cascade], 0.0f };
	water.NormalStrength = settings.NormalStrength;
	water.ReferenceAmplitude = settings.ReferenceAmplitude;
	water.Active = showVanillaNormals ? 0u : 1u;
	water.CrestScattering = settings.CrestScattering;
	waterCB->Update(water);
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
	context->PSGetConstantBuffers(kConstantBufferSlot, 1, &savedConstantBuffer);

	ID3D11ShaderResourceView* slope = texSlope->srv.get();
	ID3D11Buffer* cb = waterCB->CB();
	context->PSSetShaderResources(kSlopeSlot, 1, &slope);
	context->PSSetConstantBuffers(kConstantBufferSlot, 1, &cb);
	waterResourcesBound = true;
}

void PhysicalWater::RestoreWaterResources()
{
	if (!waterResourcesBound)
		return;

	auto context = globals::d3d::context;
	context->PSSetShaderResources(kSlopeSlot, 1, &savedSlope);
	context->PSSetConstantBuffers(kConstantBufferSlot, 1, &savedConstantBuffer);
	if (savedSlope)
		savedSlope->Release();
	if (savedConstantBuffer)
		savedConstantBuffer->Release();
	savedSlope = nullptr;
	savedConstantBuffer = nullptr;
	waterResourcesBound = false;
}

void PhysicalWater::PostPostLoad()
{
	stl::write_vfunc<0x2, Hooks::BSWaterShader_SetupTechnique>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x3, Hooks::BSWaterShader_RestoreTechnique>(RE::VTABLE_BSWaterShader[0]);
	logger::info("[Physical Water] Installed hooks");
}

bool PhysicalWater::Hooks::BSWaterShader_SetupTechnique::thunk(RE::BSShader* This, uint32_t Technique)
{
	const bool ok = func(This, Technique);
	if (ok)
		globals::features::physicalWater.BindWaterResources();
	return ok;
}

void PhysicalWater::Hooks::BSWaterShader_RestoreTechnique::thunk(RE::BSShader* This, uint32_t Technique)
{
	globals::features::physicalWater.RestoreWaterResources();
	func(This, Technique);
}
