#include "Waterfalls.h"

#include <DirectXPackedVector.h>

namespace
{
	/** @brief Game units a falls may reach past another's top, sideways or up, and still continue it. */
	constexpr float kChainMargin = 64.0f;
	/** @brief Game units from a falls' top within which the references of the falls above it are looked for. */
	constexpr float kChainSearch = 8192.0f;
	/** @brief How many falls above one another are followed to the lip at the top. */
	constexpr int kMaxChain = 8;
	/** @brief References whose falls above are looked for each frame. */
	constexpr int kSearchesPerFrame = 2;
	/** @brief Seconds after which a falls with none found above it is looked at again. */
	constexpr float kRecheckSeconds = 10.0f;
	/** @brief Shapes whose tops are remembered before the cache starts over, as cells unload. */
	constexpr size_t kMaxTops = 4096;
	/** @brief The lip of a falls that continues none above it. */
	constexpr float kNoLip = std::numeric_limits<float>::lowest();

	struct MeshKind
	{
		std::string_view name;  // the mesh's file name, lower case, or the start of it
		bool prefix;
		Waterfalls::Kind kind;
	};

	// The game's waterfall meshes, which mods replace under the same names; the first match decides
	constexpr std::array kMeshes{
		MeshKind{ "fxwaterfallthin512x64blood.nif", false, Waterfalls::Kind::None },  // a falls of blood keeps its own look
		MeshKind{ "fxwaterfallthin", true, Waterfalls::Kind::Falling },
		MeshKind{ "fxwaterfallbodytall.nif", false, Waterfalls::Kind::Falling },
		MeshKind{ "fxwaterfallbodytall02.nif", false, Waterfalls::Kind::Falling },
		MeshKind{ "fxwaterfallbodyslope.nif", false, Waterfalls::Kind::Falling },
		MeshKind{ "fxrapidsfallsline01.nif", false, Waterfalls::Kind::Falling },
		MeshKind{ "fxrapidsfallstop.nif", false, Waterfalls::Kind::Falling },
		MeshKind{ "fxwaterfallskirt", true, Waterfalls::Kind::Churn },
	};

	bool MatchesLower(std::string_view a_text, std::string_view a_lower)
	{
		return std::equal(a_text.begin(), a_text.end(), a_lower.begin(), [](char a_left, char a_right) {
			return static_cast<char>(std::tolower(static_cast<unsigned char>(a_left))) == a_right;
		});
	}
}

Waterfalls::Kind Waterfalls::KindOf(const RE::TESBoundObject* a_base)
{
	if (!a_base)
		return Kind::None;
	if (const auto cached = kinds.find(a_base->GetFormID()); cached != kinds.end())
		return cached->second;

	Kind kind = Kind::None;
	if (const auto* model = a_base->As<RE::TESModel>()) {
		std::string_view path = model->GetModel() ? model->GetModel() : "";
		if (const auto slash = path.find_last_of("\\/"); slash != std::string_view::npos)
			path.remove_prefix(slash + 1);
		for (const auto& mesh : kMeshes) {
			const bool fits = mesh.prefix ? path.size() >= mesh.name.size() : path.size() == mesh.name.size();
			if (fits && MatchesLower(path.substr(0, mesh.name.size()), mesh.name)) {
				kind = mesh.kind;
				break;
			}
		}
	}
	kinds.emplace(a_base->GetFormID(), kind);
	return kind;
}

float Waterfalls::TopOf(RE::BSGeometry* a_geometry)
{
	const auto& world = a_geometry->world;
	if (const auto cached = tops.find(a_geometry); cached != tops.end() && cached->second.translate == world.translate)
		return cached->second.top;

	// Without its vertices, the top of the shape's bounding sphere
	float top = a_geometry->worldBound.center.z + a_geometry->worldBound.radius;
	const auto* rendererData = a_geometry->GetGeometryRuntimeData().rendererData;
	const auto* triShape = a_geometry->AsTriShape();
	if (rendererData && triShape && rendererData->rawVertexData) {
		auto description = rendererData->vertexDesc;  // its accessors are not const
		const uint32_t stride = description.GetSize();
		const uint32_t count = triShape->GetTrishapeRuntimeData().vertexCount;
		const uint32_t offset = description.GetAttributeOffset(RE::BSGraphics::Vertex::Attribute::VA_POSITION);
		const bool fullPrecision = description.HasFlag(RE::BSGraphics::Vertex::Flags::VF_FULLPREC);
		if (stride > 0 && count > 0) {
			const float* row = world.rotate.entry[2];
			float highest = std::numeric_limits<float>::lowest();
			for (uint32_t index = 0; index < count; ++index) {
				const uint8_t* vertex = rendererData->rawVertexData + static_cast<size_t>(index) * stride + offset;
				float position[3];
				if (fullPrecision) {
					std::memcpy(position, vertex, sizeof(position));
				} else {
					uint16_t half[3];
					std::memcpy(half, vertex, sizeof(half));
					for (int axis = 0; axis < 3; ++axis)
						position[axis] = DirectX::PackedVector::XMConvertHalfToFloat(half[axis]);
				}
				highest = std::max(highest, row[0] * position[0] + row[1] * position[1] + row[2] * position[2]);
			}
			if (std::isfinite(highest))
				top = world.translate.z + highest * world.scale;
		}
	}

	if (tops.size() >= kMaxTops)
		tops.clear();
	tops[a_geometry] = { world.translate, top };
	return top;
}

