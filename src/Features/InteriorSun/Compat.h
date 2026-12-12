#pragma once

#include <DirectXMath.h>
#include <d3d11_1.h>
#include <winrt/base.h>

#include "Utils/D3D.h"

namespace InteriorSunCompat
{
	inline std::string ToForwardSlashes(std::string a_path)
	{
		std::ranges::replace(a_path, '\\', '/');
		return a_path;
	}

	inline std::string ToGameAssetPath(std::string_view a_path)
	{
		std::string path;
		path.reserve(a_path.size());
		for (char c : a_path)
			path.push_back(c == '/' ? '\\' : static_cast<char>(std::tolower(static_cast<unsigned char>(c))));
		return path;
	}

	inline bool IsSinglePathComponent(std::string_view a_name)
	{
		return !a_name.empty() && a_name.find_first_of("/\\:") == std::string_view::npos && a_name != "." && a_name != "..";
	}

	inline std::string DropRedundantSegments(std::string_view a_path)
	{
		std::string result;
		result.reserve(a_path.size());
		for (std::size_t start = 0; start <= a_path.size();) {
			const auto end = std::min(a_path.find('\\', start), a_path.size());
			const auto segment = a_path.substr(start, end - start);
			if (!segment.empty() && segment != ".") {
				if (!result.empty())
					result += '\\';
				result += segment;
			}
			start = end + 1;
		}
		return result;
	}

	inline std::string ResolveGameAssetPath(std::string_view a_path, std::string_view a_folder)
	{
		std::string path = DropRedundantSegments(ToGameAssetPath(a_path));
		const std::string prefix = std::string(a_folder) + '\\';
		if (path.empty())
			return prefix;
		if (path.front() == a_folder.front()) {
			if (path.starts_with(prefix))
				return path;
			return prefix + path;
		}
		for (std::size_t position = 1; position + a_folder.size() < path.size(); ++position)
			if (path[position - 1] == '\\' && path.compare(position, a_folder.size(), a_folder) == 0 &&
				path[position + a_folder.size()] == '\\')
				return path.substr(position);
		return prefix + path;
	}

	inline bool IsWindowsDeviceName(std::string_view a_segment)
	{
		const auto stem = a_segment.substr(0, a_segment.find('.'));
		if (stem == "con" || stem == "prn" || stem == "aux" || stem == "nul")
			return true;
		return stem.size() == 4 && (stem.starts_with("com") || stem.starts_with("lpt")) && stem[3] >= '1' && stem[3] <= '9';
	}

	inline bool IsValidGameAssetPath(std::string_view a_rootedPath, std::string_view a_folder, std::string_view a_extension) noexcept
	{
		if (a_rootedPath.size() <= a_folder.size() || a_rootedPath.compare(0, a_folder.size(), a_folder) != 0 ||
			a_rootedPath[a_folder.size()] != '\\' || !a_rootedPath.ends_with(a_extension) || a_rootedPath.size() >= MAX_PATH)
			return false;
		for (const char c : a_rootedPath)
			if (static_cast<unsigned char>(c) < ' ' || std::string_view(":*?\"<>|").find(c) != std::string_view::npos)
				return false;
		const std::string_view relative = a_rootedPath.substr(a_folder.size() + 1);
		for (std::string_view rest = relative;;) {
			const auto separator = rest.find('\\');
			const auto segment = rest.substr(0, separator);
			if (!IsSinglePathComponent(segment) || segment.ends_with('.') || segment.ends_with(' ') || IsWindowsDeviceName(segment))
				return false;
			if (separator == std::string_view::npos)
				break;
			rest.remove_prefix(separator + 1);
		}
		const auto lastSeparator = relative.rfind('\\');
		return relative.substr(lastSeparator == std::string_view::npos ? 0 : lastSeparator + 1) != a_extension;
	}

