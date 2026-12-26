#pragma once

#include <algorithm>
#include <execution>

#include "Utils/D3D.h"

/// A compute shader with its views at consecutive slots from 0; they are unbound again at the end of its scope.
template <size_t S, size_t U>
class ComputePass
{
public:
	ComputePass(ID3D11ComputeShader* a_shader, ID3D11ShaderResourceView* const (&a_srvs)[S], ID3D11UnorderedAccessView* const (&a_uavs)[U])
	{
		auto context = globals::d3d::context;
		context->CSSetShader(a_shader, nullptr, 0);
		context->CSSetShaderResources(0, (UINT)S, a_srvs);
		context->CSSetUnorderedAccessViews(0, (UINT)U, a_uavs, nullptr);
	}

	~ComputePass()
	{
		static constexpr ID3D11ShaderResourceView* nullSRVs[S] = {};
		static constexpr ID3D11UnorderedAccessView* nullUAVs[U] = {};
		auto context = globals::d3d::context;
		context->CSSetShaderResources(0, (UINT)S, nullSRVs);
		context->CSSetUnorderedAccessViews(0, (UINT)U, nullUAVs, nullptr);
	}

	ComputePass(const ComputePass&) = delete;
	ComputePass& operator=(const ComputePass&) = delete;

	/** @brief Runs the pass over a number of thread groups. */
	void Dispatch(uint a_x, uint a_y = 1, uint a_z = 1) const { globals::d3d::context->Dispatch(a_x, a_y, a_z); }

	/** @brief Runs the pass over the thread groups an earlier pass left at the start of a buffer. */
	void DispatchIndirect(const Buffer& a_args) const { globals::d3d::context->DispatchIndirect(a_args.resource.get(), 0); }
};

/** @brief A compute shader for CompileComputePasses to build. */
struct ComputeSource
{
	winrt::com_ptr<ID3D11ComputeShader>& target;
	const wchar_t* path;
	std::vector<std::pair<const char*, const char*>> defines = {};
	const char* entry = "main";
};

/** @brief Compiles compute shaders side by side and returns once all are done; the target of a failed one is null. */
inline void CompileComputePasses(const std::vector<ComputeSource>& a_sources)
{
	std::for_each(std::execution::par, a_sources.begin(), a_sources.end(), [](const ComputeSource& a_source) {
		a_source.target.attach(reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(a_source.path, a_source.defines, "cs_5_0", a_source.entry)));
	});
}

/** @brief Thread groups that cover a number of threads. */
constexpr uint ThreadGroups(uint a_threads, uint a_groupSize) { return (a_threads + a_groupSize - 1) / a_groupSize; }
