#include "Xpbd.h"

#include "Cage.h"
#include "Config.h"
#include "Globals.h"
#include "Modal.h"
#include "Utils/D3D.h"

#include <bitset>
#include <unordered_set>

namespace SOMBody::Xpbd
{
	namespace
	{
		constexpr float         kPinned = 0.85f;        // deeper points ride the bone (as the shader)
		// Substeps per second, at least. The swing is the bone springs' now (SoftBody.cpp's UploadBones), so the solve only has to hold
		// the flesh's shape under what presses it: 300 (7 a frame at 45 fps) where 480 (11) was for its own motion too
		#define kSubstepRate (std::clamp(SOMBody::Config::Get().dbgSubstepRate, 120.0f, 960.0f))
		// A part's lattice is coarsened to about this many points (measured: 9,500 points over five parts at 11 substeps cost 4.1 ms a body)
		// about how many lattice points a part gets: a breast the most (it is what fingers press, and they slip between a coarse lattice's points)
		float LatticePoints(const std::string& a_name)
		{
			const auto& c = SOMBody::Config::Get();
			return std::clamp(a_name.find("breast") != std::string::npos ? c.dbgLatticeBreast : c.dbgLattice, 200.0f, 1400.0f);
		}
		constexpr std::uint32_t kMaxSubsteps = 16;      // per frame (a long frame is slowed, not exploded)
		constexpr std::uint32_t kMaxColours = 256;
		constexpr std::uint32_t kStateStride = 5;  // float4 per coarse point in the state buffer
		constexpr float         kUnit = 0.014286f;  // metres per game unit
		constexpr float         kGravity = 9.81f / kUnit;
		constexpr float         kVolumeNu = 0.49f;  // the flesh's Poisson ratio for its volume term (see MaterialFor)
		constexpr float         kSkinUnits = 0.002f / kUnit;  // the skin membrane's thickness, in skin units
		constexpr std::uint32_t kNone = 0xFFFFFFFFu;

		struct FrameConstants
		{
			float         h;
			float         frameDt;
			std::uint32_t reset;
			std::uint32_t coarse;
			float         gravity[4];
			float         scale;
			std::uint32_t substeps;
			std::uint32_t fine;
			float         pad;
			float         coreFrame[kMaxParts * 3][4];  // per part: its rigid core's frame (the chest's rotation, rows), pivot in w
			float         core[kMaxParts][4];       // per part: its rigid core (PartMaterial::core)
			float         core2[kMaxParts][4];      // per part: push share, cone (radians), unused, unused
			float         pull[kMaxParts][4];       // per part: gravity's pull (PartMaterial::pull)
			float         swing[kMaxParts][4];      // per part: where its bone springs have it (PartMaterial::swing)
		};
		static_assert(sizeof(FrameConstants) == 48 + kMaxParts * 7 * 16);

		struct CapsuleConstants
		{
			std::uint32_t count, hands, grip, chestAt;  // hands: first | end << 16; grip: float bits
			float         a[kMaxCapsules][4], b[kMaxCapsules][4];    // this frame
			float         pa[kMaxCapsules][4], pb[kMaxCapsules][4];  // last frame (sweep 0: the same)
		};
		static_assert(sizeof(CapsuleConstants) % 16 == 0);
		constexpr float kSweepJump = 30.0f;  // a capsule end that moved further in a frame is a different capsule (the list changed): not swept

		struct ShaderSet
		{
			std::atomic<int>     stage{ 0 };  // 0 not started, 1 compiling (a worker), 2 done
			bool                 ok{ false };
			ID3D11ComputeShader* begin{ nullptr };
			ID3D11ComputeShader* pairs{ nullptr };
			ID3D11ComputeShader* solve{ nullptr };
			ID3D11ComputeShader* write{ nullptr };
		};
		ShaderSet g_shaders;
		Stats     g_stats{}, g_building{};

		template <class T>
		void Drop(T*& a_p)
		{
			if (a_p) {
				a_p->Release();
				a_p = nullptr;
			}
		}

		// on a worker: the first body built starts it, so picking XPBD later costs the frame nothing
		void CompileShaders()
		{
			// Its entries are listed in .github/configs/runtime-shader-variants.json for the offline shader check
			constexpr auto path = L"Data\\Shaders\\SoftBodyPhysics\\XPBD.hlsl";
			const auto compile = [](const char* a_entry) {
				return static_cast<ID3D11ComputeShader*>(Util::CompileShader(path, {}, "cs_5_0", a_entry));
			};
			g_shaders.begin = compile("xBegin");
			g_shaders.pairs = compile("xPairs");
			g_shaders.solve = compile("xSolve");
			g_shaders.write = compile("xWrite");
			g_shaders.ok = g_shaders.begin && g_shaders.pairs && g_shaders.solve && g_shaders.write;
			if (g_shaders.ok) {
				logger::info("softbody xpbd: shaders compiled");
			} else {
				Drop(g_shaders.begin), Drop(g_shaders.pairs), Drop(g_shaders.solve), Drop(g_shaders.write);
				logger::error("softbody xpbd: shaders failed to compile; the modal solver is used");
			}
			g_shaders.stage.store(2, std::memory_order_release);
		}

		void StartShaders()
		{
			int none = 0;
			if (g_shaders.stage.compare_exchange_strong(none, 1))
				std::thread(CompileShaders).detach();
		}

		bool EnsureShaders()
		{
			StartShaders();
			return g_shaders.stage.load(std::memory_order_acquire) == 2 && g_shaders.ok;
		}

		bool IsSoftPart(const std::string& a_name)
		{
			return a_name == "L breast" || a_name == "R breast" || a_name == "L butt" || a_name == "R butt" || a_name == "belly";
		}

