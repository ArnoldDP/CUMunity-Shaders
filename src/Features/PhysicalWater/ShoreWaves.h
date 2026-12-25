#pragma once

#include "Buffer.h"

// lastData's 16-byte alignment pads the class
#pragma warning(push)
#pragma warning(disable: 4324)

/**
 * @brief Travel times of waves to the shore over the terrain around the camera, which Physical Water's shore waves are
 * built from (PhysicalWater/ShoreWaves.hlsli).
 *
 * The ground and the water level are sampled at the terrain's own vertex spacing over a window that follows the
 * camera, a few thousand samples a frame, and PhysicalWater/ShoreWavesCS.hlsl relaxes the time a wave takes to reach the
 * shore from each texel a few passes a frame. The window covers about as much as the game keeps loaded, and is stored
 * toroidally, so it moves without copying (PhysicalWater/ShoreField.hlsli). Exteriors only.
 */
class ShoreWaves
{
public:
	/** @brief Texels along each side of the window. Mirrors ShoreField::kSize. */
	static constexpr uint32_t kSize = 256;
	/** @brief Texel size, game units: the terrain's vertex spacing. Mirrors ShoreField::kTexelUnits. */
	static constexpr float kTexelUnits = 128.0f;
	/** @brief Water level, where there is no water. Mirrors ShoreField::kNoLevel. */
	static constexpr float kNoLevel = -1.0e6f;
	/** @brief Ground height of a texel not sampled yet. Mirrors ShoreField::kUnknownLand. */
	static constexpr float kUnknownLand = -1.0e7f;

	/** @brief Mirrors ShoreFieldCB in PhysicalWater/ShoreWavesCS.hlsl. */
	struct alignas(16) FieldCB
	{
		int32_t Corner[2];
		int32_t PreviousCorner[2];
		float Period;
		uint32_t Reset;
		float2 Camera;
	};
	static_assert(sizeof(FieldCB) == 32);

	/** @brief Creates the field's textures and compiles its passes. */
	void SetupResources();
	/** @brief Recompiles the passes. */
	void ClearShaderCache();
	/** @brief True when every pass compiled, so the field can be solved. */
	bool ShadersReady() const;

	/**
	 * @brief Moves the window with the camera, samples the ground it has not yet sampled, and relaxes the travel times.
	 * @param a_period Seconds between the sea's waves, whose speed the travel times are measured with
	 */
	void Update(float a_period);
	/** @brief Stops the water reading the field, and starts it afresh when it next runs. */
	void Deactivate();
	/** @brief The field has been solved this frame and the water reads it. */
	bool IsActive() const { return active; }

	/** @brief For the water: xy = the window's south-west corner, world texels; z = the period the travel times are measured with, seconds; w = 1 while active. */
	float4 GetWindow() const;
	/** @brief The field: x = travel time to the shore, seconds; y = depth, metres; z = water level, metres; w = 1 where sampled. */
	ID3D11ShaderResourceView* GetFieldSRV() const;

	/** @brief Draws the field's state and a top-down view of it, inside Physical Water's Debug section. */
	void DrawDebug();

private:
	/** @brief Why the field is or isn't running, for the Debug section. */
	enum class Status : uint8_t
	{
		Off,
		Interior,
		ShadersFailed,
		Running
	};

	/** @brief The ground at a texel's centre, metres: its height, and the level of its water or kNoLevel. */
	struct Sample
	{
		float land = kUnknownLand;
		float level = kNoLevel;
	};

	void CompileShaders();
	/** @brief Samples the game's ground and water at the centre of a world texel. */
	static Sample SampleGround(RE::TES* a_tes, int32_t a_x, int32_t a_y, float a_cameraZ);
	/** @brief Places the window around the camera; texels it uncovers are forgotten until sampled again. */
	void PlaceWindow(const RE::NiPoint3& a_camera);
	/** @brief Samples up to a frame's budget of texels: first those never sampled, then one row again for changes. */
	void SampleTexels(RE::TES* a_tes, float a_cameraZ);
	/** @brief Uploads the rows of samples that changed. */
	void UploadSamples();
	void RenderDebugView();

	eastl::unique_ptr<Texture2D> texBed;
	eastl::unique_ptr<Texture2D> texField[2];
	eastl::unique_ptr<Texture2D> texDebug;
	eastl::unique_ptr<ConstantBuffer> fieldCB;
	winrt::com_ptr<ID3D11ComputeShader> relaxCS;
	winrt::com_ptr<ID3D11ComputeShader> debugCS;

	/** @brief Samples in storage order: the texel at world texel w is at w mod kSize. */
	std::vector<Sample> samples;
	/** @brief Whether each storage texel has been sampled since it last took a new world texel. */
	std::vector<uint8_t> sampled;
	uint32_t unsampledCount = 0;
	/** @brief Next storage texel to look at for one not yet sampled. */
	uint32_t cursor = 0;
	/** @brief Row of storage sampled again next, so ground and water that load in late are seen. */
	uint32_t refreshRow = 0;
	/** @brief Storage rows changed since the last upload. */
	uint32_t dirtyFirst = UINT32_MAX;
	uint32_t dirtyLast = 0;

	/** @brief The window's south-west corner, in world texels. */
	int32_t cornerX = 0;
	int32_t cornerY = 0;
	/** @brief Where the corner was when the field was last relaxed. */
	int32_t relaxedCornerX = 0;
	int32_t relaxedCornerY = 0;
	/** @brief The worldspace the window lies in; the window starts afresh in another. */
	const RE::TESWorldSpace* worldSpace = nullptr;
	bool windowValid = false;
	bool fieldValid = false;
	/** @brief Passes run since anything the travel times depend on last changed. */
	uint32_t settledPasses = 0;
	bool active = false;
	/** @brief Which of texField holds the latest times. */
	uint32_t fieldIndex = 0;
	Status status = Status::Off;
	FieldCB lastData{};
	uint32_t lastSampled = 0;
};

#pragma warning(pop)
