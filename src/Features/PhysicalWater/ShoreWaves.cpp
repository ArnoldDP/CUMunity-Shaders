#include "ShoreWaves.h"

#include "Globals.h"
#include "I18n/I18n.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/UI.h"

namespace
{
	constexpr float kUnitsPerMetre = 70.0f;
	/** @brief Relaxation passes a frame: the travel times reach this many texels further from the shore each frame. */
	constexpr uint32_t kIterations = 8;
	/**
	 * @brief Passes after the last change of the ground, the window or the period until the times have settled: a change
	 * reaches a texel further each pass, so this is eight times the window's side, for shores that wind.
	 */
	constexpr uint32_t kSettlePasses = 8 * ShoreWaves::kSize;
	/** @brief Change of the wave period, as a share of it, that the travel times are solved again for. */
	constexpr float kPeriodTolerance = 0.0025f;
	/** @brief Ground samples a frame: the whole window in about half a second at 60 frames a second. */
	constexpr uint32_t kSamplesPerFrame = 2048;
	/** @brief Texels the camera may stray from the window's centre before the window follows it. */
	constexpr int32_t kRecentreTexels = 16;
	constexpr uint32_t kTexelCount = ShoreWaves::kSize * ShoreWaves::kSize;
	/** @brief Water heights beyond this, game units, mean the cell has no water of its own. */
	constexpr float kMaxWaterHeight = 1.0e7f;

	int32_t PositiveModulo(int32_t a_value, int32_t a_modulus)
	{
		return ((a_value % a_modulus) + a_modulus) % a_modulus;
	}
}

void ShoreWaves::SetupResources()
{
	auto create = [](DXGI_FORMAT a_format, bool a_unordered, const char* a_name) {
		const D3D11_TEXTURE2D_DESC desc{
			.Width = kSize,
			.Height = kSize,
			.MipLevels = 1,
			.ArraySize = 1,
			.Format = a_format,
			.SampleDesc = { 1, 0 },
			.Usage = D3D11_USAGE_DEFAULT,
			.BindFlags = D3D11_BIND_SHADER_RESOURCE | (a_unordered ? static_cast<UINT>(D3D11_BIND_UNORDERED_ACCESS) : 0u),
			.CPUAccessFlags = 0,
			.MiscFlags = 0
		};
		auto texture = eastl::make_unique<Texture2D>(desc, a_name);

		D3D11_SHADER_RESOURCE_VIEW_DESC srvDesc{ .Format = a_format };
		srvDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2D;
		srvDesc.Texture2D = { .MostDetailedMip = 0, .MipLevels = 1 };
		texture->CreateSRV(srvDesc);
		if (a_unordered) {
			D3D11_UNORDERED_ACCESS_VIEW_DESC uavDesc{ .Format = a_format };
			uavDesc.ViewDimension = D3D11_UAV_DIMENSION_TEXTURE2D;
			uavDesc.Texture2D = { .MipSlice = 0 };
			texture->CreateUAV(uavDesc);
		}
		return texture;
	};

	texBed = create(DXGI_FORMAT_R32G32_FLOAT, false, "PhysicalWater::ShoreBed");
	texField[0] = create(DXGI_FORMAT_R32G32B32A32_FLOAT, true, "PhysicalWater::ShoreField0");
	texField[1] = create(DXGI_FORMAT_R32G32B32A32_FLOAT, true, "PhysicalWater::ShoreField1");
	texDebug = create(DXGI_FORMAT_R8G8B8A8_UNORM, true, "PhysicalWater::ShoreDebug");

	// Until the field is first solved it covers no water: no texel is marked sampled
	const float zero[4] = {};
	globals::d3d::context->ClearUnorderedAccessViewFloat(texField[0]->uav.get(), zero);
	globals::d3d::context->ClearUnorderedAccessViewFloat(texField[1]->uav.get(), zero);

	fieldCB = eastl::make_unique<ConstantBuffer>(ConstantBufferDesc<FieldCB>(), "PhysicalWater::ShoreFieldCB");

	samples.assign(kTexelCount, Sample{});
	sampled.assign(kTexelCount, 0);
	unsampledCount = kTexelCount;
	CompileShaders();
}

void ShoreWaves::ClearShaderCache()
{
	relaxCS = nullptr;
	settledPasses = 0;
	debugCS = nullptr;
	CompileShaders();
}

