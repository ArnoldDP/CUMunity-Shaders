#include "LandscapeSeamsFix.h"

#include "Features/TerrainHelper.h"
#include "Globals.h"
#include "ShaderCache.h"
#include "State.h"
#include "TruePBR.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/Hash.h"

namespace
{
	constexpr uint32_t SeamsFlag = static_cast<uint32_t>(SIE::ShaderCache::LightingShaderFlags::LandscapeSeams);

	constexpr uint32_t FlagPbr = 1u << 0;
	constexpr uint32_t FlagGlint = 1u << 8;
	constexpr uint32_t FlagDisplacement = 1u << 16;
	constexpr uint32_t FlagValid = 1u << 31;

	constexpr int GridMax = static_cast<int>(LandscapeSeamsFix::GridSize) - 1;
	constexpr float QuadSize = 2048.0f;
	constexpr float MinDelta = 1.0f / 255.0f;
	constexpr float MinLayerWeight = 4.0f / 255.0f;

	constexpr auto DiffuseTexture = static_cast<RE::BSTextureSet::Texture>(0);
	constexpr auto NormalTexture = static_cast<RE::BSTextureSet::Texture>(1);
	constexpr auto DisplacementTexture = static_cast<RE::BSTextureSet::Texture>(3);
	constexpr auto RmaosTexture = static_cast<RE::BSTextureSet::Texture>(5);

	constexpr int PerimeterIndex(int a_x, int a_y)
	{
		if (a_y == 0)
			return a_x;
		if (a_y == GridMax)
			return 17 + a_x;
		if (a_x == 0)
			return 33 + a_y;
		return 48 + a_y;
	}

	constexpr int VertexIndex(int a_x, int a_y)
	{
		return a_y * static_cast<int>(LandscapeSeamsFix::GridSize) + a_x;
	}

	template <class Visit>
	void ForEachBorderVertex(Visit&& a_visit)
	{
		for (int y = 0; y <= GridMax; ++y) {
			const int step = y == 0 || y == GridMax ? 1 : GridMax;
			for (int x = 0; x <= GridMax; x += step)
				a_visit(x, y);
		}
	}

	RE::BSGeometry* GetQuadGeometry(RE::TESObjectLAND* a_land, uint32_t a_quad)
	{
		auto* node = a_land->loadedData->mesh[a_quad];
		if (node == nullptr)
			return nullptr;
		const auto& children = node->GetChildren();
		return children.empty() ? nullptr : static_cast<RE::BSGeometry*>(children[0].get());
	}

	void ReadQuad(RE::TESObjectLAND* a_land, uint32_t a_quad, LandscapeSeamsFix::Quad& a_out)
	{
		const auto& data = *a_land->loadedData;

		auto* base = data.defQuadTextures[a_quad];
		a_out.slots[0] = base != nullptr ? base : GetDefaultLandTexture();
		a_out.grid = std::make_unique<LandscapeSeamsFix::WeightGrid>();
		for (uint32_t layer = 0; layer + 1 < LandscapeSeamsFix::EngineLayers; ++layer) {
			a_out.slots[layer + 1] = data.quadTextures[a_quad][layer];
			for (uint32_t vertex = 0; vertex < LandscapeSeamsFix::GridVertices; ++vertex)
				(*a_out.grid)[layer + 1][vertex] = static_cast<uint8_t>(data.percents[a_quad][vertex][layer]);
		}
		a_out.FinishRead();
	}

	/// Mean share of each texture at one border vertex, over the registered quads that meet there.
	struct BorderMean
	{
		struct Entry
		{
			RE::TESLandTexture* texture;
			float share;
		};

		std::array<Entry, 4 * LandscapeSeamsFix::EngineLayers> entries;  // four quads meet at a corner
		size_t count = 0;
		uint32_t quads = 0;  // a bit per neighbourhood index of the quads that meet here

		void Add(RE::TESLandTexture* a_texture, float a_share)
		{
			for (auto& entry : Entries()) {
				if (entry.texture == a_texture) {
					entry.share += a_share;
					return;
				}
			}
			entries[count++] = { a_texture, a_share };
		}

		std::span<Entry> Entries() { return { entries.data(), count }; }
	};

