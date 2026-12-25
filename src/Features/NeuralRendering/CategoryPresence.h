#pragma once

#include <array>
#include <cstdint>
#include <optional>

#include <d3d11.h>
#include <winrt/base.h>

/**
 * @brief Which material category and object group pairs cover the frame, read back without stalling.
 *
 * Each scan ORs one bit per pair seen in the Masks2 category snapshot, at bit
 * material | group << 3 (CategoryPresenceCS.hlsl), and is read kFrames scans later.
 */
class NeuralRenderingCategoryPresence
{
public:
	/// Scans in flight; a scan's result is read this many scans after it was queued.
	static constexpr std::size_t kFrames = 3;

	/**
	 * @brief Collect the oldest scan if the GPU has finished it, then queue a scan of @p a_categories.
	 *
	 * When the oldest scan is still unfinished it stays queued and no new scan starts, so a slow GPU
	 * delays results rather than dropping them.
	 *
	 * @param a_categories SRV over the category snapshot.
	 * @param a_width Active width of the snapshot; texels beyond it are not scanned.
	 * @param a_height Active height of the snapshot.
	 * @return False when the shader or buffers cannot be created; Latest() then stays empty.
	 */
	bool Scan(ID3D11ShaderResourceView* a_categories, std::uint32_t a_width, std::uint32_t a_height);

	/** @brief The pairs the most recently collected scan saw; empty until one is collected. */
	std::optional<std::uint32_t> Latest() const { return latest; }

	/** @brief Forget queued and collected scans, keeping the GPU resources. */
	void Reset();

	/** @brief Release the GPU resources as well. */
	void Release();

private:
	bool EnsureResources();

	winrt::com_ptr<ID3D11ComputeShader> shader;
	bool shaderAttempted = false;
	winrt::com_ptr<ID3D11Buffer> params;
	winrt::com_ptr<ID3D11Buffer> codes;
	winrt::com_ptr<ID3D11UnorderedAccessView> codesUAV;
	std::array<winrt::com_ptr<ID3D11Buffer>, kFrames> staging;
	std::array<bool, kFrames> pending{};
	std::size_t slot = 0;
	std::optional<std::uint32_t> latest;
};
