// Standalone D3D11 WARP regression checks; run from a VS x64 developer prompt:
// cl /nologo /EHsc /std:c++17 tools/test-neural-temporal.cpp /Febuild/test-neural-temporal.exe /Fobuild/test-neural-temporal.obj /link d3d11.lib d3dcompiler.lib
// build/test-neural-temporal.exe (repository root must be the working directory)
#include <d3d11.h>
#include <d3dcompiler.h>
#include <wrl/client.h>

#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

using Microsoft::WRL::ComPtr;
constexpr unsigned kSize = 8;
using Pixel = std::array<float, 4>;
using Image = std::array<Pixel, kSize * kSize>;

void Check(HRESULT result)
{
	if (FAILED(result))
		throw std::runtime_error("D3D failure: " + std::to_string(result));
}

struct Includes : ID3DInclude
{
	HRESULT Open(D3D_INCLUDE_TYPE, LPCSTR name, LPCVOID, LPCVOID* data, UINT* bytes) override
	{
		for (const auto* root : { "features/Neural Rendering/Shaders/", "package/Shaders/" }) {
			std::ifstream stream(std::string(root) + name, std::ios::binary | std::ios::ate);
			if (!stream)
				continue;
			*bytes = static_cast<UINT>(stream.tellg());
			auto* buffer = new char[*bytes];
			stream.seekg(0);
			stream.read(buffer, *bytes);
			*data = buffer;
			return S_OK;
		}
		return E_FAIL;
	}
	HRESULT Close(LPCVOID data) override
	{
		delete[] static_cast<const char*>(data);
		return S_OK;
	}
};

struct Texture
{
	ComPtr<ID3D11Texture2D> resource;
	ComPtr<ID3D11ShaderResourceView> srv;
	ComPtr<ID3D11UnorderedAccessView> uav;
};

struct Harness
{
	ComPtr<ID3D11Device> device;
	ComPtr<ID3D11DeviceContext> context;
	ComPtr<ID3D11Buffer> constants;
	ComPtr<ID3D11SamplerState> sampler;
	// TransferParams (TransferParams.hlsli) as dwords.
	static constexpr unsigned kCategoryTransferStrengths = 28;
	static constexpr unsigned kPreviousGuideJitter = 92;
	static constexpr unsigned kCategoryLocalTone = 96;
	static constexpr unsigned kCategoryLocalStructure = 108;
	static constexpr unsigned kControlMaskParams = 120;
	std::array<unsigned, 124> params{};
	unsigned checks = 0;