	/// Sums in the same order from every quad at the vertex, so all of them get the same mean to the bit.
	BorderMean GetBorderMean(const std::array<const LandscapeSeamsFix::Quad*, 9>& a_around, int a_x, int a_y)
	{
		BorderMean mean;
		for (int dy = a_y == 0 ? -1 : 0; dy <= (a_y == GridMax ? 1 : 0); ++dy) {
			for (int dx = a_x == 0 ? -1 : 0; dx <= (a_x == GridMax ? 1 : 0); ++dx) {
				const int index = (dy + 1) * 3 + dx + 1;
				const auto* quad = a_around[index];
				if (quad == nullptr)
					continue;

				const int perimeter = PerimeterIndex(dx < 0 ? GridMax : (dx > 0 ? 0 : a_x), dy < 0 ? GridMax : (dy > 0 ? 0 : a_y));
				uint32_t total = 0;
				for (const auto& layer : quad->border)
					total += layer[perimeter];
				if (total == 0)
					continue;

				mean.quads |= 1u << index;
				for (uint32_t slot = 0; slot < LandscapeSeamsFix::EngineLayers; ++slot) {
					if (const auto weight = quad->border[slot][perimeter]; weight != 0)
						mean.Add(quad->slots[slot], static_cast<float>(weight) / static_cast<float>(total));
				}
			}
		}
		for (auto& entry : mean.Entries())
			entry.share /= static_cast<float>(std::popcount(mean.quads));
		return mean;
	}

	ID3D11ShaderResourceView* GetView(const RE::NiSourceTexturePtr& a_texture)
	{
		return a_texture != nullptr && a_texture->rendererTexture != nullptr ? REX::W32::AsReal(a_texture->rendererTexture->resourceView) : nullptr;
	}
}

uint16_t LandscapeSeamsFix::LayerId(const RE::TESLandTexture* a_texture)
{
	return a_texture != nullptr ? static_cast<uint16_t>((a_texture->GetFormID() * 0x9E3779B1u) >> 16) : uint16_t{ 0 };
}

void LandscapeSeamsFix::Quad::FinishRead()
{
	auto& weights = *grid;
	for (uint32_t vertex = 0; vertex < GridVertices; ++vertex) {
		uint32_t total = 0;
		for (uint32_t layer = 1; layer < EngineLayers; ++layer)
			total += weights[layer][vertex];
		weights[0][vertex] = static_cast<uint8_t>(total < 255 ? 255 - total : 0);
		for (uint32_t layer = 0; layer < EngineLayers; ++layer) {
			if (slots[layer] == nullptr)
				weights[layer][vertex] = 0;
		}
	}
	ForEachBorderVertex([&](int x, int y) {
		for (uint32_t layer = 0; layer < EngineLayers; ++layer)
			border[layer][PerimeterIndex(x, y)] = weights[layer][VertexIndex(x, y)];
	});
	std::ranges::transform(slots, layerIds.begin(), LayerId);
}

bool LandscapeSeamsFix::IsBlended(RE::BSGeometry* a_geometry)
{
	const std::shared_lock lock(mutex);
	const auto loadedIt = loadedQuads.find(a_geometry);
	if (loadedIt == loadedQuads.end())
		return false;
	const auto quadIt = quads.find(loadedIt->second);
	return quadIt != quads.end() && quadIt->second.resources;
}

void LandscapeSeamsFix::Bind(RE::BSGeometry* a_geometry, bool a_blended)
{
	std::shared_ptr<Resources> resources;
	boundLayerIds = { 0, 1, 2, 3, 4, 5, 6, 7 };
	{
		const std::shared_lock lock(mutex);
		if (const auto loadedIt = loadedQuads.find(a_geometry); loadedIt != loadedQuads.end()) {
			if (const auto quadIt = quads.find(loadedIt->second); quadIt != quads.end()) {
				if (a_blended)
					resources = quadIt->second.resources;
				boundLayerIds = resources ? resources->layerIds : quadIt->second.layerIds;
			}
		}
	}
	bound = std::move(resources);
	if (!a_blended)
		return;

	std::array<ID3D11ShaderResourceView*, NumPSTextures> views{};
	if (bound) {
		views[0] = bound->weights.get();
		views[1] = bound->data.get();
		for (uint32_t extra = 0; extra < MaxExtraLayers; ++extra) {
			for (uint32_t texture = 0; texture < TexturesPerExtra; ++texture)
				views[2 + extra * TexturesPerExtra + texture] = GetView(bound->extras[extra][texture]);
		}
	}

	globals::d3d::context->PSSetShaderResources(FirstPSTexture, NumPSTextures, views.data());
}

void LandscapeSeamsFix::BindDisplacements(ID3D11DeviceContext* a_context, uint32_t a_slot) const
{
	std::array<ID3D11ShaderResourceView*, MaxExtraLayers> views{};
	if (bound)
		std::ranges::transform(bound->displacements, views.begin(), GetView);
	a_context->PSSetShaderResources(a_slot, MaxExtraLayers, views.data());
}

LandscapeSeamsFix::Neighbourhood LandscapeSeamsFix::FindNeighbours(const QuadKey& a_key) const
{
	Neighbourhood around{};
	for (int i = 0; i < static_cast<int>(around.size()); ++i) {
		if (const auto it = quads.find({ a_key.worldSpace, a_key.x + i % 3 - 1, a_key.y + i / 3 - 1 }); it != quads.end())
			around[i] = &it->second;
	}
	return around;
}