		struct V3
		{
			float x, y, z;
			V3 operator+(const V3& o) const { return { x + o.x, y + o.y, z + o.z }; }
			V3 operator-(const V3& o) const { return { x - o.x, y - o.y, z - o.z }; }
			V3 operator*(float s) const { return { x * s, y * s, z * s }; }
		};
		float Dot(const V3& a, const V3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
		V3    Cross(const V3& a, const V3& b) { return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x }; }
		float Det(const V3& a, const V3& b, const V3& c) { return Dot(a, Cross(b, c)); }

		// barycentric coordinates of p in the tetrahedron (any sign: outside it, an affine extrapolation); false if flat
		bool Bary(const V3 a_t[4], const V3& a_p, float a_out[4])
		{
			const V3    e1 = a_t[1] - a_t[0], e2 = a_t[2] - a_t[0], e3 = a_t[3] - a_t[0], d = a_p - a_t[0];
			const float det = Det(e1, e2, e3);
			if (std::abs(det) < 1e-9f)
				return false;
			a_out[1] = Det(d, e2, e3) / det;
			a_out[2] = Det(e1, d, e3) / det;
			a_out[3] = Det(e1, e2, d) / det;
			a_out[0] = 1.0f - a_out[1] - a_out[2] - a_out[3];
			return true;
		}
		float MinOf(const float a_b[4]) { return std::min(std::min(a_b[0], a_b[1]), std::min(a_b[2], a_b[3])); }

		struct Key
		{
			std::int32_t x, y, z;
			bool         operator==(const Key&) const = default;
		};
		struct KeyHash
		{
			std::size_t operator()(const Key& k) const noexcept
			{
				return (static_cast<std::size_t>(static_cast<std::uint32_t>(k.x)) * 73856093u) ^ (static_cast<std::size_t>(static_cast<std::uint32_t>(k.y)) * 19349663u) ^
				       (static_cast<std::size_t>(static_cast<std::uint32_t>(k.z)) * 83492791u);
			}
		};

		// a cube's six tetrahedra about its 0-7 diagonal (corner bits: x 1, y 2, z 4); the same split in every cube, so
		// neighbouring cubes' faces match
		constexpr std::uint8_t kKuhn[6][4]{ { 0, 1, 3, 7 }, { 0, 1, 5, 7 }, { 0, 2, 3, 7 }, { 0, 2, 6, 7 }, { 0, 4, 5, 7 }, { 0, 4, 6, 7 } };

		struct Input
		{
			std::vector<std::array<float, 4>>         points;
			std::vector<std::array<std::uint32_t, 4>> tets;
			std::vector<std::uint32_t>                ptPart;
			struct Part
			{
				std::string   name;
				std::uint32_t firstPoint, points, firstTet, tets;
				float         cell;
				bool          surround;
			};
			std::vector<Part> parts;
		};
	}

	// as the shader reads them (XPBD.hlsl)
	struct Coarse
	{
		struct Point
		{
			std::uint32_t fine[4];  // the fine points its anchor follows
			float         w[4];     // affine weights (sum 1)
			float         restVol;  // the flesh it carries (skin units^3)
			float         depth;
			std::uint32_t part;
			float         radius;  // half its lattice spacing (skin units): its contact sphere against the body's other parts
		};
		struct Tet
		{
			std::uint32_t idx[4];
			float         fill;  // how much of it is flesh
			float         skin;  // the skin membrane's share of its stiffness
			float         pad[2];
		};
		struct Embed
		{
			std::uint32_t c[4];  // c[0] kNone: not riding the coarse lattice
			float         b[4];
		};
		std::vector<Point>                        points;
		std::vector<Tet>                          tets;
		std::vector<std::array<std::uint32_t, 8>> ranges;   // per group: part, first point, points, first colour; colours, 0...
		std::vector<std::array<std::uint32_t, 2>> colours;  // first tet, count
		std::vector<Embed>                        embed;    // per fine point
		double                                    ms{ 0 };
	};

	namespace
	{
		// colours: no two tetrahedra of a colour share a point (each colour is solved in place); the all-pinned ones left out.
		// The part's tetrahedra from a_firstTet on are put in colour order and its range recorded
		void ColourPart(std::uint32_t a_pi, std::uint32_t first, std::uint32_t firstTet, Coarse& a_out)
		{
			std::vector<std::bitset<kMaxColours>>   used(a_out.points.size() - first);
			std::vector<std::vector<Coarse::Tet>> byColour;
			for (std::uint32_t k = firstTet; k < a_out.tets.size(); ++k) {
				const auto& t = a_out.tets[k];
				if (std::ranges::all_of(t.idx, [&](std::uint32_t c) { return a_out.points[c].depth > kPinned; }))
					continue;
				std::bitset<kMaxColours> taken;
				for (auto c : t.idx) taken |= used[c - first];
				std::uint32_t colour = 0;
				while (colour < kMaxColours && taken[colour]) ++colour;
				if (colour == kMaxColours)
					continue;
				for (auto c : t.idx) used[c - first].set(colour);
				if (byColour.size() <= colour)
					byColour.resize(colour + 1);
				byColour[colour].push_back(t);
			}
			a_out.tets.resize(firstTet);
			const auto firstColour = static_cast<std::uint32_t>(a_out.colours.size());
			for (auto& list : byColour) {
				if (list.empty())
					continue;
				a_out.colours.push_back({ static_cast<std::uint32_t>(a_out.tets.size()), static_cast<std::uint32_t>(list.size()) });
				a_out.tets.insert(a_out.tets.end(), list.begin(), list.end());
			}
			a_out.ranges.push_back({ a_pi, first, static_cast<std::uint32_t>(a_out.points.size() - first), firstColour,
				static_cast<std::uint32_t>(a_out.colours.size() - firstColour), 0, 0, 0 });
		}

