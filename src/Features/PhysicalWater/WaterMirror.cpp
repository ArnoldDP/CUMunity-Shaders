#include "WaterMirror.h"

#include "Deferred.h"
#include "Globals.h"
#include "I18n/I18n.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

namespace
{
	/** @brief Directions sampled along each side of a face to find whether the view's reflections reach it. */
	constexpr uint32_t kFaceSamples = 12;
	/** @brief Screen margin, a fraction of the screen, for reflections that waves bend in from just off it. */
	constexpr float kScreenMargin = 0.1f;
	/** @brief How far the sampled directions reach from the camera, game units; only their direction matters. */
	constexpr float kProbeDistance = 4096.0f;
	/** @brief Below this, a face direction points under the mirrored horizon, which waves fold back above it. */
	constexpr float kHorizonSlack = -0.05f;
	/** @brief Share of the view's height the planar view keeps above the water's horizon, for waves that bend reflections up. */
	constexpr float kPlanarHorizonMargin = 0.1f;
	/** @brief Share of the planar view's width and height added at each side, for waves that bend reflections off it. */
	constexpr float kPlanarEdgeMargin = 0.03f;
	/** @brief How far, in clip space, the planar render's camera buffer may frame its view from where it was set. */
	constexpr float kPlanarFramingTolerance = 0.02f;

	/** @brief p in clip space, as a shader's mul(M, float4(p, 1)) gives it for a row-major float4x4 M. */
	float4 ToClip(const float4x4& a_matrix, const RE::NiPoint3& a_point)
	{
		const auto& m = a_matrix.m;
		const auto row = [&](int i) { return m[i][0] * a_point.x + m[i][1] * a_point.y + m[i][2] * a_point.z + m[i][3]; };
		return { row(0), row(1), row(2), row(3) };
	}

	/** @brief The direction through point (a, b) of a cube face, a and b in [-1, 1], in BSCubeMapCamera::Face order. */
	RE::NiPoint3 FaceDirection(uint32_t a_face, float a_a, float a_b)
	{
		const float sign = (a_face & 1) ? -1.0f : 1.0f;
		switch (a_face >> 1) {
		case 0:
			return { sign, a_a, a_b };
		case 1:
			return { a_a, sign, a_b };
		default:
			return { a_a, a_b, sign };
		}
	}

	/**
	 * @brief The renderer's current camera, saved before the mirror's render and put back after it.
	 *
	 * A cube render leaves its camera as the renderer's current one, and the per-frame camera buffer holding it, until
	 * the main view sets its own. Features read the eye from it in between (HiZ Occlusion's camera motion and culling,
	 * the camera-following volumes), and the game's own cube renders leave it at the player's eye. The mirror's camera
	 * sits below the water, so the state goes back to what it was, as if only the game's faces had rendered.
	 */
	class RendererCamera
	{
	public:
		RendererCamera() :
			state(globals::game::shadowState->GetRuntimeData()),
			posAdjust(state.posAdjust),
			previousPosAdjust(state.previousPosAdjust),
			cameraData(state.cameraData),
			viewNear(state.viewNear),
			viewFar(state.viewFar),
			frameBuffer(globals::game::frameBufferCached.data)
		{}

		void Restore() const
		{
			state.posAdjust = posAdjust;
			state.previousPosAdjust = previousPosAdjust;
			state.cameraData = cameraData;
			state.viewNear = viewNear;
			state.viewFar = viewFar;

			// The per-frame buffer goes back too, through the Map hook, which caches it as globals::game::frameBufferCached;
			// its reverse-Z fixup leaves an already reversed projection alone
			auto* buffer = *globals::game::perFrame.get();
			if (!buffer)
				return;
			D3D11_BUFFER_DESC desc{};
			buffer->GetDesc(&desc);
			if (desc.ByteWidth != sizeof(globals::FrameBuffer) || desc.Usage != D3D11_USAGE_DYNAMIC) {
				static bool logged = false;
				if (!std::exchange(logged, true))
					logger::warn("[Physical Water] Mirror: per-frame buffer is {} bytes, usage {}; left as the mirror's render set it", desc.ByteWidth, static_cast<int>(desc.Usage));
				globals::game::frameBufferCached.data = frameBuffer;
				return;
			}
			auto* context = globals::d3d::context;
			D3D11_MAPPED_SUBRESOURCE mapped{};
			if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
				return;
			std::memcpy(mapped.pData, &frameBuffer, sizeof(frameBuffer));
			context->Unmap(buffer, 0);
		}

	private:
		using State = std::remove_reference_t<decltype(globals::game::shadowState->GetRuntimeData())>;
		State& state;
		decltype(State::posAdjust) posAdjust;
		decltype(State::previousPosAdjust) previousPosAdjust;
		decltype(State::cameraData) cameraData;
		float viewNear;
		float viewFar;
		globals::FrameBuffer frameBuffer;
	};
}

void WaterMirror::InstallHooks()
{
	stl::detour_thunk<BSCubeMapCamera_SetFace>(REL::RelocationID(100779, 107563));
}

void WaterMirror::BSCubeMapCamera_SetFace::thunk(RE::BSCubeMapCamera* a_camera, RE::BSCubeMapCamera::Face a_face)
{
	func(a_camera, a_face);
	if (!planarView || !a_camera)
		return;
	// The planar view replaces the face's turn and framing; the world transform follows from the local one
	a_camera->local.rotate = a_camera->parent ? a_camera->parent->world.rotate.Transpose() * planarView->rotate : planarView->rotate;
	a_camera->GetRuntimeData2().viewFrustum = planarView->frustum;
	RE::NiUpdateData update{};
	a_camera->Update(update);
	++planarFaces;

	// The face's render starts here, after the passes before it that set viewports of their own: the target's viewport
	// goes in now, and the engine's own for the face, when it sets it, is replaced by it
	if (redirect && !redirect->active) {
		redirect->active = true;
		globals::d3d::context->RSSetViewports(1, &redirect->viewport);
		globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
		globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
	}
}