void ShoreWaves::CompileShaders()
{
	struct ShaderInfo
	{
		winrt::com_ptr<ID3D11ComputeShader>* shader;
		const char* define;
	};
	const ShaderInfo shaders[] = {
		{ &relaxCS, "RELAX" },
		{ &debugCS, "DEBUG" },
	};
	constexpr auto path = L"Data\\Shaders\\PhysicalWater\\ShoreWavesCS.hlsl";
	for (const auto& info : shaders) {
		if (auto shader = reinterpret_cast<ID3D11ComputeShader*>(Util::CompileShader(path, { { info.define, nullptr } }, "cs_5_0")))
			info.shader->attach(shader);
		else
			logger::error("[Physical Water] Failed to compile the {} pass of the shore waves; waves reach the shore as they are out at sea", info.define);
	}
}

bool ShoreWaves::ShadersReady() const
{
	return relaxCS && texBed && fieldCB;
}

void ShoreWaves::Deactivate()
{
	active = false;
	windowValid = false;
	fieldValid = false;
	status = Status::Off;
}

float4 ShoreWaves::GetWindow() const
{
	return { static_cast<float>(cornerX), static_cast<float>(cornerY), lastData.Period, active ? 1.0f : 0.0f };
}

ID3D11ShaderResourceView* ShoreWaves::GetFieldSRV() const
{
	return texField[fieldIndex] ? texField[fieldIndex]->srv.get() : nullptr;
}

ShoreWaves::Sample ShoreWaves::SampleGround(RE::TES* a_tes, int32_t a_x, int32_t a_y, float a_cameraZ)
{
	Sample sample;
	RE::NiPoint3 point{ (static_cast<float>(a_x) + 0.5f) * kTexelUnits, (static_cast<float>(a_y) + 0.5f) * kTexelUnits, a_cameraZ };
	float land = 0.0f;
	if (!a_tes->GetLandHeight(point, land) || !std::isfinite(land))
		return sample;
	sample.land = land / kUnitsPerMetre;

	// The water the cell has at that point, also where the ground rises above it, so the waterline can be placed between texels
	point.z = land;
	float water = 0.0f;
	if (auto cell = a_tes->GetCell(point); cell && cell->GetWaterHeight(point, water) && std::isfinite(water) && std::abs(water) < kMaxWaterHeight)
		sample.level = water / kUnitsPerMetre;
	return sample;
}

void ShoreWaves::PlaceWindow(const RE::NiPoint3& a_camera)
{
	constexpr int32_t size = static_cast<int32_t>(kSize);
	const RE::TESWorldSpace* currentWorld = globals::game::tes->GetRuntimeData2().worldSpace;
	int32_t newCornerX = static_cast<int32_t>(std::floor(a_camera.x / kTexelUnits)) - size / 2;
	int32_t newCornerY = static_cast<int32_t>(std::floor(a_camera.y / kTexelUnits)) - size / 2;

	const bool kept = windowValid && worldSpace == currentWorld;
	// The window stays put until the camera has strayed some way, so it moves rarely and many texels at a time
	if (kept && std::max(std::abs(newCornerX - cornerX), std::abs(newCornerY - cornerY)) < kRecentreTexels) {
		newCornerX = cornerX;
		newCornerY = cornerY;
	}

	if (!kept) {
		samples.assign(kTexelCount, Sample{});
		sampled.assign(kTexelCount, 0);
		unsampledCount = kTexelCount;
		cursor = 0;
		dirtyFirst = 0;
		dirtyLast = kSize - 1;
		fieldValid = false;
	} else if (newCornerX != cornerX || newCornerY != cornerY) {
		// Storage texels whose world texel changes hold ground the window no longer covers
		for (int32_t y = 0; y < size; ++y) {
			const int32_t worldY = newCornerY + PositiveModulo(y - newCornerY, size);
			const bool rowHeld = worldY >= cornerY && worldY < cornerY + size;
			for (int32_t x = 0; x < size; ++x) {
				const int32_t worldX = newCornerX + PositiveModulo(x - newCornerX, size);
				if (rowHeld && worldX >= cornerX && worldX < cornerX + size)
					continue;
				const auto index = static_cast<size_t>(y * size + x);
				samples[index] = Sample{};
				if (sampled[index]) {
					sampled[index] = 0;
					++unsampledCount;
				}
				dirtyFirst = std::min(dirtyFirst, static_cast<uint32_t>(y));
				dirtyLast = std::max(dirtyLast, static_cast<uint32_t>(y));
			}
		}
	}

	cornerX = newCornerX;
	cornerY = newCornerY;
	worldSpace = currentWorld;
	windowValid = true;
}