		void BuildPart(const Input& a_in, std::uint32_t a_pi, Coarse& a_out)
		{
			const auto&   pt = a_in.parts[a_pi];
			const float   h = std::max(pt.cell, 1e-3f);
			const auto    P = [&](std::uint32_t i) { return V3{ a_in.points[i][0], a_in.points[i][1], a_in.points[i][2] }; };
			std::uint32_t moving = 0;
			V3            lo{ 1e30f, 1e30f, 1e30f };
			for (std::uint32_t i = pt.firstPoint; i < pt.firstPoint + pt.points; ++i) {
				const V3 p = P(i);
				lo = { std::min(lo.x, p.x), std::min(lo.y, p.y), std::min(lo.z, p.z) };
				if (a_in.points[i][3] <= kPinned)
					++moving;
			}
			if (moving == 0)
				return;

			// a cage built at the simulation's size (Cage::Input::softMaxPoints) is simulated as it is: its own points and
			// tetrahedra, each fine point riding itself
			if (static_cast<float>(pt.points) <= LatticePoints(pt.name)) {
				const auto first = static_cast<std::uint32_t>(a_out.points.size());
				const auto firstTet = static_cast<std::uint32_t>(a_out.tets.size());
				const auto local = [&](std::uint32_t c) { return c >= pt.firstPoint && c < pt.firstPoint + pt.points; };
				std::vector<float> share(pt.points, 0.0f);
				for (std::uint32_t t = pt.firstTet; t < pt.firstTet + pt.tets && t < a_in.tets.size(); ++t) {
					const auto& ft = a_in.tets[t];
					if (!std::ranges::all_of(ft, local))
						continue;
					const V3    q[4]{ P(ft[0]), P(ft[1]), P(ft[2]), P(ft[3]) };
					const float det = std::abs(Det(q[1] - q[0], q[2] - q[0], q[3] - q[0]));
					if (det < 1e-9f)
						continue;
					for (auto c : ft) share[c - pt.firstPoint] += det / 24.0f;
					Coarse::Tet ct{};
					float       depth = 1.0f;
					for (int k = 0; k < 4; ++k) ct.idx[k] = first + (ft[k] - pt.firstPoint), depth = std::min(depth, a_in.points[ft[k]][3]);
					ct.fill = 1.0f;
					ct.skin = depth < 0.05f ? std::clamp(kSkinUnits / std::cbrt(det), 0.0f, 1.0f) : 0.0f;
					a_out.tets.push_back(ct);
				}
				for (std::uint32_t k = 0; k < pt.points; ++k) {
					const std::uint32_t i = pt.firstPoint + k;
					Coarse::Point       cp{ { i, i, i, i }, { 1.0f, 0.0f, 0.0f, 0.0f }, share[k], a_in.points[i][3], a_pi, 0.5f * h };
					a_out.points.push_back(cp);
					auto& e = a_out.embed[i];
					for (int c = 0; c < 4; ++c) e.c[c] = first + k, e.b[c] = c == 0 ? 1.0f : 0.0f;
				}
				const float minVol = 0.02f * h * h * h;
				for (std::uint32_t k = first; k < a_out.points.size(); ++k) a_out.points[k].restVol = std::max(a_out.points[k].restVol, minVol);
				ColourPart(a_pi, first, firstTet, a_out);
				return;
			}

			// the coarse spacing: about LatticePoints() points, at most kMaxCoarse
			float H = h * std::max(1.0f, std::cbrt(static_cast<float>(pt.points) / LatticePoints(pt.name)));
			std::unordered_map<Key, std::uint32_t, KeyHash> corners;
			std::vector<Key>                                cells;
			const auto cellOf = [&](const V3& p, float s) { return Key{ static_cast<std::int32_t>(std::floor((p.x - lo.x) / s)) , static_cast<std::int32_t>(std::floor((p.y - lo.y) / s)), static_cast<std::int32_t>(std::floor((p.z - lo.z) / s)) }; };
			for (int tries = 0; tries < 24; ++tries, H *= 1.1f) {
				std::unordered_set<Key, KeyHash> active;
				for (std::uint32_t i = pt.firstPoint; i < pt.firstPoint + pt.points; ++i) active.insert(cellOf(P(i), H));
				corners.clear();
				for (const auto& c : active)
					for (int b = 0; b < 8; ++b) corners.try_emplace(Key{ c.x + (b & 1), c.y + ((b >> 1) & 1), c.z + ((b >> 2) & 1) }, 0u);
				if (corners.size() <= kMaxCoarse) {
					cells.assign(active.begin(), active.end());
					break;
				}
			}
			if (cells.empty() || corners.size() > kMaxCoarse)
				return;
			std::ranges::sort(cells, [](const Key& a, const Key& b) { return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x); });

			const auto first = static_cast<std::uint32_t>(a_out.points.size());
			{
				std::vector<Key> keys;
				keys.reserve(corners.size());
				for (auto& [k, v] : corners) keys.push_back(k);
				std::ranges::sort(keys, [](const Key& a, const Key& b) { return std::tie(a.z, a.y, a.x) < std::tie(b.z, b.y, b.x); });
				for (std::uint32_t k = 0; k < keys.size(); ++k) corners[keys[k]] = first + k;
				a_out.points.resize(first + keys.size());
			}
			const auto cornerPos = [&](const Key& k) { return lo + V3{ k.x * H, k.y * H, k.z * H }; };

