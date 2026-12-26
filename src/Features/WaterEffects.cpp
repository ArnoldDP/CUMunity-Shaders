#include "WaterEffects.h"

#include <DDSTextureLoader.h>

#include "Utils/D3D.h"
#include "Utils/UI.h"
#include "Utils/WorldCamera.h"

#define I18N_KEY_PREFIX "feature.water_effects."

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	WaterEffects::Settings,
	Underwater,
	Clarity,
	ColorShift,
	DepthDarkening,
	ShaftIntensity,
	ShaftLength,
	ShaftSteps)

namespace
{
	constexpr float kMinClarity = 0.25f;
	constexpr float kMaxClarity = 4.0f;
	constexpr float kMaxShaftIntensity = 4.0f;
	constexpr float kMinShaftLength = 256.0f;
	constexpr float kMaxShaftLength = 8192.0f;
	constexpr uint32_t kMaxShaftSteps = 32;
}

void WaterEffects::SetupResources()
{
	auto device = globals::d3d::device;
	auto context = globals::d3d::context;

	winrt::com_ptr<ID3D11Resource> causticsTexture;
	DirectX::CreateDDSTextureFromFile(device, context, L"Data\\Shaders\\WaterEffects\\watercaustics.dds", causticsTexture.put(), causticsView.put());
	Util::SetResourceName(causticsTexture.get(), "WaterEffects::Caustics");
	Util::SetResourceName(causticsView.get(), "WaterEffects::Caustics SRV");
}

void WaterEffects::Prepass()
{
	auto context = globals::d3d::context;
	auto srv = causticsView.get();
	context->PSSetShaderResources(65, 1, &srv);
}

bool WaterEffects::HasShaderDefine(RE::BSShader::Type)
{
	return true;
}

WaterEffects::PerFrame WaterEffects::GetCommonBufferData() const
{
	PerFrame data;
	if (Util::WorldCameraData camera{}; Util::GetWorldCameraData(camera)) {
		cameraEye = { camera.posAdjust.x, camera.posAdjust.y, camera.posAdjust.z, 0.0f };
		cameraViewProjInverse = camera.viewProj.Invert();
		hasCamera = true;
	}
	data.Underwater = settings.Underwater && causticsView && hasCamera ? 1u : 0u;
	data.EyePosition = cameraEye;
	data.ViewProjInverse = cameraViewProjInverse;
	data.Clarity = settings.Clarity;
	data.ColorShift = settings.ColorShift;
	data.DepthDarkening = settings.DepthDarkening;
	data.ShaftIntensity = settings.ShaftIntensity;
	data.ShaftLength = settings.ShaftLength;
	data.ShaftSteps = settings.ShaftSteps;
	// The height the engine picks its underwater pass from. The player's own water height is cleared between physics steps while swimming.
	if (const auto* water = RE::TESWaterSystem::GetSingleton()) {
		const float height = water->underwaterHeight;
		if (std::isfinite(height) && std::abs(height) < RE::NI_INFINITY)
			data.SurfaceHeight = height;
	}
	return data;
}

void WaterEffects::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("underwater"), "Underwater Look"), &settings.Underwater);
	Util::HoverTip(T(TKEY("underwater_tooltip"), "Replaces the flat underwater fog with water that absorbs colour with distance, red first, grows darker with depth below the surface, and carries sun shafts down from the waves."));

	Util::DisableGuard disabled(!settings.Underwater);

	ImGui::SliderFloat(T(TKEY("clarity"), "Clarity"), &settings.Clarity, kMinClarity, kMaxClarity, "%.2f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	Util::HoverTip(T(TKEY("clarity_tooltip"), "How far you can see underwater, relative to each water type's own fog distance. 1 matches the vanilla fog range."));

	ImGui::SliderFloat(T(TKEY("color_shift"), "Colour Loss"), &settings.ColorShift, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	Util::HoverTip(T(TKEY("color_shift_tooltip"), "How much faster red and orange fade than blue and green with distance. 0 fades every colour evenly."));

	ImGui::SliderFloat(T(TKEY("depth_darkening"), "Depth Darkening"), &settings.DepthDarkening, 0.0f, 2.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	Util::HoverTip(T(TKEY("depth_darkening_tooltip"), "How much light the water absorbs on its way down, so deep floors and the water around them grow darker and bluer. 0 lights every depth the same."));

	ImGui::SliderFloat(T(TKEY("shaft_intensity"), "Sun Shafts"), &settings.ShaftIntensity, 0.0f, kMaxShaftIntensity, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	Util::HoverTip(T(TKEY("shaft_intensity_tooltip"), "Brightness of the rippling shafts of sunlight that fall through the water from the waves. Brightest looking toward the sun. 0 turns them off."));

	ImGui::SliderFloat(T(TKEY("shaft_length"), "Shaft Distance"), &settings.ShaftLength, kMinShaftLength, kMaxShaftLength, "%.0f", ImGuiSliderFlags_AlwaysClamp | ImGuiSliderFlags_Logarithmic);
	Util::HoverTip(T(TKEY("shaft_length_tooltip"), "How far from the camera sun shafts are traced, in game units."));

	int steps = static_cast<int>(settings.ShaftSteps);
	if (ImGui::SliderInt(T(TKEY("shaft_steps"), "Shaft Quality"), &steps, 4, static_cast<int>(kMaxShaftSteps), "%d", ImGuiSliderFlags_AlwaysClamp))
		settings.ShaftSteps = static_cast<uint32_t>(steps);
	Util::HoverTip(T(TKEY("shaft_steps_tooltip"), "Samples per pixel along each view ray. More gives smoother shafts at a higher cost underwater."));
}

void WaterEffects::LoadSettings(json& o_json)
{
	settings = o_json;
	const Settings defaults{};
	auto sanitize = [](float& a_value, float a_default, float a_min, float a_max) {
		a_value = std::clamp(std::isfinite(a_value) ? a_value : a_default, a_min, a_max);
	};
	sanitize(settings.Clarity, defaults.Clarity, kMinClarity, kMaxClarity);
	sanitize(settings.ColorShift, defaults.ColorShift, 0.0f, 1.0f);
	sanitize(settings.DepthDarkening, defaults.DepthDarkening, 0.0f, 2.0f);
	sanitize(settings.ShaftIntensity, defaults.ShaftIntensity, 0.0f, kMaxShaftIntensity);
	sanitize(settings.ShaftLength, defaults.ShaftLength, kMinShaftLength, kMaxShaftLength);
	settings.ShaftSteps = std::clamp(settings.ShaftSteps, 4u, kMaxShaftSteps);
}

void WaterEffects::SaveSettings(json& o_json)
{
	o_json = settings;
}

void WaterEffects::RestoreDefaultSettings()
{
	settings = {};
}

#undef I18N_KEY_PREFIX