LandscapeSeamsFix::Extras LandscapeSeamsFix::PickExtras(const Neighbourhood& a_around)
{
	struct Candidate
	{
		RE::TESLandTexture* texture;
		float total;
		float peak;
	};
	const auto& own = *a_around[4];
	std::vector<Candidate> candidates;
	ForEachBorderVertex([&](int x, int y) {
		auto mean = GetBorderMean(a_around, x, y);
		for (const auto& entry : mean.Entries()) {
			if (std::ranges::contains(own.slots, entry.texture))
				continue;
			auto it = std::ranges::find(candidates, entry.texture, &Candidate::texture);
			if (it == candidates.end())
				it = candidates.insert(it, { entry.texture, 0.0f, 0.0f });
			it->total += entry.share;
			it->peak = std::max(it->peak, entry.share);
		}
	});
	std::erase_if(candidates, [&](const Candidate& a_candidate) {
		auto* textureSet = a_candidate.texture->textureSet;
		// The vanilla terrain shader would read a PBR base color as an sRGB diffuse.
		return a_candidate.peak < MinLayerWeight || textureSet == nullptr || (!own.pbr && globals::features::truePBR.IsPBRTextureSet(Util::ResolveSeasonalSwap(textureSet)));
	});
	std::ranges::sort(candidates, [](const Candidate& a_left, const Candidate& a_right) {
		return a_left.total != a_right.total ? a_left.total > a_right.total : a_left.texture->GetFormID() < a_right.texture->GetFormID();
	});

	Extras extras{};
	std::ranges::transform(candidates | std::views::take(MaxExtraLayers), extras.begin(), &Candidate::texture);
	return extras;
}