			// the fine points by coarse cell, and each fine point's tetrahedra
			std::unordered_map<Key, std::vector<std::uint32_t>, KeyHash> fineIn;
			for (std::uint32_t i = pt.firstPoint; i < pt.firstPoint + pt.points; ++i) fineIn[cellOf(P(i), H)].push_back(i);
			std::unordered_map<std::uint32_t, std::vector<std::uint32_t>> fineTets;
			for (std::uint32_t t = pt.firstTet; t < pt.firstTet + pt.tets && t < a_in.tets.size(); ++t)
				for (auto c : a_in.tets[t])
					if (c < a_in.points.size()) fineTets[c].push_back(t);
			const auto fineTet = [&](std::uint32_t t, V3 out[4]) {
				for (int c = 0; c < 4; ++c) out[c] = P(a_in.tets[t][c]);
			};

			// each corner: the depth of the fine point nearest it, and its anchor as an affine mix of a fine tetrahedron round it
			for (auto& [key, idx] : corners) {
				const V3      p = cornerPos(key);
				std::uint32_t best = kNone;
				float         bd = 1e30f;
				for (int dz = -1; dz <= 0; ++dz)
					for (int dy = -1; dy <= 0; ++dy)
						for (int dx = -1; dx <= 0; ++dx)
							if (auto it = fineIn.find(Key{ key.x + dx, key.y + dy, key.z + dz }); it != fineIn.end())
								for (auto i : it->second) {
									const V3    d = P(i) - p;
									const float l = Dot(d, d);
									if (l < bd) bd = l, best = i;
								}
				auto& cp = a_out.points[idx];
				cp.part = a_pi;
				cp.restVol = 0.0f;
				cp.radius = 0.5f * H;
				if (best == kNone) {  // a corner of an active cell always has one in a cell it touches; kept safe
					cp.depth = 1.0f;
					for (int c = 0; c < 4; ++c) cp.fine[c] = pt.firstPoint, cp.w[c] = c == 0 ? 1.0f : 0.0f;
					continue;
				}
				cp.depth = a_in.points[best][3];
				float         bb[4]{ 1.0f, 0.0f, 0.0f, 0.0f }, bestMin = -1e30f;
				std::uint32_t bt = kNone;
				if (auto it = fineTets.find(best); it != fineTets.end())
					for (auto t : it->second) {
						V3    tv[4];
						float b[4];
						fineTet(t, tv);
						if (Bary(tv, p, b) && MinOf(b) > bestMin) {
							bestMin = MinOf(b), bt = t;
							std::copy_n(b, 4, bb);
						}
					}
				if (bt == kNone) {
					for (int c = 0; c < 4; ++c) cp.fine[c] = best, cp.w[c] = c == 0 ? 1.0f : 0.0f;
				} else {
					for (int c = 0; c < 4; ++c) cp.fine[c] = a_in.tets[bt][c], cp.w[c] = bb[c];
				}
			}

			// the coarse tetrahedra, six per cell
			const auto firstTet = static_cast<std::uint32_t>(a_out.tets.size());
			std::unordered_map<Key, std::uint32_t, KeyHash> cellAt;
			for (const auto& c : cells) {
				cellAt[c] = static_cast<std::uint32_t>(a_out.tets.size());
				for (const auto& kt : kKuhn) {
					Coarse::Tet t{};
					for (int k = 0; k < 4; ++k) {
						const int b = kt[k];
						t.idx[k] = corners.at(Key{ c.x + (b & 1), c.y + ((b >> 1) & 1), c.z + ((b >> 2) & 1) });
					}
					a_out.tets.push_back(t);
				}
			}
			const auto locate = [&](const V3& p, std::uint32_t& a_tet, float a_b[4]) {
				const Key c = cellOf(p, H);
				auto      it = cellAt.find(c);
				if (it == cellAt.end())
					return false;
				float bestMin = -1e30f;
				for (std::uint32_t k = 0; k < 6; ++k) {
					V3          tv[4];
					float       b[4];
					for (int j = 0; j < 4; ++j) {
						const int bit = kKuhn[k][j];
						tv[j] = cornerPos(Key{ c.x + (bit & 1), c.y + ((bit >> 1) & 1), c.z + ((bit >> 2) & 1) });
					}
					if (Bary(tv, p, b) && MinOf(b) > bestMin) {
						bestMin = MinOf(b), a_tet = it->second + k;
						std::copy_n(b, 4, a_b);
					}
				}
				return bestMin > -1e29f;
			};

