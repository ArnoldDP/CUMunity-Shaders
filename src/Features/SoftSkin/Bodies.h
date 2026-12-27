#pragma once

#include "Feel.h"

#include "Buffer.h"

/// Finds the bodies near the camera, gives each a skin cage, steps it once a frame and hands the result to the draws.
namespace SkinCage
{
	/// What a user can change, already clamped.
	struct Options
	{
		bool enabled = false;
		bool contact = true;
		bool ownHands = true;
		bool breasts = true;
		int maxBodies = 4;
		float range = 1500.0f;
		float volume = 0.8f;
		float releaseTime = 0.1f;
		float breastTravel = 1.0f;     ///< Scales how far the breast bones may leave the pose
		float breastStiffness = 1.0f;  ///< Scales how fast they swing back
		float breastDamping = 1.0f;
		float sway = 1.0f;      ///< Scales how far butt, belly and thighs sway
		float shape = 1.0f;     ///< Scales how much a swing reshapes the skin it carries
		float fit = 1.0f;       ///< 0 moves every body alike, 1 as its own size and shape call for
		float strength = 1.0f;  ///< Scales how far everything swings
	};

	struct Stats
	{
		uint32_t bodies = 0, building = 0, dressed = 0, nodes = 0, solved = 0, contacts = 0, colliders = 0, draws = 0;
		float milliseconds = 0.0f;
		Size breast;  ///< Left breast of the first body
		Feel breastFeel;
	};

	class Bodies
	{
	public:
		/// Main thread, once a frame, after animation and other physics have written the skeletons and before anything is drawn.
		void Update(const Options& a_options, float a_deltaTime);
		/// Binds the cage of the shape about to be drawn, if it has one.
		/// a_solid: the pass writes or tests the body's own depth, so all such passes must agree on its shape.
		void BeginDraw(const RE::BSGeometry* a_geometry, bool a_solid);
		void EndDraw();
		/// Drops every body, giving its bones back to the physics mod that had them.
		void Release();
		Stats GetStats();

	private:
		/// A cage being made on a worker thread from a copy of the mesh.
		struct Build
		{
			std::vector<Float3> positions;
			std::vector<uint32_t> indices, bones;
			std::vector<float> weights;
			std::vector<std::string> boneNames;
			uint64_t hash = 0;
			Cage cage;
			std::atomic<int> state{ 0 };  // 0 working, 1 ready, 2 this mesh has no soft skin
		};

		/// A mass on a spring that follows a moving point.
		struct Spring
		{
			RE::NiPoint3 position, velocity, target;
			bool fresh = true, starting = false;
			RE::NiPoint3 Step(const RE::NiPoint3& a_target, float a_deltaTime, float a_hertz, float a_damping, float a_travel);
		};

		/// How far a breast is off its pose this frame.
		struct BreastSwing
		{
			RE::NiPoint3 position, offset;
			float scale = 1.0f;
			bool swings = false;
		};

		struct Takeover;

		struct Body
		{
			RE::ActorHandle actor;
			RE::NiPointer<RE::NiAVObject> root;
			RE::NiPointer<RE::BSGeometry> geometry;
			RE::NiPointer<RE::NiSkinInstance> skin;

			// The mesh the cage was made for. Body morphs replace it.
			uint64_t fingerprint = 0;
			const void* vertexData = nullptr;
			uint32_t stillFrames = 0;
			uint32_t vertexCount = 0;
			std::shared_ptr<Build> build;
			bool rejected = false;

			std::unique_ptr<Cage> cage;
			std::vector<BoneMatrix> palette;
			std::vector<Capsule> colliders;
			RE::NiPoint3 centre;  ///< A sphere around the body's bones that holds its skin
			float reach = 0.0f;
			std::array<Spring, kRegions> sway, outer;  ///< Each region, and the outermost skin that hangs from it
			std::array<Spring, 6> breast;
			std::array<BreastSwing, 2> breastSwing;
			std::array<RE::NiPointer<RE::NiAVObject>, 6> breastBone;
			std::array<RE::NiTransform, 6> breastRest;
			std::array<RE::NiTransform, 2> breastBind;  ///< From the mesh as it was built to the first breast bone of each side
			std::shared_ptr<Takeover> takeover;
			float sinceTakeover = FLT_MAX;
			uint32_t solved = 0;

			// Node offsets and turns, as uploaded
			std::vector<Float4> nodes;
			bool moved = false;
			uint32_t serial = 0;
			std::unique_ptr<::Buffer> bindingBuffer;
			std::array<std::unique_ptr<::Buffer>, 2> nodeBuffer;
			std::array<bool, 2> nodeBufferMoved{}, nodeBufferClear{};
			uint32_t current = 0, drawnSerial = 0, drawnFrame = 0;
			uint32_t seenFrame = 0;    ///< Last frame it was drawn in, or taken up
			uint32_t missedFrame = 0;  ///< Last frame in which a pass had no shader of ours to move it with
			bool previousValid = false;
		};

		/// The limbs of an actor that can press on a body.
		struct Limbs
		{
			RE::NiPointer<RE::NiAVObject> root;
			std::vector<RE::NiPointer<RE::NiAVObject>> bones;
			uint32_t seen = 0;
		};

		void FindBodies(const Options& a_options);
		bool Refresh(Body& a_body);
		void Adopt(Body& a_body);
		bool ReadPalette(Body& a_body, const RE::NiPoint3& a_origin);
		void Rest(Body& a_body);
		void StepBreasts(Body& a_body, const Options& a_options, float a_deltaTime);
		void GatherColliders(Body& a_body, const Options& a_options, const RE::NiPoint3& a_origin);
		void TakeBreasts(Body& a_body);
		void GiveBack(Body& a_body);
		void Present(Body& a_body, uint32_t a_frame);

		std::mutex lock;
		std::atomic<bool> any{ false };
		std::vector<std::unique_ptr<Body>> bodies;
		std::unordered_map<RE::FormID, Limbs> limbs;
		std::vector<std::pair<uint64_t, std::shared_ptr<Build>>> recent;  ///< Finished cages, so a body seen again needs no work
		uint32_t frame = 0;
		uint32_t dressed = 0;  ///< Actors in range at the last search that wear something over the skin
		Stats stats;
		std::atomic<uint32_t> draws{ 0 };
		bool bound = false;
	};
}
