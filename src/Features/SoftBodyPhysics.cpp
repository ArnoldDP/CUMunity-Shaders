#include "SoftBodyPhysics.h"

#include "Globals.h"
#include "Profiler.h"
#include "SoftBodyPhysics/Perf.h"

#include <ShlObj.h>
#include "SoftBodyPhysics/Config.h"
#include "SoftBodyPhysics/SoftBody.h"
#include "SoftBodyPhysics/Xpbd.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	SoftBodyPhysics::Settings,
	Enabled,
	Contact,
	Solver,
	Travel,
	Firmness,
	Grip,
	MaxBodies,
	Range,
	BreastWeight,
	BreastDamping,
	BreastSag,
	ButtWeight,
	ButtDamping,
	BellyWeight,
	BellyDamping,
	ThighWeight,
	ThighDamping)

SOMBody::Config& SOMBody::Config::Get()
{
	static Config singleton;
	return singleton;
}

std::filesystem::path SOMBody::CacheDir()
{
	static const std::filesystem::path dir = [] {
		std::filesystem::path found;
		PWSTR local = nullptr;
		if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local)) && local)
			found = std::filesystem::path(local) / "Bottled Shaders" / "Soft Body Cache";
		CoTaskMemFree(local);
		return found;
	}();
	return dir;
}

namespace
{
	constexpr auto kZones = static_cast<std::size_t>(SOMBody::Perf::Zone::Count);
	std::array<std::atomic<long long>, kZones> zoneTicks{};
	std::array<std::atomic<float>, kZones> zoneMs{};
}

void SOMBody::Perf::EndFrame()
{
	LARGE_INTEGER frequency;
	QueryPerformanceFrequency(&frequency);
	for (std::size_t i = 0; i < kZones; ++i) {
		const float ms = static_cast<float>(zoneTicks[i].exchange(0)) * 1000.0f / static_cast<float>(frequency.QuadPart);
		const float was = zoneMs[i].load();
		zoneMs[i].store(was + (ms - was) * 0.03f);
	}
}

float SOMBody::Perf::FrameMs(Zone a_zone)
{
	return zoneMs[static_cast<std::size_t>(a_zone)].load();
}

SOMBody::Perf::Scope::Scope(Zone a_zone) :
	zone(a_zone)
{
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	start = now.QuadPart;
	// The profiler times one pass at a time, so only the outermost zone is a pass.
	if (a_zone == Zone::SoftDraw && globals::profiler) {
		globals::profiler->BeginPass("SoftBodyPhysics::Gather");
		timed = true;
	}
}

namespace
{
	void NextPass(std::string_view a_name)
	{
		if (!globals::profiler)
			return;
		globals::profiler->EndPass();
		globals::profiler->BeginPass(a_name);
	}
}

void SOMBody::Perf::GpuStart(ID3D11DeviceContext*, const char*)
{
	NextPass("SoftBodyPhysics::Step");
}

void SOMBody::Perf::GpuEnd(ID3D11DeviceContext*, Gpu a_section)
{
	switch (a_section) {
	case Gpu::Prep:
		NextPass("SoftBodyPhysics::Modes");
		break;
	case Gpu::Material:
		NextPass("SoftBodyPhysics::Contact");
		break;
	case Gpu::Diagnostics:
		NextPass("SoftBodyPhysics::Smooth");
		break;
	case Gpu::Smooth:
		NextPass("SoftBodyPhysics::Place");
		break;
	case Gpu::Place:
		NextPass("SoftBodyPhysics::Normals");
		break;
	case Gpu::Turn:
		NextPass("SoftBodyPhysics::Finish");
		break;
	default:
		break;
	}
}

SOMBody::Perf::Scope::~Scope()
{
	if (timed)
		globals::profiler->EndPass();
	LARGE_INTEGER now;
	QueryPerformanceCounter(&now);
	zoneTicks[static_cast<std::size_t>(zone)] += now.QuadPart - start;
}

