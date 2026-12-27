#include "Bodies.h"

#include "Globals.h"
#include "State.h"

#include <DirectXPackedVector.h>

namespace SkinCage
{
	namespace
	{
		constexpr UINT kBindingSlot = 93;   // Common/SoftBody.hlsli
		constexpr UINT kPreviousSlot = 96;  // Common/SoftBody.hlsli
		constexpr uint32_t kSearchFrames = 30;
		constexpr uint32_t kSettleFrames = 15;     // body morphs arrive over several frames
		constexpr float kBodyHeight = 40.0f;       // only shapes this tall are bodies; hands, feet and small parts are not
		constexpr float kTeleport = 60.0f;         // a target that jumps this far was moved, not swung
		constexpr float kTakeoverSeconds = 30.0f;  // body mods switch their physics back on by script; ours is written last, so there is no hurry
		constexpr uint32_t kForgetFrames = 120;
		constexpr uint32_t kUnseenFrames = 3;   // a body no pass drew for this long is left at rest
		constexpr uint32_t kCompareFrames = 8;  // how often a settled mesh is compared with the one its cage was made for
		constexpr float kFlesh = 20.0f;         // skin reaches at most this far from the nearest bone that moves it
		constexpr size_t kRecentCages = 8;
		constexpr uint64_t kHashSeed = 14695981039346656037ull;

		constexpr std::array kBreastBones = { "L Breast01", "L Breast02", "L Breast03", "R Breast01", "R Breast02", "R Breast03" };

		/// Parts of the names of bones under skin that sways. Worn pieces made without physics are weighted to the pelvis alone.
		constexpr std::array<std::string_view, 5> kSwayBones = { "Pelvis", "Butt", "Belly", "FrontThigh", "RearThigh" };

		/// The second and third breast bone against the first: how much faster they swing, how much better damped they are, and
		/// their share of its travel. They let the tip trail.
		constexpr Swing kTipSwing[] = { { 1.45f, 2.2f, 0.16f }, { 1.95f, 3.0f, 0.12f } };

		/// The outermost skin hangs from the region it covers by a spring of its own: this much faster, no less damped than this,
		/// and with this share of the travel. It trails when a swing starts and carries on when one stops or turns.
		constexpr Swing kOuterSwing = { 2.2f, 0.35f, 0.35f };

		/// A capsule between two bones, or a stub past the end of one.
		struct Segment
		{
			std::string start, end;
			float radius;
			float extrude;  // above 0: from start, this far on along the way from end to start
			bool own;       // also presses the actor's own skin
		};

		const std::vector<Segment>& Segments()
		{
			static const std::vector<Segment> segments = [] {
				std::vector<Segment> list;
				for (const char* s : { "L", "R" }) {
					const auto finger = [&](int a_finger, int a_joint) { return std::format("NPC {0} Finger{1}{2} [{0}F{1}{2}]", s, a_finger, a_joint); };
					const std::string hand = std::format("NPC {0} Hand [{0}Hnd]", s), forearm = std::format("NPC {0} Forearm [{0}Lar]", s);
					for (int f = 0; f < 5; ++f) {
						const float radius = f == 0 ? 0.65f : 0.55f;
						list.push_back({ finger(f, 0), finger(f, 1), radius, 0.0f, true });
						list.push_back({ finger(f, 1), finger(f, 2), radius, 0.0f, true });
						list.push_back({ finger(f, 2), finger(f, 1), radius, 1.2f, true });
					}
					for (int f : { 1, 2, 4 })
						list.push_back({ hand, finger(f, 0), 1.0f, 0.0f, true });
					list.push_back({ forearm, hand, 1.9f, 0.0f, false });
					list.push_back({ std::format("NPC {0} UpperArm [{0}Uar]", s), forearm, 2.5f, 0.0f, false });
					list.push_back({ std::format("NPC {0} Thigh [{0}Thg]", s), std::format("NPC {0} Calf [{0}Clf]", s), 4.5f, 0.0f, false });
					list.push_back({ std::format("NPC {0} Calf [{0}Clf]", s), std::format("NPC {0} Foot [{0}ft ]", s), 2.8f, 0.0f, false });
				}
				list.push_back({ "NPC Head [Head]", "NPC Neck [Neck]", 5.0f, 4.0f, false });
				list.push_back({ "NPC Spine [Spn0]", "NPC Spine2 [Spn2]", 5.0f, 0.0f, false });
				return list;
			}();
			return segments;
		}

		uint64_t Hash(const void* a_data, size_t a_size, uint64_t a_hash = kHashSeed)
		{
			const auto* bytes = static_cast<const uint8_t*>(a_data);
			for (; a_size >= 8; a_size -= 8, bytes += 8) {
				uint64_t word;
				std::memcpy(&word, bytes, 8);
				a_hash = (a_hash ^ word) * 1099511628211ull;
				a_hash ^= a_hash >> 29;
			}
			for (; a_size; --a_size, ++bytes)
				a_hash = (a_hash ^ *bytes) * 1099511628211ull;
			return a_hash;
		}

		/// The vertices a skinned shape is drawn from.
		struct VertexView
		{
			RE::NiPointer<RE::NiSkinPartition> partition;
			const uint8_t* data = nullptr;
			uint32_t count = 0, stride = 0, skinning = 0;

			explicit VertexView(const RE::NiSkinInstance& a_skin) :
				partition(a_skin.skinPartition)
			{
				if (!partition || !partition->numPartitions || !partition->partitions[0].buffData)
					return;
				const auto* shape = partition->partitions[0].buffData;
				uint64_t desc;
				static_assert(sizeof(shape->vertexDesc) == sizeof(desc));
				std::memcpy(&desc, &shape->vertexDesc, sizeof(desc));
				stride = static_cast<uint32_t>(desc & 0xF) * 4;
				skinning = shape->vertexDesc.GetAttributeOffset(RE::BSGraphics::Vertex::VA_SKINNING);
				// A shape whose positions live in another stream (faces) has skinning where positions would be
				if (!shape->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_VERTEX) || !shape->vertexDesc.HasFlag(RE::BSGraphics::Vertex::VF_SKINNED) || skinning < 12 || skinning + 12 > stride)
					return;
				count = partition->vertexCount;
				data = shape->rawVertexData;
			}
			explicit operator bool() const { return data && count; }
			Float3 Position(uint32_t a_vertex) const
			{
				Float3 position;
				std::memcpy(&position, data + size_t(a_vertex) * stride, sizeof(position));
				return position;
			}
			/// Changes when the mesh is replaced or morphed, without reading all of it.
			uint64_t Fingerprint() const
			{
				uint64_t hash = Hash(&data, sizeof(data));
				const uint32_t step = std::max(count / 64u, 1u);
				for (uint32_t v = 0; v < count; v += step) {
					const Float3 position = Position(v);
					hash = Hash(&position, sizeof(position), hash);
				}
				return hash;
			}
		};