void ShoreWaves::SampleTexels(RE::TES* a_tes, float a_cameraZ)
{
	constexpr int32_t size = static_cast<int32_t>(kSize);
	auto sampleAt = [&](uint32_t a_index) {
		const auto x = static_cast<int32_t>(a_index % kSize);
		const auto y = static_cast<int32_t>(a_index / kSize);
		++lastSampled;
		const Sample sample = SampleGround(a_tes, cornerX + PositiveModulo(x - cornerX, size), cornerY + PositiveModulo(y - cornerY, size), a_cameraZ);
		if (sample.land == samples[a_index].land && sample.level == samples[a_index].level)
			return;
		samples[a_index] = sample;
		dirtyFirst = std::min(dirtyFirst, static_cast<uint32_t>(y));
		dirtyLast = std::max(dirtyLast, static_cast<uint32_t>(y));
	};

	lastSampled = 0;
	uint32_t budget = kSamplesPerFrame;
	while (unsampledCount > 0 && budget > 0) {
		const uint32_t index = cursor;
		cursor = (cursor + 1) % kTexelCount;
		if (sampled[index])
			continue;
		sampleAt(index);
		sampled[index] = 1;
		--unsampledCount;
		--budget;
	}

	// Once every texel is known, one row a frame is sampled again, for cells and water that load in later
	if (unsampledCount == 0 && budget >= kSize) {
		for (uint32_t x = 0; x < kSize; ++x)
			sampleAt(refreshRow * kSize + x);
		refreshRow = (refreshRow + 1) % kSize;
	}
}

void ShoreWaves::UploadSamples()
{
	if (dirtyFirst > dirtyLast)
		return;
	static_assert(sizeof(Sample) == 2 * sizeof(float), "texBed is R32G32_FLOAT");
	const D3D11_BOX box{ 0, dirtyFirst, 0, kSize, dirtyLast + 1, 1 };
	globals::d3d::context->UpdateSubresource(texBed->resource.get(), 0, &box, samples.data() + static_cast<size_t>(dirtyFirst) * kSize, kSize * sizeof(Sample), 0);
	dirtyFirst = UINT32_MAX;
	dirtyLast = 0;
}

void ShoreWaves::Update(float a_period)
{
	auto tes = globals::game::tes;
	if (!ShadersReady() || !tes || Util::IsInterior()) {
		const bool ready = ShadersReady();
		Deactivate();
		status = ready ? Status::Interior : Status::ShadersFailed;
		return;
	}

	const RE::NiPoint3 camera = Util::GetEyePosition();
	PlaceWindow(camera);
	SampleTexels(tes, camera.z);

	// Once the times have settled another pass would change nothing, so none runs until something they depend on changes
	const float period = std::max(a_period, 0.5f);
	const bool periodChanged = std::abs(period - lastData.Period) > kPeriodTolerance * lastData.Period;
	if (!fieldValid || periodChanged || dirtyFirst <= dirtyLast || cornerX != relaxedCornerX || cornerY != relaxedCornerY)
		settledPasses = 0;
	UploadSamples();
	if (settledPasses >= kSettlePasses) {
		lastData.Camera = { camera.x, camera.y };
		return;
	}
	settledPasses += kIterations;

	FieldCB data{};
	data.Corner[0] = cornerX;
	data.Corner[1] = cornerY;
	data.PreviousCorner[0] = relaxedCornerX;
	data.PreviousCorner[1] = relaxedCornerY;
	data.Period = fieldValid && !periodChanged ? lastData.Period : period;
	data.Reset = fieldValid ? 0u : 1u;
	data.Camera = { camera.x, camera.y };

	auto context = globals::d3d::context;
	globals::profiler->BeginPass("PhysicalWater::ShoreWaves");
	ID3D11Buffer* cb = fieldCB->CB();
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetShader(relaxCS.get(), nullptr, 0);
	for (uint32_t pass = 0; pass < kIterations; ++pass) {
		// Only the first pass reads times written for another corner, or none at all
		if (pass < 2)
			fieldCB->Update(data);
		ID3D11ShaderResourceView* resources[2] = { texBed->srv.get(), texField[fieldIndex]->srv.get() };
		ID3D11UnorderedAccessView* target = texField[fieldIndex ^ 1]->uav.get();
		context->CSSetShaderResources(0, 2, resources);
		context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
		context->Dispatch(kSize / 8, kSize / 8, 1);

		// Unbound after every pass, so the next can read what this one wrote
		ID3D11ShaderResourceView* noResources[2] = {};
		ID3D11UnorderedAccessView* noTarget = nullptr;
		context->CSSetShaderResources(0, 2, noResources);
		context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
		fieldIndex ^= 1;
		data.PreviousCorner[0] = cornerX;
		data.PreviousCorner[1] = cornerY;
		data.Reset = 0;
	}
	ID3D11Buffer* noBuffer = nullptr;
	context->CSSetConstantBuffers(0, 1, &noBuffer);
	context->CSSetShader(nullptr, nullptr, 0);
	globals::profiler->EndPass();

	relaxedCornerX = cornerX;
	relaxedCornerY = cornerY;
	lastData = data;
	fieldValid = true;
	active = true;
	status = Status::Running;
}

