#pragma once

#include "Buffer.h"

/**
 * @brief The water's reflection of what lies off screen, rendered from the camera mirrored through the plane of the water
 * that fills most of the view.
 *
 * The reflected ray a pixel's reflection follows from flat water, R, continues the ray from the mirrored camera through
 * that pixel, so the mirrored camera's view holds what the mirror shows there, near or far. It is kept in one of two forms:
 * - Planar: the camera's own view mirrored through the water, one render a frame, cut to the rows below the water's
 *   horizon. Flat water reads it where the mirrored camera sees the pixel; waves move that point as they bend R.
 * - Cube: a cubemap at the mirrored camera, sampled along R. Each frame renders only the faces the view's reflections
 *   reach, so looking across the water usually costs the face ahead and sometimes the one above.
 *
 * Either renders inside the game's own reflection cubemap renders, while their scenes are set up
 * (WaterReflectionCubemapFix). The cube's faces render into the game's reflection cubemap, whose faces are saved first and
 * put back after, then are copied out to the mirror's own cube. The planar view renders as the first face of that
 * cubemap, which a hook on the cube camera's SetFace turns to the mirrored view, into the mirror's own target: the
 * renderer's table entries for that face and its depth point at the mirror's for the render, and the face's viewport is
 * the target's. A compute pass then copies the render into the planar mirror with what it drew in alpha, so the water
 * reads the cubemaps where it drew nothing, the sky among it. Either keeps its own mips. Exteriors only.
 */
class WaterMirror
{
public:
	/** @brief How the mirror holds the mirrored camera's view. */
	enum class Mode : uint32_t
	{
		Planar,  // the camera's view, mirrored through the water
		Cube,    // a cubemap at the mirrored camera
	};

	/** @brief Compiles the planar mirror's coverage pass; without it the planar mirror is off. */
	void CompileShaders();

	/** @brief Installs the cube camera SetFace hook the planar view renders through. The viewport hook it also needs is
	 * installed with its first render, once the device exists. */
	static void InstallHooks();

	/** @brief Notes a water draw, so the next frame mirrors the plane of the water that fills most of the view. */
	void NoteWaterDraw(const RE::NiBound& a_bound);

	/** @brief Whether the mirror has faces to render this frame: it is enabled and the camera is above the water it mirrors. */
	bool Wanted() const;

	/**
	 * @brief Renders the mirrored camera's view: the planar view, or the cube faces the view needs.
	 * @param a_cubeCamera The cube camera of a render in progress, whose scenes the engine has set up
	 * @param a_arg4 The render's last argument, passed through unchanged
	 */
	void Render(RE::NiAVObject* a_cubeCamera, bool a_arg4);

	/**
	 * @brief True while the mirror's faces render into the game's reflection cubemap. They hold the view from below the
	 * water, so captures taken from that cubemap's faces as they render (Cloud Shadows) skip them.
	 */
	static bool IsRendering() { return rendering; }

	/** @brief Whether a water draw lies on the plane the mirror holds, and the mirror has faces for it. */
	bool Covers(const RE::NiBound& a_bound) const;

	/** @brief The mirror, a 2D texture when planar and a cubemap when not, or nullptr before its first render. */
	ID3D11ShaderResourceView* GetSRV() const
	{
		const auto& texture = mode == Mode::Planar ? planar : mirror;
		return texture ? texture->srv.get() : nullptr;
	}
	/** @brief Whether the mirror is the planar view rather than a cubemap. */
	bool IsPlanar() const { return mode == Mode::Planar; }
	/** @brief The planar view's view-projection, from its camera origin, as FrameBuffer::CameraViewProj (row-major). */
	const float4x4& GetPlanarViewProj() const { return planarViewProj; }
	/** @brief The planar view's camera origin, absolute game units, as FrameBuffer::CameraPosAdjust. */
	const float4& GetPlanarOrigin() const { return planarOrigin; }
	/** @brief BSCubeMapCamera::FaceEnableFlags of the faces that hold the current mirrored view. */
	uint32_t GetValidFaces() const { return validFaces; }
	/** @brief Share of the planar target's height its view filled, the rest of its rows unrendered. */
	float GetPlanarRowScale() const { return planarRowScale; }
	/** @brief Mips to add to a 256-texel cubemap's mip for the same blur in the mirror. */
	float GetLodOffset() const { return mode == Mode::Planar ? planarLodOffset : lodOffset; }