	inline std::string NormalizeMeshPath(std::string_view a_path) { return ResolveGameAssetPath(a_path, "meshes"); }
	inline bool IsValidMeshPath(std::string_view a_path) noexcept { return IsValidGameAssetPath(a_path, "meshes", ".nif"); }
	inline std::string NormalizeTexturePath(std::string_view a_path) { return ResolveGameAssetPath(a_path, "textures"); }
	inline bool IsValidTexturePath(std::string_view a_path) noexcept { return IsValidGameAssetPath(a_path, "textures", ".dds"); }

	template <std::floating_point T>
	[[nodiscard]] constexpr T ClampFiniteOrDefault(T a_value, T a_min, T a_max, T a_default) noexcept
	{
		return std::isfinite(a_value) ? std::clamp(a_value, a_min, a_max) : a_default;
	}

	inline void StoreTransform3x4NoScale(DirectX::XMFLOAT3X4& a_dest, const RE::NiTransform& a_source)
	{
		for (int row = 0; row < 3; ++row) {
			for (int column = 0; column < 3; ++column)
				a_dest.m[row][column] = a_source.rotate.entry[row][column];
		}
		a_dest.m[0][3] = a_source.translate.x;
		a_dest.m[1][3] = a_source.translate.y;
		a_dest.m[2][3] = a_source.translate.z;
	}

	inline winrt::com_ptr<ID3DBlob> CompileShaderBlob(const wchar_t* a_path, const std::vector<std::pair<const char*, const char*>>& a_defines, const char* a_profile, const char* a_program = "main")
	{
		winrt::com_ptr<ID3DBlob> blob;
		if (auto* shader = Util::CompileShader(a_path, a_defines, a_profile, a_program, blob.put()))
			shader->Release();
		return blob;
	}

	struct FullscreenPassScope
	{
		explicit FullscreenPassScope(ID3D11DeviceContext* a_context) :
			ctx(a_context)
		{
			ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
			ctx->OMGetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, dsv.put());
			for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
				rtvs[i].attach(rtv[i]);
			ctx->RSGetViewports(&viewportCount, viewports);
			ctx->OMGetBlendState(blend.put(), blendFactor, &sampleMask);
			ctx->OMGetDepthStencilState(depthStencil.put(), &stencilRef);
			ctx->VSGetShader(vs.put(), nullptr, nullptr);
			ctx->PSGetShader(ps.put(), nullptr, nullptr);
			ctx->GSGetShader(gs.put(), nullptr, nullptr);
			ctx->HSGetShader(hs.put(), nullptr, nullptr);
			ctx->DSGetShader(ds.put(), nullptr, nullptr);
			ctx->RSGetState(raster.put());
			Get(samplers, [&](auto** out) { ctx->PSGetSamplers(0, kSamplerCount, out); });
			Get(srvs, [&](auto** out) { ctx->PSGetShaderResources(0, kSRVCount, out); });
			Get(psCBs, [&](auto** out) { ctx->PSGetConstantBuffers(0, kCBCount, out); });
			Get(vsCBs, [&](auto** out) { ctx->VSGetConstantBuffers(0, kCBCount, out); });
			ctx->IAGetInputLayout(layout.put());
			ID3D11Buffer* vb[kVBCount]{};
			ctx->IAGetVertexBuffers(0, kVBCount, vb, strides, offsets);
			for (UINT i = 0; i < kVBCount; ++i)
				vbs[i].attach(vb[i]);
			ctx->IAGetIndexBuffer(ib.put(), &ibFormat, &ibOffset);
			ctx->IAGetPrimitiveTopology(&topology);
		}