void ShoreWaves::RenderDebugView()
{
	if (!debugCS || !texDebug || !active)
		return;

	fieldCB->Update(lastData);
	auto context = globals::d3d::context;
	ID3D11Buffer* cb = fieldCB->CB();
	ID3D11ShaderResourceView* resources[2] = { texBed->srv.get(), texField[fieldIndex]->srv.get() };
	ID3D11UnorderedAccessView* target = texDebug->uav.get();
	context->CSSetConstantBuffers(0, 1, &cb);
	context->CSSetShaderResources(0, 2, resources);
	context->CSSetUnorderedAccessViews(0, 1, &target, nullptr);
	context->CSSetShader(debugCS.get(), nullptr, 0);
	context->Dispatch(kSize / 8, kSize / 8, 1);

	ID3D11Buffer* noBuffer = nullptr;
	ID3D11ShaderResourceView* noResources[2] = {};
	ID3D11UnorderedAccessView* noTarget = nullptr;
	context->CSSetConstantBuffers(0, 1, &noBuffer);
	context->CSSetShaderResources(0, 2, noResources);
	context->CSSetUnorderedAccessViews(0, 1, &noTarget, nullptr);
	context->CSSetShader(nullptr, nullptr, 0);
}

#define I18N_KEY_PREFIX "feature.physical_water."

void ShoreWaves::DrawDebug()
{
	const char* statusText = T(TKEY("debug_shallow_off"), "off");
	switch (status) {
	case Status::Interior:
		statusText = T(TKEY("debug_shallow_interior"), "paused, interiors keep the plain surface");
		break;
	case Status::ShadersFailed:
		statusText = T(TKEY("debug_status_failed"), "shaders failed to compile");
		break;
	case Status::Running:
		statusText = T(TKEY("debug_status_running"), "running");
		break;
	default:
		break;
	}
	ImGui::Text(T(TKEY("debug_shore_status"), "Shore waves: %s"), statusText);
	if (!active)
		return;

	ImGui::Text(T(TKEY("debug_shore_samples"), "Ground samples taken last frame: %u; still to sample: %u"), lastSampled, unsampledCount);
	ImGui::TextUnformatted(settledPasses >= kSettlePasses ? T(TKEY("debug_shore_settled"), "Travel times: settled, not solved again until the ground, the window or the wind changes") : T(TKEY("debug_shore_solving"), "Travel times: being solved"));
	ImGui::Text(T(TKEY("debug_shore_period"), "Wave period the travel times are measured with: %.1f s"), lastData.Period);

	RenderDebugView();
	const float side = ImGui::GetFontSize() * 24.0f;
	ImGui::Image(texDebug->srv.get(), { side, side });
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::Text("%s", T(TKEY("debug_shore_view_tooltip"), "Top-down view of the ground the shore waves are built from, north up; the white dot is the camera.\nBrown is dry ground and dark grey ground not sampled yet. Water is darker the deeper it is, down to 10 m, and the white\nlines are its crests, one wave period of travel apart. Purple water has no shore within reach."));
}

#undef I18N_KEY_PREFIX