			// the fine points ride it; their flesh is its mass, and the fine tetrahedra's volume how much of each coarse one is flesh
			const float                    cellVol = H * H * H / 6.0f;
			std::vector<float>             flesh(a_out.tets.size() - firstTet, 0.0f), skinPts(a_out.tets.size() - firstTet, 0.0f);
			std::unordered_map<std::uint32_t, float> share;
			for (std::uint32_t t = pt.firstTet; t < pt.firstTet + pt.tets && t < a_in.tets.size(); ++t) {
				V3 tv[4];
				fineTet(t, tv);
				const float v = std::abs(Det(tv[1] - tv[0], tv[2] - tv[0], tv[3] - tv[0])) / 6.0f;
				for (auto c : a_in.tets[t]) share[c] += v * 0.25f;
				std::uint32_t ct = 0;
				float         b[4];
				if (locate((tv[0] + tv[1] + tv[2] + tv[3]) * 0.25f, ct, b)) flesh[ct - firstTet] += v;
			}
			for (std::uint32_t i = pt.firstPoint; i < pt.firstPoint + pt.points; ++i) {
				auto&         e = a_out.embed[i];
				std::uint32_t ct = 0;
				float         b[4];
				if (!locate(P(i), ct, b))
					continue;
				for (int c = 0; c < 4; ++c) e.c[c] = a_out.tets[ct].idx[c], e.b[c] = b[c];
				const float s = share.contains(i) ? share[i] : 0.0f;
				for (int c = 0; c < 4; ++c) a_out.points[e.c[c]].restVol += std::max(b[c], 0.0f) * s;
				if (a_in.points[i][3] < 0.05f) skinPts[ct - firstTet] += 1.0f;
			}
			for (std::uint32_t k = first; k < a_out.points.size(); ++k) a_out.points[k].restVol = std::max(a_out.points[k].restVol, 0.02f * H * H * H);
			for (std::uint32_t k = firstTet; k < a_out.tets.size(); ++k) {
				auto& t = a_out.tets[k];
				t.fill = std::clamp(flesh[k - firstTet] / cellVol, 0.1f, 1.0f);
				t.skin = std::clamp(skinPts[k - firstTet] * h * h * kSkinUnits / cellVol, 0.0f, 1.0f);
			}

			ColourPart(a_pi, first, firstTet, a_out);
		}