void WaterMirror::ID3D11DeviceContext_RSSetViewports::thunk(ID3D11DeviceContext* a_context, UINT a_count, const D3D11_VIEWPORT* a_viewports)
{
	// The engine sets a face's viewport to the whole face; the planar target's is smaller and not square.
	// The context goes first: other plugins' devices come through here on any thread, and redirect points into the
	// stack of the thread that renders the face
	if (a_context == globals::d3d::context && redirect && redirect->active && a_viewports && a_count >= 1 &&
		a_count <= D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE) {
		const D3D11_VIEWPORT& first = a_viewports[0];
		if (first.TopLeftX == 0.0f && first.TopLeftY == 0.0f && first.Width == redirect->faceSize && first.Height == redirect->faceSize) {
			std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> replaced{};
			std::copy_n(a_viewports, a_count, replaced.begin());
			replaced[0].Width = redirect->viewport.Width;
			replaced[0].Height = redirect->viewport.Height;
			++redirect->replaced;
			func(a_context, a_count, replaced.data());
			return;
		}
	}
	func(a_context, a_count, a_viewports);
}

void WaterMirror::NoteWaterDraw(const RE::NiBound& a_bound)
{
	const uint32_t frame = globals::state->frameCount;
	if (frame != noteFrame) {
		if (noteFrame != UINT32_MAX && noteScore > 0.0f) {
			chosenFrame = noteFrame;
			chosenLevel = noteLevel;
		}
		noteFrame = frame;
		noteScore = 0.0f;
	}

	const auto* camera = RE::Main::WorldRootCamera();
	if (!camera || Util::IsInterior())
		return;
	const RE::NiPoint3& eye = camera->world.translate;
	if (a_bound.center.z > eye.z - kMinHeight)
		return;
	// About the share of the view the water fills
	const float distance = (a_bound.center - eye).Length();
	const float score = a_bound.radius / std::max({ distance, a_bound.radius, 1.0f });
	if (score > noteScore) {
		noteScore = score;
		noteLevel = a_bound.center.z;
	}
}

std::optional<float> WaterMirror::CurrentLevel() const
{
	// Last frame's water draws, or the frame before's if last frame drew none
	const uint32_t frame = globals::state->frameCount;
	if (noteFrame != UINT32_MAX && noteFrame < frame && noteScore > 0.0f && frame - noteFrame <= 2)
		return noteLevel;
	if (chosenFrame != UINT32_MAX && frame - chosenFrame <= 2)
		return chosenLevel;
	return std::nullopt;
}

bool WaterMirror::Wanted() const
{
	if (!enabled || maxFacesPerFrame == 0 || Util::IsInterior())
		return false;
	const auto level = CurrentLevel();
	const auto* camera = RE::Main::WorldRootCamera();
	return level && camera && camera->world.translate.z > *level + kMinHeight;
}

uint32_t WaterMirror::ChooseFaces(const RE::NiPoint3& a_camera) const
{
	auto* camera = RE::Main::WorldRootCamera();
	if (!camera)
		return 0;

	// A mirror direction D the water reflects to reaches the camera along the view ray D mirrored through the plane, so a
	// face is needed where those view rays fall on the screen. The face pointing down, under the mirrored horizon, never is.
	std::array<uint32_t, 6> hits{};
	for (uint32_t face = 0; face < 5; ++face) {
		for (uint32_t i = 0; i < kFaceSamples; ++i) {
			for (uint32_t j = 0; j < kFaceSamples; ++j) {
				const float a = -1.0f + (static_cast<float>(i) + 0.5f) * 2.0f / kFaceSamples;
				const float b = -1.0f + (static_cast<float>(j) + 0.5f) * 2.0f / kFaceSamples;
				RE::NiPoint3 direction = FaceDirection(face, a, b);
				direction.Unitize();
				if (direction.z < kHorizonSlack)
					continue;
				const RE::NiPoint3 view{ direction.x, direction.y, -direction.z };
				float x = 0.0f;
				float y = 0.0f;
				float z = 0.0f;
				if (!camera->WorldPtToScreenPt3(a_camera + view * kProbeDistance, x, y, z, 1e-5f) || z <= 0.0f)
					continue;
				if (x >= -kScreenMargin && x <= 1.0f + kScreenMargin && y >= -kScreenMargin && y <= 1.0f + kScreenMargin)
					++hits[face];
			}
		}
	}

	std::array<uint32_t, 6> order{ 0, 1, 2, 3, 4, 5 };
	std::ranges::sort(order, [&](uint32_t a_lhs, uint32_t a_rhs) { return hits[a_lhs] > hits[a_rhs]; });
	uint32_t mask = 0;
	for (uint32_t rank = 0; rank < std::min<uint32_t>(maxFacesPerFrame, 6); ++rank) {
		if (hits[order[rank]] == 0)
			break;
		mask |= 1u << order[rank];
	}
	return mask;
}

