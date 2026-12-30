#pragma once

/**
 * What the game's Lighting draws are made of, and why objects of the main pass were not drawn in groups. Tree
 * Instancing's Debug section shows it, and it records only while that section is open.
 */
class LightingBreakdown
{
public:
	// What a Lighting draw draws. The first two are not part of the main pass.
	enum class Kind : std::uint8_t
	{
		Reflection,  // water reflections and cubemaps
		OtherView,   // outside the main world render, such as the first-person body
		Blended,
		Skinned,
		Land,
		LodLand,
		LodObject,
		Decal,
		Tree,
		Solid,  // rocks, walls, plants, clutter
		Special,
		Count
	};

	// What became of an object the main pass might have grouped
	enum class Reason : std::uint8_t
	{
		Grouped,
		Off,          // the option for it is off
		Unsupported,  // its technique, mesh type or render state has no batched version
		NoShader,     // the batched shader is not ready or does not stand in for the bound one
		Few,          // too few copies share its mesh, material and state
		Moved,        // it turned, or the engine did not write its constants as expected
		Textures,     // from here on: set up differently from the first object of its group
		Permutation,
		Constants,
		State,
		Lights,
		Count
	};

	static constexpr std::size_t kKeyWords = 16;
	static constexpr std::size_t kKeyParts = 7;
	static constexpr std::size_t kSlots = 64;

	// A solid object of the main pass, whether or not it was grouped
	struct Object
	{
		std::array<std::uint64_t, kKeyWords> key{};  // the group key Tree Instancing builds
	};

	/** @brief True on frames that are recorded. */
	[[nodiscard]] bool IsRecording() const { return recording; }
	/** @brief Publishes the last recorded frame and starts the next. */
	void NextFrame(bool a_record);
	/** @brief Adds one draw that covers a_objects objects. */
	void AddDraw(Kind a_kind, Reason a_reason, std::uint32_t a_objects, float a_milliseconds);
	void AddObject(const Object& a_object) { objects.push_back(a_object); }
	/** @brief Counts which pixel shader constant, by its index in the shader's constant table, first differed inside a group. */
	void AddConstant(std::size_t a_index) { ++constants[std::min(a_index, kSlots - 1)]; }
	/** @brief Counts which 32-bit word of State::PermutationCB first differed inside a group. */
	void AddPermutation(std::size_t a_word) { ++permutations[std::min(a_word, kSlots - 1)]; }
	void Draw() const;

private:
	static constexpr std::size_t kKinds = static_cast<std::size_t>(Kind::Count);
	static constexpr std::size_t kReasons = static_cast<std::size_t>(Reason::Count);

	struct Counts
	{
		std::uint32_t draws = 0;
		std::uint32_t objects = 0;
		float milliseconds = 0.0f;
	};

	struct Frame
	{
		std::array<Counts, kKinds> kinds{};
		std::array<std::uint32_t, kReasons> solid{};
		std::array<std::uint32_t, kReasons> tree{};
	};

	// How many solid objects have enough copies to group, by what the copies have to share
	struct Repeats
	{
		std::uint32_t objects = 0;
		std::uint32_t meshes = 0;     // distinct
		std::uint32_t materials = 0;  // distinct
		std::uint32_t sameMesh = 0;
		std::uint32_t sameMaterial = 0;      // same mesh and material
		std::uint32_t sameMaterialSets = 0;  // how many sets those form
		std::uint32_t sameKey = 0;           // same mesh, material and state
		std::uint32_t sameKeySets = 0;
		std::array<std::uint32_t, kKeyParts> split{};  // of sameMaterial, objects in a set that this part of the key divides
	};

	[[nodiscard]] static Repeats CountRepeats(std::vector<Object>& a_objects);

	bool recording = false;
	Frame current;
	Frame last;
	std::vector<Object> objects;
	Repeats repeats;
	std::array<std::uint32_t, kSlots> constants{};  // since recording began, as is the next
	std::array<std::uint32_t, kSlots> permutations{};
};