LandscapeSeamsFix::Healed LandscapeSeamsFix::Heal(const QuadKey& a_key, const Quad& a_quad, ExtrasCache& a_cache) const
{
	const auto around = FindNeighbours(a_key);
	std::array<Extras, 9> extras{};
	for (int i = 0; i < static_cast<int>(around.size()); ++i) {
		if (around[i] == nullptr)
			continue;
		const QuadKey key{ a_key.worldSpace, a_key.x + i % 3 - 1, a_key.y + i / 3 - 1 };
		const auto [it, added] = a_cache.try_emplace(key);
		if (added)
			it->second = PickExtras(i == 4 ? around : FindNeighbours(key));
		extras[i] = it->second;
	}

	Healed healed;
	healed.pbr = a_quad.pbr;
	std::ranges::copy(a_quad.slots, healed.layers.begin());
	std::ranges::copy(extras[4], healed.layers.begin() + EngineLayers);
	std::ranges::transform(healed.layers, healed.layerIds.begin(), LayerId);
	// MaxLayers for a texture the quad does not draw; one in two slots draws as the first.
	const auto layerOf = [&](const RE::TESLandTexture* a_texture) { return static_cast<size_t>(std::ranges::find(healed.layers, a_texture) - healed.layers.begin()); };

	std::array<std::array<float, MaxLayers>, GridVertices> own{};
	for (uint32_t vertex = 0; vertex < GridVertices; ++vertex) {
		uint32_t total = 0;
		for (const auto& layer : *a_quad.grid)
			total += layer[vertex];
		for (uint32_t slot = 0; slot < EngineLayers; ++slot) {
			if (const auto weight = (*a_quad.grid)[slot][vertex]; weight != 0)
				own[vertex][layerOf(a_quad.slots[slot])] += static_cast<float>(weight) / static_cast<float>(total);
		}
	}

	std::array<std::array<float, PerimeterVertices>, MaxLayers> delta{};
	float maxDelta = 0.0f;
	ForEachBorderVertex([&](int x, int y) {
		auto mean = GetBorderMean(around, x, y);
		if (mean.quads == 0)
			return;

		const auto everyQuadDraws = [&](const RE::TESLandTexture* a_texture) {
			for (size_t i = 0; i < around.size(); ++i) {
				if ((mean.quads & (1u << i)) != 0 && !std::ranges::contains(around[i]->slots, a_texture) && !std::ranges::contains(extras[i], a_texture))
					return false;
			}
			return true;
		};
		float common = 0.0f;
		std::array<bool, std::tuple_size_v<decltype(mean.entries)>> isCommon{};
		for (size_t i = 0; i < mean.count; ++i) {
			isCommon[i] = everyQuadDraws(mean.entries[i].texture);
			if (isCommon[i])
				common += mean.entries[i].share;
		}
		// A texture some quad here cannot draw leaves the border; where that takes over half, the shared one covering most of their borders fills in.
		const float limited = std::min(1.0f, 2.0f * common);
		RE::TESLandTexture* fill = nullptr;
		if (limited < 1.0f) {
			uint32_t most = 0;
			for (auto* texture : healed.layers) {
				if (texture == nullptr || !everyQuadDraws(texture))
					continue;
				uint32_t total = 0;
				for (size_t i = 0; i < around.size(); ++i) {
					for (uint32_t slot = 0; (mean.quads & (1u << i)) != 0 && slot < EngineLayers; ++slot) {
						if (around[i]->slots[slot] == texture)
							total = std::accumulate(around[i]->border[slot].begin(), around[i]->border[slot].end(), total);
					}
				}
				if (fill == nullptr || total > most || (total == most && texture->GetFormID() < fill->GetFormID())) {
					fill = texture;
					most = total;
				}
			}
		}
		std::array<float, MaxLayers> target{};
		for (size_t i = 0; i < mean.count; ++i) {
			const auto& entry = mean.entries[i];
			if (const size_t layer = layerOf(entry.texture); layer < MaxLayers)
				target[layer] += isCommon[i] ? entry.share / common * limited : (fill != nullptr ? 0.0f : entry.share * (1.0f - limited));
		}
		if (fill != nullptr)
			target[layerOf(fill)] += 1.0f - limited;
		for (uint32_t layer = 0; layer < MaxLayers; ++layer) {
			const float change = target[layer] - own[VertexIndex(x, y)][layer];
			delta[layer][PerimeterIndex(x, y)] = change;
			maxDelta = std::max(maxDelta, std::abs(change));
		}
	});
	// A texture in two slots draws as one: the height blend would weigh its halves apart from a whole.
	bool repeated = false;
	for (uint32_t slot = 1; slot < EngineLayers; ++slot)
		repeated |= a_quad.slots[slot] != nullptr && layerOf(a_quad.slots[slot]) != slot;
	healed.active = maxDelta >= MinDelta || repeated;
	if (maxDelta < MinDelta)
		delta = {};

	std::array<float, GridSize> falloff{};
	for (int distance = 0; distance <= GridMax; ++distance) {
		const float t = std::min(1.0f, static_cast<float>(distance) / static_cast<float>(BlendRadius));
		falloff[distance] = 1.0f - t * t * (3.0f - 2.0f * t);
	}

	for (int y = 0; y <= GridMax; ++y) {
		const float fy0 = falloff[y];
		const float fy1 = falloff[GridMax - y];
		for (int x = 0; x <= GridMax; ++x) {
			const float fx0 = falloff[x];
			const float fx1 = falloff[GridMax - x];
			const int vertex = VertexIndex(x, y);

			std::array<float, MaxLayers> field{};
			float total = 0.0f;
			for (uint32_t layer = 0; layer < MaxLayers; ++layer) {
				const auto& change = delta[layer];
				float value = fx0 * change[PerimeterIndex(0, y)] + fx1 * change[PerimeterIndex(GridMax, y)] + fy0 * change[PerimeterIndex(x, 0)] + fy1 * change[PerimeterIndex(x, GridMax)];
				value -= fx0 * fy0 * change[PerimeterIndex(0, 0)] + fx1 * fy0 * change[PerimeterIndex(GridMax, 0)] + fx0 * fy1 * change[PerimeterIndex(0, GridMax)] + fx1 * fy1 * change[PerimeterIndex(GridMax, GridMax)];
				field[layer] = std::max(0.0f, own[vertex][layer] + value);
				total += field[layer];
			}
			if (total <= 0.0f) {
				healed.weights[0][vertex] = 255;
				continue;
			}
			for (uint32_t layer = 0; layer < MaxLayers; ++layer)
				healed.weights[layer][vertex] = static_cast<uint8_t>(std::lround(field[layer] / total * 255.0f));
		}
	}

	healed.hash = 2;
	if (healed.active) {
		size_t hash = std::hash<std::string_view>{}({ reinterpret_cast<const char*>(healed.weights.data()), sizeof(healed.weights) });
		Util::CombineHash(hash, healed.pbr);
		for (const auto* layer : healed.layers)
			Util::CombineHash(hash, reinterpret_cast<size_t>(layer != nullptr ? Util::ResolveSeasonalSwap(layer->textureSet) : nullptr));
		healed.hash = hash | 1;
	}
	return healed;
}