bool WaterMirror::EnsureTextures(ID3D11Texture2D* a_source, ID3D11ShaderResourceView* a_sourceView)
{
	D3D11_TEXTURE2D_DESC desc{};
	a_source->GetDesc(&desc);
	if (mirror && saved && desc.Width == sourceDesc.Width && desc.Format == sourceDesc.Format && desc.MipLevels == sourceDesc.MipLevels)
		return true;
	mirror.reset();
	saved.reset();
	renderedFaces = 0;
	validFaces = 0;
	if (desc.ArraySize != 6 || desc.SampleDesc.Count != 1 || desc.Width == 0)
		return false;

	D3D11_SHADER_RESOURCE_VIEW_DESC sourceViewDesc{};
	a_sourceView->GetDesc(&sourceViewDesc);

	try {
		// The faces the mirror's render overwrites, every mip of them; a copy target only
		D3D11_TEXTURE2D_DESC savedDesc = desc;
		savedDesc.BindFlags = 0;
		savedDesc.MiscFlags = 0;
		savedDesc.CPUAccessFlags = 0;
		savedDesc.Usage = D3D11_USAGE_DEFAULT;
		saved = eastl::make_unique<Texture2D>(savedDesc, "PhysicalWater::MirrorSavedFaces");

		// The mirror keeps a full mip chain, built after each render, for rough water's blurred reflections
		D3D11_TEXTURE2D_DESC mirrorDesc = desc;
		mirrorDesc.MipLevels = static_cast<UINT>(std::bit_width(desc.Width));
		mirrorDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		mirrorDesc.MiscFlags = D3D11_RESOURCE_MISC_TEXTURECUBE | D3D11_RESOURCE_MISC_GENERATE_MIPS;
		mirrorDesc.CPUAccessFlags = 0;
		mirrorDesc.Usage = D3D11_USAGE_DEFAULT;
		mirror = eastl::make_unique<Texture2D>(mirrorDesc, "PhysicalWater::Mirror");
		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = sourceViewDesc.Format;
		viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURECUBE;
		viewDesc.TextureCube.MostDetailedMip = 0;
		viewDesc.TextureCube.MipLevels = mirrorDesc.MipLevels;
		mirror->CreateSRV(viewDesc);
	} catch (const std::exception& e) {
		logger::warn("[Physical Water] Mirror reflections unavailable: {}", e.what());
		mirror.reset();
		saved.reset();
		return false;
	}

	sourceDesc = desc;
	lodOffset = std::max(std::log2(static_cast<float>(desc.Width) / 256.0f), 0.0f);
	return true;
}

