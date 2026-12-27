#pragma once
// A soft layer for a skinned body: a sparse cage of nodes on the skin that carries dents, bulges and jiggle.
// The cage is solved on the CPU. The mesh reads it through smooth per-vertex weights, so nothing finer than the
// node spacing can appear on the skin, and vertices that share a position always move together.
#include <DirectXMath.h>
#include <array>
#include <cstdint>
#include <string_view>
#include <utility>
#include <vector>

namespace SkinCage
{
	using Float3 = DirectX::XMFLOAT3;
	using Float4 = DirectX::XMFLOAT4A;

	/// Row-major 3x4 matrix taking bind-pose shape space to world space for one bone.
	using BoneMatrix = DirectX::XMFLOAT3X4A;

	struct Mesh
	{
		uint32_t vertexCount = 0;
		uint32_t triangleCount = 0;
		const Float3* positions = nullptr;
		const uint32_t* indices = nullptr;
		const uint32_t* bones = nullptr;  // 4 per vertex
		const float* weights = nullptr;   // 4 per vertex
		std::vector<std::string_view> boneNames;
	};

	struct Capsule
	{
		Float3 a, b;
		float radius = 0;
	};

	struct Settings
	{
		int sweeps = 8;
		float overRelaxation = 1.5f;
		float volume = 0.8f;        // share of the pressed-in volume that comes back as a bulge
		float releaseTime = 0.10f;  // seconds for a dent to ease out
		float maxSpeed = 120.0f;    // units per second the skin may move
		float shape = 1.0f;         // how much the sway reshapes a region: stretch, squash and an outer layer that lags
	};

	/// Parts of the body that jiggle. Those up to kThighRight sway on top of their bones, which carry too little of the skin
	/// to do it. Breasts are carried by theirs, so here they are only reshaped.
	enum Region : uint32_t
	{
		kButtLeft,
		kButtRight,
		kBelly,
		kThighLeft,
		kThighRight,
		kBreastLeft,
		kBreastRight,
		kRegions
	};

	/// A region of the mesh as it was built, morphs included. For thighs only the width is worked out, as the radius.
	struct Size
	{
		float volume = 0;      // between the skin and the plane through the region's edge
		float projection = 0;  // how far it stands out from that plane
		float hang = 0;        // how far its middle is below the middle of its edge
		float width = 0;       // radius of the region on that plane; 0 when the body has no such region
		Float3 base{ 0, 0, 0 }, middle{ 0, 0, 0 }, outward{ 0, 0, 1 };
	};

	static constexpr uint32_t kInfluences = 8;

	/// What the vertex shader reads per mesh vertex. Weights already include the fade to rigid skin.
	struct Binding
	{
		uint16_t node[kInfluences];
		uint16_t weight[kInfluences];  // unorm16
	};

	class Cage
	{
	public:
		/// Builds the cage from the bind pose. Safe to call on a worker thread.
		bool Build(const Mesh& mesh);
		/// Advances one frame. sway holds how far each region is off its pose, lag how far its outermost skin is off that again,
		/// both in world axes. Returns the number of nodes solved.
		uint32_t Step(float dt, const BoneMatrix* palette, const std::vector<Capsule>& colliders, const Settings& settings, const Float3* sway = nullptr, const Float3* lag = nullptr);

		/// Where the middle of a region is this frame, before any sway. False when this body has no such region.
		const Size& RegionSize(uint32_t region) const { return sizes[region]; }
		bool Anchor(uint32_t region, const BoneMatrix* palette, Float3& point) const;

		uint32_t NodeCount() const { return static_cast<uint32_t>(rest.size()); }
		const std::vector<Binding>& Bindings() const { return bindings; }
		const std::vector<Float4>& Offsets() const { return offset; }  // world axes
		const std::vector<Float4>& Rotations() const { return turn; }  // rotation vectors, world axes
		/// Whether any node is off its skinned place.
		bool Moved() const { return moved; }
		const std::vector<Float4>& RestPositions() const { return rest; }
		const std::vector<float>& Depths() const { return depth; }
		const std::vector<float>& VertexDepth() const { return vertexDepth; }
		uint32_t ContactCount() const { return contactCount; }

	private:
		void Measure(const std::vector<Float3>& positions, const Mesh& mesh, const std::vector<uint32_t>& welded, const std::vector<std::array<float, kRegions>>& share);

		static constexpr uint32_t kCluster = 16;

		struct Contact
		{
			Float4 normal, push;
			float need = 0;
		};
		struct Cluster
		{
			uint32_t centre = 0;  // node whose bones carry the bounding sphere
			float radius = 0;
			float depth = 0;  // deepest any of its nodes can go
			bool restless = false;
			bool mixed = false;  // holds skin of two limbs, so its size changes with the pose
			bool sways = false;  // part of a swaying region, which stretches
		};

		// Per node, fixed after Build. Nodes are in spatial order limb by limb, kCluster to a cluster.
		std::vector<Float4> rest, restNormal;
		std::vector<float> depth, reach, area, extent, screen, bulgeScreen;  // extent: how far a node's samples lie from it
		std::vector<uint32_t> nodeBones;
		std::vector<uint32_t> carrier;  // the bone that holds a node most
		std::vector<float> nodeWeights;
		std::vector<uint32_t> linkStart, linkNode;
		std::vector<float> linkWeight;  // sums to 1 per node
		std::vector<Cluster> clusters;

		// Mesh vertices tested against colliders on behalf of the node nearest to them
		std::vector<uint32_t> sampleStart;
		std::vector<Float4> samplePosition;
		std::vector<Binding> sampleBinding;

		std::vector<Binding> bindings;
		std::vector<float> vertexDepth;

		// Per node, per frame
		std::vector<Float4> position, normal, dent, shown, rotation, target, dentLocal, shownLocal;
		std::vector<BoneMatrix> skin;
		std::vector<float> bulge, source;
		/// How much of the lag, and of the field that keeps the volume, a swaying node takes this frame.
		struct Give
		{
			float lag = 1, field = 0;
		};
		std::vector<Give> give;
		std::vector<int32_t> contactOf;
		std::vector<Contact> contacts;
		std::vector<uint32_t> active;
		std::vector<uint32_t> bentAt, posedAt;  // the step a node's bones, and its position, were last worked out for
		uint32_t stepIndex = 0;
		std::vector<Float4> offset, turn;  // what the mesh is drawn with: dents and sway together
		bool moved = false;

		/// How much of a region's sway a node takes, which way that share grows over the skin, and how the region's shape
		/// answers. All in bind-pose axes.
		struct Sway
		{
			uint32_t node, region;
			float share;
			float swell;            // growth . arm
			Float4 slope;           // of the share, along the skin
			Float4 growth;          // of the share, along the skin and out of the body
			Float4 arm;             // from the middle of the region
			Float4 swellSlope;      // of swell, along the skin
			Float4 growthSlope[3];  // of each component of growth, along the skin
		};
		std::vector<Sway> sways;
		int32_t anchor[kRegions] = {};
		Size sizes[kRegions];
		std::vector<uint64_t> inReach;  // per cluster, the colliders that can touch it
		std::vector<std::pair<float, uint32_t>> nearest;
		uint32_t contactCount = 0;
	};
}