std::shared_ptr<LandscapeSeamsFix::Resources> LandscapeSeamsFix::CreateResources(const QuadKey& a_key, const Healed& a_healed)
{
	auto resources = std::make_shared<Resources>();
	const auto& defaults = globals::game::graphicsState->GetRuntimeData();
	auto& truePBR = globals::features::truePBR;

	resources->layerIds = a_healed.layerIds;

	QuadData data{};
	data.Origin = { static_cast<float>(a_key.x) * QuadSize, static_cast<float>(a_key.y) * QuadSize };
	data.Flags = FlagValid;

	for (uint32_t extra = 0; extra < MaxExtraLayers; ++extra) {
		data.PBRParams[extra] = { 1.0f, 1.0f, 0.04f, 0.0f };

		auto* landTexture = a_healed.layers[EngineLayers + extra];
		auto* textureSet = landTexture != nullptr ? Util::ResolveSeasonalSwap(landTexture->textureSet) : nullptr;
		if (textureSet == nullptr)
			continue;
		data.ExtraCount = extra + 1;

		auto& layer = resources->extras[extra];
		auto& displacement = resources->displacements[extra];
		textureSet->SetTexture(DiffuseTexture, layer[0]);
		textureSet->SetTexture(NormalTexture, layer[1]);

		if (a_healed.pbr) {
			if (const auto* pbrData = truePBR.GetPBRTextureSetData(textureSet)) {
				textureSet->SetTexture(RmaosTexture, layer[2]);
				textureSet->SetTexture(DisplacementTexture, displacement);

				data.Flags |= FlagPbr << extra;
				if (pbrData->glintParameters.enabled)
					data.Flags |= FlagGlint << extra;
				data.PBRParams[extra] = { pbrData->roughnessScale, pbrData->displacementScale, pbrData->specularLevel, 0.0f };
				data.GlintParams[extra] = {
					pbrData->glintParameters.screenSpaceScale,
					40.0f - pbrData->glintParameters.logMicrofacetDensity,
					pbrData->glintParameters.microfacetRoughness,
					pbrData->glintParameters.densityRandomization
				};
				if (layer[2] == nullptr)
					layer[2] = defaults.defaultTextureWhite;
			}
		} else {
			static_assert(MaxExtraLayers == 2, "IsSnow and SpecPower hold one component per borrowed layer");
			(extra == 0 ? data.IsSnow.x : data.IsSnow.y) = landTexture->shaderTextureIndex != 0 ? 1.0f : 0.0f;
			(extra == 0 ? data.SpecPower.x : data.SpecPower.y) = static_cast<float>(static_cast<uint8_t>(landTexture->specularExponent));
			if (auto* displacementSet = globals::features::terrainHelper.GetDisplacementSet(landTexture))
				displacementSet->SetTexture(DisplacementTexture, displacement);
		}

		// The engine's stand-ins for a missing map.
		if (displacement == defaults.defaultTextureBlack || displacement == defaults.defaultTextureNormalMap)
			displacement = nullptr;
		if (displacement != nullptr)
			data.Flags |= FlagDisplacement << extra;
		if (layer[0] == nullptr)
			layer[0] = defaults.defaultTextureBlack;
		if (layer[1] == nullptr)
			layer[1] = defaults.defaultTextureNormalMap;
	}

	constexpr uint32_t sliceCount = (MaxLayers + 3) / 4;
	constexpr uint32_t sliceBytes = GridVertices * 4;
	std::array<std::array<uint8_t, sliceBytes>, sliceCount> pixels{};
	for (uint32_t layer = 0; layer < MaxLayers; ++layer) {
		auto& slice = pixels[layer / 4];
		const uint32_t channel = layer % 4;
		for (uint32_t vertex = 0; vertex < GridVertices; ++vertex) {
			slice[vertex * 4 + channel] = a_healed.weights[layer][vertex];
		}
	}

	auto* device = globals::d3d::device;

	D3D11_TEXTURE2D_DESC textureDesc{};
	textureDesc.Width = GridSize;
	textureDesc.Height = GridSize;
	textureDesc.MipLevels = 1;
	textureDesc.ArraySize = sliceCount;
	textureDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	textureDesc.SampleDesc = { 1, 0 };
	textureDesc.Usage = D3D11_USAGE_IMMUTABLE;
	textureDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	std::array<D3D11_SUBRESOURCE_DATA, sliceCount> textureData{};
	for (uint32_t slice = 0; slice < sliceCount; ++slice) {
		textureData[slice].pSysMem = pixels[slice].data();
		textureData[slice].SysMemPitch = GridSize * 4;
	}

	winrt::com_ptr<ID3D11Texture2D> texture;
	if (FAILED(device->CreateTexture2D(&textureDesc, textureData.data(), texture.put())))
		return nullptr;
	Util::SetResourceName(texture.get(), "LandscapeSeamsFix::Weights");

	D3D11_SHADER_RESOURCE_VIEW_DESC textureViewDesc{};
	textureViewDesc.Format = textureDesc.Format;
	textureViewDesc.ViewDimension = D3D11_SRV_DIMENSION_TEXTURE2DARRAY;
	textureViewDesc.Texture2DArray.MipLevels = 1;
	textureViewDesc.Texture2DArray.ArraySize = sliceCount;
	if (FAILED(device->CreateShaderResourceView(texture.get(), &textureViewDesc, resources->weights.put())))
		return nullptr;
	Util::SetResourceName(resources->weights.get(), "LandscapeSeamsFix::Weights SRV");

	D3D11_BUFFER_DESC bufferDesc{};
	bufferDesc.ByteWidth = sizeof(QuadData);
	bufferDesc.Usage = D3D11_USAGE_IMMUTABLE;
	bufferDesc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	bufferDesc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_STRUCTURED;
	bufferDesc.StructureByteStride = sizeof(QuadData);

	D3D11_SUBRESOURCE_DATA bufferData{};
	bufferData.pSysMem = &data;

	winrt::com_ptr<ID3D11Buffer> buffer;
	if (FAILED(device->CreateBuffer(&bufferDesc, &bufferData, buffer.put())))
		return nullptr;
	Util::SetResourceName(buffer.get(), "LandscapeSeamsFix::QuadData");

	D3D11_SHADER_RESOURCE_VIEW_DESC bufferViewDesc{};
	bufferViewDesc.Format = DXGI_FORMAT_UNKNOWN;
	bufferViewDesc.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
	bufferViewDesc.Buffer.NumElements = 1;
	if (FAILED(device->CreateShaderResourceView(buffer.get(), &bufferViewDesc, resources->data.put())))
		return nullptr;
	Util::SetResourceName(resources->data.get(), "LandscapeSeamsFix::QuadData SRV");

	return resources;
}