bool WaterMirror::EnsurePlanarTargets(uint32_t a_width, uint32_t a_height)
{
	auto* renderer = globals::game::renderer;
	const auto& cube = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	const auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kCUBEMAP_REFLECTIONS];
	auto* cubeTexture = REX::W32::AsReal(cube.texture);
	auto* cubeView = REX::W32::AsReal(cube.SRV);
	auto* faceView = REX::W32::AsReal(cube.cubeSideRTV[0]);
	auto* depthTexture = REX::W32::AsReal(depth.texture);
	auto* depthView = REX::W32::AsReal(depth.views[0]);
	if (!cubeTexture || !cubeView || !faceView || !depthTexture || !depthView)
		return false;
	D3D11_TEXTURE2D_DESC colorSource{};
	cubeTexture->GetDesc(&colorSource);
	D3D11_TEXTURE2D_DESC depthSource{};
	depthTexture->GetDesc(&depthSource);
	if (planar && planarScene && planarDepth && planar->desc.Width == a_width && planar->desc.Height == a_height &&
		planarSceneFormat == colorSource.Format && planarDepthFormat == depthSource.Format)
		return true;
	ReleasePlanarTargets();

	// The coverage pass reads the render's depth, so the depth must be typeless, as the engine's are
	DXGI_FORMAT depthReadFormat = DXGI_FORMAT_UNKNOWN;
	switch (depthSource.Format) {
	case DXGI_FORMAT_R32G8X24_TYPELESS:
		depthReadFormat = DXGI_FORMAT_R32_FLOAT_X8X24_TYPELESS;
		break;
	case DXGI_FORMAT_R24G8_TYPELESS:
		depthReadFormat = DXGI_FORMAT_R24_UNORM_X8_TYPELESS;
		break;
	case DXGI_FORMAT_R32_TYPELESS:
		depthReadFormat = DXGI_FORMAT_R32_FLOAT;
		break;
	case DXGI_FORMAT_R16_TYPELESS:
		depthReadFormat = DXGI_FORMAT_R16_UNORM;
		break;
	default:
		logger::warn("[Physical Water] Planar mirror unavailable: the reflection cubemap's depth format {} cannot be read", static_cast<int>(depthSource.Format));
		return false;
	}

	try {
		// The render goes to the game's face format, as the cubemap's faces do
		D3D11_TEXTURE2D_DESC sceneDesc = colorSource;
		sceneDesc.Width = a_width;
		sceneDesc.Height = a_height;
		sceneDesc.ArraySize = 1;
		sceneDesc.MipLevels = 1;
		sceneDesc.SampleDesc = { 1, 0 };
		sceneDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
		sceneDesc.MiscFlags = 0;
		sceneDesc.CPUAccessFlags = 0;
		sceneDesc.Usage = D3D11_USAGE_DEFAULT;
		planarScene = eastl::make_unique<Texture2D>(sceneDesc, "PhysicalWater::PlanarMirrorScene");
		D3D11_SHADER_RESOURCE_VIEW_DESC cubeViewDesc{};
		cubeView->GetDesc(&cubeViewDesc);
		D3D11_SHADER_RESOURCE_VIEW_DESC sceneViewDesc{};
		sceneViewDesc.Format = cubeViewDesc.Format;
		sceneViewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		sceneViewDesc.Texture2D.MostDetailedMip = 0;
		sceneViewDesc.Texture2D.MipLevels = 1;
		planarScene->CreateSRV(sceneViewDesc);
		D3D11_RENDER_TARGET_VIEW_DESC faceViewDesc{};
		faceView->GetDesc(&faceViewDesc);
		D3D11_RENDER_TARGET_VIEW_DESC targetDesc{};
		targetDesc.Format = faceViewDesc.Format;
		targetDesc.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
		targetDesc.Texture2D.MipSlice = 0;
		planarScene->CreateRTV(targetDesc);

		// The mirror the water reads: the render with its coverage in alpha, colour premultiplied by it, and a full mip
		// chain, built after each render, for rough water's blurred reflections
		D3D11_TEXTURE2D_DESC mirrorDesc = sceneDesc;
		mirrorDesc.Format = DXGI_FORMAT_R16G16B16A16_FLOAT;
		mirrorDesc.MipLevels = static_cast<UINT>(std::bit_width(std::max(a_width, a_height)));
		mirrorDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET | D3D11_BIND_UNORDERED_ACCESS;
		mirrorDesc.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
		planar = eastl::make_unique<Texture2D>(mirrorDesc, "PhysicalWater::PlanarMirror");
		D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
		viewDesc.Format = mirrorDesc.Format;
		viewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		viewDesc.Texture2D.MostDetailedMip = 0;
		viewDesc.Texture2D.MipLevels = mirrorDesc.MipLevels;
		planar->CreateSRV(viewDesc);
		D3D11_UNORDERED_ACCESS_VIEW_DESC writeDesc{};
		writeDesc.Format = mirrorDesc.Format;
		writeDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
		writeDesc.Texture2D.MipSlice = 0;
		planar->CreateUAV(writeDesc);

		// The game's cubemap depth's format and views, so Reverse Z treats the render's depth as it treats that
		D3D11_TEXTURE2D_DESC depthDesc = depthSource;
		depthDesc.Width = a_width;
		depthDesc.Height = a_height;
		depthDesc.ArraySize = 1;
		depthDesc.MipLevels = 1;
		depthDesc.SampleDesc = { 1, 0 };
		depthDesc.BindFlags |= D3D11_BIND_SHADER_RESOURCE;
		depthDesc.MiscFlags = 0;
		planarDepth = eastl::make_unique<Texture2D>(depthDesc, "PhysicalWater::PlanarMirrorDepth");
		const auto depthViewDesc = [](ID3D11DepthStencilView* a_view) {
			D3D11_DEPTH_STENCIL_VIEW_DESC source{};
			a_view->GetDesc(&source);
			D3D11_DEPTH_STENCIL_VIEW_DESC desc{};
			desc.Format = source.Format;
			desc.Flags = source.Flags;
			desc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
			desc.Texture2D.MipSlice = 0;
			return desc;
		};
		const auto readDesc = [](DXGI_FORMAT a_format) {
			D3D11_SHADER_RESOURCE_VIEW_DESC desc{};
			desc.Format = a_format;
			desc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
			desc.Texture2D.MostDetailedMip = 0;
			desc.Texture2D.MipLevels = 1;
			return desc;
		};
		planarDepth->CreateDSV(depthViewDesc(depthView));
		planarDepth->CreateSRV(readDesc(depthReadFormat));
		if (auto* readOnly = REX::W32::AsReal(depth.readOnlyViews[0])) {
			const auto desc = depthViewDesc(readOnly);
			DX::ThrowIfFailed(globals::d3d::device->CreateDepthStencilView(planarDepth->resource.get(), &desc, planarDepthReadOnly.put()));
			Util::SetResourceName(planarDepthReadOnly.get(), "PhysicalWater::PlanarMirrorDepth RODSV");
		}
		if (auto* stencilSRV = REX::W32::AsReal(depth.stencilSRV)) {
			D3D11_SHADER_RESOURCE_VIEW_DESC source{};
			stencilSRV->GetDesc(&source);
			const auto desc = readDesc(source.Format);
			DX::ThrowIfFailed(globals::d3d::device->CreateShaderResourceView(planarDepth->resource.get(), &desc, planarStencilSRV.put()));
			Util::SetResourceName(planarStencilSRV.get(), "PhysicalWater::PlanarMirrorDepth StencilSRV");
		}

		if (!coverageCB)
			coverageCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<CoverageCB>(), "PhysicalWater::PlanarMirrorCoverageCB");
	} catch (const std::exception& e) {
		logger::warn("[Physical Water] Planar mirror unavailable: {}", e.what());
		ReleasePlanarTargets();
		return false;
	}

	planarSceneFormat = colorSource.Format;
	planarDepthFormat = depthSource.Format;
	// Reverse Z keeps depth in this format, reversed, and clears it to 0 (ReverseZ's ProbeReverseView)
	planarFarDepth = depthSource.Format == DXGI_FORMAT_R32G8X24_TYPELESS ? 0.0f : 1.0f;
	return true;
}

void WaterMirror::ReleasePlanarTargets()
{
	planar.reset();
	planarScene.reset();
	planarDepth.reset();
	planarDepthReadOnly = nullptr;
	planarStencilSRV = nullptr;
	planarSceneFormat = DXGI_FORMAT_UNKNOWN;
	planarDepthFormat = DXGI_FORMAT_UNKNOWN;
	planarValid = false;
}