		/// Children are never given a body, and never press on one. Stands apart from every other test, so that no change to
		/// those can let a child through, and an actor whose race is unknown counts as one.
		bool IsChild(const RE::Actor& a_actor)
		{
			const auto* race = a_actor.GetRace();
			if (!race || a_actor.IsChild() || race->IsChildRace())
				return true;
			// Races added by mods do not always set the flag
			const char* id = race->GetFormEditorID();
			std::string name = id ? id : "";
			std::ranges::transform(name, name.begin(), [](unsigned char a_letter) { return static_cast<char>(std::tolower(a_letter)); });
			return name.find("child") != std::string::npos;
		}

		bool IsBodyShape(RE::BSGeometry& a_geometry)
		{
			const auto& data = a_geometry.GetGeometryRuntimeData();
			if (!data.skinInstance || !data.skinInstance->skinData || a_geometry.GetFlags().any(RE::NiAVObject::Flag::kHidden))
				return false;
			// Overlays share the body's vertices and are found through them
			if (std::string_view(a_geometry.name.c_str() ? a_geometry.name.c_str() : "").starts_with('['))
				return false;
			auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(data.shaderProperty.get());
			if (!property || !property->material || property->material->GetFeature() != RE::BSShaderMaterial::Feature::kFaceGenRGBTint)
				return false;
			const VertexView vertices(*data.skinInstance);
			if (!vertices || vertices.count < 1000)
				return false;
			float low = FLT_MAX, high = -FLT_MAX;
			for (uint32_t v = 0; v < vertices.count; v += 7) {
				const float z = vertices.Position(v).z;
				low = std::min(low, z);
				high = std::max(high, z);
			}
			return high - low >= kBodyHeight;
		}

		/// Whether anything worn lies on the skin that moves. Cloth has vertices of its own, so it would not follow the skin's
		/// offsets. Underwear and stockings leave the body slot free, so the bones a piece is weighted to tell.
		bool IsDressed(RE::Actor& a_actor, bool a_known)
		{
			const auto& biped = a_actor.GetBiped(false);
			const RE::TESForm* skin = a_actor.GetSkin();
			if (biped) {
				// Many outfits carry a body of their own under the cloth, so anything in the body slot counts
				const auto* body = biped->objects[RE::BIPED_OBJECTS::kBody].item;
				if (body && body != skin && body->Is(RE::FormType::Armor))
					return true;
			}
			// The inventory is slow to go through. A body already found bare needs only what it is seen to wear.
			if ((!a_known || !biped) && a_actor.GetWornArmor(RE::BGSBipedObjectForm::BipedObjectSlot::kBody, true))
				return true;
			if (!biped)
				return false;
			for (uint32_t slot = 0; slot < RE::BIPED_OBJECTS::kEditorTotal; ++slot) {
				// Tails, cloaks and backpacks hang off the body
				if (slot == RE::BIPED_OBJECTS::kTail || slot == RE::BIPED_OBJECTS::kModChestPrimary || slot == RE::BIPED_OBJECTS::kModBack)
					continue;
				const auto& worn = biped->objects[slot];
				if (!worn.partClone || !worn.item || worn.item == skin || !worn.item->Is(RE::FormType::Armor))
					continue;
				bool covers = false;
				RE::BSVisit::TraverseScenegraphGeometries(worn.partClone.get(), [&](RE::BSGeometry* a_geometry) {
					if (!a_geometry || a_geometry->GetFlags().any(RE::NiAVObject::Flag::kHidden))
						return RE::BSVisit::BSVisitControl::kContinue;
					const auto& data = a_geometry->GetGeometryRuntimeData();
					const auto* skinned = data.skinInstance.get();
					auto* property = netimmerse_cast<RE::BSLightingShaderProperty*>(data.shaderProperty.get());
					// Parts with a skin tint add to the body and are not cloth
					if (!skinned || !skinned->skinData || !skinned->bones || !property || !property->material || property->material->GetFeature() == RE::BSShaderMaterial::Feature::kFaceGenRGBTint)
						return RE::BSVisit::BSVisitControl::kContinue;
					for (uint32_t b = 0; b < skinned->skinData->GetBoneCount() && !covers; ++b)
						if (const auto* bone = skinned->bones[b]; bone && bone->name.c_str()) {
							const std::string_view name = bone->name.c_str();
							covers = std::ranges::any_of(kSwayBones, [&](std::string_view a_part) { return name.find(a_part) != std::string_view::npos; });
						}
					return covers ? RE::BSVisit::BSVisitControl::kStop : RE::BSVisit::BSVisitControl::kContinue;
				});
				if (covers)
					return true;
			}
			return false;
		}

		RE::NiPoint3 Limit(const RE::NiPoint3& a_offset, float a_travel)
		{
			// Follows the offset closely, then levels off at the travel
			if (a_travel <= 1e-4f)
				return {};
			const float ratio = a_offset.Length() / a_travel;
			return a_offset * (1.0f / std::cbrt(1.0f + ratio * ratio * ratio));
		}

		/// A rest pose at the scale the bone has now, which body mods change at any time.
		RE::NiTransform WithScale(RE::NiTransform a_rest, float a_scale)
		{
			a_rest.scale = a_scale;
			return a_rest;
		}

		/// Moves what hangs from a bone along with it. Chained breast bones follow in their own turn.
		void CarryChildren(RE::NiAVObject& a_bone)
		{
			auto* node = a_bone.AsNode();
			if (!node)
				return;
			for (auto& child : node->GetChildren()) {
				if (!child || std::ranges::any_of(kBreastBones, [&](const char* a_name) { return child->name == a_name; }))
					continue;
				child->world = a_bone.world * child->local;
				CarryChildren(*child);
			}
		}