void SoftBodyPhysics::Apply()
{
	const auto finite = [](float a_value, float a_fallback) { return std::isfinite(a_value) ? a_value : a_fallback; };
	settings.MaxBodies = std::clamp(settings.MaxBodies, 1, 8);
	settings.Solver = std::clamp(settings.Solver, 0, 1);
	settings.Travel = std::clamp(finite(settings.Travel, 8.0f), 2.0f, 20.0f);
	settings.Firmness = std::clamp(finite(settings.Firmness, 15.0f), 0.0f, 60.0f);
	settings.Grip = std::clamp(finite(settings.Grip, 0.1f), 0.0f, 1.0f);
	settings.Range = std::clamp(finite(settings.Range, 1500.0f), 300.0f, 5000.0f);
	settings.BreastWeight = std::clamp(finite(settings.BreastWeight, 1.0f), 0.25f, 4.0f);
	settings.BreastDamping = std::clamp(finite(settings.BreastDamping, 1.4f), 0.25f, 4.0f);
	settings.BreastSag = std::clamp(finite(settings.BreastSag, 3.0f), 1.0f, 6.0f);
	settings.ButtWeight = std::clamp(finite(settings.ButtWeight, 1.0f), 0.25f, 4.0f);
	settings.ButtDamping = std::clamp(finite(settings.ButtDamping, 1.0f), 0.25f, 4.0f);
	settings.BellyWeight = std::clamp(finite(settings.BellyWeight, 1.0f), 0.25f, 4.0f);
	settings.BellyDamping = std::clamp(finite(settings.BellyDamping, 1.0f), 0.25f, 4.0f);
	settings.ThighWeight = std::clamp(finite(settings.ThighWeight, 1.0f), 0.0f, 4.0f);
	settings.ThighDamping = std::clamp(finite(settings.ThighDamping, 1.0f), 0.25f, 4.0f);

	auto& config = SOMBody::Config::Get();
	config.nearby = settings.Enabled && !standalone;
	config.contact = config.contactModes = settings.Contact;
	config.maxBodies = static_cast<float>(settings.MaxBodies);
	config.xpbd = settings.Solver == 1;
	config.travel = settings.Travel * 0.01f;
	config.firmness = settings.Firmness;
	config.grip = settings.Grip;
	config.range = settings.Range;
	config.breastWeight = settings.BreastWeight;
	config.breastDamping = settings.BreastDamping;
	config.breastSag = settings.BreastSag;
	config.buttWeight = settings.ButtWeight;
	config.buttDamping = settings.ButtDamping;
	config.bellyWeight = settings.BellyWeight;
	config.bellyDamping = settings.BellyDamping;
	config.thighWeight = settings.ThighWeight;
	config.thighDamping = settings.ThighDamping;
}

void SoftBodyPhysics::RestoreDefaultSettings()
{
	settings = {};
	Apply();
}

void SoftBodyPhysics::LoadSettings(json& o_json)
{
	try {
		settings = o_json;
	} catch (const std::exception& e) {
		logger::warn("[Soft Body Physics] Settings not read ({}); defaults used", e.what());
		settings = {};
	}
	Apply();
}

void SoftBodyPhysics::SaveSettings(json& o_json)
{
	o_json = settings;
}

void SoftBodyPhysics::DataLoaded()
{
	// The plugin this came from does the same work through the same hooks; two of them on one body would fight over its vertices.
	standalone = GetModuleHandleW(L"SOMBodyPhysics.dll") != nullptr;
	if (standalone) {
		logger::warn("[Soft Body Physics] SOMBodyPhysics.dll is loaded: this feature stays off. Remove that plugin to use it.");
		Apply();
		return;
	}
	GpuSoftBody::Install();
	installed = true;
	Apply();
}

void SoftBodyPhysics::GameReset()
{
	if (installed)
		GpuSoftBody::Forget();
}

void SoftBodyPhysics::Reset()
{
	if (installed) {
		SOMBody::Xpbd::NewFrame();
		GpuSoftBody::OnPresent();
		SOMBody::Perf::EndFrame();
	}
}

#define I18N_KEY_PREFIX "feature.soft_body_physics."