void WaterMirror::CompileShaders()
{
	coverageCS = nullptr;
	if (auto* shader = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\PhysicalWater\\MirrorCoverageCS.hlsl", {}, "cs_5_0")))
		coverageCS.attach(shader);
	else
		logger::error("[Physical Water] Failed to compile MirrorCoverageCS.hlsl; the planar mirror is off");
}

void WaterMirror::ResolvePlanar(uint32_t a_rows)
{
	auto* context = globals::d3d::context;
	const auto& desc = planar->desc;
	coverageCB->Update(CoverageCB{ .Width = desc.Width, .Height = desc.Height, .Rows = a_rows, .FarDepth = planarFarDepth });
	ID3D11ShaderResourceView* reads[2] = { planarScene->srv.get(), planarDepth->srv.get() };
	ID3D11UnorderedAccessView* write = planar->uav.get();
	ID3D11Buffer* constants = coverageCB->CB();
	context->CSSetShaderResources(0, 2, reads);
	context->CSSetUnorderedAccessViews(0, 1, &write, nullptr);
	context->CSSetConstantBuffers(0, 1, &constants);
	context->CSSetShader(coverageCS.get(), nullptr, 0);
	context->Dispatch((desc.Width + 7) / 8, (desc.Height + 7) / 8, 1);

	ID3D11ShaderResourceView* noReads[2] = {};
	ID3D11UnorderedAccessView* noWrite = nullptr;
	ID3D11Buffer* noConstants = nullptr;
	context->CSSetShaderResources(0, 2, noReads);
	context->CSSetUnorderedAccessViews(0, 1, &noWrite, nullptr);
	context->CSSetConstantBuffers(0, 1, &noConstants);
	context->CSSetShader(nullptr, nullptr, 0);
	context->GenerateMips(planar->srv.get());
}

void WaterMirror::Render(RE::NiAVObject* a_cubeCamera, bool a_arg4)
{
	const auto level = CurrentLevel();
	auto* mainCamera = RE::Main::WorldRootCamera();
	if (!level || !mainCamera || !a_cubeCamera)
		return;
	// Only the current mode's textures are kept
	if (mode == Mode::Cube) {
		ReleasePlanarTargets();
		RenderCube(a_cubeCamera, a_arg4, *level, mainCamera->world.translate);
		return;
	}
	mirror.reset();
	saved.reset();
	renderedFaces = 0;
	validFaces = 0;
	if (auto* cubeCamera = netimmerse_cast<RE::NiCamera*>(a_cubeCamera); cubeCamera && BSCubeMapCamera_SetFace::func.address())
		RenderPlanar(cubeCamera, a_arg4, *level, *mainCamera);
}

std::optional<WaterMirror::PlanarView> WaterMirror::MirroredView(const RE::NiCamera& a_main, const RE::NiFrustum& a_cube)
{
	const auto& frustum = a_main.GetRuntimeData2().viewFrustum;
	if (frustum.bOrtho || frustum.fRight <= frustum.fLeft || frustum.fTop <= frustum.fBottom)
		return std::nullopt;
	// NiCamera looks along its world rotation's first column, with the second up and the third right
	const auto& rotate = a_main.world.rotate;
	const RE::NiPoint3 direction{ rotate.entry[0][0], rotate.entry[1][0], rotate.entry[2][0] };
	const RE::NiPoint3 up{ rotate.entry[0][1], rotate.entry[1][1], rotate.entry[2][1] };
	const RE::NiPoint3 right{ rotate.entry[0][2], rotate.entry[1][2], rotate.entry[2][2] };

	// A view ray direction + x right + y up, x and y across the frustum, points down to the water below its horizon,
	// y = -(direction.z + x right.z) / up.z. Mirrored, it reaches the water at the same y, so the planar view needs only the
	// rows up to the highest point of that horizon, and a margin above it
	float top = frustum.fTop;
	if (up.z > 1e-3f) {
		const float horizon = -(direction.z + std::min(frustum.fLeft * right.z, frustum.fRight * right.z)) / up.z;
		if (horizon <= frustum.fBottom)
			return std::nullopt;
		top = std::min(top, horizon + kPlanarHorizonMargin * (frustum.fTop - frustum.fBottom));
	}

	// Mirrored through the horizontal plane, direction and up flip their heights; right turns round as well, so the turn
	// stays a rotation, and a view ray's x becomes -x in the mirrored view
	PlanarView view{};
	view.rotate.entry[0][0] = direction.x;
	view.rotate.entry[1][0] = direction.y;
	view.rotate.entry[2][0] = -direction.z;
	view.rotate.entry[0][1] = up.x;
	view.rotate.entry[1][1] = up.y;
	view.rotate.entry[2][1] = -up.z;
	view.rotate.entry[0][2] = -right.x;
	view.rotate.entry[1][2] = -right.y;
	view.rotate.entry[2][2] = right.z;
	const float marginX = kPlanarEdgeMargin * (frustum.fRight - frustum.fLeft);
	const float marginY = kPlanarEdgeMargin * (top - frustum.fBottom);
	view.frustum = a_cube;
	view.frustum.fLeft = -frustum.fRight - marginX;
	view.frustum.fRight = -frustum.fLeft + marginX;
	view.frustum.fTop = top + marginY;
	view.frustum.fBottom = frustum.fBottom - marginY;
	view.frustum.bOrtho = false;
	return view;
}

void WaterMirror::RenderPlanar(RE::NiCamera* a_cubeCamera, bool a_arg4, float a_level, const RE::NiCamera& a_main)
{
	auto& cubeFrustum = a_cubeCamera->GetRuntimeData2().viewFrustum;
	const auto view = MirroredView(a_main, cubeFrustum);
	lastMask = view ? 1u : 0u;
	if (!view)
		return;

	auto* renderer = globals::game::renderer;
	auto& cube = renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kCUBEMAP_REFLECTIONS];
	auto* screenTexture = REX::W32::AsReal(renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN].texture);
	auto* cubeTexture = REX::W32::AsReal(cube.texture);
	if (!screenTexture || !cubeTexture)
		return;
	D3D11_TEXTURE2D_DESC screen{};
	screenTexture->GetDesc(&screen);
	D3D11_TEXTURE2D_DESC cubeDesc{};
	cubeTexture->GetDesc(&cubeDesc);

	// The target holds the screen's columns and rows at planarScale, with the margins the planar view adds round them;
	// the view fills its rows down from the top as far as it reaches, at the same density
	const float margins = 1.0f + 2.0f * kPlanarEdgeMargin;
	const uint32_t width = std::max(static_cast<uint32_t>(std::ceil(static_cast<float>(screen.Width) * planarScale * margins)), 16u);
	const uint32_t height = std::max(static_cast<uint32_t>(std::ceil(static_cast<float>(screen.Height) * planarScale * margins)), 16u);
	if (!coverageCS) {
		planarFailure = PlanarFailure::NoCoverage;
		planarValid = false;
		return;
	}
	if (!EnsurePlanarTargets(width, height)) {
		planarFailure = PlanarFailure::NoTarget;
		planarValid = false;
		return;
	}
	const auto& mainFrustum = a_main.GetRuntimeData2().viewFrustum;
	const float rowShare = std::clamp((view->frustum.fTop - view->frustum.fBottom) / ((mainFrustum.fTop - mainFrustum.fBottom) * margins), 0.0f, 1.0f);
	const uint32_t rows = std::clamp(static_cast<uint32_t>(std::ceil(rowShare * static_cast<float>(height))), 1u, height);

	auto* context = globals::d3d::context;
	if (!viewportHookInstalled) {
		stl::detour_vfunc<44, ID3D11DeviceContext_RSSetViewports>(context);
		viewportHookInstalled = true;
	}

	// The renderer's entries for the first face and its depth point at the planar target for this render only
	const auto savedFace = cube.cubeSideRTV[0];
	const auto savedDepth = depth;
	cube.cubeSideRTV[0] = REX::W32::AsW32(planarScene->rtv.get());
	depth.texture = REX::W32::AsW32(planarDepth->resource.get());
	depth.views[0] = REX::W32::AsW32(planarDepth->dsv.get());
	if (savedDepth.readOnlyViews[0])
		depth.readOnlyViews[0] = REX::W32::AsW32(planarDepthReadOnly.get());
	if (savedDepth.depthSRV)
		depth.depthSRV = REX::W32::AsW32(planarDepth->srv.get());
	if (savedDepth.stencilSRV)
		depth.stencilSRV = REX::W32::AsW32(planarStencilSRV.get());
	PlanarRedirect target{
		.viewport = { 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(rows), 0.0f, 1.0f },
		.faceSize = static_cast<float>(cubeDesc.Width),
	};
	redirect = &target;

	// The cube camera moves to the camera mirrored through the water's plane and SetFace turns it to the mirrored view, for
	// this render only; the renderer's current camera is put back after it
	const RendererCamera rendererCamera;
	const RE::NiPoint3 eye = a_main.world.translate;
	const RE::NiPoint3 mirrored{ eye.x, eye.y, 2.0f * a_level - eye.z };
	const RE::NiTransform savedLocal = a_cubeCamera->local;
	const RE::NiTransform savedWorld = a_cubeCamera->world;
	const RE::NiFrustum savedFrustum = cubeFrustum;
	a_cubeCamera->local.translate = a_cubeCamera->parent ? a_cubeCamera->parent->world.Invert() * mirrored : mirrored;
	a_cubeCamera->world.translate = mirrored;
	RE::NiUpdateData update{};
	a_cubeCamera->Update(update);
	const uint32_t turnedBefore = planarFaces;
	planarView = &*view;
	rendering = true;
	Deferred::RenderReflectionFaces(a_cubeCamera, static_cast<int>(RE::BSCubeMapCamera::FaceEnableFlags::kEnablePosX), false, false, a_arg4);
	rendering = false;
	planarView = nullptr;
	redirect = nullptr;
	const bool turned = planarFaces != turnedBefore;
	// The camera the render used, from the per-frame camera buffer it set
	const float4x4 viewProj = globals::game::frameBufferCached.data.CameraViewProjUnjittered;
	const float4 origin = globals::game::frameBufferCached.data.CameraPosAdjust;
	a_cubeCamera->local = savedLocal;
	a_cubeCamera->world = savedWorld;
	cubeFrustum = savedFrustum;
	a_cubeCamera->Update(update);
	rendererCamera.Restore();

	// The renderer's entries go back, and its own targets and viewport with them on its next draw
	cube.cubeSideRTV[0] = savedFace;
	depth = savedDepth;
	{
		// The target is read by the water's draws, so it is not left bound for output
		winrt::com_ptr<ID3D11RenderTargetView> bound;
		context->OMGetRenderTargets(1, bound.put(), nullptr);
		if (bound.get() == planarScene->rtv.get())
			context->OMSetRenderTargets(0, nullptr, nullptr);
	}
	const auto engineViewport = std::bit_cast<D3D11_VIEWPORT>(globals::game::shadowState->GetRuntimeData().viewPort);
	context->RSSetViewports(1, &engineViewport);
	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
	globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
	planarViewportsReplaced = target.replaced;

	// The render is kept only if its camera framed the view as set: the frustum's centre at the centre of clip space, and
	// the point a quarter of the way to its top right corner half way up (left and right may swap, which reading it
	// through the same camera undoes)
	planarFailure = PlanarFailure::None;
	if (!turned) {
		planarFailure = PlanarFailure::NotTurned;
	} else {
		const auto& frustum = view->frustum;
		const RE::NiPoint3 direction{ view->rotate.entry[0][0], view->rotate.entry[1][0], view->rotate.entry[2][0] };
		const RE::NiPoint3 up{ view->rotate.entry[0][1], view->rotate.entry[1][1], view->rotate.entry[2][1] };
		const RE::NiPoint3 right{ view->rotate.entry[0][2], view->rotate.entry[1][2], view->rotate.entry[2][2] };
		const RE::NiPoint3 cameraOrigin{ origin.x, origin.y, origin.z };
		const auto clipAt = [&](float a_x, float a_y) {
			const RE::NiPoint3 point = mirrored + (direction + right * a_x + up * a_y) * kProbeDistance;
			const float4 clip = ToClip(viewProj, point - cameraOrigin);
			return clip.w > 1e-3f ? float2(clip.x / clip.w, clip.y / clip.w) : float2(1e9f, 1e9f);
		};
		const float centreX = 0.5f * (frustum.fLeft + frustum.fRight);
		const float centreY = 0.5f * (frustum.fTop + frustum.fBottom);
		const float2 centre = clipAt(centreX, centreY);
		const float2 quarter = clipAt(centreX + 0.25f * (frustum.fRight - frustum.fLeft), centreY + 0.25f * (frustum.fTop - frustum.fBottom));
		if (std::abs(centre.x) > kPlanarFramingTolerance || std::abs(centre.y) > kPlanarFramingTolerance ||
			std::abs(std::abs(quarter.x) - 0.5f) > kPlanarFramingTolerance || std::abs(quarter.y - 0.5f) > kPlanarFramingTolerance)
			planarFailure = PlanarFailure::Misframed;
	}

	planarValid = planarFailure == PlanarFailure::None;
	if (planarValid) {
		ResolvePlanar(rows);
		planarViewProj = viewProj;
		planarOrigin = origin;
		planarRowScale = static_cast<float>(rows) / static_cast<float>(height);
		// A 256-texel cube face spans two tangent units with 256 texels; the target spans the view's width with its own
		planarLodOffset = std::max(std::log2(static_cast<float>(width) / (view->frustum.fRight - view->frustum.fLeft) / 128.0f), 0.0f);
		renderedLevel = a_level;
		renderedFrame = globals::state->frameCount;
	}
	CountRenders(1);
}