void LandscapeSeamsFix::Rebuild(const std::vector<QuadKey>& a_keys)
{
	struct Pending
	{
		QuadKey key;
		uint64_t generation = 0;
		bool unchanged = false;
		Healed healed;
		std::shared_ptr<Resources> resources;
	};
	std::vector<Pending> pending;
	pending.reserve(a_keys.size());
	{
		const std::unique_lock lock(mutex);
		for (const auto& key : a_keys) {
			const auto it = quads.find(key);
			if (it == quads.end() || !it->second.grid || !it->second.geometry)
				continue;

			auto& entry = pending.emplace_back();
			entry.key = key;
			entry.generation = ++it->second.generation;
		}
	}

	{
		const std::shared_lock lock(mutex);
		ExtrasCache cache;
		for (auto& entry : pending) {
			const auto it = quads.find(entry.key);
			if (it == quads.end() || !it->second.grid || it->second.generation != entry.generation)
				continue;
			entry.healed = Heal(entry.key, it->second, cache);
			entry.unchanged = entry.healed.hash == it->second.blendHash && (it->second.resources != nullptr || !entry.healed.active);
		}
	}

	for (auto& entry : pending) {
		if (entry.healed.active && !entry.unchanged)
			entry.resources = CreateResources(entry.key, entry.healed);
	}

	{
		const std::unique_lock lock(mutex);
		for (auto& entry : pending) {
			const auto it = quads.find(entry.key);
			if (entry.unchanged || it == quads.end() || it->second.generation != entry.generation)
				continue;
			auto& quad = it->second;
			if (quad.blendHash != 0 && quad.blendHash != entry.healed.hash)
				changedQuads.push_back(entry.key);
			quad.blendHash = entry.healed.hash;
			std::swap(quad.resources, entry.resources);
		}
	}
}

void LandscapeSeamsFix::EnterWorldSpace(uint32_t a_worldSpace)
{
	if (a_worldSpace == currentWorldSpace)
		return;
	currentWorldSpace = a_worldSpace;
	std::erase_if(quads, [&](const auto& a_entry) { return a_entry.first.worldSpace != a_worldSpace && a_entry.second.geometry == nullptr; });
}

template <class Visit>
void LandscapeSeamsFix::ForEachInfluenced(const QuadKey& a_key, Visit&& a_visit) const
{
	for (int32_t dy = -InfluenceRadius; dy <= InfluenceRadius; ++dy) {
		for (int32_t dx = -InfluenceRadius; dx <= InfluenceRadius; ++dx) {
			const QuadKey key{ a_key.worldSpace, a_key.x + dx, a_key.y + dy };
			if (const auto it = quads.find(key); it != quads.end() && it->second.grid && it->second.geometry)
				a_visit(key);
		}
	}
}