void SoftBodyPhysics::DrawSettings()
{
	if (standalone) {
		Util::Text::WrappedSecondary("%s", T(TKEY("standalone"), "The SOMBody Physics plugin is installed as well. It does the same work, so this feature stays off. Remove SOMBodyPhysics.dll and restart to use it."));
		return;
	}

	bool changed = false;
	changed |= ImGui::Checkbox(T(TKEY("enabled"), "Soft bodies"), &settings.Enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enabled_tooltip"), "Nude bodies near the camera get soft breasts, butt and belly. Each body shape is prepared once in the background, which can take a minute the first time, and is kept on disk after that. Until it is ready the body is drawn as usual."));
	}
	{
		auto disabled = Util::DisableGuard(!settings.Enabled);
		changed |= ImGui::SliderInt(T(TKEY("max_bodies"), "Bodies at once"), &settings.MaxBodies, 1, 8, "%d", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("max_bodies_tooltip"), "How many bodies are simulated at the same time: the player first, then whoever is nearest the camera. Each costs GPU time every frame."));
		}
		changed |= ImGui::SliderFloat(T(TKEY("range"), "Range"), &settings.Range, 300.0f, 5000.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("range_tooltip"), "Game units from the camera within which a body is taken up. A body is let go a quarter further out, so it does not flicker at the edge."));
		}
		ImGui::SeparatorText(T(TKEY("breasts"), "Breasts"));
		ImGui::PushID("breasts");
		changed |= ImGui::SliderFloat(T(TKEY("weight"), "Weight"), &settings.BreastWeight, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat(T(TKEY("damping"), "Damping"), &settings.BreastDamping, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat(T(TKEY("sag"), "Sag"), &settings.BreastSag, 1.0f, 6.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("%s", T(TKEY("sag_tooltip"), "How much further the breasts settle when a pose is held (leaning, lying down) than they move in a bounce. 1 is no extra."));
		ImGui::PopID();
		ImGui::SeparatorText(T(TKEY("butt"), "Butt"));
		ImGui::PushID("butt");
		changed |= ImGui::SliderFloat(T(TKEY("weight"), "Weight"), &settings.ButtWeight, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat(T(TKEY("damping"), "Damping"), &settings.ButtDamping, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::PopID();
		ImGui::SeparatorText(T(TKEY("belly"), "Belly"));
		ImGui::PushID("belly");
		changed |= ImGui::SliderFloat(T(TKEY("weight"), "Weight"), &settings.BellyWeight, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		changed |= ImGui::SliderFloat(T(TKEY("damping"), "Damping"), &settings.BellyDamping, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::PopID();
		ImGui::SeparatorText(T(TKEY("thighs"), "Thighs"));
		ImGui::PushID("thighs");
		changed |= ImGui::SliderFloat(T(TKEY("weight"), "Weight"), &settings.ThighWeight, 0.0f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		if (ImGui::IsItemHovered())
			ImGui::SetTooltip("%s", T(TKEY("thigh_weight_tooltip"), "How fleshy the thighs are: heavier thighs trail their bones further and slower. 0 turns the thighs' motion off."));
		changed |= ImGui::SliderFloat(T(TKEY("damping"), "Damping"), &settings.ThighDamping, 0.25f, 4.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::PopID();
		Util::Text::WrappedSecondary("%s", T(TKEY("weight_help"), "Weight and damping are against measured tissue: 1 is as measured. Heavier flesh swings slower and further and sags more. Lower weight or higher damping calms the motion."));

		ImGui::SeparatorText(T(TKEY("experimental"), "Experimental"));
		changed |= ImGui::Checkbox(T(TKEY("contact"), "Hands and bodies press the flesh"), &settings.Contact);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("contact_tooltip"), "Hands, limbs and nearby actors push and dent the soft parts. Unfinished: it can jitter where something rests against the body."));
		}
		const char* solvers[] = { T(TKEY("solver_modal"), "Modal"), T(TKEY("solver_xpbd"), "XPBD") };
		changed |= ImGui::Combo(T(TKEY("solver"), "Solver"), &settings.Solver, solvers, IM_ARRAYSIZE(solvers));
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("solver_tooltip"), "Modal moves each soft part by its lowest natural modes, solved once per body shape. XPBD solves the flesh's tetrahedra directly every frame, in small substeps: more GPU time, and contact is part of the solve. Switch between them to compare on the same body."));
		}
		{
			auto xpbdOnly = Util::DisableGuard(settings.Solver != 1);
			changed |= ImGui::SliderFloat(T(TKEY("travel"), "Travel"), &settings.Travel, 2.0f, 20.0f, "%.0f cm", ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s", T(TKEY("travel_tooltip"), "XPBD only: how far the flesh can swing from its pose. It moves freely up to half of this, then ever more stiffly; flesh near the bone moves a third as far."));
			}
			changed |= ImGui::SliderFloat(T(TKEY("firmness"), "Firmness"), &settings.Firmness, 0.0f, 60.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s", T(TKEY("firmness_tooltip"), "XPBD only: how much each part keeps its own shape as a whole. Higher: a hand pushes the whole breast or cheek aside, and it jiggles less; lower: it dents and ripples more. 0 turns it off."));
			}
			changed |= ImGui::SliderFloat(T(TKEY("grip"), "Grip"), &settings.Grip, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s", T(TKEY("grip_tooltip"), "XPBD only: how much the flesh is carried along by a hand sliding over it. 0 slides freely; higher drags the skin with the hand."));
			}
		}
	}
	if (changed)
		Apply();
}

void SoftBodyPhysics::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section)
		return;
	if (!installed) {
		ImGui::Text("%s", T(TKEY("debug_not_installed"), "Not running."));
		return;
	}
	ImGui::Text(T(TKEY("debug_bodies"), "Bodies held: %d"), GpuSoftBody::BodyCount());
	{
		const auto sp = GpuSoftBody::LastSpringStats();
		ImGui::Text(T(TKEY("debug_springs"), "Bone springs: %d shapes uploaded, %d with XPBD picked, %d with XPBD running; %d bones sprung"), sp.uploads, sp.wanted, sp.ran, sp.bones);
		ImGui::Text(T(TKEY("debug_springs_move"), "  largest offset now %.2f, peak %.2f (units); fastest sprung bone %.0f units/s"), sp.offset, sp.peak, sp.boneSpeed);
	}
	if (const auto xs = SOMBody::Xpbd::LastStats(); xs.shaderFailed) {
		ImGui::Text("%s", T(TKEY("debug_xpbd_failed"), "XPBD shaders failed to compile: the modal solver is used."));
	} else if (xs.bodies > 0) {
		ImGui::Text(T(TKEY("debug_xpbd"), "XPBD: %u shapes, %u coarse points, %u tetrahedra, %u colours, %u substeps"), xs.bodies, xs.coarsePoints, xs.tets, xs.colours, xs.substeps);
	}
	{
		auto& dc = SOMBody::Config::Get();
		ImGui::Checkbox(T(TKEY("debug_cores"), "XPBD: deep press pushes breast springs"), &dc.dbgCores);
		ImGui::SliderFloat(T(TKEY("debug_substeps"), "XPBD: substeps per second"), &dc.dbgSubstepRate, 120.0f, 960.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("debug_lattice"), "XPBD: lattice points per part (not breasts)"), &dc.dbgLattice, 200.0f, 1400.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		ImGui::SliderFloat(T(TKEY("debug_lattice_breast"), "XPBD: lattice points per breast"), &dc.dbgLatticeBreast, 200.0f, 1400.0f, "%.0f", ImGuiSliderFlags_AlwaysClamp);
		if (Util::Button(T(TKEY("debug_rebuild"), "Rebuild bodies (applies lattice points)"))) GpuSoftBody::Forget();
	}
	{
		using Zone = SOMBody::Perf::Zone;
		const float total = SOMBody::Perf::FrameMs(Zone::SoftDraw), capsules = SOMBody::Perf::FrameMs(Zone::Capsules), bones = SOMBody::Perf::FrameMs(Zone::Bones);
		const float modes = SOMBody::Perf::FrameMs(Zone::Modes), passes = SOMBody::Perf::FrameMs(Zone::Passes), state = SOMBody::Perf::FrameMs(Zone::State);
		ImGui::SeparatorText(T(TKEY("debug_cpu"), "CPU time a frame, all bodies (ms)"));
		ImGui::Text(T(TKEY("debug_cpu_update"), "Update: %.3f"), total);
		ImGui::Text(T(TKEY("debug_cpu_capsules"), "  Gathering what can press them: %.3f"), capsules);
		ImGui::Text(T(TKEY("debug_cpu_bones"), "  Reading and uploading bones: %.3f"), bones);
		ImGui::Text(T(TKEY("debug_cpu_modes"), "  Stepping modes, checking what is near: %.3f"), modes);
		ImGui::Text(T(TKEY("debug_cpu_passes"), "  Issuing compute passes: %.3f"), passes);
		ImGui::Text(T(TKEY("debug_cpu_state"), "  Reading the game's state to keep: %.3f"), state);
		ImGui::Text(T(TKEY("debug_cpu_rest"), "  The rest (buffer copies, constants): %.3f"), std::max(total - capsules - bones - modes - passes - state, 0.0f));
		ImGui::Text(T(TKEY("debug_cpu_present"), "Once-a-frame bookkeeping: %.3f"), SOMBody::Perf::FrameMs(Zone::SoftPresent));
	}
	if (const auto building = GpuSoftBody::Progress(); building.count > 0) {
		const char* stage = building.stage == 0 ? T(TKEY("debug_stage_cage"), "building the cage") : T(TKEY("debug_stage_modes"), "solving the motion");
		ImGui::Text(T(TKEY("debug_building"), "Preparing %d: %s, %.0f s"), building.count, stage, building.seconds);
	} else {
		ImGui::Text("%s", T(TKEY("debug_idle"), "Nothing being prepared."));
	}
}

#undef I18N_KEY_PREFIX
