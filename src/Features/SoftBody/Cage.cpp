#include "Cage.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <queue>
#include <tuple>
#include <unordered_map>

namespace SkinCage
{
	namespace
	{
		Float3 operator+(Float3 a, Float3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
		Float3 operator-(Float3 a, Float3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
		Float3 operator*(Float3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }
		Float3& operator+=(Float3& a, Float3 b) { return a = a + b; }
		float Dot(Float3 a, Float3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		Float3 Cross(Float3 a, Float3 b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		float Length(Float3 a) { return std::sqrt(Dot(a, a)); }
		Float3 Normalize(Float3 a, Float3 fallback = { 0, 0, 1 })
		{
			const float l = Length(a);
			return l > 1e-8f ? a * (1.0f / l) : fallback;
		}
		float Saturate(float x) { return std::clamp(x, 0.0f, 1.0f); }
		float Smoothstep(float a, float b, float x)
		{
			const float t = Saturate((x - a) / (b - a));
			return t * t * (3 - 2 * t);
		}

		using namespace DirectX;

		XMVECTOR Load(const Float4& v) { return XMLoadFloat4A(&v); }
		void Store(Float4& to, FXMVECTOR v) { XMStoreFloat4A(&to, v); }
		float Dot3(FXMVECTOR a, FXMVECTOR b) { return XMVectorGetX(XMVector3Dot(a, b)); }

		/// Closest point to p on a capsule's axis.
		XMVECTOR AxisPoint(FXMVECTOR p, FXMVECTOR a, FXMVECTOR axis, float inverseLength2)
		{
			const float t = Saturate(Dot3(XMVectorSubtract(p, a), axis) * inverseLength2);
			return XMVectorMultiplyAdd(axis, XMVectorReplicate(t), a);
		}

		uint32_t Spread(uint32_t x)
		{
			x = (x | x << 16) & 0x030000FF;
			x = (x | x << 8) & 0x0300F00F;
			x = (x | x << 4) & 0x030C30C3;
			return (x | x << 2) & 0x09249249;
		}

		/// How far skin over a bone can be pressed in, in game units (1 unit is 1.43 cm).
		/// Physics bones carry little weight even at their centre, so those are scaled by their usual peak.
		struct Tissue
		{
			std::string_view name;
			float depth;
			float peak;  // 0 for ordinary bones
		};
		constexpr Tissue kTissue[] = {
			{ "Breast", 3.0f, 0.55f }, { "Butt", 2.6f, 0.15f }, { "Belly", 2.0f, 0.14f },
			{ "FrontThigh", 0.8f, 0.08f }, { "RearThigh", 1.2f, 0.12f }, { "RearCalf", 0.6f, 0.08f },
			{ "Thigh", 1.2f, 0 }, { "Pelvis", 1.0f, 0 }, { "Spine2", 0.4f, 0 }, { "Spine1", 0.7f, 0 }, { "Spine", 1.0f, 0 },
			{ "Calf", 0.6f, 0 }, { "UpperArm", 0.5f, 0 }, { "Upperarm", 0.5f, 0 }, { "Forearm", 0.3f, 0 }, { "Clavicle", 0.2f, 0 }
		};
		/// The physics bones whose weights say which skin belongs to a swaying region.
		struct SwayBone
		{
			std::string_view name;
			Region region;
			float peak;  // the usual largest weight, which stands for the whole sway; 0 when the bone carries the skin itself
		};
		constexpr SwayBone kSwayBones[] = {
			{ "L Butt", kButtLeft, 0.15f }, { "R Butt", kButtRight, 0.15f }, { "Belly", kBelly, 0.14f },
			{ "L FrontThigh", kThighLeft, 0.12f }, { "L RearThigh", kThighLeft, 0.12f },
			{ "R FrontThigh", kThighRight, 0.12f }, { "R RearThigh", kThighRight, 0.12f },
			{ "L Breast", kBreastLeft, 0 }, { "R Breast", kBreastRight, 0 }
		};
		/// Bones that open and close the body. Skin they move is left to whatever drives them.
		constexpr std::string_view kOpenings[] = { "Pussy", "Clitoral", "Vagina", "Anus", "Genital" };

		/// Projection of each region, or radius of a thigh, whose skin gives as deep as kTissue says, in game units.
		constexpr float kFullness[kRegions] = { 3.8f, 3.8f, 1.3f, 6.5f, 6.5f, 4.8f, 4.8f };

		constexpr float kLeastSway = 0.01f;      // 0.14 mm; anything less, such as breathing, is not worth a solve
		constexpr float kMinDepth = 0.03f;       // softer than this counts as soft
		constexpr float kBorderFade = 3.0f;      // units over which softness fades in from an open edge
		constexpr float kThickness = 1.2f;       // how deep a swaying region reaches, in units of its own spread
		constexpr float kFoldRoom = 0.7f;        // how far skin may be squeezed along itself before it counts as folding
		constexpr float kSwayFade = 5.0f;        // units over which sway fades in from skin the cage leaves alone
		constexpr float kFineSpacing = 0.75f;    // node spacing on breasts
		constexpr float kCoarseSpacing = 1.35f;  // node spacing elsewhere
		constexpr float kSupport = 2.3f;         // kernel radius in node spacings
		constexpr float kLink = 1.9f;            // neighbour radius in node spacings

		/// Shortest paths along mesh edges out to a limit, reusing its arrays between calls.
		class LocalPaths
		{
		public:
			explicit LocalPaths(size_t count) :
				distance(count, 0.0f), stamp(count, 0) {}

			void Run(uint32_t source, float limit, const std::vector<uint32_t>& start, const std::vector<uint32_t>& next, const std::vector<float>& length)
			{
				reached.clear();
				++current;
				heap.clear();
				Push(source, 0.0f);
				while (!heap.empty()) {
					std::pop_heap(heap.begin(), heap.end(), std::greater<>{});
					const auto [d, v] = heap.back();
					heap.pop_back();
					if (d > distance[v])
						continue;
					reached.push_back(v);
					for (uint32_t e = start[v]; e < start[v + 1]; ++e) {
						const float nd = d + length[e];
						if (nd <= limit)
							Push(next[e], nd);
					}
				}
			}
			std::vector<uint32_t> reached;
			std::vector<float> distance;

		private:
			void Push(uint32_t v, float d)
			{
				if (stamp[v] == current && distance[v] <= d)
					return;
				stamp[v] = current;
				distance[v] = d;
				heap.emplace_back(d, v);
				std::push_heap(heap.begin(), heap.end(), std::greater<>{});
			}
			std::vector<uint32_t> stamp;
			std::vector<std::pair<float, uint32_t>> heap;
			uint32_t current = 0;
		};

		/// Gives vertices that share a position one index, so UV seams disappear.
		std::vector<uint32_t> Weld(const Mesh& mesh, std::vector<uint32_t>& representative)
		{
			constexpr float cell = 1e-3f, tolerance2 = 1e-8f;
			std::unordered_multimap<uint64_t, uint32_t> grid;
			grid.reserve(mesh.vertexCount * 2);
			auto key = [](int64_t x, int64_t y, int64_t z) {
				return (uint64_t(x) * 73856093ull) ^ (uint64_t(y) * 19349663ull << 1) ^ (uint64_t(z) * 83492791ull << 2);
			};
			std::vector<uint32_t> map(mesh.vertexCount);
			for (uint32_t i = 0; i < mesh.vertexCount; ++i) {
				const Float3 p = mesh.positions[i];
				const int64_t c[3] = { int64_t(std::floor(p.x / cell)), int64_t(std::floor(p.y / cell)), int64_t(std::floor(p.z / cell)) };
				uint32_t found = UINT32_MAX;
				for (int n = 0; n < 27 && found == UINT32_MAX; ++n) {
					const auto [first, last] = grid.equal_range(key(c[0] + n % 3 - 1, c[1] + n / 3 % 3 - 1, c[2] + n / 9 - 1));
					for (auto it = first; it != last; ++it) {
						const Float3 delta = mesh.positions[representative[it->second]] - p;
						if (Dot(delta, delta) < tolerance2) {
							found = it->second;
							break;
						}
					}
				}
				if (found == UINT32_MAX) {
					found = uint32_t(representative.size());
					representative.push_back(i);
					grid.emplace(key(c[0], c[1], c[2]), found);
				}
				map[i] = found;
			}
			return map;
		}
	}

	void Cage::Measure(const std::vector<Float3>& positions, const Mesh& mesh, const std::vector<uint32_t>& welded, const std::vector<std::array<float, kRegions>>& share)
	{
		for (uint32_t r = 0; r < kRegions; ++r) {
			struct Face
			{
				Float3 centre, area;
				float size, share;
			};
			std::vector<Face> faces;
			Float3 facing = { 0, 0, 0 }, middle = { 0, 0, 0 }, base = { 0, 0, 0 };
			float total = 0, edge = 0;
			for (uint32_t t = 0; t < mesh.triangleCount; ++t) {
				const uint32_t v[3] = { welded[mesh.indices[t * 3]], welded[mesh.indices[t * 3 + 1]], welded[mesh.indices[t * 3 + 2]] };
				const float s = (share[v[0]][r] + share[v[1]][r] + share[v[2]][r]) / 3;
				if (s <= 0.004f)
					continue;
				Face f;
				f.centre = (positions[v[0]] + positions[v[1]] + positions[v[2]]) * (1.0f / 3);
				f.area = Cross(positions[v[1]] - positions[v[0]], positions[v[2]] - positions[v[0]]) * 0.5f;
				f.size = Length(f.area);
				f.share = s;
				faces.push_back(f);
				facing += f.area * s;
				middle += f.centre * (f.size * s);
				total += f.size * s;
				if (s > 0.05f && s < 0.3f) {
					base += f.centre * f.size;
					edge += f.size;
				}
			}
			Size& size = sizes[r];
			if (total < 1.0f || edge < 0.1f)
				continue;
			middle = middle * (1 / total);
			base = base * (1 / edge);
			size.middle = middle;
			size.base = base;
			if (r == kThighLeft || r == kThighRight) {
				float spread = 0;
				for (const Face& f : faces) {
					const Float3 d = f.centre - middle;
					spread += f.size * f.share * (d.x * d.x + d.y * d.y);
				}
				size.width = std::sqrt(spread / total);
				continue;
			}
			// The plane through the region's edge: its normal is the direction the edge spreads least in, found by power iteration
			// on the spread taken from its own trace
			float a[3][3] = {};
			for (const Face& f : faces)
				if (f.share > 0.05f && f.share < 0.3f) {
					const Float3 d = f.centre - base;
					const float x[3] = { d.x, d.y, d.z };
					for (int i = 0; i < 3; ++i)
						for (int j = 0; j < 3; ++j)
							a[i][j] -= f.size * x[i] * x[j];
				}
			const float trace = -(a[0][0] + a[1][1] + a[2][2]);
			for (int i = 0; i < 3; ++i)
				a[i][i] += trace;
			Float3 n = Normalize(facing);
			for (int pass = 0; pass < 200; ++pass)
				n = Normalize(Float3{ a[0][0] * n.x + a[0][1] * n.y + a[0][2] * n.z, a[1][0] * n.x + a[1][1] * n.y + a[1][2] * n.z, a[2][0] * n.x + a[2][1] * n.y + a[2][2] * n.z });
			if (Dot(n, facing) < 0)
				n = n * -1.0f;
			float volume = 0, inside = 0;
			std::vector<std::pair<float, float>> heights;
			for (const Face& f : faces) {
				const float height = Dot(f.centre - base, n), across = Dot(f.area, n) * f.share;
				volume += height * across;
				inside += across;
				if (f.share > 0.3f)
					heights.emplace_back(height, f.size);
			}
			if (heights.empty() || inside <= 0)
				continue;
			// All but the outermost 5% of the skin, so a nipple does not count
			std::sort(heights.begin(), heights.end());
			float covered = 0, sum = 0;
			for (const auto& [height, area_] : heights)
				sum += area_;
			for (const auto& [height, area_] : heights) {
				covered += area_;
				size.projection = std::max(height, 0.0f);
				if (covered > 0.95f * sum)
					break;
			}
			size.volume = std::max(volume, 0.0f);
			size.hang = base.z - middle.z;
			size.width = std::sqrt(inside / 3.14159265f);
			size.outward = n;
		}
	}

	bool Cage::Build(const Mesh& mesh)
	{
		*this = {};
		if (!mesh.vertexCount || !mesh.triangleCount)
			return false;

		std::vector<uint32_t> representative;
		const auto welded = Weld(mesh, representative);
		const uint32_t count = uint32_t(representative.size());
		std::vector<Float3> positions(count), normals(count, Float3{ 0, 0, 0 });
		std::vector<float> areas(count, 0.0f);
		for (uint32_t i = 0; i < count; ++i)
			positions[i] = mesh.positions[representative[i]];

		// Edges, open borders, areas and normals
		std::unordered_map<uint64_t, uint32_t> edges;
		edges.reserve(mesh.triangleCount * 2);
		for (uint32_t t = 0; t < mesh.triangleCount; ++t) {
			const uint32_t v[3] = { welded[mesh.indices[t * 3]], welded[mesh.indices[t * 3 + 1]], welded[mesh.indices[t * 3 + 2]] };
			const Float3 n = Cross(positions[v[1]] - positions[v[0]], positions[v[2]] - positions[v[0]]);
			for (int k = 0; k < 3; ++k) {
				normals[v[k]] += n;
				areas[v[k]] += Length(n) / 6.0f;
				const uint32_t a = v[k], b = v[(k + 1) % 3];
				if (a != b)
					++edges[uint64_t(std::min(a, b)) << 32 | std::max(a, b)];
			}
		}
		std::vector<uint32_t> start(count + 1, 0), next;
		std::vector<float> length;
		std::vector<uint32_t> borders;
		for (const auto& [e, uses] : edges) {
			++start[(e >> 32) + 1];
			++start[(e & 0xFFFFFFFF) + 1];
			if (uses == 1) {
				borders.push_back(uint32_t(e >> 32));
				borders.push_back(uint32_t(e));
			}
		}
		for (uint32_t i = 0; i < count; ++i)
			start[i + 1] += start[i];
		next.resize(start[count]);
		length.resize(start[count]);
		{
			auto cursor = start;
			for (const auto& [e, uses] : edges) {
				const uint32_t a = uint32_t(e >> 32), b = uint32_t(e);
				const float l = Length(positions[a] - positions[b]);
				length[cursor[a]] = length[cursor[b]] = l;
				next[cursor[a]++] = b;
				next[cursor[b]++] = a;
			}
		}
		for (auto& n : normals)
			n = Normalize(n);

		// Softness from bone weights
		const size_t boneCount = mesh.boneNames.size();
		std::vector<int> tissue(boneCount, -1);
		std::vector<bool> opening(boneCount, false);
		for (size_t b = 0; b < boneCount; ++b) {
			for (auto name : kOpenings)
				opening[b] = opening[b] || mesh.boneNames[b].find(name) != std::string_view::npos;
			for (int t = 0; !opening[b] && t < int(std::size(kTissue)); ++t)
				if (mesh.boneNames[b].find(kTissue[t].name) != std::string_view::npos) {
					tissue[b] = t;
					break;
				}
		}
		// Shares of each region's sway, and the region's measurements
		std::vector<std::array<float, kRegions>> share(count);
		for (uint32_t i = 0; i < count; ++i) {
			std::array<float, kRegions> sum{};
			for (int k = 0; k < 4; ++k) {
				const uint32_t b = mesh.bones[representative[i] * 4 + k];
				if (b >= boneCount || opening[b])
					continue;
				for (const auto& bone : kSwayBones)
					if (mesh.boneNames[b].find(bone.name) != std::string_view::npos)
						sum[bone.region] += std::max(mesh.weights[representative[i] * 4 + k], 0.0f) / (bone.peak > 0 ? bone.peak : 1.0f);
			}
			for (uint32_t r = 0; r < kRegions; ++r)
				share[i][r] = r < kBreastLeft ? Smoothstep(0.0f, 1.0f, sum[r]) : Saturate(sum[r]);
		}
		Measure(positions, mesh, welded, share);

		std::vector<float> soft(count), fine(count);
		for (uint32_t i = 0; i < count; ++i) {
			float base = 0, openings = 0;
			float group[std::size(kTissue)] = {};
			for (int k = 0; k < 4; ++k) {
				const uint32_t b = mesh.bones[representative[i] * 4 + k];
				const float w = mesh.weights[representative[i] * 4 + k];
				if (b >= boneCount || w <= 0)
					continue;
				if (opening[b])
					openings += w;
				else if (tissue[b] >= 0) {
					if (kTissue[tissue[b]].peak > 0)
						group[tissue[b]] += w;
					else
						base += w * kTissue[tissue[b]].depth;
				}
			}
			// Flat regions can be pressed in less than full ones
			float fullness = 0, shares = 0;
			for (uint32_t r = 0; r < kRegions; ++r)
				if (share[i][r] > 0) {
					const float full = r == kThighLeft || r == kThighRight ? sizes[r].width / kFullness[r] : sizes[r].projection / kFullness[r];
					fullness += share[i][r] * std::clamp(full, 0.35f, 1.35f);
					shares += share[i][r];
				}
			fullness = (fullness + std::max(1 - shares, 0.0f)) / std::max(shares, 1.0f);
			for (size_t t = 0; t < std::size(kTissue); ++t)
				if (group[t] > 0)
					base += kTissue[t].depth * fullness * Smoothstep(0, kTissue[t].peak, group[t]);
			soft[i] = base * (1 - Smoothstep(0.0f, 0.06f, openings));
			fine[i] = Smoothstep(0.02f, 0.25f, group[0]);
		}
		for (int pass = 0; pass < 6; ++pass) {
			auto before = soft;
			for (uint32_t i = 0; i < count; ++i) {
				float sum = before[i], total = 1;
				for (uint32_t e = start[i]; e < start[i + 1]; ++e) {
					const float w = 1.0f / (1.0f + 4 * length[e]);
					sum += before[next[e]] * w;
					total += w;
				}
				soft[i] = sum / total;
			}
		}
		// Distance along the skin to the nearest of some vertices, up to a limit
		auto distanceFrom = [&](const std::vector<uint32_t>& sources, float limit) {
			std::vector<float> away(count, limit);
			std::priority_queue<std::pair<float, uint32_t>, std::vector<std::pair<float, uint32_t>>, std::greater<>> heap;
			for (uint32_t s : sources) {
				away[s] = 0;
				heap.emplace(0.0f, s);
			}
			while (!heap.empty()) {
				const auto [d, v] = heap.top();
				heap.pop();
				if (d > away[v])
					continue;
				for (uint32_t e = start[v]; e < start[v + 1]; ++e)
					if (d + length[e] < away[next[e]]) {
						away[next[e]] = d + length[e];
						heap.emplace(d + length[e], next[e]);
					}
			}
			return away;
		};
		{
			const auto away = distanceFrom(borders, kBorderFade);
			for (uint32_t i = 0; i < count; ++i)
				soft[i] *= Smoothstep(0.0f, kBorderFade, away[i]);
		}

		// Smoothed the same way, and never on skin the cage leaves alone
		for (int pass = 0; pass < 12; ++pass) {
			auto before = share;
			for (uint32_t i = 0; i < count; ++i) {
				auto sum = before[i];
				float total = 1;
				for (uint32_t e = start[i]; e < start[i + 1]; ++e) {
					const float w = 1.0f / (1.0f + 4 * length[e]);
					for (uint32_t r = 0; r < kRegions; ++r)
						sum[r] += before[next[e]][r] * w;
					total += w;
				}
				for (uint32_t r = 0; r < kRegions; ++r)
					share[i][r] = sum[r] / total;
			}
		}
		std::vector<float> clear(count);  // fades out whatever else a sway does near skin that stays put
		{
			// Faded out over a distance longer than any sway, so skin cannot fold against skin that stays put
			std::vector<uint32_t> fixed;
			for (uint32_t i = 0; i < count; ++i)
				if (soft[i] < 0.3f)
					fixed.push_back(i);
			const auto away = distanceFrom(fixed, kSwayFade);
			for (uint32_t i = 0; i < count; ++i) {
				float total = 0;
				for (float s : share[i])
					total += s;
				clear[i] = Smoothstep(0.0f, 0.5f * kSwayFade, away[i]);
				const float most = Smoothstep(0.0f, kSwayFade, away[i]);
				if (total > most)
					for (auto& s : share[i])
						s *= most / total;
			}
		}

		// Nodes: a blue-noise subset of the soft vertices, visited in a fixed shuffled order
		std::vector<uint32_t> order;
		for (uint32_t i = 0; i < count; ++i)
			if (soft[i] > kMinDepth)
				order.push_back(i);
		std::sort(order.begin(), order.end(), [](uint32_t a, uint32_t b) {
			return std::pair(a * 2654435761u, a) < std::pair(b * 2654435761u, b);
		});
		LocalPaths paths(count);
		std::vector<bool> covered(count, false);
		std::vector<uint32_t> nodes;
		std::vector<int32_t> nodeAt(count, -1);
		auto spacingAt = [&](uint32_t v) { return kCoarseSpacing + (kFineSpacing - kCoarseSpacing) * fine[v]; };
		for (uint32_t v : order) {
			if (covered[v])
				continue;
			paths.Run(v, spacingAt(v), start, next, length);
			for (uint32_t r : paths.reached)
				covered[r] = true;
			nodes.push_back(v);
		}
		// Which arm or leg holds a node most, so that skin which moves apart is not put in one cluster
		std::vector<uint8_t> limb(count, 0);
		for (uint32_t v : nodes) {
			float held[5] = {};
			for (int k = 0; k < 4; ++k) {
				const uint32_t bone = mesh.bones[representative[v] * 4 + k];
				if (bone >= mesh.boneNames.size())
					continue;
				const auto has = [&](std::string_view part) { return mesh.boneNames[bone].find(part) != std::string_view::npos; };
				const int side = has(" L ") ? 1 : has(" R ") ? 2 :
				                                               0;
				int which = 0;
				if (side && (has("Thigh") || has("Calf") || has("Foot")))
					which = side;
				else if (side && (has("UpperArm") || has("Upperarm") || has("Forearm") || has("Hand")))
					which = 2 + side;
				held[which] += mesh.weights[representative[v] * 4 + k];
			}
			limb[v] = uint8_t(std::max_element(held, held + 5) - held);
		}
		{
			Float3 low = { 1e9f, 1e9f, 1e9f };
			for (uint32_t v : nodes)
				low = { std::min(low.x, positions[v].x), std::min(low.y, positions[v].y), std::min(low.z, positions[v].z) };
			auto code = [&](uint32_t v) {
				const Float3 p = (positions[v] - low) * 4.0f;
				return Spread(uint32_t(p.x) & 1023) | Spread(uint32_t(p.y) & 1023) << 1 | Spread(uint32_t(p.z) & 1023) << 2;
			};
			std::sort(nodes.begin(), nodes.end(), [&](uint32_t a, uint32_t b) { return std::tuple(limb[a], code(a), a) < std::tuple(limb[b], code(b), b); });
			for (uint32_t k = 0; k < nodes.size(); ++k)
				nodeAt[nodes[k]] = int32_t(k);
		}
		const uint32_t nodeCount = uint32_t(nodes.size());
		if (!nodeCount || nodeCount > 0xFFFF)
			return false;

		rest.resize(nodeCount);
		restNormal.resize(nodeCount);
		depth.resize(nodeCount);
		reach.resize(nodeCount);
		area.assign(nodeCount, 0.0f);
		std::vector<float> spacing(nodeCount);
		screen.resize(nodeCount);
		bulgeScreen.resize(nodeCount);
		nodeBones.resize(nodeCount * 4);
		nodeWeights.resize(nodeCount * 4);
		carrier.resize(nodeCount);
		for (uint32_t k = 0; k < nodeCount; ++k) {
			const uint32_t v = nodes[k];
			rest[k] = { positions[v].x, positions[v].y, positions[v].z, 1.0f };
			depth[k] = soft[v];
			spacing[k] = spacingAt(v);
			reach[k] = std::clamp(0.5f + 0.8f * soft[v], 0.5f, 3.0f);
			float total = 0;
			for (int b = 0; b < 4; ++b)
				total += mesh.weights[representative[v] * 4 + b];
			for (int b = 0; b < 4; ++b) {
				nodeBones[k * 4 + b] = mesh.bones[representative[v] * 4 + b];
				nodeWeights[k * 4 + b] = mesh.weights[representative[v] * 4 + b] / std::max(total, 1e-6f);
			}
			carrier[k] = nodeBones[k * 4 + (std::max_element(&nodeWeights[k * 4], &nodeWeights[k * 4] + 4) - &nodeWeights[k * 4])];
		}

		// Kernels: which vertices each node moves, and which nodes are neighbours
		struct Influence
		{
			float weight;
			uint32_t node;
		};
		std::vector<std::vector<Influence>> influences(count);
		std::vector<std::vector<std::pair<uint32_t, float>>> links(nodeCount);
		for (uint32_t k = 0; k < nodeCount; ++k) {
			const float radius = kSupport * spacing[k];
			paths.Run(nodes[k], 1.5f * radius, start, next, length);
			const Float3 centre = positions[nodes[k]];
			Float3 average = { 0, 0, 0 };
			for (uint32_t v : paths.reached) {
				const float line = Length(positions[v] - centre) / radius;
				const float walk = paths.distance[v] / (1.5f * radius);
				if (line >= 1)
					continue;
				const float kernel = std::pow(1 - line * line, 3.0f) * (1 - walk * walk);
				if (kernel > 0) {
					influences[v].push_back({ kernel, k });
					average += normals[v] * (areas[v] * kernel);
				}
				const int32_t other = nodeAt[v];
				if (other > int32_t(k)) {
					const float closeness = Length(positions[v] - centre) / (kLink * 0.5f * (spacing[k] + spacing[other]));
					if (closeness < 1) {
						const float w = (1 - closeness * closeness) * (1 - closeness * closeness) + 0.02f;
						links[k].emplace_back(other, w);
						links[other].emplace_back(k, w);
					}
				}
			}
			average = Normalize(average, normals[nodes[k]]);
			restNormal[k] = { average.x, average.y, average.z, 0.0f };
		}

		std::vector<Binding> weldedBinding(count);
		vertexDepth = soft;
		for (uint32_t v = 0; v < count; ++v) {
			auto& list = influences[v];
			Binding& out = weldedBinding[v];
			std::fill(std::begin(out.node), std::end(out.node), uint16_t(0));
			std::fill(std::begin(out.weight), std::end(out.weight), uint16_t(0));
			if (list.empty() || soft[v] <= kMinDepth)
				continue;
			std::sort(list.begin(), list.end(), [](const Influence& a, const Influence& b) { return a.weight > b.weight; });
			// Subtracting the first dropped weight lets influences enter and leave without a step
			const float floor = list.size() > kInfluences ? list[kInfluences].weight : 0.0f;
			const size_t used = std::min<size_t>(list.size(), kInfluences);
			float total = 0;
			for (size_t i = 0; i < used; ++i)
				total += list[i].weight - floor;
			if (total <= 1e-6f)
				continue;
			const float fade = Smoothstep(kMinDepth, 0.25f, soft[v]);
			for (size_t i = 0; i < used; ++i) {
				const float w = (list[i].weight - floor) / total;
				out.node[i] = uint16_t(list[i].node);
				out.weight[i] = uint16_t(std::lround(w * fade * 65535.0f));
				area[list[i].node] += w * areas[v];
			}
		}
		bindings.resize(mesh.vertexCount);
		for (uint32_t i = 0; i < mesh.vertexCount; ++i)
			bindings[i] = weldedBinding[welded[i]];

		linkStart.assign(nodeCount + 1, 0);
		for (uint32_t k = 0; k < nodeCount; ++k) {
			float total = 0, square = 0;
			for (const auto& [j, w] : links[k])
				total += w;
			for (const auto& [j, w] : links[k]) {
				const Float3 e = positions[nodes[j]] - positions[nodes[k]];
				linkNode.push_back(j);
				linkWeight.push_back(w / total);
				square += w / total * Dot(e, e);
			}
			linkStart[k + 1] = uint32_t(linkNode.size());
			screen[k] = square / (4 * reach[k] * reach[k]);
			bulgeScreen[k] = screen[k] / 1.7f;
		}

		// Sway shares per node. Skin moved by share * sway alone would swell or shrink as it swings, so each region also gets
		// the field that keeps its volume: the curl of share * (sway x arm) / 2, which is
		//     share * sway + ((growth . arm) * sway - arm * (growth . sway)) / 2
		// with growth the gradient of the share. Whatever swings out grows narrower, whatever swings in is pressed flat, and
		// skin ahead of the motion fills up from the skin behind it.
		{
			// Least-squares slopes along the skin of a few values known at every node
			const auto slopes = [&](uint32_t k, const auto& value, auto& out) {
				constexpr size_t kValues = std::tuple_size_v<std::remove_reference_t<decltype(out)>>;
				const Float3 n = { restNormal[k].x, restNormal[k].y, restNormal[k].z };
				const auto own = value(k);
				float a[3][3] = {}, g[kValues][3] = {};
				for (uint32_t e = linkStart[k]; e < linkStart[k + 1]; ++e) {
					const Float3 d = positions[nodes[linkNode[e]]] - positions[nodes[k]];
					const float x[3] = { d.x, d.y, d.z };
					const auto there = value(linkNode[e]);
					for (int i = 0; i < 3; ++i) {
						for (size_t v = 0; v < kValues; ++v)
							g[v][i] += linkWeight[e] * (there[v] - own[v]) * x[i];
						for (int j = 0; j < 3; ++j)
							a[i][j] += linkWeight[e] * x[i] * x[j];
					}
				}
				// The ridge keeps the slope along the skin, where the neighbours are
				const float ridge = 0.05f * (a[0][0] + a[1][1] + a[2][2]) + 1e-6f;
				for (int i = 0; i < 3; ++i)
					a[i][i] += ridge;
				const Float3 row0 = { a[0][0], a[0][1], a[0][2] }, row1 = { a[1][0], a[1][1], a[1][2] }, row2 = { a[2][0], a[2][1], a[2][2] };
				const float inverse = 1.0f / Dot(row0, Cross(row1, row2));
				for (size_t v = 0; v < kValues; ++v) {
					const Float3 slope = (Cross(row1, row2) * g[v][0] + Cross(row2, row0) * g[v][1] + Cross(row0, row1) * g[v][2]) * inverse;
					out[v] = slope - n * Dot(slope, n);
				}
			};
			std::vector<Float3> slope(nodeCount), growth(nodeCount);
			for (uint32_t r = 0; r < kRegions; ++r) {
				const auto own = [&](uint32_t k) { return share[nodes[k]][r]; };
				Float3 middle = { 0, 0, 0 };
				float total = 0;
				for (uint32_t k = 0; k < nodeCount; ++k) {
					const float w = own(k) * own(k) * areas[nodes[k]];
					middle += positions[nodes[k]] * w;
					total += w;
				}
				if (total <= 1e-6f)
					continue;
				middle = middle * (1 / total);
				float spread = 0;
				for (uint32_t k = 0; k < nodeCount; ++k) {
					const Float3 arm = positions[nodes[k]] - middle;
					spread += own(k) * own(k) * areas[nodes[k]] * Dot(arm, arm) / total;
				}
				// Below the skin the share falls to nothing over about the size of the region
				const float thickness = std::max(kThickness * std::sqrt(spread), 1.0f);
				for (uint32_t k = 0; k < nodeCount; ++k) {
					std::array<Float3, 1> out;
					slopes(k, [&](uint32_t n) { return std::array{ own(n) }; }, out);
					slope[k] = out[0];
					growth[k] = (out[0] + Float3{ restNormal[k].x, restNormal[k].y, restNormal[k].z } * (own(k) / thickness)) * clear[nodes[k]];
				}
				const auto shape = [&](uint32_t k) {
					return std::array{ Dot(growth[k], positions[nodes[k]] - middle), growth[k].x, growth[k].y, growth[k].z };
				};
				const auto vector = [](const Float3& v) { return Float4{ v.x, v.y, v.z, 0 }; };
				for (uint32_t k = 0; k < nodeCount; ++k) {
					bool any = own(k) > 0.004f;
					for (uint32_t e = linkStart[k]; e < linkStart[k + 1] && !any; ++e)
						any = own(linkNode[e]) > 0.004f;
					if (!any)
						continue;
					std::array<Float3, 4> out;
					slopes(k, shape, out);
					const Float3 arm = positions[nodes[k]] - middle;
					Sway s{ k, r, own(k), shape(k)[0], vector(slope[k]), vector(growth[k]), vector(arm), vector(out[0]), { vector(out[1]), vector(out[2]), vector(out[3]) } };
					// The most this field can squeeze or stretch the skin here, per unit of sway
					s.swellSlope.w = 0.5f * (Length(out[0]) + Length(growth[k]) + Length(arm) * std::sqrt(Dot(out[1], out[1]) + Dot(out[2], out[2]) + Dot(out[3], out[3])));
					sways.push_back(s);
				}
			}
			std::sort(sways.begin(), sways.end(), [](const Sway& a, const Sway& b) { return std::pair(a.node, a.region) < std::pair(b.node, b.region); });
		}

		for (uint32_t r = 0; r < kRegions; ++r) {
			anchor[r] = -1;
			float best = 0.3f;
			for (const Sway& s : sways)
				if (s.region == r && s.share > best) {
					best = s.share;
					anchor[r] = int32_t(s.node);
				}
		}

		// Contact samples: vertices spread at no more than half the node spacing or a fingertip, so a thin collider between nodes
		// is still felt
		{
			constexpr float kFingertip = 0.55f;
			std::vector<std::vector<uint32_t>> owned(nodeCount);
			std::fill(covered.begin(), covered.end(), false);
			auto sample = [&](uint32_t v) {
				if (covered[v] || influences[v].empty())
					return;
				paths.Run(v, std::min(0.45f * spacingAt(v), kFingertip), start, next, length);
				for (uint32_t r : paths.reached)
					covered[r] = true;
				owned[influences[v][0].node].push_back(v);
			};
			for (uint32_t v : nodes)
				sample(v);
			for (uint32_t v : order)
				sample(v);
			sampleStart.assign(1, 0);
			for (uint32_t k = 0; k < nodeCount; ++k) {
				float furthest = 0;
				for (uint32_t v : owned[k]) {
					furthest = std::max(furthest, Length(positions[v] - positions[nodes[k]]));
					samplePosition.push_back({ positions[v].x, positions[v].y, positions[v].z, 1.0f });
					sampleBinding.push_back(weldedBinding[v]);
				}
				extent.push_back(furthest * 1.1f);
				sampleStart.push_back(uint32_t(samplePosition.size()));
			}
		}

		for (uint32_t first = 0; first < nodeCount; first += kCluster) {
			const uint32_t last = std::min(first + kCluster, nodeCount);
			Float3 middle = { 0, 0, 0 };
			for (uint32_t k = first; k < last; ++k)
				middle += positions[nodes[k]] * (1.0f / (last - first));
			Cluster cluster;
			float best = FLT_MAX;
			for (uint32_t k = first; k < last; ++k)
				if (const float d = Length(positions[nodes[k]] - middle); d < best) {
					best = d;
					cluster.centre = k;
				}
			for (uint32_t k = first; k < last; ++k) {
				cluster.radius = std::max(cluster.radius, Length(positions[nodes[k]] - positions[nodes[cluster.centre]]) + extent[k]);
				cluster.depth = std::max(cluster.depth, depth[k]);
				cluster.mixed |= limb[nodes[k]] != limb[nodes[first]];
			}
			clusters.push_back(cluster);
		}
		for (const Sway& s : sways)
			clusters[s.node / kCluster].sways = true;

		const Float4 zero = { 0, 0, 0, 0 };
		for (auto* v : { &position, &normal, &dent, &shown, &rotation, &target, &dentLocal, &shownLocal, &offset, &turn })
			v->assign(nodeCount, zero);
		skin.resize(nodeCount);
		bentAt.assign(nodeCount, 0);
		posedAt.assign(nodeCount, 0);
		bulge.assign(nodeCount, 0.0f);
		source.assign(nodeCount, 0.0f);
		contactOf.assign(nodeCount, -1);
		inReach.assign(clusters.size(), 0);
		shifts.assign(clusters.size(), 0.0f);
		return true;
	}

	bool Cage::Anchor(uint32_t region, const BoneMatrix* palette, Float3& point) const
	{
		if (region >= kRegions || anchor[region] < 0)
			return false;
		const uint32_t k = uint32_t(anchor[region]);
		point = { 0, 0, 0 };
		for (int b = 0; b < 4; ++b) {
			const float w = nodeWeights[k * 4 + b];
			if (w <= 0)
				continue;
			const BoneMatrix& p = palette[nodeBones[k * 4 + b]];
			const Float4& v = rest[k];
			point += Float3{ p.m[0][0] * v.x + p.m[0][1] * v.y + p.m[0][2] * v.z + p.m[0][3], p.m[1][0] * v.x + p.m[1][1] * v.y + p.m[1][2] * v.z + p.m[1][3], p.m[2][0] * v.x + p.m[2][1] * v.y + p.m[2][2] * v.z + p.m[2][3] } * w;
		}
		return true;
	}

#ifdef SKINCAGE_PROFILE
}
#	include <chrono>
namespace SkinCage
{
	double gSection[8];
	static auto gMark = std::chrono::steady_clock::now();
	static void Mark(int s)
	{
		const auto now = std::chrono::steady_clock::now();
		if (s >= 0)
			gSection[s] += std::chrono::duration<double, std::micro>(now - gMark).count();
		gMark = now;
	}
#else
	static void Mark(int) {}
#endif

	uint32_t Cage::Step(float dt, const BoneMatrix* palette, const std::vector<Capsule>& colliders, const Settings& settings, const Float3* sway, const Float3* lag)
	{
		Mark(-1);
		dt = std::clamp(dt, 0.0f, 0.1f);
		const uint32_t count = NodeCount();
		++stepIndex;
		constexpr float kBand = 0.5f;  // a contact stays alive this far off the surface so it can ease away

		auto pose = [&](uint32_t k) {
			XMVECTOR row[3] = { XMVectorZero(), XMVectorZero(), XMVectorZero() };
			for (int b = 0; b < 4; ++b) {
				const float w = nodeWeights[k * 4 + b];
				if (w <= 0)
					continue;
				const BoneMatrix& p = palette[nodeBones[k * 4 + b]];
				for (int r = 0; r < 3; ++r)
					row[r] = XMVectorMultiplyAdd(XMLoadFloat4A(reinterpret_cast<const Float4*>(p.m[r])), XMVectorReplicate(w), row[r]);
			}
			for (int r = 0; r < 3; ++r)
				XMStoreFloat4A(reinterpret_cast<Float4*>(skin[k].m[r]), row[r]);
		};
		auto transform = [](const BoneMatrix& m, FXMVECTOR v) {
			// XMLoadFloat3x4A transposes, so row-vector maths applies the matrix as stored
			return XMVector4Transform(v, XMLoadFloat3x4A(&m));
		};
		// The square of the scale a matrix holds, taken as uniform
		auto scale2Of = [](const BoneMatrix& m) {
			const XMVECTOR a = XMLoadFloat4A(reinterpret_cast<const Float4*>(m.m[0])), b = XMLoadFloat4A(reinterpret_cast<const Float4*>(m.m[1])), c = XMLoadFloat4A(reinterpret_cast<const Float4*>(m.m[2]));
			return std::max((Dot3(a, a) + Dot3(b, b) + Dot3(c, c)) / 3, 1e-6f);
		};
		auto transformBack = [&](const BoneMatrix& m, FXMVECTOR v) {
			XMVECTOR r = XMVectorMultiply(XMVectorSplatX(v), XMLoadFloat4A(reinterpret_cast<const Float4*>(m.m[0])));
			r = XMVectorMultiplyAdd(XMVectorSplatY(v), XMLoadFloat4A(reinterpret_cast<const Float4*>(m.m[1])), r);
			r = XMVectorMultiplyAdd(XMVectorSplatZ(v), XMLoadFloat4A(reinterpret_cast<const Float4*>(m.m[2])), r);
			// The inverse of a turn and a uniform scale is the transpose over the scale squared
			return XMVectorScale(XMVectorAndInt(r, g_XMMask3), 1 / scale2Of(m));
		};

		// Dents are kept between frames in the frame of the bone that holds the node most. A blend of bones is not a turn,
		// so going through one and back would grow them every frame over a bent joint.
		auto carry = [&](uint32_t k) -> const BoneMatrix& { return palette[carrier[k]]; };

		auto bend = [&](uint32_t k) {
			if (bentAt[k] == stepIndex)
				return;
			bentAt[k] = stepIndex;
			pose(k);
			Store(normal[k], XMVector3Normalize(transform(skin[k], Load(restNormal[k]))));
		};
		// Contacts see the skin where the sway has carried it
		auto place = [&](uint32_t k) {
			if (posedAt[k] == stepIndex)
				return;
			posedAt[k] = stepIndex;
			bend(k);
			Store(position[k], XMVectorAdd(transform(skin[k], Load(rest[k])), Load(offset[k])));
		};
		XMVECTOR swayNow[kRegions], lagNow[kRegions];
		bool swings[kRegions], swaying = false;
		float widest = 0;  // the furthest any region is off its pose
		for (uint32_t r = 0; r < kRegions; ++r) {
			swayNow[r] = sway ? XMLoadFloat3(&sway[r]) : XMVectorZero();
			lagNow[r] = lag ? XMVectorScale(XMLoadFloat3(&lag[r]), settings.shape) : XMVectorZero();
			swings[r] = Dot3(swayNow[r], swayNow[r]) + Dot3(lagNow[r], lagNow[r]) > kLeastSway * kLeastSway;
			swaying = swaying || swings[r];
			widest = std::max(widest, std::sqrt(Dot3(swayNow[r], swayNow[r])));
		}
		if (moved) {
			std::fill(offset.begin(), offset.end(), Float4{ 0, 0, 0, 0 });
			std::fill(turn.begin(), turn.end(), Float4{ 0, 0, 0, 0 });
		}
		if (swaying) {
			std::fill(shifts.begin(), shifts.end(), 0.0f);
			for (size_t first = 0, last; first < sways.size(); first = last) {
				const uint32_t k = sways[first].node;
				// Skin the sway already squeezes, ahead of the motion, has little left to give before it folds. There the lag eases
				// off first, then the fields of all the regions the node belongs to.
				float bySway = 0, byLag = 0;
				bool any = false;
				XMMATRIX back = {};                                    // from world axes to bind-pose axes
				float shrink = 1;                                      // one over the scale of the bones
				XMVECTOR swayIn[kRegions] = {}, lagIn[kRegions] = {};  // of the regions this node belongs to, in bind-pose axes
				for (last = first; last < sways.size() && sways[last].node == k; ++last) {
					const Sway& s = sways[last];
					if (!swings[s.region])
						continue;
					if (!any) {
						bend(k);
						const float inverse2 = 1 / scale2Of(skin[k]);
						shrink = std::sqrt(inverse2);
						const XMVECTOR size = XMVectorReplicate(inverse2);
						for (int r = 0; r < 3; ++r)
							back.r[r] = XMVectorMultiply(XMLoadFloat4A(reinterpret_cast<const Float4*>(skin[k].m[r])), size);
					}
					any = true;
					swayIn[s.region] = XMVector3TransformNormal(swayNow[s.region], back);
					lagIn[s.region] = XMVector3TransformNormal(lagNow[s.region], back);
					bySway += Dot3(Load(s.slope), swayIn[s.region]);
					byLag += 2 * s.share * Dot3(Load(s.slope), lagIn[s.region]);
				}
				if (!any)
					continue;
				const auto eased = [](float squeezed, float strain) {
					const float room = std::max(kFoldRoom + std::min(squeezed, 0.0f), 0.05f);
					// Next to nothing is lost until the strain nears the room there is
					const float ratio2 = strain * strain / (room * room);
					return 1.0f / std::sqrt(std::sqrt(1.0f + ratio2 * ratio2));
				};
				const float trailing = eased(bySway, std::min(byLag, 0.0f));
				// What a region's motion comes to here. The lag reaches skin by the square of the share, so it belongs to the
				// outermost skin. Its field is the same curl with that square for the share, which comes to the one field for
				// sway + 2 * share * lag.
				float strain = 0;
				for (size_t i = first; i < last; ++i) {
					const Sway& s = sways[i];
					if (!swings[s.region])
						continue;
					swayIn[s.region] = XMVectorMultiplyAdd(lagIn[s.region], XMVectorReplicate(2 * s.share * trailing), swayIn[s.region]);
					strain += s.swellSlope.w * std::sqrt(Dot3(swayIn[s.region], swayIn[s.region]));
				}
				const float field = 0.5f * std::min(settings.shape, 1.0f) * eased(bySway + trailing * byLag, strain);
				const XMVECTOR n = Load(restNormal[k]);
				XMVECTOR kept = XMVectorZero(), moves = XMVectorZero(), rise = XMVectorZero();
				for (size_t i = first; i < last; ++i) {
					const Sway& s = sways[i];
					if (!swings[s.region])
						continue;
					const XMVECTOR local = swayIn[s.region], arm = Load(s.arm);
					kept = XMVectorAdd(kept, XMVectorSubtract(XMVectorScale(local, s.swell), XMVectorMultiply(arm, XMVector3Dot(Load(s.growth), local))));
					moves = XMVectorMultiplyAdd(lagNow[s.region], XMVectorReplicate(s.share * s.share * trailing), moves);
					if (s.region < kBreastLeft)
						moves = XMVectorMultiplyAdd(swayNow[s.region], XMVectorReplicate(s.share), moves);
					// How fast the skin rises along itself. Displaced by u it tips its normal n by minus the slope of u . n.
					const XMVECTOR out = XMVector3Dot(local, n);
					XMVECTOR along = XMVectorMultiply(XMVectorSplatX(local), Load(s.growthSlope[0]));
					along = XMVectorMultiplyAdd(XMVectorSplatY(local), Load(s.growthSlope[1]), along);
					along = XMVectorMultiplyAdd(XMVectorSplatZ(local), Load(s.growthSlope[2]), along);
					const XMVECTOR swells = XMVectorSubtract(XMVectorMultiply(Load(s.swellSlope), out), XMVectorMultiply(along, XMVector3Dot(arm, n)));
					rise = XMVectorAdd(rise, XMVectorMultiplyAdd(swells, XMVectorReplicate(field), XMVectorMultiply(Load(s.slope), out)));
				}
				Store(offset[k], XMVectorMultiplyAdd(transform(skin[k], XMVectorAndInt(kept, g_XMMask3)), XMVectorReplicate(field), moves));
				Store(turn[k], XMVector3Cross(Load(normal[k]), XMVectorScale(transform(skin[k], XMVectorAndInt(rise, g_XMMask3)), -shrink)));
				const float shift2 = Dot3(Load(offset[k]), Load(offset[k]));
				shifts[k / kCluster] = std::max(shifts[k / kCluster], shift2);
			}
		}
		// Dents and sway together, as the mesh is drawn
		auto finish = [&](bool dented) {
			if (dented)
				for (uint32_t k : active) {
					Store(offset[k], XMVectorAdd(Load(offset[k]), Load(shown[k])));
					Store(turn[k], XMVectorAdd(Load(turn[k]), Load(rotation[k])));
				}
			moved = dented || swaying;
		};

		struct Axis
		{
			XMVECTOR a, axis;
			float inverseLength2, radius;
		};
		// Each cluster marks the colliders in its reach in 64 bits. When a crowd brings more, those nearest the skin count.
		const auto axisOf = [](const Capsule& capsule) {
			Axis axis;
			axis.a = XMLoadFloat3(&capsule.a);
			axis.axis = XMVectorSubtract(XMLoadFloat3(&capsule.b), axis.a);
			axis.inverseLength2 = 1.0f / std::max(Dot3(axis.axis, axis.axis), 1e-8f);
			axis.radius = capsule.radius;
			return axis;
		};
		Axis axes[64];
		const uint32_t colliderCount = std::min<uint32_t>(uint32_t(colliders.size()), 64);
		if (colliders.size() <= 64) {
			for (uint32_t i = 0; i < colliderCount; ++i)
				axes[i] = axisOf(colliders[i]);
		} else {
			nearest.clear();
			for (uint32_t i = 0; i < colliders.size(); ++i) {
				const Axis axis = axisOf(colliders[i]);
				float gap = FLT_MAX;
				for (const Cluster& cluster : clusters) {
					place(cluster.centre);
					const XMVECTOR centre = Load(position[cluster.centre]);
					const XMVECTOR away = XMVectorSubtract(centre, AxisPoint(centre, axis.a, axis.axis, axis.inverseLength2));
					gap = std::min(gap, std::sqrt(Dot3(away, away)) - cluster.radius);
				}
				nearest.emplace_back(gap - axis.radius, i);
			}
			std::nth_element(nearest.begin(), nearest.begin() + 63, nearest.end());
			for (uint32_t i = 0; i < 64; ++i)
				axes[i] = axisOf(colliders[nearest[i].second]);
		}

		// Only clusters near a collider, or still easing back from one, are solved
		active.clear();
		constexpr float kMargin = 2.5f;  // the solve fades to zero over at least this distance
		for (uint32_t c = 0; c < clusters.size(); ++c) {
			const Cluster& cluster = clusters[c];
			place(cluster.centre);
			const XMVECTOR centre = Load(position[cluster.centre]);
			const uint32_t first = c * kCluster, last = std::min(first + kCluster, count);
			float radius = cluster.radius;
			bool measure = cluster.mixed;
			if (cluster.sways && swaying && !measure) {
				// Its size is worked out only when something could be in reach. Two of its nodes part by no more than each is moved
				// by the cage and by the bones that swing.
				const float bound = radius + 2 * (std::sqrt(shifts[c]) + widest) + kBand + std::max(kMargin, cluster.depth);
				for (uint32_t i = 0; i < colliderCount && !measure; ++i) {
					const XMVECTOR gap = XMVectorSubtract(centre, AxisPoint(centre, axes[i].a, axes[i].axis, axes[i].inverseLength2));
					measure = Dot3(gap, gap) < (bound + axes[i].radius) * (bound + axes[i].radius);
				}
			}
			if (measure)
				for (uint32_t k = first; k < last; ++k) {
					place(k);
					const XMVECTOR away = XMVectorSubtract(Load(position[k]), centre);
					radius = std::max(radius, std::sqrt(Dot3(away, away)) + extent[k]);
				}
			bool wake = cluster.restless;
			inReach[c] = 0;
			for (uint32_t i = 0; i < colliderCount; ++i) {
				const XMVECTOR gap = XMVectorSubtract(centre, AxisPoint(centre, axes[i].a, axes[i].axis, axes[i].inverseLength2));
				const float distance2 = Dot3(gap, gap);
				const float touch = axes[i].radius + kBand + radius;
				if (distance2 < (touch + kMargin) * (touch + kMargin))
					wake = true;
				const float reachable = touch + cluster.depth;  // skin may already be pressed in this far
				if (distance2 < reachable * reachable)
					inReach[c] |= 1ull << i;
			}
			if (wake)
				for (uint32_t k = first; k < last; ++k)
					active.push_back(k);
		}
		if (active.empty()) {
			contactCount = 0;
			finish(false);
			return 0;
		}

		Mark(0);
		for (uint32_t k : active) {
			place(k);
			Store(dent[k], transform(carry(k), Load(dentLocal[k])));
			Store(shown[k], transform(carry(k), Load(shownLocal[k])));
			contactOf[k] = -1;
		}

		Mark(1);
		// Contacts are measured on the skin as last shown, which also decides which side of a collider it is on:
		// a deep press keeps its side, and something moving about inside the body does not push the skin.
		// The need is what the node already gives plus what its worst sample still lacks, so nodes end up exactly
		// far enough to clear the collider however the kernels blend.
		contacts.clear();
		for (uint32_t k : active) {
			if (!inReach[k / kCluster] || depth[k] <= kMinDepth)
				continue;
			const XMVECTOR n = Load(normal[k]), own = Load(shown[k]);
			const XMVECTOR middle = XMVectorAdd(Load(position[k]), own);
			uint64_t mask = 0;
			for (uint64_t bits = inReach[k / kCluster]; bits; bits &= bits - 1) {
				const Axis& axis = axes[std::countr_zero(bits)];
				const XMVECTOR gap = XMVectorSubtract(middle, AxisPoint(middle, axis.a, axis.axis, axis.inverseLength2));
				// Samples blend several nodes, so they can lag this node by part of its own displacement
				const float range = axis.radius + kBand + extent[k] + 0.5f;
				if (Dot3(gap, gap) < range * range)
					mask |= bits & (~bits + 1);
			}
			if (!mask)
				continue;
			float worst = 0;
			XMVECTOR worstNormal = XMVectorZero();
			for (uint32_t s = sampleStart[k]; s < sampleStart[k + 1]; ++s) {
				const Binding& binding = sampleBinding[s];
				XMVECTOR at = XMVectorAdd(transform(skin[k], Load(samplePosition[s])), Load(offset[k]));
				for (uint32_t i = 0; i < kInfluences && binding.weight[i]; ++i)
					at = XMVectorMultiplyAdd(Load(shown[binding.node[i]]), XMVectorReplicate(binding.weight[i] * (1.0f / 65535.0f)), at);
				for (uint64_t bits = mask; bits; bits &= bits - 1) {
					const Axis& axis = axes[std::countr_zero(bits)];
					const XMVECTOR out = XMVectorSubtract(at, AxisPoint(at, axis.a, axis.axis, axis.inverseLength2));
					const float distance2 = Dot3(out, out);
					const float range = axis.radius + kBand;
					if (distance2 > range * range || distance2 < 1e-8f)
						continue;
					const float distance = std::sqrt(distance2);
					const XMVECTOR facing = XMVectorScale(out, 1 / distance);
					const float side = 1 - Smoothstep(0.2f, 0.6f, Dot3(facing, n));
					const float need = (Dot3(own, facing) + axis.radius - distance) * side;
					if (need > worst) {
						worst = need;
						worstNormal = facing;
					}
				}
			}
			if (worst <= 0)
				continue;
			// Leaning the push towards the inside stops skin fanning out around thin colliders
			const XMVECTOR push = XMVector3Normalize(XMVectorNegativeMultiplySubtract(n, XMVectorReplicate(1.5f), worstNormal));
			const float slope = std::max(Dot3(push, worstNormal), 0.35f);
			// Past the depth this skin has, the collider sinks in instead of dragging the skin along
			const float ratio = worst / (slope * depth[k]);
			contactOf[k] = int32_t(contacts.size());
			Contact& contact = contacts.emplace_back();
			contact.need = worst / std::cbrt(1 + ratio * ratio * ratio);
			Store(contact.normal, worstNormal);
			Store(contact.push, XMVectorScale(push, 1 / slope));
		}
		contactCount = uint32_t(contacts.size());

		Mark(2);
		auto project = [&](uint32_t k, FXMVECTOR d) -> XMVECTOR {
			if (contactOf[k] < 0)
				return d;
			const Contact& c = contacts[contactOf[k]];
			const float gap = c.need - Dot3(d, Load(c.normal));
			if (gap <= 0)
				return d;
			// Never past the skin's depth, whatever its neighbours were pulling it towards
			const XMVECTOR pushed = XMVectorMultiplyAdd(Load(c.push), XMVectorReplicate(gap), d);
			const float size2 = Dot3(pushed, pushed);
			return size2 > depth[k] * depth[k] ? XMVectorScale(pushed, depth[k] / std::sqrt(size2)) : pushed;
		};
		auto average = [&](uint32_t k, const std::vector<Float4>& field) {
			XMVECTOR sum = XMVectorZero();
			for (uint32_t e = linkStart[k]; e < linkStart[k + 1]; ++e)
				sum = XMVectorMultiplyAdd(Load(field[linkNode[e]]), XMVectorReplicate(linkWeight[e]), sum);
			return sum;
		};
		const uint32_t solved = uint32_t(active.size());

		// Smallest smooth displacement that clears the contacts
		for (int sweep = 0; sweep < settings.sweeps; ++sweep) {
			for (uint32_t i = 0; i < solved; ++i) {
				const uint32_t k = active[sweep & 1 ? solved - 1 - i : i];
				const XMVECTOR was = Load(dent[k]);
				const XMVECTOR smooth = XMVectorScale(average(k, dent), 1 / (1 + screen[k]));
				Store(dent[k], project(k, XMVectorMultiplyAdd(XMVectorSubtract(smooth, was), XMVectorReplicate(settings.overRelaxation), was)));
			}
		}

		Mark(3);
		// Spread the volume that was pressed in over the skin around the contact
		for (uint32_t k : active)
			source[k] = std::max(0.0f, -Dot3(Load(dent[k]), Load(normal[k])));
		for (int sweep = 0; sweep < 6; ++sweep) {
			for (uint32_t i = 0; i < solved; ++i) {
				const uint32_t k = active[sweep & 1 ? solved - 1 - i : i];
				float sum = 0;
				for (uint32_t e = linkStart[k]; e < linkStart[k + 1]; ++e)
					sum += bulge[linkNode[e]] * linkWeight[e];
				bulge[k] = (sum + bulgeScreen[k] * source[k]) / (1 + bulgeScreen[k]);
			}
		}
		float lost = 0, given = 0;
		for (uint32_t k : active) {
			lost += source[k] * area[k];
			if (contactOf[k] < 0)
				given += bulge[k] * area[k];
		}
		const float gain = given > 1e-4f ? std::min(settings.volume * lost / given, 4.0f) : 0.0f;
		for (uint32_t k : active)
			Store(target[k], XMVectorMultiplyAdd(Load(normal[k]), XMVectorReplicate(contactOf[k] < 0 ? gain * bulge[k] : 0.0f), Load(dent[k])));
		for (int sweep = 0; sweep < 2; ++sweep) {
			for (uint32_t k : active) {
				const XMVECTOR was = Load(target[k]);
				Store(target[k], project(k, XMVectorMultiplyAdd(XMVectorSubtract(average(k, target), was), XMVectorReplicate(0.5f * Saturate(depth[k] * 2)), was)));
			}
		}

		Mark(4);
		// Pressing in is immediate, coming back out is eased
		const float ease = settings.releaseTime > 0 ? 1 - std::exp(-dt / settings.releaseTime) : 1.0f;
		const float limit = settings.maxSpeed * dt;
		constexpr float kFurthest = 16.0f;  // no dent or bulge gets near this, so anything past it is a broken pose
		bool broken = false;
		float largest[2] = {};
		for (uint32_t i = 0; i < solved; ++i) {
			const uint32_t k = active[i];
			const XMVECTOR was = Load(shown[k]);
			const XMVECTOR move = XMVectorSubtract(Load(target[k]), was);
			XMVECTOR d = project(k, XMVectorMultiplyAdd(move, XMVectorReplicate(Dot3(move, Load(normal[k])) < 0 ? 1.0f : ease), was));
			// Large steps go through up to the speed limit. Small ones are halved, which settles nodes that
			// would otherwise trade the same contact back and forth.
			const XMVECTOR step = XMVectorSubtract(d, was);
			const float size = std::sqrt(Dot3(step, step));
			const float take = size > limit ? limit / size : 0.5f + 0.5f * Saturate(size / 0.3f);
			d = XMVectorMultiplyAdd(step, XMVectorReplicate(take), was);
			// Also false for NaN
			if (!XMVector3InBounds(d, XMVectorReplicate(kFurthest))) {
				broken = true;
				break;
			}
			Store(shown[k], d);
			Store(shownLocal[k], transformBack(carry(k), d));
			Store(dentLocal[k], transformBack(carry(k), Load(dent[k])));
			largest[0] = std::max({ largest[0], Dot3(d, d), Dot3(Load(dent[k]), Load(dent[k])) });

			if (i + 1 == solved || active[i + 1] / kCluster != k / kCluster) {
				Cluster& cluster = clusters[k / kCluster];
				cluster.restless = largest[0] > 1e-6f;
				largest[0] = 0;
			}
		}
		if (broken) {
			// Nodes read their neighbours whether or not those are solved, so one bad value left anywhere would spread again
			for (auto* v : { &dent, &shown, &target, &rotation, &dentLocal, &shownLocal })
				std::fill(v->begin(), v->end(), Float4{ 0, 0, 0, 0 });
			std::fill(bulge.begin(), bulge.end(), 0.0f);
			for (Cluster& cluster : clusters)
				cluster.restless = false;
		}

		Mark(5);
		// How far the surface turned at each node, from a least-squares fit of the displacement around it
		for (uint32_t k : active) {
			if (!clusters[k / kCluster].restless) {
				rotation[k] = {};
				continue;
			}
			const XMVECTOR n = Load(normal[k]);
			const XMVECTOR t1 = XMVector3Normalize(XMVector3Cross(std::abs(normal[k].z) < 0.9f ? g_XMIdentityR2 : g_XMIdentityR0, n));
			const XMVECTOR t2 = XMVector3Cross(n, t1);
			float a = 1e-6f, b = 0, c = 1e-6f;
			XMVECTOR g1 = XMVectorZero(), g2 = XMVectorZero();
			for (uint32_t e = linkStart[k]; e < linkStart[k + 1]; ++e) {
				const uint32_t j = linkNode[e];
				place(j);
				const XMVECTOR edge = XMVectorSubtract(Load(position[j]), Load(position[k]));
				const XMVECTOR change = XMVectorSubtract(Load(shown[j]), Load(shown[k]));
				const float u = Dot3(edge, t1), v = Dot3(edge, t2), w = linkWeight[e];
				a += w * u * u;
				b += w * u * v;
				c += w * v * v;
				g1 = XMVectorMultiplyAdd(change, XMVectorReplicate(w * u), g1);
				g2 = XMVectorMultiplyAdd(change, XMVectorReplicate(w * v), g2);
			}
			const float inverse = 1 / std::max(a * c - b * b, 1e-3f * (a + c) * (a + c));
			const XMVECTOR d1 = XMVectorScale(XMVectorSubtract(XMVectorScale(g1, c), XMVectorScale(g2, b)), inverse);
			const XMVECTOR d2 = XMVectorScale(XMVectorSubtract(XMVectorScale(g2, a), XMVectorScale(g1, b)), inverse);
			const XMVECTOR turned = XMVector3Normalize(XMVector3Cross(XMVectorAdd(t1, d1), XMVectorAdd(t2, d2)));
			const XMVECTOR spin = XMVector3Cross(n, turned);
			const float sine = std::sqrt(Dot3(spin, spin));
			const float angle = std::atan2(sine, Dot3(n, turned));
			Store(rotation[k], sine > 1e-6f ? XMVectorScale(spin, angle / sine) : XMVectorZero());
		}
		finish(true);
		Mark(6);
		return solved;
	}
}