	Harness()
	{
		Check(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0,
			D3D11_SDK_VERSION, &device, nullptr, &context));
		D3D11_BUFFER_DESC buffer{};
		buffer.ByteWidth = sizeof(params);
		buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		Check(device->CreateBuffer(&buffer, nullptr, &constants));
		D3D11_SAMPLER_DESC desc{};
		desc.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
		desc.AddressU = desc.AddressV = desc.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
		desc.MaxLOD = D3D11_FLOAT32_MAX;
		Check(device->CreateSamplerState(&desc, &sampler));
	}

	void SetFloat(unsigned index, float value) { std::memcpy(&params[index], &value, sizeof(value)); }
	void ResetParams()
	{
		params.fill(0);
		params[4] = params[5] = params[6] = params[7] = params[8] = params[9] = kSize;
		SetFloat(2, 1.0f);
		SetFloat(3, 1.0f);
		params[11] = 1;  // StaleAnswer
		params[15] = 1;  // Display gamma
		for (unsigned index = 16; index < 64; ++index)
			SetFloat(index, 1.0f);  // Category strengths
		SetFloat(80, 1.0f);         // BroadLuminosity
		SetFloat(82, 1000000.0f);   // MaxRatio
		SetFloat(85, -1.0f);        // WipePosition
		SetFloat(88, 1.0f);         // Detail luminosity
		for (unsigned index = kCategoryLocalTone; index < kControlMaskParams + 3; ++index)
			SetFloat(index, 1.0f);                // Model tone/structure multipliers; mask intensity, tone, structure
		SetFloat(kControlMaskParams + 3, -1.0f);  // Skin follows Local Structure
	}

	Texture MakeTexture(const Image& image, bool destination = false)
	{
		Texture texture;
		D3D11_TEXTURE2D_DESC desc{};
		desc.Width = desc.Height = kSize;
		desc.MipLevels = desc.ArraySize = desc.SampleDesc.Count = 1;
		desc.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
		desc.BindFlags = D3D11_BIND_SHADER_RESOURCE | (destination ? D3D11_BIND_UNORDERED_ACCESS : 0);
		D3D11_SUBRESOURCE_DATA data{ image.data(), sizeof(Pixel) * kSize, 0 };
		Check(device->CreateTexture2D(&desc, &data, &texture.resource));
		Check(device->CreateShaderResourceView(texture.resource.Get(), nullptr, &texture.srv));
		if (destination)
			Check(device->CreateUnorderedAccessView(texture.resource.Get(), nullptr, &texture.uav));
		return texture;
	}

	ComPtr<ID3D11ComputeShader> Compile(const wchar_t* path, bool reverse)
	{
		Includes includes;
		D3D_SHADER_MACRO macros[]{ { "REVERSE_Z", "1" }, { nullptr, nullptr } };
		ComPtr<ID3DBlob> code, errors;
		auto result = D3DCompileFromFile(path, reverse ? macros : nullptr, &includes, "main", "cs_5_0",
			D3DCOMPILE_WARNINGS_ARE_ERRORS, 0, &code, &errors);
		if (errors)
			std::cerr << static_cast<const char*>(errors->GetBufferPointer());
		Check(result);
		ComPtr<ID3D11ComputeShader> shader;
		Check(device->CreateComputeShader(code->GetBufferPointer(), code->GetBufferSize(), nullptr, &shader));
		return shader;
	}

	Image Run(ID3D11ComputeShader* shader, const std::array<ID3D11ShaderResourceView*, 10>& sources)
	{
		auto output = MakeTexture(Image{}, true);
		context->UpdateSubresource(constants.Get(), 0, nullptr, params.data(), 0, 0);
		auto* cb = constants.Get();
		auto* state = sampler.Get();
		auto* uav = output.uav.Get();
		context->CSSetShader(shader, nullptr, 0);
		context->CSSetShaderResources(0, 10, sources.data());
		context->CSSetUnorderedAccessViews(0, 1, &uav, nullptr);
		context->CSSetConstantBuffers(0, 1, &cb);
		context->CSSetSamplers(0, 1, &state);
		context->Dispatch(1, 1, 1);
		context->ClearState();
		D3D11_TEXTURE2D_DESC desc{};
		output.resource->GetDesc(&desc);
		desc.BindFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Texture2D> readback;
		Check(device->CreateTexture2D(&desc, nullptr, &readback));
		context->CopyResource(readback.Get(), output.resource.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		Image image;
		for (unsigned y = 0; y < kSize; ++y)
			std::memcpy(image.data() + y * kSize, static_cast<const char*>(mapped.pData) + y * mapped.RowPitch, sizeof(Pixel) * kSize);
		context->Unmap(readback.Get(), 0);
		return image;
	}

	// CategoryPresenceCS: the code bits it ORs into its one-element buffer. Its Extent is params[0..1].
	unsigned RunPresence(ID3D11ComputeShader* shader, ID3D11ShaderResourceView* categories)
	{
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = sizeof(unsigned);
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
		desc.StructureByteStride = sizeof(unsigned);
		const unsigned zero = 0;
		D3D11_SUBRESOURCE_DATA data{ &zero, 0, 0 };
		ComPtr<ID3D11Buffer> buffer;
		Check(device->CreateBuffer(&desc, &data, &buffer));
		D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{};
		uavDesc.Format = DXGI_FORMAT_UNKNOWN;
		uavDesc.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uavDesc.Buffer.NumElements = 1;
		ComPtr<ID3D11UnorderedAccessView> uav;
		Check(device->CreateUnorderedAccessView(buffer.Get(), &uavDesc, &uav));
		context->UpdateSubresource(constants.Get(), 0, nullptr, params.data(), 0, 0);
		auto* cb = constants.Get();
		auto* view = uav.Get();
		context->CSSetShader(shader, nullptr, 0);
		context->CSSetShaderResources(0, 1, &categories);
		context->CSSetUnorderedAccessViews(0, 1, &view, nullptr);
		context->CSSetConstantBuffers(0, 1, &cb);
		context->Dispatch(1, 1, 1);
		context->ClearState();
		desc.BindFlags = 0;
		desc.MiscFlags = 0;
		desc.Usage = D3D11_USAGE_STAGING;
		desc.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
		ComPtr<ID3D11Buffer> readback;
		Check(device->CreateBuffer(&desc, nullptr, &readback));
		context->CopyResource(readback.Get(), buffer.Get());
		D3D11_MAPPED_SUBRESOURCE mapped{};
		Check(context->Map(readback.Get(), 0, D3D11_MAP_READ, 0, &mapped));
		const unsigned codes = *static_cast<const unsigned*>(mapped.pData);
		context->Unmap(readback.Get(), 0);
		return codes;
	}

	void ExpectBits(const char* name, unsigned actual, unsigned expected)
	{
		if (actual != expected)
			throw std::runtime_error(std::string(name) + ": got " + std::to_string(actual) + ", expected " + std::to_string(expected));
		++checks;
	}

	void Expect(const char* name, float actual, float expected)
	{
		if (!std::isfinite(actual) || std::abs(actual - expected) > 0.0001f)
			throw std::runtime_error(std::string(name) + ": got " + std::to_string(actual) + ", expected " + std::to_string(expected));
		++checks;
	}

	void ExpectBetween(const char* name, float actual, float low, float high)
	{
		if (!std::isfinite(actual) || actual <= low + 0.0001f || actual >= high - 0.0001f)
			throw std::runtime_error(std::string(name) + ": got " + std::to_string(actual) + ", expected between " + std::to_string(low) + " and " + std::to_string(high));
		++checks;
	}

	void Test(bool reverse, const wchar_t* decodePath)
	{
		ResetParams();
		const float nearDepth = reverse ? 0.2f : 0.8f;
		const float farDepth = reverse ? 0.01f : 0.99f;
		Image motion{}, history{}, depth{}, categories{};
		motion.fill({ -0.125f, 0, 0, 0 });
		history.fill({ -0.25f, 0, nearDepth, 0 });
		depth.fill({ nearDepth, 0, 0, 0 });
		auto compose = Compile(L"features/Neural Rendering/Shaders/NeuralRendering/ComposeMotionCS.hlsl", reverse);
		auto composeCase = [&](const char* name, float expected) {
			auto mv = MakeTexture(motion), prev = MakeTexture(history), z = MakeTexture(depth), cat = MakeTexture(categories);
			Expect(name, Run(compose.Get(), { mv.srv.Get(), prev.srv.Get(), z.srv.Get(), cat.srv.Get() })[4 * kSize + 4][0], expected);
		};
		composeCase("acceleration uses both frames", -0.375f);
		history[4 * kSize + 4][0] = 0.5f;
		composeCase("previous motion sampled along trajectory", -0.375f);
		SetFloat(kPreviousGuideJitter, 0.75f);
		composeCase("previous raster jitter", 0.375f);
		SetFloat(kPreviousGuideJitter, 0.0f);
		history.fill({ 0.125f, 0, nearDepth, 0 });
		composeCase("direction reversal", 0.0f);
		history.fill({ 0, 0, farDepth, 0 });
		composeCase("disocclusion invalidates motion chain", 2.0f);
		history.fill({ 0, 0, nearDepth, 1 });
		composeCase("material change invalidates motion chain", 2.0f);
		motion.fill({ 2, 0, 0, 0 });
		composeCase("offscreen invalidates motion chain", 2.0f);
		motion.fill({ std::numeric_limits<float>::quiet_NaN(), 0, 0, 0 });
		composeCase("non-finite motion is rejected", 2.0f);

		motion.fill({ 0, 0, 0, 0 });
		Image model{}, original{}, proxy{};
		model.fill({ 0.75f, 0.75f, 0.75f, 1 });
		original.fill({ 0.5f, 0.5f, 0.5f, 1 });
		proxy = original;
		auto decode = Compile(decodePath, reverse);
		auto decodePixel = [&]() {
			auto mv = MakeTexture(motion), prev = MakeTexture(history), z = MakeTexture(depth), cat = MakeTexture(categories);
			auto answer = MakeTexture(model), clean = MakeTexture(original), oldProxy = MakeTexture(proxy);
			return Run(decode.Get(), { answer.srv.Get(), clean.srv.Get(), oldProxy.srv.Get(), z.srv.Get(), cat.srv.Get(), nullptr, nullptr, mv.srv.Get(), nullptr, prev.srv.Get() })[4 * kSize + 4][0];
		};
		auto decodeCase = [&](const char* name, float expected) { Expect(name, decodePixel(), expected); };
		history.fill({ 0, 0, nearDepth, 0 });
		decodeCase("matching history preserves enhancement", 0.75f);
		history.fill({ 0, 0, farDepth, 0 });
		decodeCase("same-color exposed surface stays clean", 0.5f);
		history.fill({ 0, 0, nearDepth, 1 });
		decodeCase("same-depth different material stays clean", 0.5f);
		motion.fill({ 2, 0, 0, 0 });
		decodeCase("offscreen stale edit stays clean", 0.5f);
		// A same-surface texel within three guide texels replaces a rejected nearest texel; farther ones do not.
		motion.fill({ 0, 0, 0, 0 });
		history.fill({ 0, 0, farDepth, 0 });
		history[4 * kSize + 6] = { 0, 0, nearDepth, 0 };
		decodeCase("same surface two texels away is found", 0.75f);
		history[4 * kSize + 6] = { 0, 0, farDepth, 0 };
		history[4 * kSize + 0] = { 0, 0, nearDepth, 0 };
		decodeCase("same surface four texels away stays clean", 0.5f);
		// Half the bilinear footprint on the same surface keeps part of the edit.
		history.fill({ 0, 0, farDepth, 0 });
		history[4 * kSize + 3] = { 0, 0, nearDepth, 0 };
		motion.fill({ -0.5f / kSize, 0, 0, 0 });
		ExpectBetween("partial footprint keeps a partial edit", decodePixel(), 0.5f, 0.75f);
		motion.fill({ 2, 0, 0, 0 });
		history.fill({ 0, 0, nearDepth, 1 });
		params[11] = 0;
		decodeCase("fresh evaluation keeps enhancement", 0.75f);
		// An object group's strengths (slots 7-10: Everything Else, Player, NPC, Creature) multiply its
		// material's; other groups' do not apply.
		categories.fill({ (1.0f + 8.0f) / 65535.0f, 0, 0, 0 });  // Skin, Player
		SetFloat(kCategoryTransferStrengths + 8, 0.0f);
		decodeCase("player group strength removes the edit", 0.5f);
		SetFloat(kCategoryTransferStrengths + 8, 0.5f);
		ExpectBetween("group strength scales the edit", decodePixel(), 0.5f, 0.75f);
		categories.fill({ 1.0f / 65535.0f, 0, 0, 0 });  // Skin, Everything Else
		decodeCase("other groups' strengths do not apply", 0.75f);
		SetFloat(kCategoryTransferStrengths + 7, 0.0f);
		decodeCase("everything-else group strength removes the edit", 0.5f);
		SetFloat(kCategoryTransferStrengths + 7, 1.0f);
		SetFloat(kCategoryTransferStrengths + 8, 1.0f);
		categories.fill({ (1.0f + 16.0f) / 65535.0f, 0, 0, 0 });  // Skin, NPC
		SetFloat(kCategoryTransferStrengths + 9, 0.0f);
		decodeCase("npc group strength removes the edit", 0.5f);
		SetFloat(kCategoryTransferStrengths + 9, 1.0f);
		categories.fill({ 0, 0, 0, 0 });
		params[11] = 1;
		motion.fill({ 0, 0, 0, 0 });
		history.fill({ 0, 0, nearDepth, 0 });
		original.fill({ 0.5f, 0, 0, 1 });
		proxy.fill({ 0, 0.5f * std::pow(0.2126f / 0.7152f, 1.0f / 2.2f), 0, 1 });
		decodeCase("equal-luminance chroma change stays clean", 0.5f);

		auto capture = Compile(L"features/Neural Rendering/Shaders/NeuralRendering/CaptureTemporalGuidesCS.hlsl", reverse);
		motion.fill({ 0.125f, -0.25f, 0, 0 });
		categories.fill({ 2.0f / 65535.0f, 0, 0, 0 });
		auto mv = MakeTexture(motion), z = MakeTexture(depth), cat = MakeTexture(categories);
		const auto captured = Run(capture.Get(), { mv.srv.Get(), z.srv.Get(), cat.srv.Get() })[4 * kSize + 4];
		Expect("capture motion x", captured[0], 0.125f);
		Expect("capture motion y", captured[1], -0.25f);
		Expect("capture depth", captured[2], nearDepth);
		Expect("capture unpacked category", captured[3], 2.0f);
		categories.fill({ (2.0f + 16.0f) / 65535.0f, 0, 0, 0 });  // Hair, Player
		auto groupedCat = MakeTexture(categories);
		Expect("capture drops the object group", Run(capture.Get(), { mv.srv.Get(), z.srv.Get(), groupedCat.srv.Get() })[4 * kSize + 4][3], 2.0f);

		// Control mask: RGB = intensity, global x material x group tone, and structure; A = 1.
		auto mask = Compile(L"features/Neural Rendering/Shaders/NeuralRendering/BuildControlMaskCS.hlsl", reverse);
		auto maskPixel = [&]() {
			auto cats = MakeTexture(categories);
			return Run(mask.Get(), { cats.srv.Get() })[4 * kSize + 4];
		};
		SetFloat(kControlMaskParams, 0.8f);
		SetFloat(kControlMaskParams + 1, 1.5f);
		SetFloat(kCategoryLocalTone + 1, 0.5f);  // Skin
		categories.fill({ 1.0f / 65535.0f, 0, 0, 0 });
		auto pixel = maskPixel();
		Expect("mask intensity", pixel[0], 0.8f);
		Expect("mask tone is global x material", pixel[1], 0.75f);
		Expect("mask structure untouched", pixel[2], 1.0f);
		Expect("mask alpha", pixel[3], 1.0f);
		SetFloat(kCategoryLocalStructure + 8, 0.0f);  // Player
		Expect("other groups' structure does not apply", maskPixel()[2], 1.0f);
		categories.fill({ (1.0f + 8.0f) / 65535.0f, 0, 0, 0 });  // Skin, Player
		Expect("player group removes structure", maskPixel()[2], 0.0f);
		SetFloat(kCategoryLocalStructure + 8, 1.0f);
		SetFloat(kControlMaskParams + 3, 0.25f);
		Expect("skin carries skin structure", maskPixel()[2], 0.25f);
		categories.fill({ 0, 0, 0, 0 });
		Expect("other materials keep local structure", maskPixel()[2], 1.0f);
		SetFloat(kCategoryLocalTone, 2.0f);  // Everything Else: 1.5 x 2 clamps to 2
		Expect("mask tone clamps to two", maskPixel()[1], 2.0f);

		// Category presence: one bit per code at material | group << 3, inside Extent only.
		auto presence = Compile(L"features/Neural Rendering/Shaders/NeuralRendering/CategoryPresenceCS.hlsl", reverse);
		params[0] = params[1] = kSize - 1;
		categories.fill({ 1.0f / 65535.0f, 0, 0, 0 });                       // Skin, Everything Else: bit 1
		categories[2 * kSize + 3] = { (2.0f + 16.0f) / 65535.0f, 0, 0, 0 };  // Hair, NPC: bit 18
		categories[5 * kSize + 1] = { (7.0f + 8.0f) / 65535.0f, 0, 0, 0 };   // Invalid material, Player: bit 8
		categories[7 * kSize + 7] = { (3.0f + 24.0f) / 65535.0f, 0, 0, 0 };  // Eyes, Creature: outside Extent
		auto presenceCats = MakeTexture(categories);
		ExpectBits("presence reports each code once", RunPresence(presence.Get(), presenceCats.srv.Get()),
			(1u << 1) | (1u << 18) | (1u << 8));
		params[0] = params[1] = kSize;
		ExpectBits("presence covers the whole extent", RunPresence(presence.Get(), presenceCats.srv.Get()),
			(1u << 1) | (1u << 18) | (1u << 8) | (1u << 27));
	}
};

int wmain(int argc, wchar_t** argv)
{
	try {
		Harness harness;
		const auto* decodePath = argc > 1 ? argv[1] : L"features/Neural Rendering/Shaders/NeuralRendering/DecodeColorCS.hlsl";
		harness.Test(false, decodePath);
		harness.Test(true, decodePath);
		std::cout << "PASS: " << harness.checks << " D3D11 WARP temporal regression checks (normal and Reverse Z).\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << "FAIL: " << error.what() << '\n';
		return 1;
	}
}
