#include "Rapids.h"

#include "Globals.h"

namespace
{
	/** @brief Seconds between searches for rapids: the window moves a few metres at a time, and what enters it lies at its edge. */
	constexpr float kScanInterval = 0.5f;
	/** @brief Largest half size of a source's footprint, game units, against a mesh with a broken bound. */
	constexpr float kMaxHalfSize = 2048.0f;
	/** @brief Half size of a source whose mesh has no bound, used with its drawn bounding sphere instead. */
	constexpr float kMinHalfSize = 16.0f;
	/** @brief Distance past the window's corners a source's centre may lie and still reach into it, game units. */
	constexpr float kSearchMargin = 1024.0f;

	/** @brief What a kind of mesh adds to the simulation over its footprint. Mirrors Rapids::Source::effect. */
	struct Effect
	{
		float whitewater;  // 1/s
		float roughness;   // share of the depth its tallest boulders rise
		float stir;        // m/s
		float boil;        // m/s
	};

	// Rapids break over rocks; a fall line marks a step down in the river; churn is the pool under a waterfall, deep,
	// white and boiling out from where the water lands; creek riffles break gently over a shallow bed.
	constexpr Effect kRapids{ 0.5f, 0.75f, 0.5f, 0.0f };
	constexpr Effect kFalls{ 0.7f, 0.5f, 0.6f, 0.0f };
	constexpr Effect kChurn{ 0.9f, 0.0f, 0.9f, 0.8f };
	constexpr Effect kCreek{ 0.12f, 0.5f, 0.2f, 0.0f };

	struct MeshEffect
	{
		std::string_view mesh;  // the mesh's file name, lower case
		Effect effect;
	};

	// The game's rapids meshes, which mods replace under the same names
	constexpr std::array kMeshes{
		MeshEffect{ "fxrapids.nif", kRapids },
		MeshEffect{ "fxrapids02.nif", kRapids },
		MeshEffect{ "fxrapidsbig01.nif", kRapids },
		MeshEffect{ "fxrapidsringheavy.nif", kRapids },
		MeshEffect{ "fxrapidsrocks01.nif", kRapids },
		MeshEffect{ "fxrapidsfallsline01.nif", kFalls },
		MeshEffect{ "fxrapidsfallstop.nif", kFalls },
		MeshEffect{ "fxsplashlargechurn.nif", kChurn },
		MeshEffect{ "fxsplashlargechurnnorapids.nif", kChurn },
		MeshEffect{ "fxcreekflatlong01.nif", kCreek },
		MeshEffect{ "fxcreekflatlarge.nif", kCreek },
	};

	constexpr int8_t kNotRapids = -1;
}

int8_t Rapids::MeshOf(const RE::TESBoundObject* a_base)
{
	if (!a_base)
		return kNotRapids;
	if (const auto cached = meshes.find(a_base->GetFormID()); cached != meshes.end())
		return cached->second;

	int8_t index = kNotRapids;
	if (const auto* model = a_base->As<RE::TESModel>()) {
		std::string_view path = model->GetModel() ? model->GetModel() : "";
		if (const auto slash = path.find_last_of("\\/"); slash != std::string_view::npos)
			path.remove_prefix(slash + 1);
		for (size_t entry = 0; entry < kMeshes.size(); ++entry) {
			const auto name = kMeshes[entry].mesh;
			if (path.size() == name.size() && std::equal(path.begin(), path.end(), name.begin(), [](char a_left, char a_right) {
					return static_cast<char>(std::tolower(static_cast<unsigned char>(a_left))) == a_right;
				})) {
				index = static_cast<int8_t>(entry);
				break;
			}
		}
	}
	meshes.emplace(a_base->GetFormID(), index);
	return index;
}