void LandscapeSeamsFix::TESObjectLAND_SetupMaterial(RE::TESObjectLAND* a_land)
{
	if (a_land == nullptr || a_land->loadedData == nullptr || a_land->parentCell == nullptr)
		return;

	auto* cell = a_land->parentCell;
	if (!cell->IsExteriorCell())
		return;

	const auto* coordinates = cell->GetCoordinates();
	const auto* worldSpace = Util::GetLandDataWorldspace(cell->GetRuntimeData().worldSpace);
	if (coordinates == nullptr || worldSpace == nullptr)
		return;

	struct LoadedQuad
	{
		QuadKey key;
		Quad quad;
	};
	std::vector<LoadedQuad> loadedNow;
	loadedNow.reserve(4);
	// Asked directly: True PBR's own SetupMaterial detour may assign the PBR property only after this hook returns.
	const bool pbr = globals::features::truePBR.IsPBRLand(a_land);

	for (uint32_t quadIndex = 0; quadIndex < 4; ++quadIndex) {
		auto* geometry = GetQuadGeometry(a_land, quadIndex);
		if (geometry == nullptr)
			continue;

		auto& entry = loadedNow.emplace_back();
		entry.key = {
			worldSpace->GetFormID(),
			coordinates->cellX * 2 + static_cast<int32_t>(quadIndex & 1),
			coordinates->cellY * 2 + static_cast<int32_t>(quadIndex >> 1)
		};
		ReadQuad(a_land, quadIndex, entry.quad);
		geometry->IncRefCount();
		entry.quad.geometry = geometry;
		entry.quad.pbr = pbr;
	}

	if (loadedNow.empty())
		return;

	std::vector<QuadKey> keys;
	keys.reserve(4 + (2 * InfluenceRadius + 2) * (2 * InfluenceRadius + 2));
	std::vector<std::shared_ptr<Resources>> staleResources;
	{
		const std::unique_lock lock(mutex);

		// Unloaded quads stay registered so their neighbours still blend against their borders.
		EnterWorldSpace(worldSpace->GetFormID());

		std::vector<QuadKey> differing;
		for (auto& entry : loadedNow) {
			auto& quad = quads[entry.key];
			if (quad.geometry != nullptr) {
				loadedQuads.erase(quad.geometry);
				retiredGeometry.push_back(quad.geometry);
			}
			loadedQuads[entry.quad.geometry] = entry.key;

			if (quad.slots != entry.quad.slots || quad.border != entry.quad.border || quad.pbr != entry.quad.pbr)
				differing.push_back(entry.key);
			quad.slots = entry.quad.slots;
			quad.border = entry.quad.border;
			quad.grid = std::move(entry.quad.grid);
			quad.layerIds = entry.quad.layerIds;
			quad.geometry = entry.quad.geometry;
			quad.pbr = entry.quad.pbr;
			// Healed from the previous data, so they must not be bound until Rebuild replaces them.
			staleResources.push_back(std::move(quad.resources));

			keys.push_back(entry.key);
		}

		for (const auto& changedKey : differing) {
			ForEachInfluenced(changedKey, [&](const QuadKey& a_key) {
				if (!std::ranges::contains(keys, a_key))
					keys.push_back(a_key);
			});
		}
	}

	Rebuild(keys);
}

bool LandscapeSeamsFix::HasCell(uint32_t a_worldSpace, int32_t a_cellX, int32_t a_cellY)
{
	const std::shared_lock lock(mutex);
	for (int32_t quad = 0; quad < 4; ++quad) {
		if (!quads.contains({ a_worldSpace, a_cellX * 2 + (quad & 1), a_cellY * 2 + (quad >> 1) }))
			return false;
	}
	return true;
}

void LandscapeSeamsFix::AddDistantCell(uint32_t a_worldSpace, int32_t a_cellX, int32_t a_cellY, const std::array<Quad, 4>& a_quads)
{
	const std::unique_lock lock(mutex);
	EnterWorldSpace(a_worldSpace);
	if (quads.size() > pruneAt) {
		std::erase_if(quads, [&](const auto& a_entry) {
			return a_entry.second.geometry == nullptr && std::max(std::abs(a_entry.first.x - a_cellX * 2), std::abs(a_entry.first.y - a_cellY * 2)) > KeptRadius;
		});
		pruneAt = quads.size() + MaxQuads;
	}
	for (int32_t i = 0; i < 4; ++i) {
		const QuadKey key{ a_worldSpace, a_cellX * 2 + (i & 1), a_cellY * 2 + (i >> 1) };
		const auto [it, added] = quads.try_emplace(key);
		if (!added)
			continue;
		it->second.slots = a_quads[i].slots;
		it->second.border = a_quads[i].border;
		it->second.layerIds = a_quads[i].layerIds;
		it->second.pbr = a_quads[i].pbr;
		ForEachInfluenced(key, [&](const QuadKey& a_key) { pendingQuads.insert(a_key); });
	}
}

void LandscapeSeamsFix::ForgetDistant()
{
	const std::unique_lock lock(mutex);
	std::erase_if(quads, [](const auto& a_entry) { return a_entry.second.geometry == nullptr; });
}

LandscapeSeamsFix::Healed LandscapeSeamsFix::HealDistant(const QuadKey& a_key, const Quad& a_quad)
{
	const std::shared_lock lock(mutex);
	ExtrasCache cache;
	return Heal(a_key, a_quad, cache);
}

std::vector<LandscapeSeamsFix::QuadKey> LandscapeSeamsFix::TakeChangedQuads()
{
	const std::unique_lock lock(mutex);
	return std::exchange(changedQuads, {});
}