void WaterMirror::RenderCube(RE::NiAVObject* a_cubeCamera, bool a_arg4, float a_level, const RE::NiPoint3& a_eye)
{
	const uint32_t mask = ChooseFaces(a_eye);
	lastMask = mask;
	if (!mask)
		return;

	auto& cube = globals::game::renderer->GetRendererData().cubemapRenderTargets[RE::RENDER_TARGETS_CUBEMAP::kREFLECTIONS];
	auto* source = REX::W32::AsReal(cube.texture);
	auto* sourceView = REX::W32::AsReal(cube.SRV);
	if (!source || !sourceView || !EnsureTextures(source, sourceView))
		return;
	if (std::abs(a_level - renderedLevel) > kLevelTolerance) {
		renderedFaces = 0;
		validFaces = 0;
	}

	auto* context = globals::d3d::context;
	const UINT sourceMips = sourceDesc.MipLevels;
	const UINT mirrorMips = mirror->desc.MipLevels;
	const auto forEachFace = [mask](auto&& a_function) {
		for (UINT face = 0; face < 6; ++face)
			if (mask & (1u << face))
				a_function(face);
	};

	// The game's faces, kept to put back once the mirror's render has been copied out
	forEachFace([&](UINT a_face) {
		for (UINT mip = 0; mip < sourceMips; ++mip) {
			const UINT subresource = D3D11CalcSubresource(mip, a_face, sourceMips);
			context->CopySubresourceRegion(saved->resource.get(), subresource, 0, 0, 0, source, subresource, nullptr);
		}
	});

	// The cube camera moves to the camera mirrored through the water's plane for this render only, and the renderer's
	// current camera is put back after it
	const RendererCamera rendererCamera;
	const RE::NiPoint3 mirrored{ a_eye.x, a_eye.y, 2.0f * a_level - a_eye.z };
	const RE::NiPoint3 savedLocal = a_cubeCamera->local.translate;
	const RE::NiPoint3 savedWorld = a_cubeCamera->world.translate;
	a_cubeCamera->local.translate = a_cubeCamera->parent ? a_cubeCamera->parent->world.Invert() * mirrored : mirrored;
	a_cubeCamera->world.translate = mirrored;
	RE::NiUpdateData update{};
	a_cubeCamera->Update(update);
	rendering = true;
	Deferred::RenderReflectionFaces(a_cubeCamera, static_cast<int>(mask), false, false, a_arg4);
	rendering = false;
	a_cubeCamera->local.translate = savedLocal;
	a_cubeCamera->world.translate = savedWorld;
	a_cubeCamera->Update(update);
	rendererCamera.Restore();

	forEachFace([&](UINT a_face) {
		context->CopySubresourceRegion(mirror->resource.get(), D3D11CalcSubresource(0, a_face, mirrorMips), 0, 0, 0, source, D3D11CalcSubresource(0, a_face, sourceMips), nullptr);
		for (UINT mip = 0; mip < sourceMips; ++mip) {
			const UINT subresource = D3D11CalcSubresource(mip, a_face, sourceMips);
			context->CopySubresourceRegion(source, subresource, 0, 0, 0, saved->resource.get(), subresource, nullptr);
		}
		facePositions[a_face] = mirrored;
	});
	context->GenerateMips(mirror->srv.get());

	// Faces rendered from a mirrored camera near enough to this one still hold its view
	renderedFaces |= mask;
	validFaces = 0;
	for (uint32_t face = 0; face < 6; ++face) {
		if ((renderedFaces & (1u << face)) && facePositions[face].GetDistance(mirrored) <= kStaleDistance)
			validFaces |= 1u << face;
	}
	renderedLevel = a_level;
	renderedFrame = globals::state->frameCount;
	CountRenders(static_cast<uint32_t>(std::popcount(mask)));
}

