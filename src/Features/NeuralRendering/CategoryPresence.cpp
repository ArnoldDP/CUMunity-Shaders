#include "CategoryPresence.h"

#include "Globals.h"
#include "Utils/D3D.h"

namespace
{
	constexpr const wchar_t* kCategoryPresencePath = L"Data\\Shaders\\NeuralRendering\\CategoryPresenceCS.hlsl";
	/// Texels one CategoryPresenceCS group covers per axis: 16 threads of 4x4 texels each.
	constexpr std::uint32_t kGroupTexels = 64;

	/** Mirrors PresenceParams in CategoryPresenceCS.hlsl. */
	struct PresenceParams
	{
		std::uint32_t extent[2];
		std::uint32_t pad[2];
	};
	static_assert(sizeof(PresenceParams) == 16);
}

bool NeuralRenderingCategoryPresence::EnsureResources()
{
	if (!shaderAttempted) {
		shaderAttempted = true;
		shader.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(kCategoryPresencePath, {}, "cs_5_0")));
		if (shader)
			Util::SetResourceName(shader.get(), "NeuralRendering::CategoryPresenceCS");
		else
			logger::warn("[NeuralRendering] Failed to compile CategoryPresenceCS; Neural Rendering will not pause when nothing on screen would change.");
	}
	if (!shader)
		return false;
	if (codes && codesUAV && params)
		return true;

	auto* device = globals::d3d::device;
	D3D11_BUFFER_DESC paramsDesc{};
	paramsDesc.ByteWidth = sizeof(PresenceParams);
	paramsDesc.Usage = D3D11_USAGE_DEFAULT;
	paramsDesc.BindFlags = D3D11_BIND_CONSTANT_BUFFER;

	D3D11_BUFFER_DESC codesDesc{};
	codesDesc.ByteWidth = sizeof(std::uint32_t);
	codesDesc.Usage = D3D11_USAGE_DEFAULT;
	codesDesc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
	codesDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	codesDesc.StructureByteStride = sizeof(std::uint32_t);

	D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
	uavDesc.Format = DXGI_FORMAT_UNKNOWN;
	uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
	uavDesc.Buffer.NumElements = 1;

	D3D11_BUFFER_DESC stagingDesc{};
	stagingDesc.ByteWidth = sizeof(std::uint32_t);
	stagingDesc.Usage = D3D11_USAGE_STAGING;
	stagingDesc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;

	bool created = SUCCEEDED(device->CreateBuffer(&paramsDesc, nullptr, params.put())) &&
	               SUCCEEDED(device->CreateBuffer(&codesDesc, nullptr, codes.put())) &&
	               SUCCEEDED(device->CreateUnorderedAccessView(codes.get(), &uavDesc, codesUAV.put()));
	for (auto& buffer : staging)
		created = created && SUCCEEDED(device->CreateBuffer(&stagingDesc, nullptr, buffer.put()));
	if (!created) {
		logger::warn("[NeuralRendering] Category presence buffers could not be created; Neural Rendering will not pause when nothing on screen would change.");
		Release();
		shaderAttempted = true;  // Do not retry every frame.
		shader = nullptr;
		return false;
	}

	Util::SetResourceName(params.get(), "NeuralRendering::CategoryPresenceParams");
	Util::SetResourceName(codes.get(), "NeuralRendering::CategoryPresence");
	Util::SetResourceName(codesUAV.get(), "NeuralRendering::CategoryPresence UAV");
	for (auto& buffer : staging)
		Util::SetResourceName(buffer.get(), "NeuralRendering::CategoryPresence Readback");
	Reset();
	return true;
}

bool NeuralRenderingCategoryPresence::Scan(ID3D11ShaderResourceView* a_categories, std::uint32_t a_width, std::uint32_t a_height)
{
	if (!a_categories || !a_width || !a_height || !EnsureResources())
		return false;

	auto* context = globals::d3d::context;
	auto& oldest = staging[slot];
	if (pending[slot]) {
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(oldest.get(), 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &mapped)) || !mapped.pData)
			return true;  // Still in flight: keep it rather than overwrite it.
		latest = *static_cast<const std::uint32_t*>(mapped.pData);
		context->Unmap(oldest.get(), 0);
		pending[slot] = false;
	}

	const PresenceParams values{ { a_width, a_height }, {} };
	context->UpdateSubresource(params.get(), 0, nullptr, &values, 0, 0);
	const UINT zero[4]{};
	context->ClearUnorderedAccessViewUint(codesUAV.get(), zero);

	auto* cb = params.get();
	auto* uav = codesUAV.get();
	context->CSSetShader(shader.get(), nullptr, 0);
	context->CSSetShaderResources(0, 1, &a_categories);
	context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
	context->CSSetConstantBuffers(0, 1, &cb);
	context->Dispatch((a_width + kGroupTexels - 1) / kGroupTexels, (a_height + kGroupTexels - 1) / kGroupTexels, 1);

	ID3D11ShaderResourceView* nullSRV = nullptr;
	ID3D11UnorderedAccessView* nullUAV = nullptr;
	ID3D11Buffer* nullCB = nullptr;
	context->CSSetShaderResources(0, 1, &nullSRV);
	context->CSSetUnorderedAccessViews(0, 1, &nullUAV, nullptr);
	context->CSSetConstantBuffers(0, 1, &nullCB);
	context->CSSetShader(nullptr, nullptr, 0);

	context->CopyResource(oldest.get(), codes.get());
	pending[slot] = true;
	slot = (slot + 1) % kFrames;
	return true;
}

void NeuralRenderingCategoryPresence::Reset()
{
	pending.fill(false);
	slot = 0;
	latest.reset();
}

void NeuralRenderingCategoryPresence::Release()
{
	Reset();
	params = nullptr;
	codes = nullptr;
	codesUAV = nullptr;
	for (auto& buffer : staging)
		buffer = nullptr;
}