void Rapids::Consider(RE::TESObjectREFR* a_reference, float2 a_windowMin, float2 a_windowMax, const RE::NiPoint3& a_camera)
{
	if (!a_reference || a_reference->IsDisabled() || a_reference->IsDeleted())
		return;
	auto* base = a_reference->GetBaseObject();
	const int8_t mesh = MeshOf(base);
	if (mesh == kNotRapids)
		return;
	// Only a drawn mesh has shapes to fade, and its world transform places the footprint
	const auto* root = a_reference->Get3D();
	if (!root)
		return;

	// The footprint is the base object's bound, turned and scaled as its mesh is drawn, flattened onto the water
	const auto& world = root->world;
	const auto& bound = base->boundData;
	const RE::NiPoint3 boundMin{ static_cast<float>(bound.boundMin.x), static_cast<float>(bound.boundMin.y), static_cast<float>(bound.boundMin.z) };
	const RE::NiPoint3 boundMax{ static_cast<float>(bound.boundMax.x), static_cast<float>(bound.boundMax.y), static_cast<float>(bound.boundMax.z) };
	float2 axis{ world.rotate.entry[0][0], world.rotate.entry[1][0] };
	const float axisLength = std::sqrt(axis.x * axis.x + axis.y * axis.y);
	axis = axisLength > 1e-3f ? float2{ axis.x / axisLength, axis.y / axisLength } : float2{ 1.0f, 0.0f };

	RE::NiPoint3 centre;
	float2 half;
	if (boundMax.x > boundMin.x && boundMax.y > boundMin.y) {
		centre = world.translate + world.rotate * ((boundMin + boundMax) * (0.5f * world.scale));
		half = { 0.5f * (boundMax.x - boundMin.x) * world.scale, 0.5f * (boundMax.y - boundMin.y) * world.scale };
	} else {
		centre = root->worldBound.center;
		half = { root->worldBound.radius, root->worldBound.radius };
	}
	if (!std::isfinite(centre.x) || !std::isfinite(centre.y) || !std::isfinite(half.x) || !std::isfinite(half.y))
		return;
	half = { std::clamp(half.x, kMinHalfSize, kMaxHalfSize), std::clamp(half.y, kMinHalfSize, kMaxHalfSize) };

	// It must reach into the window
	const float reachX = std::abs(axis.x) * half.x + std::abs(axis.y) * half.y;
	const float reachY = std::abs(axis.y) * half.x + std::abs(axis.x) * half.y;
	if (centre.x + reachX < a_windowMin.x || centre.x - reachX > a_windowMax.x || centre.y + reachY < a_windowMin.y || centre.y - reachY > a_windowMax.y)
		return;

	const Effect& effect = kMeshes[static_cast<size_t>(mesh)].effect;
	const float dx = centre.x - a_camera.x;
	const float dy = centre.y - a_camera.y;
	candidates.push_back({ .source = { .placement = { centre.x, centre.y, axis.x, axis.y },
							   .extent = { half.x, half.y, 0.0f, 0.0f },
							   .effect = { effect.whitewater, effect.roughness, effect.stir, effect.boil } },
		.formID = a_reference->GetFormID(),
		.distanceSquared = dx * dx + dy * dy });
}

void Rapids::Update(float a_deltaTime, float2 a_windowMin, float2 a_windowMax, const RE::NiPoint3& a_camera)
{
	sinceScan += std::max(a_deltaTime, 0.0f);
	if (scanned && sinceScan < kScanInterval)
		return;
	sinceScan = 0.0f;
	scanned = true;

	candidates.clear();
	auto* tes = globals::game::tes;
	if (tes && tes->gridCells) {
		const RE::NiPoint3 origin{ 0.5f * (a_windowMin.x + a_windowMax.x), 0.5f * (a_windowMin.y + a_windowMax.y), a_camera.z };
		const float width = a_windowMax.x - a_windowMin.x;
		const float height = a_windowMax.y - a_windowMin.y;
		// The search is a sphere around the camera's height: its margin also reaches rivers well below or above it
		const float radius = 0.5f * std::sqrt(width * width + height * height) + kSearchMargin;
		auto visit = [&](RE::TESObjectREFR* a_reference) {
			Consider(a_reference, a_windowMin, a_windowMax, a_camera);
			return RE::BSContainer::ForEachResult::kContinue;
		};
		// The loaded exterior cells overlapping the search; persistent references, which rapids never are in the game's
		// own worldspaces, are not searched, as the persistent cell holds thousands
		constexpr float kCellUnits = 4096.0f;
		const auto* grid = tes->gridCells;
		for (uint32_t x = 0; x < grid->length; ++x) {
			for (uint32_t y = 0; y < grid->length; ++y) {
				auto* cell = grid->GetCell(x, y);
				if (!cell || !cell->IsAttached())
					continue;
				const auto* coordinates = cell->GetCoordinates();
				if (!coordinates || coordinates->worldX > origin.x + radius || coordinates->worldX + kCellUnits < origin.x - radius ||
					coordinates->worldY > origin.y + radius || coordinates->worldY + kCellUnits < origin.y - radius)
					continue;
				cell->ForEachReferenceInRange(origin, radius, visit);
			}
		}
	}

	std::sort(candidates.begin(), candidates.end(), [](const Found& a_left, const Found& a_right) { return a_left.distanceSquared < a_right.distanceSquared; });
	found = static_cast<uint32_t>(candidates.size());
	const size_t count = std::min<size_t>(candidates.size(), kMaxSources);
	sources.clear();
	replaced.clear();
	for (size_t index = 0; index < count; ++index) {
		sources.push_back(candidates[index].source);
		replaced.push_back(candidates[index].formID);
	}
	std::sort(replaced.begin(), replaced.end());
}

void Rapids::Clear()
{
	sources.clear();
	replaced.clear();
	candidates.clear();
	found = 0;
	scanned = false;
	sinceScan = 0.0f;
}

bool Rapids::Replaces(RE::BSGeometry* a_geometry, bool a_effectShader) const
{
	if (replaced.empty() || !a_geometry)
		return false;
	const auto* reference = a_geometry->GetUserData();
	if (!reference || !std::binary_search(replaced.begin(), replaced.end(), reference->GetFormID()))
		return false;

	if (a_effectShader) {
		// Spray particles fly above the water, which the simulation does not draw
		using Type = RE::BSGeometry::Type;
		const auto type = a_geometry->GetType().get();
		return type != Type::kParticles && type != Type::kStripParticles && type != Type::kParticleShaderDynamicTriShape;
	}
	// Foam and water planes are blended or alpha tested; the riverbeds and rocks some rapids carry are opaque
	const auto* alpha = a_geometry->GetGeometryRuntimeData().alphaProperty.get();
	return alpha && (alpha->GetAlphaBlending() || alpha->GetAlphaTesting());
}