void WaterMirror::CountRenders(uint32_t a_count)
{
	statsFaces += a_count;
	const auto now = std::chrono::steady_clock::now();
	const double seconds = std::chrono::duration<double>(now - statsStart).count();
	if (seconds >= 1.0) {
		facesPerSecond = static_cast<float>(statsFaces / seconds);
		statsFaces = 0;
		statsStart = now;
	}
}

bool WaterMirror::Covers(const RE::NiBound& a_bound) const
{
	// The mirror goes stale as the camera moves, so a mirror that has not rendered for a few frames is left unread, as it
	// is once the camera dips under the water
	const uint32_t frame = globals::state->frameCount;
	const auto* camera = RE::Main::WorldRootCamera();
	const bool holdsView = mode == Mode::Planar ? planarValid && planar : validFaces != 0 && mirror;
	return enabled && holdsView && camera && renderedFrame != UINT32_MAX && frame - renderedFrame <= 4 &&
	       std::abs(a_bound.center.z - renderedLevel) <= kLevelTolerance && camera->world.translate.z > renderedLevel + kMinHeight;
}

#define I18N_KEY_PREFIX "feature.physical_water."

void WaterMirror::DrawDebug()
{
	const auto level = CurrentLevel();
	if (!enabled) {
		ImGui::TextUnformatted(T(TKEY("debug_mirror_off"), "Mirror reflections: off"));
		return;
	}
	if (!level) {
		ImGui::TextUnformatted(T(TKEY("debug_mirror_no_water"), "Mirror reflections: no water below the camera"));
		return;
	}
	const auto* camera = RE::Main::WorldRootCamera();
	constexpr float kUnitsPerMetre = 70.0f;
	ImGui::Text(T(TKEY("debug_mirror_level"), "Mirror plane: %.0f, %.1f m below the camera"), *level, camera ? (camera->world.translate.z - *level) / kUnitsPerMetre : 0.0f);
	if (mode == Mode::Cube) {
		ImGui::Text(T(TKEY("debug_mirror_faces"), "Mirror faces: %.0f rendered a second, last frame's 0x%02X, current 0x%02X"), facesPerSecond, lastMask, validFaces);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("debug_mirror_faces_tooltip"), "Faces by bit: +X 0x01, -X 0x02, +Y 0x04, -Y 0x08, +Z (up) 0x10. Current faces hold the view from where the camera is now;\nwater reads the older cubemaps where they do not."));
		return;
	}
	if (!BSCubeMapCamera_SetFace::func.address()) {
		ImGui::TextUnformatted(T(TKEY("debug_mirror_planar_no_hook"), "Planar mirror: unavailable, its cube camera hook did not install"));
		return;
	}
	ImGui::Text(T(TKEY("debug_mirror_planar"), "Planar mirror: %.0f renders a second"), facesPerSecond);
	switch (planarFailure) {
	case PlanarFailure::None:
		ImGui::TextUnformatted(lastMask ? T(TKEY("debug_mirror_planar_ok"), "Planar view: rendered as framed") : T(TKEY("debug_mirror_planar_off_screen"), "Planar view: no water on screen"));
		break;
	case PlanarFailure::NotTurned:
		ImGui::TextUnformatted(T(TKEY("debug_mirror_planar_not_turned"), "Planar view: not kept, the cube camera did not turn to it"));
		break;
	case PlanarFailure::Misframed:
		ImGui::TextUnformatted(T(TKEY("debug_mirror_planar_misframed"), "Planar view: not kept, its render framed it differently"));
		break;
	case PlanarFailure::NoTarget:
		ImGui::TextUnformatted(T(TKEY("debug_mirror_planar_no_target"), "Planar view: no target, it could not be made to match the game's cubemap"));
		break;
	case PlanarFailure::NoCoverage:
		ImGui::TextUnformatted(T(TKEY("debug_mirror_planar_no_coverage"), "Planar view: off, its coverage shader did not compile"));
		break;
	}
	if (planar) {
		ImGui::Text(T(TKEY("debug_mirror_planar_target"), "Planar target: %ux%u, the view's %.0f%% of its rows; %u face viewports replaced"), planar->desc.Width, planar->desc.Height, planarRowScale * 100.0f, planarViewportsReplaced);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::Text("%s", T(TKEY("debug_mirror_planar_target_tooltip"), "The view renders into the top rows of the target, as many as reach the water's horizon and a margin above it.\nWhere the render drew nothing, the sky, the water reads the cubemaps instead.\nFace viewports replaced: the engine's viewports for the face this frame, which became the target's. None means it set\nnone during the render, and the target's own, set as the render started, stood."));
	}
}

#undef I18N_KEY_PREFIX
