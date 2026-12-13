#include "WaterReflectionCubemapFix.h"

#include "Features/PhysicalWater.h"
#include "Globals.h"
#include "State.h"
#include "Utils/D3D.h"

namespace
{
	/** @brief Times each reflection cubemap render on the CPU and, with timestamp queries read back a few frames later, on the GPU. */
	class CubemapTimer
	{
	public:
		/** @brief Starts timing one render; renders issued while every query slot is still in flight go untimed on the GPU. */
		void Begin(ID3D11DeviceContext* a_context, uint a_frame)
		{
			cpuStart = std::chrono::steady_clock::now();
			open = nullptr;
			if (!Create())
				return;
			Slot& slot = slots[next];
			if (slot.pending)
				return;
			a_context->Begin(slot.disjoint.get());
			a_context->End(slot.begin.get());
			slot.frame = a_frame;
			open = &slot;
		}

		void End(ID3D11DeviceContext* a_context)
		{
			window.cpuMs += std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - cpuStart).count();
			++window.renders;
			if (!open)
				return;
			a_context->End(open->end.get());
			a_context->End(open->disjoint.get());
			open->pending = true;
			open = nullptr;
			next = (next + 1) % kSlots;
		}

		/** @brief Adds the GPU times that finished to the open window, and publishes the window once it spans a second. */
		void Collect(ID3D11DeviceContext* a_context, uint a_frame)
		{
			// Queries finish in the order they were issued, so reading stops at the first one still in flight
			for (size_t offset = 0; offset < kSlots; ++offset) {
				Slot& slot = slots[(next + offset) % kSlots];
				if (!slot.pending)
					continue;
				D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
				UINT64 begin = 0;
				UINT64 end = 0;
				if (a_context->GetData(slot.disjoint.get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
					a_context->GetData(slot.begin.get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK ||
					a_context->GetData(slot.end.get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK)
					break;
				slot.pending = false;
				if (disjoint.Disjoint || disjoint.Frequency == 0 || end < begin)
					continue;
				if (slot.frame != gpuFrame) {
					window.gpuPeak = std::max(window.gpuPeak, gpuFrameMs);
					gpuFrame = slot.frame;
					gpuFrameMs = 0.0;
				}
				const double milliseconds = static_cast<double>(end - begin) * 1000.0 / static_cast<double>(disjoint.Frequency);
				gpuFrameMs += milliseconds;
				window.gpuMs += milliseconds;
				window.gpuMeasured = true;
			}

			const auto now = std::chrono::steady_clock::now();
			if (window.startFrame == UINT32_MAX) {
				window = Window{ .start = now, .startFrame = a_frame };
				return;
			}
			const double seconds = std::chrono::duration<double>(now - window.start).count();
			if (seconds < 1.0)
				return;
			const double frames = std::max(1.0, static_cast<double>(a_frame - window.startFrame));
			cost.cpuMsPerFrame = static_cast<float>(window.cpuMs / frames);
			cost.gpuMsPerFrame = static_cast<float>(window.gpuMs / frames);
			cost.gpuMsPeak = static_cast<float>(std::max(window.gpuPeak, gpuFrameMs));
			cost.rendersPerSecond = static_cast<float>(window.renders / seconds);
			cost.gpuMeasured = window.gpuMeasured;
			window = Window{ .start = now, .startFrame = a_frame };
		}

		WaterReflectionCubemapFix::Cost cost{};

	private:
		struct Slot
		{
			winrt::com_ptr<ID3D11Query> disjoint;
			winrt::com_ptr<ID3D11Query> begin;
			winrt::com_ptr<ID3D11Query> end;
			uint frame = 0;
			bool pending = false;
		};

		struct Window
		{
			std::chrono::steady_clock::time_point start{};
			uint startFrame = UINT32_MAX;
			double cpuMs = 0.0;
			double gpuMs = 0.0;
			double gpuPeak = 0.0;
			uint renders = 0;
			bool gpuMeasured = false;
		};

		/** @brief Creates the query slots on first use; false if the device refused them, leaving only CPU timing. */
		bool Create()
		{
			if (created || failed)
				return created;
			auto* device = globals::d3d::device;
			const D3D11_QUERY_DESC disjointDesc{ .Query = D3D11_QUERY_TIMESTAMP_DISJOINT };
			const D3D11_QUERY_DESC timestampDesc{ .Query = D3D11_QUERY_TIMESTAMP };
			for (auto& slot : slots) {
				if (FAILED(device->CreateQuery(&disjointDesc, slot.disjoint.put())) ||
					FAILED(device->CreateQuery(&timestampDesc, slot.begin.put())) ||
					FAILED(device->CreateQuery(&timestampDesc, slot.end.put()))) {
					failed = true;
					return false;
				}
				Util::SetResourceName(slot.disjoint.get(), "WaterReflectionCubemapFix::RenderDisjoint");
				Util::SetResourceName(slot.begin.get(), "WaterReflectionCubemapFix::RenderBegin");
				Util::SetResourceName(slot.end.get(), "WaterReflectionCubemapFix::RenderEnd");
			}
			created = true;
			return true;
		}

		// Enough for several frames of the engine's renders to be in flight at once
		static constexpr size_t kSlots = 32;
		std::array<Slot, kSlots> slots{};
		size_t next = 0;
		Slot* open = nullptr;
		bool created = false;
		bool failed = false;
		std::chrono::steady_clock::time_point cpuStart{};
		Window window{};
		uint gpuFrame = UINT32_MAX;
		double gpuFrameMs = 0.0;
	};

	CubemapTimer cubemapTimer;
}

namespace
{
	/** @brief Builds a dynamic cubemap reflection the way TESWaterReflections' constructor builds an exterior water's, with no water material. */
	RE::TESWaterReflections* CreateDynamicReflections()
	{
		auto* reflections = RE::malloc<RE::TESWaterReflections>();
		if (!reflections)
			return nullptr;
		std::memset(static_cast<void*>(reflections), 0, sizeof(RE::TESWaterReflections));
		*reinterpret_cast<std::uintptr_t*>(reflections) = RE::VTABLE_TESWaterReflections[0].address();
		stl::atomic_ref objectCount{ *RE::NiRefObject::GetTotalObjectCount() };
		++objectCount;

		reflections->flags.set(RE::TESWaterReflections::Flags::kDynamicCubemap);
		for (std::uint32_t side = 0; side < std::size(reflections->cubeMapSides); ++side)
			reflections->cubeMapSides[side] = { side, 0.0f };
		reflections->IncRefCount();
		return reflections;
	}
}

void WaterReflectionCubemapFix::Install()
{
	stl::detour_thunk<Main_RenderWaterEffects>(REL::RelocationID(35561, 36560));
	stl::write_vfunc<0x6, BSWaterShader_SetupGeometry>(RE::VTABLE_BSWaterShader[0]);
	stl::write_vfunc<0x35, BSCubeMapCamera_RenderCubemap>(RE::VTABLE_BSCubeMapCamera[0]);
}

void WaterReflectionCubemapFix::ResetCubemapOnSceneChange()
{
	const auto tes = RE::TES::GetSingleton();
	const auto renderer = globals::game::renderer;
	const auto context = globals::d3d::context;
	if (!tes || !renderer || !context)
		return;

	const auto interiorCell = tes->interiorCell;
	const auto worldSpace = interiorCell ? nullptr : tes->GetRuntimeData2().worldSpace;
	static const RE::TESObjectCELL* previousInteriorCell = nullptr;
	static const RE::TESWorldSpace* previousWorldSpace = nullptr;
	static bool initialized = false;
	if (initialized && interiorCell == previousInteriorCell && worldSpace == previousWorldSpace)
		return;

	auto& reflections = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	for (auto* rtv : reflections.cubeSideRTV)
		if (!rtv)
			return;

	const float clear[4]{};
	for (auto* rtv : reflections.cubeSideRTV)
		context->ClearRenderTargetView(REX::W32::AsReal(rtv), clear);

	captureCell = nullptr;
	previousInteriorCell = interiorCell;
	previousWorldSpace = worldSpace;
	initialized = true;
}

void WaterReflectionCubemapFix::RenderExteriorCubemap()
{
	// Dynamic Cubemaps and IBL read the cubemap every frame outdoors, but the engine renders it only for dynamic-cubemap
	// water. Physical Water's mirror renders inside this render too, every frame it has faces to render.
	const auto sky = globals::game::sky;
	const auto state = globals::state;
	if (!sky || sky->mode.get() != RE::Sky::Mode::kFull || state->isMapMenuOpen || state->isLoadingMenuOpen)
		return;
	const bool engineRendered = lastCubemapFrame == state->frameCount;
	auto* mirror = globals::features::physicalWater.GetMirror();
	const bool mirrorWanted = mirror && mirror->Wanted();
	if (engineRendered && !mirrorWanted)
		return;

	const auto player = RE::PlayerCharacter::GetSingleton();
	const auto cell = player ? player->GetParentCell() : nullptr;
	const auto waterSystem = RE::TESWaterSystem::GetSingleton();
	if (!cell || !waterSystem)
		return;

	if (!exteriorReflections)
		exteriorReflections = CreateDynamicReflections();
	if (!exteriorReflections)
		return;

	// The game's cubemap takes a face a frame until all six are fresh, then rests, unless the engine rendered it this frame
	constexpr float kExteriorRefreshSeconds = 1.0f;
	static std::size_t remainingFaces = 0;
	static float nextRefresh = 0.0f;
	bool refresh = !engineRendered;
	if (refresh && (cell != captureCell || remainingFaces == 0)) {
		if (cell == captureCell && state->timer < nextRefresh && !experiment.continuousRefresh)
			refresh = false;
		else
			remainingFaces = std::size(exteriorReflections->cubeMapSides);
	}
	if (!refresh && !mirrorWanted)
		return;

	// The mirror needs the whole scene; the game's own faces share it, as they share the render. Only the scene bits are
	// set here: the engine keeps changing others, such as kDirty, itself.
	using Flags = RE::TESWaterReflections::Flags;
	constexpr auto kSceneFlags = static_cast<std::uint16_t>(std::to_underlying(Flags::kFullScene) | std::to_underlying(Flags::kLODScene) |
															std::to_underlying(Flags::kLand) | std::to_underlying(Flags::kSky));
	const auto wanted = static_cast<std::uint16_t>((mirrorWanted ? kSceneFlags : 0) | experiment.forcedFlags);
	const auto current = static_cast<std::uint16_t>(exteriorReflections->flags.underlying());
	exteriorReflections->flags = static_cast<Flags>((current & ~kSceneFlags) | wanted | std::to_underlying(Flags::kDynamicCubemap));

	exteriorPass = ExteriorPass{ .active = true, .refresh = refresh, .mirror = mirrorWanted ? mirror : nullptr };
	{
		// TESWaterSystem::Update holds this lock while it updates the water's own reflections
		RE::BSSpinLockGuard guard(waterSystem->lock);
		exteriorReflections->UpdateActor();
	}
	const bool rendered = exteriorPass.rendered;
	exteriorPass = {};
	if (!refresh || !rendered)
		return;
	captureCell = cell;
	if (--remainingFaces == 0)
		nextRefresh = state->timer + kExteriorRefreshSeconds;
}

void WaterReflectionCubemapFix::ApplyForcedFlags()
{
	using Flags = RE::TESWaterReflections::Flags;
	const auto waterSystem = RE::TESWaterSystem::GetSingleton();
	if (!waterSystem || (!experiment.forcedFlags && addedFlags.empty()))
		return;

	// Only reflections in the water system's list are touched, which holds a reference to each, so no entry here
	// outlives its reflection by more than a frame; CS's own takes the flags when it renders (RenderExteriorCubemap).
	// Only the bits added here are taken back: the engine keeps changing others, such as kDirty, itself.
	std::unordered_map<RE::TESWaterReflections*, std::uint16_t> live;
	const auto apply = [&](RE::TESWaterReflections* a_reflections) {
		if (!a_reflections || live.contains(a_reflections))
			return;
		std::uint16_t flags = a_reflections->flags.underlying();
		if (const auto added = addedFlags.find(a_reflections); added != addedFlags.end())
			flags &= static_cast<std::uint16_t>(~added->second);
		const auto adding = static_cast<std::uint16_t>(experiment.forcedFlags & ~flags);
		a_reflections->flags = static_cast<Flags>(flags | adding);
		live.emplace(a_reflections, adding);
	};

	{
		RE::BSSpinLockGuard guard(waterSystem->lock);
		for (const auto& reflections : waterSystem->waterReflections)
			apply(reflections.get());
	}
	addedFlags = std::move(live);
}

void WaterReflectionCubemapFix::Main_RenderWaterEffects::thunk()
{
	ResetCubemapOnSceneChange();
	ApplyForcedFlags();
	func();
	RenderExteriorCubemap();
}

void WaterReflectionCubemapFix::BSWaterShader_SetupGeometry::thunk(RE::BSShader* shader, RE::BSRenderPass* pass, uint32_t renderFlags)
{
	func(shader, pass, renderFlags);

	const auto tes = RE::TES::GetSingleton();
	const auto renderer = globals::game::renderer;
	const auto shadowState = globals::game::shadowState;
	if (!tes || !renderer || !shadowState || globals::state->isMapMenuOpen)
		return;

	const auto& reflections = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	if (!REX::W32::AsReal(reflections.SRV) || REX::W32::AsReal(shadowState->GetRuntimeData().PSTexture[3]) != REX::W32::AsReal(reflections.SRV))
		return;

	if (!tes->interiorCell) {
		const auto player = RE::PlayerCharacter::GetSingleton();
		const auto cell = player ? player->GetParentCell() : nullptr;
		if (!cell || !cell->IsInteriorCell())
			return;
	}

	shadowState->SetPSTexture(3, nullptr);
}

void WaterReflectionCubemapFix::BSCubeMapCamera_RenderCubemap::thunk(RE::NiAVObject* camera, int faces, bool a3, bool a4, bool a5)
{
	const uint frame = globals::state->frameCount;
	lastCubemapFrame = frame;

	// Timed with queries of its own: the features drawing into the cubemap open profiler passes, which do not nest.
	// This hook wraps Deferred's, so the faces Deferred holds back are timed in the call that renders them.
	auto* context = globals::d3d::context;
	cubemapTimer.Collect(context, frame);
	cubemapTimer.Begin(context, frame);
	if (exteriorPass.active) {
		// The mirror renders first, once, while the engine's scenes for this render are still set up; the engine's
		// own call follows, with no faces when the game's cubemap is not due one, to finish the render as it expects
		if (exteriorPass.mirror && !exteriorPass.mirrorDone) {
			exteriorPass.mirrorDone = true;
			exteriorPass.mirror->Render(camera, a5);
		}
		if (!exteriorPass.refresh)
			faces = 0;
		else if (faces)
			exteriorPass.rendered = true;
	}
	func(camera, faces, a3, a4, a5);
	cubemapTimer.End(context);
}

WaterReflectionCubemapFix::Cost WaterReflectionCubemapFix::GetCost()
{
	cubemapTimer.Collect(globals::d3d::context, globals::state->frameCount);
	return cubemapTimer.cost;
}