bool Waterfalls::BoundsOf(const RE::TESObjectREFR* a_reference, RE::NiPoint3& a_min, RE::NiPoint3& a_max)
{
	const auto* base = a_reference->GetBaseObject();
	const auto* root = a_reference->Get3D();
	if (!base || !root)
		return false;
	const auto& bound = base->boundData;
	if (bound.boundMax.z <= bound.boundMin.z)
		return false;
	// The bound's eight corners, as the mesh is drawn
	const auto& world = root->world;
	a_min = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(), std::numeric_limits<float>::max() };
	a_max = { std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest(), std::numeric_limits<float>::lowest() };
	for (int corner = 0; corner < 8; ++corner) {
		const RE::NiPoint3 local{
			static_cast<float>((corner & 1) ? bound.boundMax.x : bound.boundMin.x),
			static_cast<float>((corner & 2) ? bound.boundMax.y : bound.boundMin.y),
			static_cast<float>((corner & 4) ? bound.boundMax.z : bound.boundMin.z)
		};
		const RE::NiPoint3 point = world.translate + world.rotate * (local * world.scale);
		a_min = { std::min(a_min.x, point.x), std::min(a_min.y, point.y), std::min(a_min.z, point.z) };
		a_max = { std::max(a_max.x, point.x), std::max(a_max.y, point.y), std::max(a_max.z, point.z) };
	}
	return std::isfinite(a_min.x) && std::isfinite(a_max.z);
}

bool Waterfalls::Stale(const Upstream& a_upstream) const
{
	return a_upstream.lip == kNoLip && now - a_upstream.checked > kRecheckSeconds;
}

float Waterfalls::FindUpstreamLip(RE::TESObjectREFR* a_reference, int a_depth)
{
	if (const auto known = upstreams.find(a_reference->GetFormID()); known != upstreams.end() && !Stale(known->second))
		return known->second.lip;

	float lip = kNoLip;
	RE::NiPoint3 low, high;
	auto* tes = globals::game::tes;
	if (a_depth < kMaxChain && tes && BoundsOf(a_reference, low, high)) {
		// A falls above this one reaches down to its top over the same ground
		std::vector<RE::TESObjectREFR*> above;
		tes->ForEachReferenceInRange(a_reference, kChainSearch, [&](RE::TESObjectREFR* a_other) {
			if (a_other != a_reference && !a_other->IsDisabled() && !a_other->IsDeleted() && KindOf(a_other->GetBaseObject()) == Kind::Falling) {
				RE::NiPoint3 otherLow, otherHigh;
				if (BoundsOf(a_other, otherLow, otherHigh) && otherHigh.z > high.z + kChainMargin && otherLow.z <= high.z + kChainMargin &&
					otherLow.x <= high.x + kChainMargin && otherHigh.x >= low.x - kChainMargin && otherLow.y <= high.y + kChainMargin &&
					otherHigh.y >= low.y - kChainMargin)
					above.push_back(a_other);
			}
			return RE::BSContainer::ForEachResult::kContinue;
		});
		for (auto* other : above) {
			RE::NiPoint3 otherLow, otherHigh;
			BoundsOf(other, otherLow, otherHigh);
			lip = std::max({ lip, otherHigh.z, FindUpstreamLip(other, a_depth + 1) });
		}
	}
	upstreams[a_reference->GetFormID()] = { lip, now };
	return lip;
}

Waterfalls::Draw Waterfalls::Describe(RE::BSRenderPass* a_pass)
{
	Draw draw;
	if (!a_pass || !a_pass->geometry || !a_pass->shaderProperty)
		return draw;
	// Waterfall water is env-mapped, as few other lit shapes are, so most draws stop here
	const auto* material = a_pass->shaderProperty->material;
	if (!material || material->GetFeature() != RE::BSShaderMaterial::Feature::kEnvironmentMap)
		return draw;
	auto* reference = a_pass->geometry->GetUserData();
	if (!reference)
		return draw;
	draw.kind = KindOf(reference->GetBaseObject());
	if (draw.kind == Kind::None)
		return draw;

	draw.lip = TopOf(a_pass->geometry);
	const auto upstream = upstreams.find(reference->GetFormID());
	if (upstream != upstreams.end())
		draw.lip = std::max(draw.lip, upstream->second.lip);
	const bool stale = upstream == upstreams.end() || Stale(upstream->second);
	if (stale && std::find(pending.begin(), pending.end(), reference->GetFormID()) == pending.end())
		pending.push_back(reference->GetFormID());
	++drawnThisFrame;
	return draw;
}

void Waterfalls::Update(float a_time)
{
	now = a_time;
	drawnLastFrame = drawnThisFrame;
	drawnThisFrame = 0;
	for (int search = 0; search < kSearchesPerFrame && !pending.empty(); ++search) {
		if (auto* reference = RE::TESForm::LookupByID<RE::TESObjectREFR>(pending.front()))
			FindUpstreamLip(reference, 0);
		pending.pop_front();
	}
}

void Waterfalls::Clear()
{
	tops.clear();
	upstreams.clear();
	pending.clear();
	drawnThisFrame = 0;
	drawnLastFrame = 0;
}