	/** @brief Settings, from PhysicalWater::Settings. */
	bool enabled = true;
	Mode mode = Mode::Planar;
	uint32_t maxFacesPerFrame = 2;
	/** @brief The planar target's resolution, a share of the screen's on each side. */
	float planarScale = 0.5f;

	/** @brief Debug readout. */
	void DrawDebug();

private:
	/** @brief The camera turned and framed to look out of the cube camera while the planar view renders. */
	struct PlanarView
	{
		RE::NiMatrix3 rotate;
		RE::NiFrustum frustum;
	};

	/** @brief BSCubeMapCamera::SetFace: turns the cube camera to the planar view while it renders. */
	struct BSCubeMapCamera_SetFace
	{
		static void thunk(RE::BSCubeMapCamera* a_camera, RE::BSCubeMapCamera::Face a_face);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief ID3D11DeviceContext::RSSetViewports: while the planar view renders, the face's viewport becomes the planar
	 * target's. */
	struct ID3D11DeviceContext_RSSetViewports
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_count, const D3D11_VIEWPORT* a_viewports);
		static inline REL::Relocation<decltype(thunk)> func;
	};

	/** @brief The viewport a cube face's becomes while the planar view renders into the planar target. */
	struct PlanarRedirect
	{
		D3D11_VIEWPORT viewport;
		/** @brief Side of the game's cubemap faces, texels: the viewport the engine sets for a face. */
		float faceSize;
		/** @brief Whether SetFace has started the face's render, after the passes before it that set their own viewports. */
		bool active = false;
		/** @brief Face viewports the engine set and the hook replaced. */
		uint32_t replaced = 0;
	};

	/** @brief The main camera mirrored through the water, framed on the rows below the water's horizon, with the cube
	 * camera's near and far planes; nothing when the water is off screen. */
	static std::optional<PlanarView> MirroredView(const RE::NiCamera& a_main, const RE::NiFrustum& a_cube);
	/** @brief Renders the planar view into the planar target. */
	void RenderPlanar(RE::NiCamera* a_cubeCamera, bool a_arg4, float a_level, const RE::NiCamera& a_main);
	/** @brief Creates the planar target and its depth, a_width by a_height, in the formats of the game's reflection
	 * cubemap and its depth; false if it cannot. */
	bool EnsurePlanarTargets(uint32_t a_width, uint32_t a_height);
	/** @brief Releases the planar target and its depth. */
	void ReleasePlanarTargets();
	/** @brief Copies the planar render into the mirror with its coverage, a_rows rows of it drawn, and builds the mips. */
	void ResolvePlanar(uint32_t a_rows);

	/** @brief Mirrors MirrorCoverageCS.hlsl's CoverageCB. */
	struct CoverageCB
	{
		uint32_t Width;
		uint32_t Height;
		uint32_t Rows;
		float FarDepth;
	};
	static_assert(sizeof(CoverageCB) % 16 == 0);
	/** @brief Renders the cube faces the view's reflections reach. */
	void RenderCube(RE::NiAVObject* a_cubeCamera, bool a_arg4, float a_level, const RE::NiPoint3& a_eye);
	/** @brief Counts a render for the debug readout. */
	void CountRenders(uint32_t a_count);

	/** @brief The faces whose directions the view's reflections reach, most of the view first, at most maxFacesPerFrame. */
	uint32_t ChooseFaces(const RE::NiPoint3& a_camera) const;
	/** @brief Creates the cube mirror and the saved faces to match the game's reflection cubemap; false if it cannot. */
	bool EnsureTextures(ID3D11Texture2D* a_source, ID3D11ShaderResourceView* a_sourceView);
	/** @brief The level of the water to mirror: last frame's choice, while it is recent. */
	std::optional<float> CurrentLevel() const;

	/** @brief Faces rendered from a mirrored camera further than this from the current one, game units, are out of date.
	 * The faces the view needs render every frame; this keeps the others the view reaches less, for waves to bend into. */
	static constexpr float kStaleDistance = 256.0f;
	/** @brief Water draws within this height of the mirror's plane, game units, read the mirror. */
	static constexpr float kLevelTolerance = 32.0f;
	/** @brief The camera must be this far above the water, game units, for the mirror to render. */
	static constexpr float kMinHeight = 8.0f;

	static inline bool rendering = false;
	/** @brief The view SetFace turns the cube camera to, while the planar view renders. */
	static inline const PlanarView* planarView = nullptr;
	/** @brief SetFace calls that turned the cube camera to the planar view. */
	static inline uint32_t planarFaces = 0;
	/** @brief The planar target's viewport, while the planar view renders. */
	static inline PlanarRedirect* redirect = nullptr;
	static inline bool viewportHookInstalled = false;

	/** @brief The cube mirror. */
	eastl::unique_ptr<Texture2D> mirror;
	/** @brief The planar mirror, coverage in alpha; the target and depth its view renders into, in the game cubemap's
	 * formats. */
	eastl::unique_ptr<Texture2D> planar;
	eastl::unique_ptr<Texture2D> planarScene;
	eastl::unique_ptr<Texture2D> planarDepth;
	winrt::com_ptr<ID3D11DepthStencilView> planarDepthReadOnly;
	winrt::com_ptr<ID3D11ShaderResourceView> planarStencilSRV;
	/** @brief Formats the planar target and its depth were created to match. */
	DXGI_FORMAT planarSceneFormat = DXGI_FORMAT_UNKNOWN;
	DXGI_FORMAT planarDepthFormat = DXGI_FORMAT_UNKNOWN;
	/** @brief The depth the planar render's depth is cleared to, where it draws nothing. */
	float planarFarDepth = 1.0f;
	winrt::com_ptr<ID3D11ComputeShader> coverageCS;
	eastl::unique_ptr<ConstantBuffer> coverageCB;
	float4x4 planarViewProj{};
	float4 planarOrigin{};
	float planarRowScale = 1.0f;
	float planarLodOffset = 0.0f;
	/** @brief Face viewports the last planar render replaced, for the debug readout. */
	uint32_t planarViewportsReplaced = 0;
	/** @brief Whether the planar mirror holds a view that rendered as framed. */
	bool planarValid = false;
	/** @brief Why the last planar render was not kept, for the debug readout. */
	enum class PlanarFailure
	{
		None,
		NotTurned,   // SetFace did not run for the render, so the cube camera kept its face's turn
		Misframed,   // the render's camera buffer does not frame the planar view as set
		NoTarget,    // the planar target could not be created to match the game's cubemap
		NoCoverage,  // the coverage pass did not compile
	};
	PlanarFailure planarFailure = PlanarFailure::None;
	/** @brief The game's reflection cubemap faces the mirror's render replaces, kept to put back. */
	eastl::unique_ptr<Texture2D> saved;
	D3D11_TEXTURE2D_DESC sourceDesc{};
	float lodOffset = 0.0f;

	// Water levels the draws found: the frame being drawn, and the last one finished
	uint32_t noteFrame = UINT32_MAX;
	float noteLevel = 0.0f;
	float noteScore = 0.0f;
	uint32_t chosenFrame = UINT32_MAX;
	float chosenLevel = 0.0f;

	// The faces the mirror holds, each rendered from its own mirrored camera
	std::array<RE::NiPoint3, 6> facePositions{};
	uint32_t renderedFaces = 0;
	uint32_t validFaces = 0;
	float renderedLevel = 0.0f;
	uint32_t renderedFrame = UINT32_MAX;

	// Faces rendered, counted over about a second
	std::chrono::steady_clock::time_point statsStart{};
	uint32_t statsFaces = 0;
	float facesPerSecond = 0.0f;
	uint32_t lastMask = 0;
};