		/// Looks at the bits, since the plugin is compiled with /fp:fast, which lets the compiler assume there is no NaN.
		template <class T>
		bool IsFinite(const T& a_value)
		{
			std::array<uint32_t, sizeof(T) / sizeof(uint32_t)> bits;
			std::memcpy(bits.data(), &a_value, sizeof(bits));
			return std::ranges::none_of(bits, [](uint32_t a_bits) { return (a_bits & 0x7F800000u) == 0x7F800000u; });
		}

		Float3 ToFloat3(const RE::NiPoint3& a_point) { return { a_point.x, a_point.y, a_point.z }; }

		std::unique_ptr<::Buffer> MakeNodeBuffer(uint32_t a_elements)
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = a_elements * sizeof(Float4);
			desc.Usage = D3D11_USAGE_DYNAMIC;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
			// Whichever buffer is drawn from first, the other is read as last frame's offsets, so both start with none
			const std::vector<Float4> still(a_elements, Float4{ 0, 0, 0, 0 });
			D3D11_SUBRESOURCE_DATA data{ still.data(), 0, 0 };
			auto buffer = std::make_unique<::Buffer>(desc, &data, "SoftBody::Nodes");
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_R32G32B32A32_FLOAT;
			view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			view.Buffer.NumElements = a_elements;
			buffer->CreateSRV(view);
			return buffer;
		}

		std::unique_ptr<::Buffer> MakeBindingBuffer(const std::vector<Binding>& a_bindings)
		{
			D3D11_BUFFER_DESC desc{};
			desc.ByteWidth = static_cast<UINT>(a_bindings.size() * sizeof(Binding));
			desc.Usage = D3D11_USAGE_IMMUTABLE;
			desc.BindFlags = D3D11_BIND_SHADER_RESOURCE;
			desc.MiscFlags = D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
			D3D11_SUBRESOURCE_DATA data{ a_bindings.data(), 0, 0 };
			auto buffer = std::make_unique<::Buffer>(desc, &data, "SoftBody::Bindings");
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_R32_TYPELESS;
			view.ViewDimension = D3D11_SRV_DIMENSION_BUFFEREX;
			view.BufferEx.NumElements = desc.ByteWidth / 4;
			view.BufferEx.Flags = D3D11_BUFFEREX_SRV_FLAG_RAW;
			buffer->CreateSRV(view);
			return buffer;
		}
	}

	/// FSMP's hold on an actor's breast bones, from when it is asked to let go until it has them back. CBPC needs none: it writes
	/// the bones earlier in the same update, so ours are the ones drawn.
	struct Bodies::Takeover
	{
		RE::ActorHandle actor;
		std::array<std::atomic<bool>, kBreastBones.size()> simulated{};  ///< Bones FSMP was moving before it was stopped
		std::atomic<bool> released{ false };

		/// Has FSMP move the bones it was moving again. Main thread.
		void Restore() const
		{
			const auto owner = actor.get();
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			std::vector<RE::BSFixedString> bones;
			for (size_t i = 0; i < kBreastBones.size(); ++i)
				if (simulated[i])
					bones.emplace_back(kBreastBones[i]);
			if (!owner || !vm || bones.empty())
				return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> none;
			vm->DispatchStaticCall("DynamicHDT", "TogglePhysics", RE::MakeFunctionArguments(static_cast<RE::Actor*>(owner.get()), std::move(bones), true), none);
		}

		class Callback : public RE::BSScript::IStackCallbackFunctor
		{
		public:
			explicit Callback(std::shared_ptr<Takeover> a_owner) :
				owner(std::move(a_owner)) {}
			void operator()(RE::BSScript::Variable a_result) override
			{
				if (!a_result.IsArray())
					return;
				const auto states = a_result.GetArray();
				for (uint32_t i = 0; states && i < std::min<uint32_t>(states->size(), static_cast<uint32_t>(owner->simulated.size())); ++i)
					if ((*states)[i].IsBool() && (*states)[i].GetBool())
						owner->simulated[i] = true;
				// The body may be gone by the time the script answers. Release sets its flag before it reads these states,
				// so one of the two always sees the other.
				if (owner->released)
					if (auto* tasks = SKSE::GetTaskInterface())
						tasks->AddTask([takeover = owner] { takeover->Restore(); });
			}
			void SetObject(const RE::BSTSmartPointer<RE::BSScript::Object>&) override {}

		private:
			std::shared_ptr<Takeover> owner;
		};
	};

	RE::NiPoint3 Bodies::Spring::Step(const RE::NiPoint3& a_target, float a_deltaTime, float a_hertz, float a_damping, float a_travel)
	{
		// Starts over once the bone it hangs from has a place again
		if (!IsFinite(a_target)) {
			fresh = true;
			return {};
		}
		if (fresh || a_target.GetDistance(target) > kTeleport) {
			position = target = a_target;
			velocity = {};
			fresh = false;
			starting = true;
			return {};
		}
		const RE::NiPoint3 targetVelocity = (a_target - target) * (1.0f / a_deltaTime);
		// The mass sets out at the speed of the body, or a runner would leave it behind
		if (starting)
			velocity = targetVelocity;
		starting = false;
		const float rate = 2.0f * std::numbers::pi_v<float> * a_hertz;
		// Several small steps, so it swings the same at any frame rate
		const int steps = std::clamp(static_cast<int>(std::ceil(a_deltaTime * 120.0f)), 1, 12);
		const float step = a_deltaTime / static_cast<float>(steps);
		for (int i = 0; i < steps; ++i) {
			// The pull is taken from where both are at the start of the step, so at a steady speed the mass sits on its target
			const RE::NiPoint3 at = target + (a_target - target) * (static_cast<float>(i) / static_cast<float>(steps));
			// Damping is taken from the speed after the step, so heavy damping settles instead of overshooting
			const RE::NiPoint3 relative = (velocity - targetVelocity + (at - position) * (rate * rate * step)) * (1.0f / (1.0f + 2.0f * a_damping * rate * step));
			velocity = targetVelocity + relative;
			position += velocity * step;
		}
		target = a_target;
		// The mass itself stays within twice its shown travel, so it is never far behind when the body stops
		RE::NiPoint3 offset = position - target;
		if (const float length = offset.Length(); length > 2.0f * a_travel && length > 1e-5f) {
			const RE::NiPoint3 out = offset * (1.0f / length);
			offset = out * (2.0f * a_travel);
			position = target + offset;
			if (const float speed = (velocity - targetVelocity).Dot(out); speed > 0.0f)
				velocity -= out * speed;
		}
		if (!std::isfinite(offset.x + offset.y + offset.z)) {
			fresh = true;
			return {};
		}
		return Limit(offset, a_travel);
	}

	void Bodies::FindBodies(const Options& a_options)
	{
		// Nothing of this frame is drawn yet, and Util::GetEyePosition() is the last camera the previous frame used, not always the world's
		const auto* worldCamera = RE::Main::WorldRootCamera();
		if (!worldCamera)
			return;
		const RE::NiPoint3 eye = worldCamera->world.translate;
		const auto held = [&](const RE::Actor* a_actor) {
			return std::ranges::any_of(bodies, [&](const auto& a_body) { return a_body->actor.get().get() == a_actor; });
		};

		dressed = 0;
		std::vector<std::pair<float, RE::ActorPtr>> candidates;
		const auto consider = [&](RE::ActorPtr a_actor, bool a_player) {
			if (!a_actor || IsChild(*a_actor) || !a_actor->Is3DLoaded() || a_actor->IsDisabled())
				return;
			// A held body is kept a quarter further out than it was taken up, and gives way only to one clearly nearer,
			// so bodies at the edge do not take turns
			const bool keep = held(a_actor.get());
			const float distance = eye.GetDistance(a_actor->GetPosition()) * (keep ? 0.8f : 1.0f);
			if (!a_player && distance > a_options.range)
				return;
			if (IsDressed(*a_actor, keep)) {
				++dressed;
				return;
			}
			candidates.emplace_back(a_player ? -1.0f : distance, std::move(a_actor));
		};
		const auto* camera = RE::PlayerCamera::GetSingleton();
		if (auto* player = globals::game::player; player && !(camera && camera->IsInFirstPerson()))
			consider(RE::ActorPtr(player), true);
		if (auto* lists = RE::ProcessLists::GetSingleton())
			for (auto& handle : lists->highActorHandles)
				consider(handle.get(), false);
		std::ranges::sort(candidates, {}, [](const auto& a_entry) { return a_entry.first; });

		struct Found
		{
			RE::ActorPtr actor;
			RE::NiAVObject* root;
			RE::BSGeometry* geometry;
		};
		std::vector<Found> found;
		for (auto& [distance, actor] : candidates) {
			if (found.size() >= static_cast<size_t>(a_options.maxBodies))
				break;
			auto* root = actor->Get3D(false);
			if (!root)
				continue;
			// A body already held keeps its shape while that is still part of the actor
			RE::BSGeometry* shape = nullptr;
			for (const auto& body : bodies)
				if (body->root.get() == root && body->geometry->parent)
					shape = body->geometry.get();
			if (!shape) {
				uint32_t most = 0;
				RE::BSVisit::TraverseScenegraphGeometries(root, [&](RE::BSGeometry* a_geometry) {
					if (a_geometry && IsBodyShape(*a_geometry))
						if (const uint32_t count = a_geometry->GetGeometryRuntimeData().skinInstance->skinPartition->vertexCount; count > most) {
							most = count;
							shape = a_geometry;
						}
					return RE::BSVisit::BSVisitControl::kContinue;
				});
			}
			if (shape)
				found.push_back({ actor, root, shape });
		}

		std::erase_if(bodies, [&](const auto& a_body) {
			if (std::ranges::any_of(found, [&](const Found& a_found) { return a_found.geometry == a_body->geometry.get(); }))
				return false;
			GiveBack(*a_body);
			return true;
		});
		for (const auto& entry : found) {
			if (std::ranges::any_of(bodies, [&](const auto& a_body) { return a_body->geometry.get() == entry.geometry; }))
				continue;
			auto body = std::make_unique<Body>();
			body->actor = entry.actor->GetHandle();
			body->root = RE::NiPointer<RE::NiAVObject>(entry.root);
			body->geometry = RE::NiPointer<RE::BSGeometry>(entry.geometry);
			body->seenFrame = globals::state->frameCount;
			bodies.push_back(std::move(body));
		}
	}

	bool Bodies::Refresh(Body& a_body)
	{
		const auto actor = a_body.actor.get();
		if (!actor || actor->Get3D(false) != a_body.root.get() || !a_body.geometry->parent)
			return false;
		auto& skin = a_body.geometry->GetGeometryRuntimeData().skinInstance;
		if (!skin || !skin->skinData || !skin->bones || !skin->boneWorldTransforms)
			return false;
		a_body.skin = skin;

		const VertexView vertices(*skin);
		if (!vertices)
			return false;
		if (a_body.cage && vertices.count != a_body.vertexCount) {
			// Bindings are per vertex: another mesh needs its own before it can be drawn with a cage
			a_body.cage.reset();
			a_body.bindingBuffer.reset();
			a_body.moved = false;
		}
		const bool settled = a_body.stillFrames > kSettleFrames && vertices.data == a_body.vertexData;
		if (settled && frame % kCompareFrames)
			return true;
		a_body.vertexData = vertices.data;
		const uint64_t fingerprint = vertices.Fingerprint();
		if (fingerprint != a_body.fingerprint) {
			a_body.fingerprint = fingerprint;
			a_body.stillFrames = 0;
			a_body.build.reset();
			a_body.rejected = false;
			return true;
		}
		if (a_body.stillFrames > kSettleFrames)
			return true;
		if (++a_body.stillFrames <= kSettleFrames)
			return true;

		// The mesh has held still: copy it and make its cage on a worker thread
		auto build = std::make_shared<Build>();
		const uint32_t boneCount = skin->skinData->GetBoneCount();
		build->boneNames.resize(boneCount);
		for (uint32_t b = 0; b < boneCount; ++b)
			if (const auto* bone = skin->bones[b]; bone && bone->name.c_str())
				build->boneNames[b] = bone->name.c_str();
		build->positions.resize(vertices.count);
		build->bones.resize(size_t(vertices.count) * 4);
		build->weights.resize(size_t(vertices.count) * 4);
		for (uint32_t v = 0; v < vertices.count; ++v) {
			build->positions[v] = vertices.Position(v);
			DirectX::PackedVector::HALF weights[4];
			uint8_t indices[4];
			std::memcpy(weights, vertices.data + size_t(v) * vertices.stride + vertices.skinning, sizeof(weights));
			std::memcpy(indices, vertices.data + size_t(v) * vertices.stride + vertices.skinning + sizeof(weights), sizeof(indices));
			for (int k = 0; k < 4; ++k) {
				const bool valid = indices[k] < boneCount;
				build->bones[size_t(v) * 4 + k] = valid ? indices[k] : 0;
				build->weights[size_t(v) * 4 + k] = valid ? DirectX::PackedVector::XMConvertHalfToFloat(weights[k]) : 0.0f;
			}
		}
		// Partitions index the whole vertex list
		for (uint32_t p = 0; p < vertices.partition->numPartitions; ++p) {
			const auto& partition = vertices.partition->partitions[p];
			const uint16_t* list = partition.triList ? partition.triList : (partition.buffData ? partition.buffData->rawIndexData : nullptr);
			for (uint32_t i = 0; list && i + 2 < uint32_t(partition.triangles) * 3; i += 3)
				if (list[i] < vertices.count && list[i + 1] < vertices.count && list[i + 2] < vertices.count)
					build->indices.insert(build->indices.end(), { list[i], list[i + 1], list[i + 2] });
		}
		build->hash = Hash(build->positions.data(), build->positions.size() * sizeof(Float3), boneCount);
		build->hash = Hash(build->weights.data(), build->weights.size() * sizeof(float), build->hash);
		build->hash = Hash(build->indices.data(), build->indices.size() * sizeof(uint32_t), build->hash);

		for (const auto& [hash, known] : recent)
			if (hash == build->hash) {
				a_body.build = known;
				return true;
			}
		a_body.build = build;
		recent.emplace_back(build->hash, build);
		if (recent.size() > kRecentCages)
			recent.erase(recent.begin());
		const auto prepare = [build] {
			SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
			int result = 2;
			try {
				Mesh mesh;
				mesh.vertexCount = static_cast<uint32_t>(build->positions.size());
				mesh.triangleCount = static_cast<uint32_t>(build->indices.size() / 3);
				mesh.positions = build->positions.data();
				mesh.indices = build->indices.data();
				mesh.bones = build->bones.data();
				mesh.weights = build->weights.data();
				mesh.boneNames.assign(build->boneNames.begin(), build->boneNames.end());
				if (build->cage.Build(mesh))
					result = 1;
				// Only the cage is kept
				build->positions = {};
				build->indices = {};
				build->bones = {};
				build->weights = {};
			} catch (const std::exception& e) {
				logger::error("[Soft Body] Could not prepare a body: {}", e.what());
			}
			build->state.store(result, std::memory_order_release);
		};
		try {
			std::thread(prepare).detach();
		} catch (const std::system_error& e) {
			logger::error("[Soft Body] Could not start preparing a body: {}", e.what());
			build->state.store(2, std::memory_order_release);
		}
		return true;
	}

	void Bodies::Adopt(Body& a_body)
	{
		if (!a_body.build)
			return;
		const int state = a_body.build->state.load(std::memory_order_acquire);
		if (!state)
			return;
		const auto build = std::exchange(a_body.build, nullptr);
		if (state == 2) {
			a_body.rejected = true;
			a_body.cage.reset();
			return;
		}
		try {
			auto cage = std::make_unique<Cage>(build->cage);
			auto bindings = MakeBindingBuffer(cage->Bindings());
			const uint32_t elements = cage->NodeCount() * 2;
			std::array<std::unique_ptr<::Buffer>, 2> nodeBuffers = { MakeNodeBuffer(elements), MakeNodeBuffer(elements) };
			a_body.vertexCount = static_cast<uint32_t>(cage->Bindings().size());
			a_body.cage = std::move(cage);
			a_body.bindingBuffer = std::move(bindings);
			a_body.nodeBuffer = std::move(nodeBuffers);
			a_body.nodeBufferMoved = {};
			a_body.nodeBufferClear = { true, true };
			a_body.missedFrame = a_body.seenFrame = globals::state->frameCount;
			a_body.nodes.assign(elements, Float4{ 0, 0, 0, 0 });
			a_body.moved = false;
			a_body.previousValid = false;
			for (uint32_t r = 0; r < kRegions; ++r)
				a_body.sway[r].fresh = a_body.outer[r].fresh = true;
		} catch (const std::exception& e) {
			logger::error("[Soft Body] Could not create a body's buffers: {}", e.what());
			a_body.cage.reset();
			a_body.rejected = true;
			return;
		}

		// The breast bones, with the pose the mesh was made for
		a_body.breastBone = {};
		const auto* data = a_body.skin->skinData.get();
		const uint32_t boneCount = data->GetBoneCount();
		const auto indexOf = [&](const RE::NiAVObject* a_bone) {
			for (uint32_t b = 0; b < boneCount; ++b)
				if (a_bone && a_body.skin->bones[b] == a_bone)
					return static_cast<int>(b);
			return -1;
		};
		for (size_t i = 0; i < kBreastBones.size(); ++i) {
			auto* bone = a_body.root->GetObjectByName(kBreastBones[i]);
			const int own = indexOf(bone);
			if (!bone || !bone->parent || own < 0)
				continue;
			if (const int parent = indexOf(bone->parent); parent >= 0)
				a_body.breastRest[i] = data->GetBoneDataSkinToBone(parent) * data->GetBoneDataSkinToBone(own).Invert();
			else {
				// The first bone hangs from one no vertex uses. This is where the 3BA skeleton puts it.
				a_body.breastRest[i] = {};
				a_body.breastRest[i].translate = { i < 3 ? -1.120f : 1.120f, 3.091f, -0.538f };
			}
			if (!a_body.breastBone[i / 3 * 3] && !(i % 3 == 2 && a_body.breastBone[i - 1]))
				a_body.breastBind[i / 3] = data->GetBoneDataSkinToBone(own);
			a_body.breastBone[i] = RE::NiPointer<RE::NiAVObject>(bone);
			a_body.breast[i].fresh = true;
		}
	}

	bool Bodies::ReadPalette(Body& a_body, const RE::NiPoint3& a_origin)
	{
		const auto& skin = *a_body.skin;
		const uint32_t count = skin.skinData->GetBoneCount();
		a_body.palette.resize(count);
		RE::NiPoint3 low(FLT_MAX, FLT_MAX, FLT_MAX), high(-FLT_MAX, -FLT_MAX, -FLT_MAX);
		for (uint32_t b = 0; b < count; ++b) {
			if (!skin.boneWorldTransforms[b])
				return false;
			const RE::NiPoint3& joint = skin.boneWorldTransforms[b]->translate;
			// A physics mod that blew up can leave a bone without a place
			if (!IsFinite(*skin.boneWorldTransforms[b]))
				return false;
			low = { std::min(low.x, joint.x), std::min(low.y, joint.y), std::min(low.z, joint.z) };
			high = { std::max(high.x, joint.x), std::max(high.y, joint.y), std::max(high.z, joint.z) };
			const RE::NiTransform transform = *skin.boneWorldTransforms[b] * skin.skinData->GetBoneDataSkinToBone(b);
			const RE::NiPoint3 position = transform.translate - a_origin;
			const float offset[3] = { position.x, position.y, position.z };
			for (int r = 0; r < 3; ++r) {
				for (int c = 0; c < 3; ++c)
					a_body.palette[b].m[r][c] = transform.rotate.entry[r][c] * transform.scale;
				a_body.palette[b].m[r][3] = offset[r];
			}
		}
		a_body.centre = (low + high) * 0.5f;
		a_body.reach = high.GetDistance(low) * 0.5f + kFlesh * a_body.root->world.scale;
		return true;
	}

	void Bodies::TakeBreasts(Body& a_body)
	{
		if (!a_body.takeover) {
			a_body.takeover = std::make_shared<Takeover>();
			a_body.takeover->actor = a_body.actor;
		}
		static const bool fsmp = GetModuleHandleW(L"hdtsmp64.dll") != nullptr;
		auto* tasks = SKSE::GetTaskInterface();
		if (!tasks || !fsmp)
			return;
		tasks->AddTask([takeover = a_body.takeover] {
			const auto actor = takeover->actor.get();
			auto* vm = RE::BSScript::Internal::VirtualMachine::GetSingleton();
			if (!actor || !vm || takeover->released)
				return;
			RE::BSTSmartPointer<RE::BSScript::IStackCallbackFunctor> callback(new Takeover::Callback(takeover));
			vm->DispatchStaticCall("DynamicHDT", "TogglePhysics", RE::MakeFunctionArguments(static_cast<RE::Actor*>(actor.get()), std::vector<RE::BSFixedString>(kBreastBones.begin(), kBreastBones.end()), false), callback);
		});
	}

	void Bodies::GiveBack(Body& a_body)
	{
		if (!a_body.takeover)
			return;
		for (size_t i = 0; i < a_body.breastBone.size(); ++i)
			if (auto& bone = a_body.breastBone[i])
				bone->local = WithScale(a_body.breastRest[i], bone->local.scale);
		if (auto* tasks = SKSE::GetTaskInterface())
			tasks->AddTask([takeover = a_body.takeover] {
				takeover->released = true;
				takeover->Restore();
			});
		a_body.takeover.reset();
		a_body.sinceTakeover = FLT_MAX;
	}

	/// Leaves the skin unmoved. Every swing starts over once the body is stepped again.
	void Bodies::Rest(Body& a_body)
	{
		for (auto* springs : { &a_body.sway, &a_body.outer })
			for (auto& spring : *springs)
				spring.fresh = true;
		for (auto& spring : a_body.breast)
			spring.fresh = true;
		if (!a_body.moved)
			return;
		std::ranges::fill(a_body.nodes, Float4{ 0, 0, 0, 0 });
		a_body.moved = false;
		++a_body.serial;
	}

	void Bodies::StepBreasts(Body& a_body, const Options& a_options, float a_deltaTime)
	{
		a_body.breastSwing = {};
		if (!a_options.breasts || std::ranges::none_of(a_body.breastBone, [](const auto& a_bone) { return a_bone != nullptr; })) {
			for (auto& spring : a_body.breast)
				spring.fresh = true;
			GiveBack(a_body);
			return;
		}
		a_body.sinceTakeover += a_deltaTime;
		if (a_body.sinceTakeover > kTakeoverSeconds) {
			a_body.sinceTakeover = 0.0f;
			TakeBreasts(a_body);
		}
		for (uint32_t side = 0; side < 2; ++side) {
			const auto* bones = &a_body.breastBone[side * 3];
			const auto* rests = &a_body.breastRest[side * 3];
			const size_t first = bones[0] ? 0 : bones[1] ? 1 :
			                                               2;
			if (!bones[first] || !bones[first]->parent)
				continue;
			const uint32_t region = kBreastLeft + side;
			const Feel feel = Fit(region, a_body.cage->RegionSize(region), a_options.fit);
			const Swing swing{ feel.swing.hertz * a_options.breastStiffness, feel.swing.damping * a_options.breastDamping, feel.swing.travel * a_options.breastTravel * a_options.strength };

			// The breast as a whole swings about the middle of its skin. The bones follow as one piece.
			const RE::NiTransform rest = WithScale(rests[first], bones[first]->local.scale);
			const RE::NiTransform pose = bones[first]->parent->world * rest;
			const float scale = pose.scale;
			const RE::NiTransform place = pose * a_body.breastBind[side];
			const Size& size = a_body.cage->RegionSize(region);
			const auto point = [](const Float3& a_point) { return RE::NiPoint3(a_point.x, a_point.y, a_point.z); };
			const RE::NiPoint3 middle = place * point(size.middle), outward = place.rotate * point(size.outward);
			const RE::NiPoint3 up = place.rotate * RE::NiPoint3(0.0f, 0.0f, 1.0f);
			// Its upper edge on the chest wall
			const RE::NiPoint3 pivot = place * point(size.base) + (up - outward * up.Dot(outward)) * (0.7f * size.width * scale);
			const RE::NiPoint3 offset = a_body.breast[side * 3].Step(middle, a_deltaTime, swing.hertz, swing.damping, swing.travel * scale);
			// Worked out from the pivot, where floats are precise wherever the body is
			const Motion motion = Carry(feel, { 0, 0, 0 }, ToFloat3(middle - pivot), ToFloat3(outward), ToFloat3(offset));
			RE::NiMatrix3 turn;
			for (int column = 0; column < 3; ++column) {
				const Float3 axis = FeelMath::Turn({ column == 0 ? 1.0f : 0.0f, column == 1 ? 1.0f : 0.0f, column == 2 ? 1.0f : 0.0f }, motion.axis, motion.angle);
				turn.entry[0][column] = axis.x;
				turn.entry[1][column] = axis.y;
				turn.entry[2][column] = axis.z;
			}

			RE::NiPoint3 total = offset - outward * (outward.Dot(offset) * (1.0f - feel.press));
			for (size_t i = first; i < 3; ++i) {
				auto* bone = bones[i].get();
				if (!bone || !bone->parent)
					continue;
				// Other physics mods read local as the pose to rest in, so the swing goes into world alone
				bone->local = i == first ? rest : WithScale(rests[i], bone->local.scale);
				if (i == first) {
					bone->world = pose;
					bone->world.translate = pivot + turn * (pose.translate - pivot) + point(motion.shift);
					bone->world.rotate = turn * pose.rotate;
				} else {
					// Parents come first, so each bone hangs from where its parent is now
					const Swing& tip = kTipSwing[i - 1];
					bone->world = bone->parent->world * bone->local;
					const RE::NiPoint3 trailing = a_body.breast[side * 3 + i].Step(bone->world.translate, a_deltaTime, swing.hertz * tip.hertz, swing.damping * tip.damping, swing.travel * tip.travel * feel.trail * scale);
					bone->world.translate += trailing;
					// The middle bone of the chain speaks for the skin, which hangs from all three
					if (i == 1)
						total += trailing;
				}
				CarryChildren(*bone);
			}
			a_body.breastSwing[side] = { middle + total, total, scale, true };
		}
	}

	void Bodies::GatherColliders(Body& a_body, const Options& a_options, const RE::NiPoint3& a_origin)
	{
		a_body.colliders.clear();
		if (!a_options.contact)
			return;
		const auto self = a_body.actor.get();
		const auto& segments = Segments();

		const auto add = [&](RE::Actor* a_actor) {
			if (!a_actor || IsChild(*a_actor))
				return;
			auto* root = a_actor->Get3D(false);
			const bool own = a_actor == self.get();
			if (!root || (own && !a_options.ownHands) || root->world.translate.GetDistance(a_body.centre) > a_body.reach + 150.0f)
				return;
			auto& entry = limbs[a_actor->GetFormID()];
			entry.seen = frame;
			if (entry.root.get() != root) {
				entry.root = RE::NiPointer<RE::NiAVObject>(root);
				entry.bones.assign(segments.size() * 2, nullptr);
				for (size_t s = 0; s < segments.size(); ++s) {
					entry.bones[s * 2] = RE::NiPointer<RE::NiAVObject>(root->GetObjectByName(segments[s].start));
					entry.bones[s * 2 + 1] = RE::NiPointer<RE::NiAVObject>(root->GetObjectByName(segments[s].end));
				}
			}
			const float scale = root->world.scale;
			for (size_t s = 0; s < segments.size(); ++s) {
				const auto *start = entry.bones[s * 2].get(), *end = entry.bones[s * 2 + 1].get();
				if (!start || !end || (own && !segments[s].own))
					continue;
				RE::NiPoint3 a = start->world.translate, b = end->world.translate;
				if (segments[s].extrude > 0.0f) {
					RE::NiPoint3 way = a - b;
					if (const float length = way.Length(); length > 1e-3f)
						way *= segments[s].extrude * scale / length;
					b = a + way;
				}
				const float radius = segments[s].radius * scale;
				if (((a + b) * 0.5f).GetDistance(a_body.centre) - a.GetDistance(b) * 0.5f - radius < a_body.reach)
					a_body.colliders.push_back({ ToFloat3(a - a_origin), ToFloat3(b - a_origin), radius });
			}
		};
		add(self.get());
		if (auto* player = globals::game::player; player && player != self.get())
			add(player);
		if (auto* lists = RE::ProcessLists::GetSingleton())
			for (auto& handle : lists->highActorHandles)
				if (const auto other = handle.get(); other && other != self)
					add(other.get());
	}

	void Bodies::Update(const Options& a_options, float a_deltaTime)
	{
		if (!a_options.enabled && !any.load(std::memory_order_relaxed))
			return;
		const std::scoped_lock guard(lock);
		LARGE_INTEGER began, ended, frequency;
		QueryPerformanceCounter(&began);
		++frame;

		if (!a_options.enabled) {
			for (auto& body : bodies)
				GiveBack(*body);
			bodies.clear();
			limbs.clear();
			any = false;
			stats = {};
			return;
		}
		if (frame % kSearchFrames == 1)
			FindBodies(a_options);
		std::erase_if(bodies, [&](const auto& a_body) {
			if (Refresh(*a_body))
				return false;
			GiveBack(*a_body);
			return true;
		});

		Settings settings;
		settings.volume = a_options.volume;
		settings.releaseTime = a_options.releaseTime;
		settings.shape = a_options.shape;
		Stats now;
		for (auto& entry : bodies) {
			Body& body = *entry;
			Adopt(body);
			++now.bodies;
			now.building += !body.cage && !body.rejected;
			// A paused game draws the same frame again
			if (!body.cage || a_deltaTime <= 0.0f)
				continue;
			// No camera or light sees it
			if (globals::state->frameCount - body.seenFrame > kUnseenFrames) {
				Rest(body);
				continue;
			}
			StepBreasts(body, a_options, a_deltaTime);

			// Everything is worked out near the body, where floats are precise wherever it is in the world
			const RE::NiPoint3 origin = body.root->world.translate;
			if (!ReadPalette(body, origin)) {
				Rest(body);
				continue;
			}
			GatherColliders(body, a_options, origin);
			Float3 sway[kRegions] = {}, lag[kRegions] = {};
			// The outer skin follows the point it hangs from, wherever the region has swung it
			const auto trail = [&](uint32_t a_region, const RE::NiPoint3& a_point, float a_hertz, float a_damping, float a_travel) {
				if (a_options.shape > 0.0f)
					lag[a_region] = ToFloat3(body.outer[a_region].Step(a_point, a_deltaTime, a_hertz * kOuterSwing.hertz, std::max(a_damping, kOuterSwing.damping), a_travel * kOuterSwing.travel));
				else
					body.outer[a_region].fresh = true;
			};
			for (uint32_t r = 0; r < kBreastLeft; ++r) {
				Float3 anchor;
				if (a_options.sway <= 0.0f || !body.cage->Anchor(r, body.palette.data(), anchor)) {
					body.sway[r].fresh = body.outer[r].fresh = true;
					continue;
				}
				Swing swing = Fit(r, body.cage->RegionSize(r), a_options.fit).swing;
				swing.travel *= a_options.strength;
				const RE::NiPoint3 at = origin + RE::NiPoint3(anchor.x, anchor.y, anchor.z);
				const RE::NiPoint3 offset = body.sway[r].Step(at, a_deltaTime, swing.hertz, swing.damping, swing.travel * a_options.sway);
				sway[r] = ToFloat3(offset);
				trail(r, at + offset, swing.hertz, swing.damping, swing.travel * a_options.sway);
			}
			for (uint32_t side = 0; side < 2; ++side) {
				const uint32_t r = kBreastLeft + side;
				const BreastSwing& breast = body.breastSwing[side];
				if (!breast.swings) {
					body.outer[r].fresh = true;
					continue;
				}
				const Feel feel = Fit(r, body.cage->RegionSize(r), a_options.fit);
				const Swing& swing = feel.swing;
				sway[r] = ToFloat3(breast.offset);
				trail(r, breast.position, swing.hertz * a_options.breastStiffness, swing.damping * a_options.breastDamping, swing.travel * feel.trail * a_options.breastTravel * a_options.strength * breast.scale);
			}
			body.solved = body.cage->Step(a_deltaTime, body.palette.data(), body.colliders, settings, sway, lag);

			if (body.moved || body.cage->Moved()) {
				const auto& offsets = body.cage->Offsets();
				const auto& turns = body.cage->Rotations();
				for (size_t n = 0; n < offsets.size(); ++n) {
					body.nodes[n * 2] = offsets[n];
					body.nodes[n * 2 + 1] = turns[n];
				}
			}
			body.moved = body.cage->Moved();
			++body.serial;
			if (!now.nodes) {
				now.breast = body.cage->RegionSize(kBreastLeft);
				now.breastFeel = Fit(kBreastLeft, now.breast, a_options.fit);
			}
			now.nodes += body.cage->NodeCount();
			now.solved += body.solved;
			now.contacts += body.cage->ContactCount();
			now.colliders += static_cast<uint32_t>(body.colliders.size());
		}
		std::erase_if(limbs, [&](const auto& a_entry) { return a_entry.second.seen + kForgetFrames < frame; });
		any = !bodies.empty();

		QueryPerformanceCounter(&ended);
		QueryPerformanceFrequency(&frequency);
		const float spent = static_cast<float>(ended.QuadPart - began.QuadPart) * 1000.0f / static_cast<float>(frequency.QuadPart);
		now.milliseconds = stats.milliseconds + (spent - stats.milliseconds) * 0.05f;
		now.draws = draws.exchange(0);
		now.dressed = dressed;
		stats = now;
	}

	void Bodies::Present(Body& a_body, uint32_t a_frame)
	{
		// Last frame's offsets were on screen only if the body was drawn with them
		const bool continued = a_body.drawnFrame + 1 == a_frame && a_frame - a_body.missedFrame > 2;
		a_body.drawnFrame = a_body.seenFrame = a_frame;
		if (a_body.serial == a_body.drawnSerial) {
			// Nothing stepped since it was last drawn: it did not move
			a_body.previousValid = false;
			return;
		}
		a_body.drawnSerial = a_body.serial;
		a_body.current ^= 1;
		a_body.previousValid = continued;
		a_body.nodeBufferMoved[a_body.current] = a_body.moved;
		// A resting body needs its buffers cleared once, then nothing
		if (!a_body.moved && a_body.nodeBufferClear[a_body.current])
			return;
		auto* context = globals::d3d::context;
		auto* buffer = a_body.nodeBuffer[a_body.current]->resource.get();
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(context->Map(buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
			a_body.nodeBufferMoved = {};
			a_body.nodeBufferClear = {};
			return;
		}
		std::memcpy(mapped.pData, a_body.nodes.data(), a_body.nodes.size() * sizeof(Float4));
		context->Unmap(buffer, 0);
		a_body.nodeBufferClear[a_body.current] = !a_body.moved;
	}

	void Bodies::BeginDraw(const RE::BSGeometry* a_geometry, bool a_solid)
	{
		if (!a_geometry || !any.load(std::memory_order_relaxed))
			return;
		const auto* skin = a_geometry->GetGeometryRuntimeData().skinInstance.get();
		if (!skin || !skin->skinPartition || !skin->skinPartition->numPartitions || !skin->skinPartition->partitions[0].buffData)
			return;
		const std::scoped_lock guard(lock);
		Body* body = nullptr;
		for (const auto& entry : bodies) {
			if (!entry->cage || !entry->skin)
				continue;
			// A layer over the body (tattoos, dirt) is a copy of the same mesh on the same skeleton
			if (entry->skin.get() == skin || (entry->skin->rootParent == skin->rootParent && entry->vertexCount == skin->skinPartition->vertexCount)) {
				body = entry.get();
				break;
			}
		}
		// A mesh swapped since the last update has bindings for other vertices
		if (!body || skin->skinPartition->vertexCount != body->vertexCount)
			return;
		const uint32_t now = globals::state->frameCount;
		if (body->drawnFrame != now)
			Present(*body, now);
		// A pass still waiting for its shader draws the body in its skinned shape, and the main pass keeps only what matches
		// the depth pass. So the body is moved only from the frame after one in which every solid pass had its shader.
		if (a_solid && !globals::state->customVertexShader)
			body->missedFrame = now;
		if (now - body->missedFrame <= 1)
			return;
		const uint32_t previous = body->previousValid ? body->current ^ 1 : body->current;
		if (!body->nodeBufferMoved[body->current] && !body->nodeBufferMoved[previous])
			return;
		ID3D11ShaderResourceView* views[] = { body->bindingBuffer->srv.get(), body->nodeBuffer[body->current]->srv.get() };
		ID3D11ShaderResourceView* last = body->nodeBuffer[previous]->srv.get();
		auto* context = globals::d3d::context;
		context->VSSetShaderResources(kBindingSlot, ARRAYSIZE(views), views);
		context->VSSetShaderResources(kPreviousSlot, 1, &last);
		bound = true;
		draws.fetch_add(1, std::memory_order_relaxed);
	}

	void Bodies::EndDraw()
	{
		if (!bound)
			return;
		bound = false;
		ID3D11ShaderResourceView* none[2] = {};
		auto* context = globals::d3d::context;
		context->VSSetShaderResources(kBindingSlot, ARRAYSIZE(none), none);
		context->VSSetShaderResources(kPreviousSlot, 1, none);
	}

	void Bodies::Release()
	{
		const std::scoped_lock guard(lock);
		for (auto& body : bodies)
			GiveBack(*body);
		bodies.clear();
		limbs.clear();
		any = false;
	}

	Stats Bodies::GetStats()
	{
		const std::scoped_lock guard(lock);
		return stats;
	}
}