		~FullscreenPassScope()
		{
			ID3D11ShaderResourceView* none[kSRVCount]{};
			ctx->PSSetShaderResources(0, kSRVCount, none);
			ID3D11RenderTargetView* rtv[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT]{};
			for (UINT i = 0; i < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++i)
				rtv[i] = rtvs[i].get();
			ctx->OMSetRenderTargets(D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT, rtv, dsv.get());
			Set(srvs, [&](auto* const* in) { ctx->PSSetShaderResources(0, kSRVCount, in); });
			ctx->RSSetViewports(viewportCount, viewports);
			ctx->OMSetBlendState(blend.get(), blendFactor, sampleMask);
			ctx->OMSetDepthStencilState(depthStencil.get(), stencilRef);
			ctx->VSSetShader(vs.get(), nullptr, 0);
			ctx->PSSetShader(ps.get(), nullptr, 0);
			ctx->GSSetShader(gs.get(), nullptr, 0);
			ctx->HSSetShader(hs.get(), nullptr, 0);
			ctx->DSSetShader(ds.get(), nullptr, 0);
			ctx->RSSetState(raster.get());
			Set(samplers, [&](auto* const* in) { ctx->PSSetSamplers(0, kSamplerCount, in); });
			Set(psCBs, [&](auto* const* in) { ctx->PSSetConstantBuffers(0, kCBCount, in); });
			Set(vsCBs, [&](auto* const* in) { ctx->VSSetConstantBuffers(0, kCBCount, in); });
			ctx->IASetInputLayout(layout.get());
			ID3D11Buffer* vb[kVBCount]{};
			for (UINT i = 0; i < kVBCount; ++i)
				vb[i] = vbs[i].get();
			ctx->IASetVertexBuffers(0, kVBCount, vb, strides, offsets);
			ctx->IASetIndexBuffer(ib.get(), ibFormat, ibOffset);
			ctx->IASetPrimitiveTopology(topology);
		}

		FullscreenPassScope(const FullscreenPassScope&) = delete;
		FullscreenPassScope& operator=(const FullscreenPassScope&) = delete;

	private:
		static constexpr UINT kSRVCount = 16;
		static constexpr UINT kSamplerCount = D3D11_COMMONSHADER_SAMPLER_SLOT_COUNT;
		static constexpr UINT kCBCount = D3D11_COMMONSHADER_CONSTANT_BUFFER_API_SLOT_COUNT;
		static constexpr UINT kVBCount = D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT;

		template <class T, size_t N, class F>
		static void Get(winrt::com_ptr<T> (&a_out)[N], F&& a_get)
		{
			T* raw[N]{};
			a_get(raw);
			for (size_t i = 0; i < N; ++i)
				a_out[i].attach(raw[i]);
		}

		template <class T, size_t N, class F>
		static void Set(const winrt::com_ptr<T> (&a_in)[N], F&& a_set)
		{
			T* raw[N]{};
			for (size_t i = 0; i < N; ++i)
				raw[i] = a_in[i].get();
			a_set(raw);
		}

		ID3D11DeviceContext* ctx;
		winrt::com_ptr<ID3D11RenderTargetView> rtvs[D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT];
		winrt::com_ptr<ID3D11DepthStencilView> dsv;
		UINT viewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
		D3D11_VIEWPORT viewports[D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE]{};
		winrt::com_ptr<ID3D11BlendState> blend;
		FLOAT blendFactor[4]{};
		UINT sampleMask = 0;
		winrt::com_ptr<ID3D11DepthStencilState> depthStencil;
		UINT stencilRef = 0;
		winrt::com_ptr<ID3D11VertexShader> vs;
		winrt::com_ptr<ID3D11PixelShader> ps;
		winrt::com_ptr<ID3D11GeometryShader> gs;
		winrt::com_ptr<ID3D11HullShader> hs;
		winrt::com_ptr<ID3D11DomainShader> ds;
		winrt::com_ptr<ID3D11RasterizerState> raster;
		winrt::com_ptr<ID3D11SamplerState> samplers[kSamplerCount];
		winrt::com_ptr<ID3D11ShaderResourceView> srvs[kSRVCount];
		winrt::com_ptr<ID3D11Buffer> psCBs[kCBCount];
		winrt::com_ptr<ID3D11Buffer> vsCBs[kCBCount];
		winrt::com_ptr<ID3D11InputLayout> layout;
		winrt::com_ptr<ID3D11Buffer> vbs[kVBCount];
		UINT strides[kVBCount]{};
		UINT offsets[kVBCount]{};
		winrt::com_ptr<ID3D11Buffer> ib;
		DXGI_FORMAT ibFormat = DXGI_FORMAT_UNKNOWN;
		UINT ibOffset = 0;
		D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	};
}