		std::shared_ptr<const Coarse> BuildCoarse(const Input& a_in)
		{
			const auto t0 = std::chrono::steady_clock::now();
			auto       out = std::make_shared<Coarse>();
			out->embed.resize(a_in.points.size());
			for (auto& e : out->embed) e.c[0] = e.c[1] = e.c[2] = e.c[3] = kNone, e.b[0] = e.b[1] = e.b[2] = e.b[3] = 0.0f;
			for (std::uint32_t pi = 0; pi < a_in.parts.size() && out->ranges.size() < kMaxParts; ++pi) {
				const auto& pt = a_in.parts[pi];
				if (pi >= kMaxParts || pt.surround || !IsSoftPart(pt.name) || pt.firstPoint + pt.points > a_in.points.size())
					continue;
				BuildPart(a_in, pi, *out);
			}
			out->ms = std::chrono::duration<double, std::milli>(std::chrono::steady_clock::now() - t0).count();
			return out;
		}
	}

	PartMaterial MaterialFor(const std::string& a_part, float a_weight, float a_damping, float a_omega0, float a_jolt, float a_travel, float a_firmness)
	{
		PartMaterial m;
		m.on = IsSoftPart(a_part);
		if (!m.on)
			return m;
		const Modal::Tissue t = Modal::ForPart(a_part, Modal::Tissue{});
		const float         nu = std::clamp(t.nu, 0.0f, 0.49f);
		const auto          lame = [](float a_e, float a_nu, float& a_mu, float& a_lambda) {
            a_mu = a_e / (2.0f * (1.0f + a_nu));
            a_lambda = a_e * a_nu / ((1.0f + a_nu) * (1.0f - 2.0f * a_nu));
		};
		// the flesh's volume held as near incompressible tissue (0.49: lambda 49 mu), not the modal solver's 0.45 (lambda 4.5 mu): one
		// Gauss-Seidel sweep a substep against the pose's gravity squeezed a breast lying down flat instead of spreading it aside. The
		// shear (mu) is the tissue's own either way
		float lambdaOnly = 0.0f;
		lame(t.E, nu, m.mu, m.lambda);
		lame(t.E, kVolumeNu, lambdaOnly, m.lambda);
		lame(t.skinE, nu, m.skinMu, m.skinLambda);
		const float weight = std::max(a_weight, 0.05f);
		m.rho = t.rho * weight;
		// the modal solver damps its lowest mode at zeta of critical: the same rate here, on all of the part's motion. A heavier
		// part on the same tissue rings 1/sqrt(weight) as fast
		const float omega = (a_omega0 > 0.0f ? a_omega0 : 2.0f * std::numbers::pi_v<float> * 3.0f) / std::sqrt(weight);
		m.damping = 2.0f * t.zeta * omega * std::max(a_damping, 0.0f);
		m.jolt = std::max(a_jolt, 0.0f) / kUnit;
		m.travel = std::max(a_travel, 0.0f) / kUnit;
		m.firmness = std::max(a_firmness, 0.0f);
		m.slideK = (a_part == "L breast" || a_part == "R breast") ? std::max(t.slideK, 0.0f) : 0.0f;
		m.gravity = (a_part == "belly" || a_part == "L butt" || a_part == "R butt") ? 1.0f : 0.0f;
		return m;
	}

	void Body::Build(const Cage::Result& a_cage, const std::vector<std::uint32_t>& a_ptPart)
	{
		Release();
		auto in = std::make_shared<Input>();
		in->points = a_cage.points;
		in->tets = a_cage.tets;
		in->ptPart = a_ptPart;
		for (const auto& p : a_cage.parts) in->parts.push_back({ p.name, p.firstPoint, p.points, p.firstTet, p.tets, p.cell, p.surround });
		finePoints = static_cast<std::uint32_t>(a_cage.points.size());
		StartShaders();
		pending = std::async(std::launch::async, [in] { return BuildCoarse(*in); }).share();
	}

	void Body::Release()
	{
		pending = {};
		data.reset();
		Drop(stateView), Drop(state), Drop(partsView), Drop(parts), Drop(frame), Drop(caps);
		Drop(outView), Drop(out), Drop(outRead[0]), Drop(outRead[1]);
		outCopied[0] = outCopied[1] = false;
		cores = {};
		prevCaps.clear();
		prevCapCount = 0;
		for (auto& v : views) Drop(v);
		for (auto& b : buffers) Drop(b);
		coarsePoints = groups = tetCount = colourCount = 0;
		failed = false;
		reset = true;
	}

	bool Body::Ready()
	{
		if (data)
			return !failed;
		if (failed || !pending.valid() || pending.wait_for(std::chrono::seconds(0)) != std::future_status::ready)
			return false;
		data = pending.get();
		pending = {};
		auto* device = globals::d3d::device;
		failed = true;
		if (!device || !data || data->ranges.empty() || data->tets.empty())
			return false;

		const auto make = [&](const void* a_src, std::size_t a_count, UINT a_stride, int a_slot, const char* a_name) {
			D3D11_BUFFER_DESC      d{ static_cast<UINT>(a_count * a_stride), D3D11_USAGE_IMMUTABLE, D3D11_BIND_SHADER_RESOURCE, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, a_stride };
			D3D11_SUBRESOURCE_DATA init{ a_src, 0, 0 };
			if (FAILED(device->CreateBuffer(&d, &init, &buffers[a_slot])) || !buffers[a_slot])
				return false;
			Util::SetResourceName(buffers[a_slot], "SoftBodyPhysics::XPBD %s", a_name);
			if (FAILED(device->CreateShaderResourceView(buffers[a_slot], nullptr, &views[a_slot])) || !views[a_slot])
				return false;
			Util::SetResourceName(views[a_slot], "SoftBodyPhysics::XPBD %s SRV", a_name);
			return true;
		};
		if (!make(data->points.data(), data->points.size(), sizeof(Coarse::Point), 0, "Coarse Points") ||
			!make(data->tets.data(), data->tets.size(), sizeof(Coarse::Tet), 1, "Coarse Tetrahedra") ||
			!make(data->ranges.data(), data->ranges.size() * 2, 16, 2, "Part Ranges") ||
			!make(data->colours.data(), data->colours.size(), 8, 3, "Colours") ||
			!make(data->embed.data(), data->embed.size(), sizeof(Coarse::Embed), 4, "Fine Embedding"))
			return false;
		coarsePoints = static_cast<std::uint32_t>(data->points.size());
		{
			const std::vector<float> zero(static_cast<std::size_t>(coarsePoints) * kStateStride * 4, 0.0f);
			D3D11_BUFFER_DESC        d{ coarsePoints * kStateStride * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16 };
			D3D11_SUBRESOURCE_DATA   init{ zero.data(), 0, 0 };
			if (FAILED(device->CreateBuffer(&d, &init, &state)) || !state)
				return false;
			Util::SetResourceName(state, "SoftBodyPhysics::XPBD State");
			if (FAILED(device->CreateUnorderedAccessView(state, nullptr, &stateView)) || !stateView)
				return false;
			Util::SetResourceName(stateView, "SoftBodyPhysics::XPBD State UAV");
		}
		{
			const std::vector<float> zero(kMaxParts * 3 * 4, 0.0f);
			D3D11_BUFFER_DESC        d{ kMaxParts * 3 * 16, D3D11_USAGE_DEFAULT, D3D11_BIND_UNORDERED_ACCESS, 0, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16 };
			D3D11_SUBRESOURCE_DATA   init{ zero.data(), 0, 0 };
			if (FAILED(device->CreateBuffer(&d, &init, &out)) || !out)
				return false;
			Util::SetResourceName(out, "SoftBodyPhysics::XPBD Part Cores");
			if (FAILED(device->CreateUnorderedAccessView(out, nullptr, &outView)) || !outView)
				return false;
			Util::SetResourceName(outView, "SoftBodyPhysics::XPBD Part Cores UAV");
			D3D11_BUFFER_DESC rd{ kMaxParts * 3 * 16, D3D11_USAGE_STAGING, 0, D3D11_CPU_ACCESS_READ, 0, 0 };
			for (int k = 0; k < 2; ++k) {
				if (FAILED(device->CreateBuffer(&rd, nullptr, &outRead[k])) || !outRead[k])
					return false;
				Util::SetResourceName(outRead[k], "SoftBodyPhysics::XPBD Part Cores Readback");
			}
		}
		{
			D3D11_BUFFER_DESC d{ kMaxParts * 3 * 16, D3D11_USAGE_DYNAMIC, D3D11_BIND_SHADER_RESOURCE, D3D11_CPU_ACCESS_WRITE, D3D11_RESOURCE_MISC_BUFFER_STRUCTURED, 16 };
			if (FAILED(device->CreateBuffer(&d, nullptr, &parts)) || !parts)
				return false;
			Util::SetResourceName(parts, "SoftBodyPhysics::XPBD Parts");
			if (FAILED(device->CreateShaderResourceView(parts, nullptr, &partsView)) || !partsView)
				return false;
			Util::SetResourceName(partsView, "SoftBodyPhysics::XPBD Parts SRV");
		}
		{
			D3D11_BUFFER_DESC d{ sizeof(FrameConstants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
			if (FAILED(device->CreateBuffer(&d, nullptr, &frame)) || !frame)
				return false;
			Util::SetResourceName(frame, "SoftBodyPhysics::XPBD Frame");
		}
		{
			D3D11_BUFFER_DESC d{ sizeof(CapsuleConstants), D3D11_USAGE_DYNAMIC, D3D11_BIND_CONSTANT_BUFFER, D3D11_CPU_ACCESS_WRITE, 0, 0 };
			if (FAILED(device->CreateBuffer(&d, nullptr, &caps)) || !caps)
				return false;
			Util::SetResourceName(caps, "SoftBodyPhysics::XPBD Capsules");
		}
		groups = static_cast<std::uint32_t>(data->ranges.size());
		tetCount = static_cast<std::uint32_t>(data->tets.size());
		colourCount = static_cast<std::uint32_t>(data->colours.size());
		failed = false;
		reset = true;
		logger::info("softbody xpbd: coarse lattice in {:.0f} ms: {} parts, {} points, {} tetrahedra, {} colours", data->ms, groups, coarsePoints, tetCount, colourCount);
		return true;
	}

	bool Body::Run(ID3D11DeviceContext* a_ctx, float a_frameDt, const std::vector<PartMaterial>& a_parts, float a_scale,
		const float (*a_ca)[4], const float (*a_cb)[4], std::uint32_t a_capsules, std::uint32_t a_chestAt, std::uint32_t a_handFrom, std::uint32_t a_handTo, float a_grip)
	{
		if (!a_ctx || !Ready() || !EnsureShaders())
			return false;

		const float         dt = std::isfinite(a_frameDt) ? std::clamp(a_frameDt, 0.0f, 0.1f) : 0.0f;
		const std::uint32_t substeps = dt > 0.0f ? std::clamp(static_cast<std::uint32_t>(std::ceil(dt * kSubstepRate)), 1u, kMaxSubsteps) : 0u;
		// past kMaxSubsteps the frame is slowed rather than taken in steps too long to hold
		const float h = substeps ? std::min(dt / static_cast<float>(substeps), 1.0f / kSubstepRate * 2.0f) : 0.0f;

		D3D11_MAPPED_SUBRESOURCE m{};
		if (FAILED(a_ctx->Map(parts, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
			return false;
		{
			auto* p = static_cast<float*>(m.pData);
			std::memset(p, 0, kMaxParts * 3 * 16);
			for (std::uint32_t k = 0; k < kMaxParts && k < a_parts.size(); ++k) {
				const auto& mat = a_parts[k];
				const bool  on = mat.on && mat.mu > 0.0f && mat.lambda > 0.0f && mat.rho > 0.0f;
				float*      row = p + k * 12;
				row[0] = mat.mu, row[1] = mat.lambda, row[2] = mat.skinMu, row[3] = mat.damping;
				row[4] = mat.rho, row[5] = on ? 1.0f : 0.0f, row[6] = mat.skinLambda, row[7] = mat.gravity;
				row[8] = mat.jolt, row[9] = mat.travel, row[10] = mat.firmness, row[11] = mat.slideK;
			}
		}
		a_ctx->Unmap(parts, 0);
		if (FAILED(a_ctx->Map(frame, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
			return false;
		const float          scale = std::isfinite(a_scale) && a_scale > 0.05f ? a_scale : 1.0f;
		FrameConstants fc{ h, dt, reset ? 1u : 0u, coarsePoints, { 0.0f, 0.0f, -kGravity, 0.0f }, scale, substeps, finePoints, 0.0f, {}, {}, {}, {} };
		for (std::uint32_t k = 0; k < kMaxParts; ++k)
			for (int r = 0; r < 3; ++r)
				for (int j = 0; j < 4; ++j) {
					const float v = k < a_parts.size() ? a_parts[k].coreFrame[r][j] : (j == r ? 1.0f : 0.0f);
					fc.coreFrame[k * 3 + r][j] = std::isfinite(v) ? v : (j == r ? 1.0f : 0.0f);
				}
		for (std::uint32_t k = 0; k < kMaxParts && k < a_parts.size(); ++k)
			for (int j = 0; j < 4; ++j) fc.core[k][j] = std::isfinite(a_parts[k].core[j]) ? a_parts[k].core[j] : 0.0f;
		for (std::uint32_t k = 0; k < kMaxParts && k < a_parts.size(); ++k) {
			fc.core2[k][0] = std::isfinite(a_parts[k].corePush) ? std::clamp(a_parts[k].corePush, 0.0f, 3.0f) : 1.0f;
			fc.core2[k][2] = a_parts[k].coreBase > 0.5f ? 1.0f : 0.0f;
			fc.core2[k][1] = std::isfinite(a_parts[k].coreCone) ? std::clamp(a_parts[k].coreCone, 0.1f, 3.0f) : 2.62f;
			for (int j = 0; j < 3; ++j) fc.pull[k][j] = std::isfinite(a_parts[k].pull[j]) ? std::clamp(a_parts[k].pull[j], -3.0f * kGravity, 3.0f * kGravity) : 0.0f;
			for (int j = 0; j < 3; ++j) fc.swing[k][j] = std::isfinite(a_parts[k].swing[j]) ? std::clamp(a_parts[k].swing[j], -10.0f, 10.0f) : 0.0f;
		}
		std::memcpy(m.pData, &fc, sizeof(fc));
		a_ctx->Unmap(frame, 0);

		// the colliders, now and last frame, so the substeps sweep them (a fast hand can't skip through the flesh)
		const std::uint32_t n = (a_ca && a_cb) ? std::min(a_capsules, kMaxCapsules) : 0u;
		if (FAILED(a_ctx->Map(caps, 0, D3D11_MAP_WRITE_DISCARD, 0, &m)))
			return false;
		{
			auto* cc = static_cast<CapsuleConstants*>(m.pData);
			cc->count = n;
			cc->grip = std::bit_cast<std::uint32_t>(std::isfinite(a_grip) ? std::clamp(a_grip, 0.0f, 1.0f) : 0.0f);
			cc->chestAt = std::min(a_chestAt, n);
			bool sweep = n > 0 && prevCapCount == n && prevCaps.size() == static_cast<std::size_t>(n) * 8;
			for (std::uint32_t k = 0; k < n; ++k) {
				for (int j = 0; j < 4; ++j) {
					const float va = std::isfinite(a_ca[k][j]) ? a_ca[k][j] : 0.0f, vb = std::isfinite(a_cb[k][j]) ? a_cb[k][j] : 0.0f;
					cc->a[k][j] = va, cc->b[k][j] = vb;
				}
				if (sweep)
					for (int j = 0; j < 3 && sweep; ++j)
						sweep = std::abs(prevCaps[k * 8 + j] - cc->a[k][j]) < kSweepJump && std::abs(prevCaps[k * 8 + 4 + j] - cc->b[k][j]) < kSweepJump;
			}
			for (std::uint32_t k = 0; k < n; ++k)
				for (int j = 0; j < 4; ++j) {
					cc->pa[k][j] = sweep ? prevCaps[k * 8 + j] : cc->a[k][j];
					cc->pb[k][j] = sweep ? prevCaps[k * 8 + 4 + j] : cc->b[k][j];
				}
			cc->hands = std::min(a_handFrom, n) | (std::min(std::max(a_handTo, a_handFrom), n) << 16);
			if (dt > 0.0f) {  // paused: last frame's stay
				prevCaps.resize(static_cast<std::size_t>(n) * 8);
				for (std::uint32_t k = 0; k < n; ++k)
					for (int j = 0; j < 4; ++j) prevCaps[k * 8 + j] = cc->a[k][j], prevCaps[k * 8 + 4 + j] = cc->b[k][j];
				prevCapCount = n;
			}
		}
		a_ctx->Unmap(caps, 0);

		// the slots this pass adds, kept and put back
		ID3D11ShaderResourceView*  oldSrv[6]{};
		ID3D11UnorderedAccessView* oldUav[2]{};
		ID3D11Buffer*              oldCb[2]{};
		a_ctx->CSGetShaderResources(16, 6, oldSrv);
		a_ctx->CSGetUnorderedAccessViews(7, 2, oldUav);
		a_ctx->CSGetConstantBuffers(2, 2, oldCb);

		ID3D11ShaderResourceView* srv[6]{ views[0], partsView, views[1], views[2], views[3], views[4] };
		a_ctx->CSSetShaderResources(16, 6, srv);
		ID3D11UnorderedAccessView* uav[2]{ stateView, outView };
		a_ctx->CSSetUnorderedAccessViews(7, 2, uav, nullptr);
		ID3D11Buffer* cbs[2]{ frame, caps };
		a_ctx->CSSetConstantBuffers(2, 2, cbs);

		if (substeps > 0) {
			a_ctx->CSSetShader(g_shaders.begin, nullptr, 0);
			a_ctx->Dispatch((coarsePoints + 63) / 64, 1, 1);
			a_ctx->CSSetShader(g_shaders.pairs, nullptr, 0);  // which skin point of another part each one may meet this frame
			a_ctx->Dispatch((coarsePoints + 63) / 64, 1, 1);
			a_ctx->CSSetShader(g_shaders.solve, nullptr, 0);  // every substep of every part, one group per part
			a_ctx->Dispatch(groups, 1, 1);
			reset = false;
		}
		a_ctx->CSSetShader(g_shaders.write, nullptr, 0);
		a_ctx->Dispatch((finePoints + 63) / 64, 1, 1);

		a_ctx->CSSetShaderResources(16, 6, oldSrv);
		a_ctx->CSSetUnorderedAccessViews(7, 2, oldUav, nullptr);
		a_ctx->CSSetConstantBuffers(2, 2, oldCb);
		for (auto* v : oldSrv) Drop(v);
		for (auto* v : oldUav) Drop(v);
		for (auto* b : oldCb) Drop(b);

		// the parts' rigid cores: copied out now, the copy of the frame before read if it's there (never waited on)
		if (substeps > 0) {
			a_ctx->CopyResource(outRead[outRing], out);
			outCopied[outRing] = true;
			outRing ^= 1;
			D3D11_MAPPED_SUBRESOURCE rm{};
			if (outCopied[outRing] && a_ctx->Map(outRead[outRing], 0, D3D11_MAP_READ, D3D11_MAP_FLAG_DO_NOT_WAIT, &rm) == S_OK) {
				const auto* q = static_cast<const float*>(rm.pData);
				for (std::uint32_t k = 0; k < kMaxParts; ++k, q += 12) {
					CoreState cs;
					bool      finite = true;
					for (int j = 0; j < 12; ++j) finite = finite && std::isfinite(q[j]);
					cs.angle = q[8], cs.cone = q[9], cs.touched = q[10] > 0.5f;
					cs.valid = finite && q[11] > 0.5f;
					cores[k] = cs;
				}
				a_ctx->Unmap(outRead[outRing], 0);
			}
		}

		++g_building.bodies;
		g_building.coarsePoints += coarsePoints;
		g_building.tets += tetCount;
		g_building.colours += colourCount;
		g_building.substeps = std::max(g_building.substeps, substeps);
		return true;
	}

	void NoteSwing(int a_side, float a_deg, float a_cap, bool a_touched)
	{
		if (a_side < 0 || a_side > 1)
			return;
		if (a_deg >= g_building.swing[a_side])
			g_building.swing[a_side] = a_deg, g_building.swingCap[a_side] = a_cap;
		g_building.touched[a_side] = g_building.touched[a_side] || a_touched;
	}

	void NewFrame()
	{
		g_stats = g_building;
		g_stats.shaderFailed = g_shaders.stage.load(std::memory_order_acquire) == 2 && !g_shaders.ok;
		g_building = {};
	}

	Stats LastStats()
	{
		return g_stats;
	}
}
