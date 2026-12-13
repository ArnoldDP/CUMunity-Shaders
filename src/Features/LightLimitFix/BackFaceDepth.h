#pragma once

/** @brief Depth of the nearest back faces, drawn during the engine's depth prepass, giving contact shadows each occluder's real thickness. */
namespace BackFaceDepth
{
	/** @brief Pixel shader slot the back-face depth is bound to for the Lighting shader. */
	inline constexpr uint32_t PixelSlot = 29;

	/** @brief Hooks the depth prepass and the draw call it replays; needs the D3D11 context. */
	void Install();

	/** @brief True when this frame's depth prepass filled the back-face depth. */
	[[nodiscard]] bool IsAvailable();

	/** @brief Number of draws the previous depth prepass replayed into the back-face depth. */
	[[nodiscard]] uint32_t GetLastDrawCount();

	/** @brief Number of draws the previous depth prepass skipped as landscape or beyond the contact-shadow range. */
	[[nodiscard]] uint32_t GetLastCulledCount();

	/** @brief Binds the back-face depth to the Lighting pixel shader, or clears the slot when it is unavailable. */
	void Bind(ID3D11DeviceContext* a_context);

	/** @brief Releases the depth texture and its views. */
	void Release();
}