void LandscapeSeamsFix::Reset()
{
	std::vector<RE::BSGeometry*> released;
	std::vector<std::shared_ptr<Resources>> releasedResources;
	std::vector<QuadKey> rebuild;
	{
		const std::unique_lock lock(mutex, std::try_to_lock);
		if (!lock.owns_lock())
			return;
		released.swap(retiredGeometry);

		for (auto it = loadedQuads.begin(); it != loadedQuads.end();) {
			const auto quadIt = quads.find(it->second);
			if (quadIt == quads.end()) {
				it = loadedQuads.erase(it);
				continue;
			}

			auto& quad = quadIt->second;
			if (quad.geometry == nullptr || quad.geometry != it->first) {
				it = loadedQuads.erase(it);
				continue;
			}

			if (quad.geometry->GetRefCount() <= 1) {
				released.push_back(quad.geometry);
				releasedResources.push_back(std::move(quad.resources));
				quad.geometry = nullptr;
				quad.grid.reset();
				quad.blendHash = 0;
				++quad.generation;
				it = loadedQuads.erase(it);
				continue;
			}

			++it;
		}

		while (!pendingQuads.empty() && rebuild.size() < RebuildsPerFrame)
			rebuild.push_back(pendingQuads.extract(pendingQuads.begin()).value());
	}

	for (auto* geometry : released) {
		geometry->DecRefCount();
	}
	if (!rebuild.empty())
		Rebuild(rebuild);
}

struct LandscapeSeamsFix::Hooks
{
	struct TESObjectLAND_SetupMaterial
	{
		static bool thunk(RE::TESObjectLAND* a_land)
		{
			const bool result = func(a_land);
			if (result)
				GetInstance().TESObjectLAND_SetupMaterial(a_land);
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	static bool IsLandscape(uint32_t a_technique)
	{
		const auto type = SIE::ShaderCache::GetLightingTechnique(a_technique);
		return type == SIE::ShaderCache::LightingShaderTechniques::MTLand || type == SIE::ShaderCache::LightingShaderTechniques::MTLandLODBlend;
	}

	struct BSLightingShaderProperty_GetRenderPasses
	{
		static RE::BSShaderProperty::RenderPassArray* thunk(RE::BSLightingShaderProperty* a_property, RE::BSGeometry* a_geometry, std::uint32_t a_renderFlags, RE::BSShaderAccumulator* a_accumulator)
		{
			auto* renderPasses = func(a_property, a_geometry, a_renderFlags, a_accumulator);
			if (renderPasses == nullptr)
				return renderPasses;

			const bool blended = a_property->flags.any(RE::BSShaderProperty::EShaderPropertyFlag::kMultiTextureLandscape) && GetInstance().IsBlended(a_geometry);

			for (auto* pass = renderPasses->head; pass != nullptr; pass = pass->next) {
				if (pass->shader->shaderType.get() != RE::BSShader::Type::Lighting)
					continue;

				auto technique = pass->passEnum - SIE::ShaderCache::LightingTechniqueStart;
				// Vanilla packs a light count into the seams bit, so it is cleared on every other lighting pass.
				// Only the seams bit is added: BeginTechnique's fallback clears just this bit, so it must
				// leave the quad's own permutation. Borrowed glint layers glint only on quads that already use GLINT.
				if (blended && IsLandscape(technique))
					technique |= SeamsFlag;
				else
					technique &= ~SeamsFlag;
				pass->passEnum = technique + SIE::ShaderCache::LightingTechniqueStart;
			}

			return renderPasses;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSLightingShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, uint32_t a_renderFlags)
		{
			if (const uint32_t technique = a_pass != nullptr ? a_pass->passEnum - SIE::ShaderCache::LightingTechniqueStart : 0; IsLandscape(technique)) {
				const bool blended = (technique & SeamsFlag) != 0;
				GetInstance().Bind(a_pass->geometry, blended);
				// BeginTechnique drops the bit while the on-screen shader compiles; a terrain page baked meanwhile blends all the same.
				if (blended)
					globals::state->permutationData.PixelShaderDescriptor |= SeamsFlag;
			}
			func(a_shader, a_pass, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	static void Install()
	{
		stl::detour_thunk<TESObjectLAND_SetupMaterial>(REL::RelocationID(18368, 18791));
		stl::write_vfunc<0x2A, BSLightingShaderProperty_GetRenderPasses>(RE::VTABLE_BSLightingShaderProperty[0]);
		stl::write_vfunc<0x6, BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
	}
};

LandscapeSeamsFix& LandscapeSeamsFix::GetInstance()
{
	static LandscapeSeamsFix instance;
	return instance;
}

void LandscapeSeamsFix::Install()
{
	if (!globals::features::truePBR.loaded) {
		logger::warn("[Landscape Seams] True PBR is not loaded, landscape seam blending is disabled.");
		return;
	}

	Hooks::Install();
	installed = true;
}
