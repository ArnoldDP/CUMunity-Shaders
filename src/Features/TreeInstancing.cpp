#include "TreeInstancing.h"

#include "Deferred.h"
#include "Features/HiZOcclusion/SunCascades.h"
#include "Features/LightLimitFix.h"
#include "Features/ReverseZ.h"
#include "Features/SnowCover.h"
#include "Features/TerrainBlending.h"
#include "Features/WetnessEffects.h"
#include "HiZPyramid.h"
#include "ShaderCache.h"
#include "State.h"
#include "TruePBR.h"
#include "Util.h"
#include "Utils/DebugSection.h"
#include "Utils/UI.h"

#include <RE/B/BSLeafAnimNode.h>
#include <RE/B/BSShaderProperty.h>

#include <DirectXPackedVector.h>
#include <future>
#include <numeric>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	TreeInstancing::Settings,
	Enabled,
	Shadows,
	LightShadows,
	AllStatics,
	DepthPrepass,
	MainPass,
	MainPassStatics)

#define I18N_KEY_PREFIX "feature.tree_instancing."

namespace
{
	constexpr UINT kInstanceSlot = 3;   // Mirrors register(b3) in TreeInstancing.hlsli
	constexpr UINT kPerFrameSlot = 12;  // the engine's camera constants
	// BSShadowLight::RenderMap flag for the volumetric lighting map, which this feature leaves alone
	constexpr std::uint32_t kVolumetricPass = 0x100;

	// Rows per instance. Mirrors LoadUtility and LoadLighting in TreeInstancing.hlsli.
	constexpr std::uint32_t kStaticRows = 3;                   // World
	constexpr std::uint32_t kUtilityTreeRows = 4;              // World, wind
	constexpr std::uint32_t kLightingRows = 5;                 // World, previous position and wind strength, wind timers
	constexpr std::uint32_t kLightingProjectedRows = 8;        // the same and TextureProj
	constexpr std::uint32_t kLightingStaticRows = 4;           // World, previous position
	constexpr std::uint32_t kLightingStaticProjectedRows = 7;  // the same and TextureProj

	// Smallest groups worth an instanced draw. A Lighting group runs the engine's setup for every member, so it pays
	// off later than a Utility group, and a static mesh outside the all-statics mode has to repeat often.
	constexpr std::uint32_t kMinUtilityInstances = 2;
	constexpr std::uint32_t kMinLightingInstances = 3;
	constexpr std::uint32_t kMinStaticInstances = 8;
	constexpr std::uint32_t kMinLightingStaticInstances = 4;

	// How long a static object in the main pass draws without the engine setting it up again. The second number spreads
	// the checks over frames.
	constexpr std::uint32_t kStaticCheckFrames = 32;
	constexpr std::uint32_t kStaticCheckSpread = 32;
	// How many frames a static mesh stays queued after it last repeated. Hi-Z's staggered sun cascades redraw the mid
	// and far cascades every other frame, so this has to cover a skipped frame.
	constexpr std::uint32_t kRepeatFrames = 4;

	// What a static member of the main pass was filled from
	constexpr std::uint8_t kSetUp = 1;      // the engine's own setup
	constexpr std::uint8_t kPredicted = 2;  // its last check

	constexpr std::uint32_t kSkipFrames = 120;         // how long a mesh that did not group is left to the engine
	constexpr std::uint32_t kWaitingFlushLimit = 300;  // flushes without a shader, and nothing compiling, that mean it failed

	// Static groups in the shadow maps split by distance from the light, so near ones draw first and hide the rest:
	// by ratio under a perspective or paraboloid light, by length under the sun
	constexpr float kSplitRatio = 2.5f;
	constexpr float kSplitStart = 64.0f;
	constexpr float kSplitLength = 900.0f;
	constexpr std::uint32_t kCutoutOrder = 1u << 31;  // sorts alpha-tested groups after the opaque ones

	// Variable indices into a vertex shader's constant table (ShaderCache GetVariableIndices)
	constexpr std::size_t kUtilityWorldIndex = 0;
	constexpr std::size_t kUtilityTreeParamsIndex = 6;
	constexpr std::size_t kLightingWorldIndex = 0;
	constexpr std::size_t kLightingPreviousWorldIndex = 1;
	constexpr std::size_t kLightingTreeParamsIndex = 4;
	constexpr std::size_t kLightingWindTimersIndex = 5;
	constexpr std::size_t kLightingTextureProjIndex = 6;

	// Terrain Blending sets this around the engine's own draw only, so it is kept per group and set around the replay
	constexpr auto kTerrainNoBlend = static_cast<std::uint32_t>(State::ExtraFeatureDescriptors::TerrainNoBlend);

	constexpr auto kPerGeometry = static_cast<std::size_t>(RE::BSGraphics::ConstantGroupLevel::PerGeometry);

	using UtilityFlags = SIE::ShaderCache::UtilityShaderFlags;
	using LightingFlags = SIE::ShaderCache::LightingShaderFlags;
	using PropertyFlag = RE::BSShaderProperty::EShaderPropertyFlag;

	template <class E>
	constexpr std::uint32_t Bit(E a_flag)
	{
		return static_cast<std::uint32_t>(a_flag);
	}

	// Bits that mean a Utility pass draws something other than a plain tree or static mesh into a shadow map or the
	// depth prepass. RenderShadowmapClamped shares its bit with GrayscaleToAlpha and RenderShadowmapPb with
	// AdditionalAlphaMask, so neither is listed: SetupUtilityGroup rejects those per view.
	constexpr std::uint32_t kUtilityRejectedBits =
		Bit(UtilityFlags::Skinned) | Bit(UtilityFlags::TreeInstancing) | Bit(UtilityFlags::LodLandscape) |
		Bit(UtilityFlags::RenderNormal) | Bit(UtilityFlags::RenderNormalFalloff) | Bit(UtilityFlags::RenderNormalClamp) |
		Bit(UtilityFlags::RenderNormalClear) | Bit(UtilityFlags::DepthWriteDecals) | Bit(UtilityFlags::DebugShadowSplit) |
		Bit(UtilityFlags::DebugColor) | Bit(UtilityFlags::GrayscaleMask) | Bit(UtilityFlags::RenderShadowmask) |
		Bit(UtilityFlags::RenderShadowmaskSpot) | Bit(UtilityFlags::RenderShadowmaskPb) | Bit(UtilityFlags::RenderShadowmaskDpb) |
		Bit(UtilityFlags::RenderBaseTexture) | Bit(UtilityFlags::LodObject) | Bit(UtilityFlags::LocalMapFogOfWar) |
		Bit(UtilityFlags::OpaqueEffect) | Bit(UtilityFlags::TruePbr);

	// Bits that mean a Lighting vertex shader is not the plain tree shader the instanced variant stands in for.
	constexpr std::uint32_t kLightingRejectedBits =
		Bit(LightingFlags::Skinned) | Bit(LightingFlags::FurShells) | Bit(LightingFlags::FurShellsDepth) |
		Bit(LightingFlags::Reflections) | Bit(LightingFlags::WorldMap) | Bit(LightingFlags::TreeInstancing);

	// Lighting techniques whose vertex shader reads nothing per object but World, PreviousWorld and TextureProj
	bool IsStaticLightingPass(std::uint32_t a_technique)
	{
		using Technique = SIE::ShaderCache::LightingShaderTechniques;
		if (globals::features::truePBR.IsHybridPass(a_technique - SIE::ShaderCache::LightingTechniqueStart)) {
			return false;  // binds a constant buffer per geometry
		}
		switch (SIE::ShaderCache::GetLightingPassTechnique(a_technique)) {
		case Technique::None:
		case Technique::Envmap:
		case Technique::Glowmap:
		case Technique::Parallax:
		case Technique::MultilayerParallax:
		case Technique::MultiIndexSparkle:
			return true;
		default:
			return false;
		}
	}

	// TextureProj holds no camera position when it comes out the same, but for rounding, from two eye positions
	bool NearlyEqual(const std::array<std::array<float, 4>, 3>& a_left, const std::array<std::array<float, 4>, 3>& a_right)
	{
		for (std::size_t row = 0; row < a_left.size(); ++row) {
			for (std::size_t i = 0; i < a_left[row].size(); ++i) {
				if (!(std::abs(a_left[row][i] - a_right[row][i]) <= 1e-4f * std::max(1.0f, std::abs(a_left[row][i])))) {
					return false;
				}
			}
		}
		return true;
	}

	// Terrain and distant LOD are one mesh per cell, and decals, faces, hair and refraction carry per-object state the
	// group key does not cover
	bool HasExcludedFlag(const RE::BSShaderProperty* a_property)
	{
		return a_property->flags.any(PropertyFlag::kMultiTextureLandscape, PropertyFlag::kLODLandscape, PropertyFlag::kLODObjects,
			PropertyFlag::kHDLODObjects, PropertyFlag::kCloudLOD, PropertyFlag::kDecal, PropertyFlag::kDynamicDecal, PropertyFlag::kFace,
			PropertyFlag::kFaceGenRGBTint, PropertyFlag::kEyeReflect, PropertyFlag::kHairTint, PropertyFlag::kRefraction, PropertyFlag::kTempRefraction);
	}

	RE::BSLeafAnimNode* LeafNode(const RE::BSRenderPass* a_pass)
	{
		auto* fadeNode = a_pass->shaderProperty->fadeNode;
		if (!fadeNode) {
			return nullptr;
		}
		return fadeNode->AsLeafAnimNode();
	}

#pragma float_control(precise, on, push)
#pragma fp_contract(off)
	// Rounds each product as the vertex shader does, so a wind phase multiplied here matches one multiplied there
	float Multiply(float a_first, float a_second)
	{
		return _mm_cvtss_f32(_mm_mul_ss(_mm_set_ss(a_first), _mm_set_ss(a_second)));
	}

	// ViewProj * World for a three-row World, for culling only: the vertex shaders multiply their own
	void MultiplyClip(const float* a_viewProj, const float* a_world, float* a_out)
	{
		const __m128 world0 = _mm_loadu_ps(a_world);
		const __m128 world1 = _mm_loadu_ps(a_world + 4);
		const __m128 world2 = _mm_loadu_ps(a_world + 8);
		const __m128 world3 = _mm_setr_ps(0.0f, 0.0f, 0.0f, 1.0f);
		for (std::size_t i = 0; i < 4; ++i) {
			const float* row = a_viewProj + i * 4;
			__m128 sum = _mm_mul_ps(_mm_set1_ps(row[0]), world0);
			sum = _mm_add_ps(sum, _mm_mul_ps(_mm_set1_ps(row[1]), world1));
			sum = _mm_add_ps(sum, _mm_mul_ps(_mm_set1_ps(row[2]), world2));
			sum = _mm_add_ps(sum, _mm_mul_ps(_mm_set1_ps(row[3]), world3));
			_mm_storeu_ps(a_out + i * 4, sum);
		}
	}
#pragma fp_contract(on)
#pragma float_control(pop)

	constexpr std::size_t kTimedViews = 4;
	constexpr std::size_t kTimerCount = kTimedViews * 2;
	constexpr std::size_t kTimerFrames = 6;
	constexpr std::size_t kTimerSamples = 150;
	constexpr std::uint32_t kTimerHoldFrames = 3;

	using TimerClock = std::chrono::steady_clock;

	struct TimerInterval
	{
		std::size_t timer = 0;
		winrt::com_ptr<ID3D11Query> begin;
		winrt::com_ptr<ID3D11Query> end;
		winrt::com_ptr<ID3D11Query> statistics;
		float cpuMs = 0.0f;
	};

	struct TimerFrame
	{
		winrt::com_ptr<ID3D11Query> disjoint;
		std::vector<TimerInterval> intervals;
		std::size_t used = 0;
		bool failed = false;
		bool batched = true;
	};

	struct TimerSample
	{
		std::array<float, kTimerCount> gpu{};
		std::array<float, kTimerCount> cpu{};
		bool batched = true;
	};

	struct CountSample
	{
		std::array<float, kTimerCount> vertices{};
		std::array<float, kTimerCount> vertexRuns{};
		std::array<float, kTimerCount> triangles{};
		std::array<float, kTimerCount> pixelRuns{};
	};

	/**
	 * GPU and CPU time and pipeline statistics per view, for the Debug section. Records only while the section keeps
	 * requesting it. Frames alternate between timestamps and statistics, which do not nest.
	 */
	class PassTimers
	{
	public:
		static constexpr std::size_t kNoInterval = std::numeric_limits<std::size_t>::max();

		void Request()
		{
			if (hold == 0) {
				sampleCount = 0;
				nextSample = 0;
				countCount = 0;
				nextCount = 0;
			}
			hold = kTimerHoldFrames;
		}

		void Release()
		{
			*this = {};
		}

		[[nodiscard]] bool IsRequested() const { return hold > 0; }

		void Advance(bool a_batched)
		{
			if (recording) {
				globals::d3d::context->End(frames[writeFrame].disjoint.get());
				recording = false;
				writeFrame = (writeFrame + 1) % kTimerFrames;
				++pendingFrames;
			}
			Collect();
			if (hold == 0) {
				return;
			}
			--hold;
			if (pendingFrames == kTimerFrames) {
				return;
			}
			auto& frame = frames[writeFrame];
			if (!frame.disjoint && !CreateQuery(D3D11_QUERY_TIMESTAMP_DISJOINT, frame.disjoint)) {
				return;
			}
			frame.used = 0;
			frame.failed = false;
			frame.batched = a_batched;
			globals::d3d::context->Begin(frame.disjoint.get());
			thread = GetCurrentThreadId();
			recording = true;
		}

		std::size_t Begin(std::size_t a_timer)
		{
			if (!recording || GetCurrentThreadId() != thread) {
				return kNoInterval;
			}
			auto& frame = frames[writeFrame];
			if (frame.used == frame.intervals.size()) {
				TimerInterval created;
				if (!CreateInterval(IsCounting(writeFrame), created)) {
					frame.failed = true;
					return kNoInterval;
				}
				frame.intervals.push_back(std::move(created));
			}
			auto& interval = frame.intervals[frame.used];
			interval.timer = a_timer;
			if (IsCounting(writeFrame)) {
				globals::d3d::context->Begin(interval.statistics.get());
			} else {
				globals::d3d::context->End(interval.begin.get());
			}
			return frame.used++;
		}

		void End(std::size_t a_interval, float a_cpuMs)
		{
			auto& interval = frames[writeFrame].intervals[a_interval];
			interval.cpuMs = a_cpuMs;
			if (IsCounting(writeFrame)) {
				globals::d3d::context->End(interval.statistics.get());
			} else {
				globals::d3d::context->End(interval.end.get());
			}
		}

		[[nodiscard]] std::array<float, kTimerCount> AverageCpu(bool a_batched) const
		{
			std::array<float, kTimerCount> average{};
			std::size_t count = 0;
			for (std::size_t i = 0; i < sampleCount; ++i) {
				if (samples[i].batched != a_batched) {
					continue;
				}
				++count;
				for (std::size_t timer = 0; timer < kTimerCount; ++timer) {
					average[timer] += samples[i].cpu[timer];
				}
			}
			for (auto& value : average) {
				value /= static_cast<float>(std::max<std::size_t>(count, 1));
			}
			return average;
		}

		[[nodiscard]] TimerSample Average() const
		{
			TimerSample average;
			if (sampleCount == 0) {
				return average;
			}
			for (std::size_t i = 0; i < sampleCount; ++i) {
				for (std::size_t timer = 0; timer < kTimerCount; ++timer) {
					average.gpu[timer] += samples[i].gpu[timer];
					average.cpu[timer] += samples[i].cpu[timer];
				}
			}
			for (std::size_t timer = 0; timer < kTimerCount; ++timer) {
				average.gpu[timer] /= static_cast<float>(sampleCount);
				average.cpu[timer] /= static_cast<float>(sampleCount);
			}
			return average;
		}

		[[nodiscard]] CountSample AverageCounts() const
		{
			CountSample average;
			if (countCount == 0) {
				return average;
			}
			const float weight = 1.0f / static_cast<float>(countCount);
			for (std::size_t i = 0; i < countCount; ++i) {
				for (std::size_t timer = 0; timer < kTimerCount; ++timer) {
					average.vertices[timer] += counts[i].vertices[timer] * weight;
					average.vertexRuns[timer] += counts[i].vertexRuns[timer] * weight;
					average.triangles[timer] += counts[i].triangles[timer] * weight;
					average.pixelRuns[timer] += counts[i].pixelRuns[timer] * weight;
				}
			}
			return average;
		}

	private:
		static_assert(kTimerFrames % 2 == 0);

		static bool IsCounting(std::size_t a_frame)
		{
			return a_frame % 2 != 0;
		}

		static bool CreateInterval(bool a_counting, TimerInterval& a_interval)
		{
			if (a_counting) {
				return CreateQuery(D3D11_QUERY_PIPELINE_STATISTICS, a_interval.statistics);
			}
			return CreateQuery(D3D11_QUERY_TIMESTAMP, a_interval.begin) && CreateQuery(D3D11_QUERY_TIMESTAMP, a_interval.end);
		}

		static bool CreateQuery(D3D11_QUERY a_type, winrt::com_ptr<ID3D11Query>& a_query)
		{
			const D3D11_QUERY_DESC desc{ a_type, 0 };
			if (FAILED(globals::d3d::device->CreateQuery(&desc, a_query.put()))) {
				return false;
			}
			Util::SetResourceName(a_query.get(), "TreeInstancing::Timer");
			return true;
		}

		static bool ReadFrame(const TimerFrame& a_frame, const D3D11_QUERY_DATA_TIMESTAMP_DISJOINT& a_disjoint, TimerSample& a_sample)
		{
			if (a_frame.failed || a_disjoint.Disjoint || a_disjoint.Frequency == 0) {
				return false;
			}
			for (std::size_t i = 0; i < a_frame.used; ++i) {
				const auto& interval = a_frame.intervals[i];
				std::uint64_t begin = 0;
				std::uint64_t end = 0;
				if (globals::d3d::context->GetData(interval.begin.get(), &begin, sizeof(begin), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
					return false;
				}
				if (globals::d3d::context->GetData(interval.end.get(), &end, sizeof(end), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
					return false;
				}
				if (end < begin) {
					return false;
				}
				a_sample.gpu[interval.timer] += static_cast<float>(static_cast<double>(end - begin) * 1000.0 / static_cast<double>(a_disjoint.Frequency));
				a_sample.cpu[interval.timer] += interval.cpuMs;
			}
			return true;
		}

		static bool ReadCounts(const TimerFrame& a_frame, CountSample& a_sample)
		{
			if (a_frame.failed) {
				return false;
			}
			for (std::size_t i = 0; i < a_frame.used; ++i) {
				const auto& interval = a_frame.intervals[i];
				D3D11_QUERY_DATA_PIPELINE_STATISTICS data{};
				if (globals::d3d::context->GetData(interval.statistics.get(), &data, sizeof(data), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
					return false;
				}
				a_sample.vertices[interval.timer] += static_cast<float>(data.IAVertices);
				a_sample.vertexRuns[interval.timer] += static_cast<float>(data.VSInvocations);
				a_sample.triangles[interval.timer] += static_cast<float>(data.CPrimitives);
				a_sample.pixelRuns[interval.timer] += static_cast<float>(data.PSInvocations);
			}
			return true;
		}

		void StoreFrame(const TimerFrame& a_frame, const D3D11_QUERY_DATA_TIMESTAMP_DISJOINT& a_disjoint)
		{
			if (IsCounting(readFrame)) {
				CountSample sample;
				if (ReadCounts(a_frame, sample)) {
					counts[nextCount] = sample;
					nextCount = (nextCount + 1) % kTimerSamples;
					countCount = std::min(countCount + 1, kTimerSamples);
				}
				return;
			}
			TimerSample sample;
			sample.batched = a_frame.batched;
			if (ReadFrame(a_frame, a_disjoint, sample)) {
				samples[nextSample] = sample;
				nextSample = (nextSample + 1) % kTimerSamples;
				sampleCount = std::min(sampleCount + 1, kTimerSamples);
			}
		}

		void Collect()
		{
			while (pendingFrames > 0) {
				const auto& frame = frames[readFrame];
				D3D11_QUERY_DATA_TIMESTAMP_DISJOINT disjoint{};
				if (globals::d3d::context->GetData(frame.disjoint.get(), &disjoint, sizeof(disjoint), D3D11_ASYNC_GETDATA_DONOTFLUSH) != S_OK) {
					return;
				}
				StoreFrame(frame, disjoint);
				readFrame = (readFrame + 1) % kTimerFrames;
				--pendingFrames;
			}
		}

		std::array<TimerFrame, kTimerFrames> frames{};
		std::array<TimerSample, kTimerSamples> samples{};
		std::array<CountSample, kTimerSamples> counts{};
		std::size_t writeFrame = 0;
		std::size_t readFrame = 0;
		std::size_t pendingFrames = 0;
		std::size_t nextSample = 0;
		std::size_t sampleCount = 0;
		std::size_t nextCount = 0;
		std::size_t countCount = 0;
		std::uint32_t hold = 0;
		DWORD thread = 0;
		bool recording = false;
	};

	PassTimers passTimers;

	void DrawTimerRow(const char* a_label, const std::array<float, kTimerCount>& a_times, std::size_t a_first)
	{
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		ImGui::TextUnformatted(a_label);
		for (std::size_t view = 0; view < kTimedViews; ++view) {
			ImGui::TableSetColumnIndex(static_cast<int>(view) + 1);
			ImGui::Text(T(TKEY("milliseconds"), "%.2f ms"), a_times[a_first + view]);
		}
	}

	void DrawCountRow(const char* a_label, const std::array<float, kTimerCount>& a_counts, std::size_t a_first)
	{
		ImGui::TableNextRow();
		ImGui::TableSetColumnIndex(0);
		ImGui::TextUnformatted(a_label);
		for (std::size_t view = 0; view < kTimedViews; ++view) {
			ImGui::TableSetColumnIndex(static_cast<int>(view) + 1);
			ImGui::Text(T(TKEY("thousands"), "%.1f K"), a_counts[a_first + view] / 1000.0f);
		}
	}

	class ScopedPassTimer
	{
	public:
		explicit ScopedPassTimer(std::size_t a_timer) :
			interval(passTimers.Begin(a_timer))
		{
			if (interval != PassTimers::kNoInterval) {
				start = TimerClock::now();
			}
		}

		~ScopedPassTimer()
		{
			if (interval != PassTimers::kNoInterval) {
				passTimers.End(interval, std::chrono::duration<float, std::milli>(TimerClock::now() - start).count());
			}
		}

		ScopedPassTimer(const ScopedPassTimer&) = delete;
		ScopedPassTimer& operator=(const ScopedPassTimer&) = delete;

	private:
		std::size_t interval;
		TimerClock::time_point start{};
	};

	bool IsSun(RE::BSShadowLight* a_light)
	{
		return a_light && *reinterpret_cast<std::uintptr_t*>(a_light) == RE::VTABLE_BSShadowDirectionalLight[0].address();
	}

	constexpr std::uint32_t kUtilityTechniqueStart = 0x2B;  // a Utility technique is its descriptor plus this

	// Sort keys: distance in the high half, index in the low half
	std::vector<std::uint64_t> groupOrder;
	std::vector<std::uint64_t> splitOrder;
	std::vector<std::uint64_t> memberOrder;

	// Maps floats to integers that sort the same way
	std::uint32_t OrderedBits(float a_value)
	{
		const auto bits = std::bit_cast<std::uint32_t>(a_value);
		if (bits & 0x80000000u) {
			return ~bits;
		}
		return bits | 0x80000000u;
	}

	std::uint64_t OrderKey(std::uint32_t a_distance, std::uint32_t a_index)
	{
		return static_cast<std::uint64_t>(a_distance) << 32 | a_index;
	}

	float RowLength(const float* a_viewProj, std::size_t a_row)
	{
		const float* row = a_viewProj + a_row * 4;
		return std::sqrt(row[0] * row[0] + row[1] * row[1] + row[2] * row[2]);
	}

	bool IsPerspective(const float* a_viewProj)
	{
		return RowLength(a_viewProj, 3) > 0.5f;
	}

	float ClipRow(const float* a_viewProj, std::size_t a_row, const RE::NiPoint3& a_offset)
	{
		const float* row = a_viewProj + a_row * 4;
		return row[0] * a_offset.x + row[1] * a_offset.y + row[2] * a_offset.z + row[3];
	}

	bool IsCutout(std::uint32_t a_technique, bool a_alphaTest)
	{
		return a_alphaTest || ((a_technique - kUtilityTechniqueStart) & Bit(UtilityFlags::AlphaTest)) != 0;
	}

	// Distance from the light in game units, for splitting static groups
	float LightDepth(const RE::NiPoint3& a_offset, std::uint32_t a_technique)
	{
		const auto* viewProj = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraViewProj());
		const float z = ClipRow(viewProj, 2, a_offset);
		if ((a_technique - kUtilityTechniqueStart) & Bit(UtilityFlags::RenderShadowmapPb)) {
			const float x = ClipRow(viewProj, 0, a_offset);
			const float y = ClipRow(viewProj, 1, a_offset);
			return std::sqrt(x * x + y * y + z * z);
		}
		if (IsPerspective(viewProj)) {
			return ClipRow(viewProj, 3, a_offset);
		}
		return z / RowLength(viewProj, 2);
	}

	float SplitDistance(float a_first, std::uint32_t a_technique)
	{
		const auto* viewProj = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraViewProj());
		if (((a_technique - kUtilityTechniqueStart) & Bit(UtilityFlags::RenderShadowmapPb)) || IsPerspective(viewProj)) {
			return std::max(a_first, kSplitStart) * kSplitRatio;
		}
		return a_first + kSplitLength;
	}

	// Cheaper than LightDepth and in no particular unit, for sorting only
	float LightDistance(const RE::NiPoint3& a_offset, std::uint32_t a_technique)
	{
		const auto* viewProj = reinterpret_cast<const float*>(&globals::game::frameBufferCached.GetCameraViewProj());
		const float z = ClipRow(viewProj, 2, a_offset);
		if (!((a_technique - kUtilityTechniqueStart) & Bit(UtilityFlags::RenderShadowmapPb))) {
			return z;
		}
		const float x = ClipRow(viewProj, 0, a_offset);
		const float y = ClipRow(viewProj, 1, a_offset);
		return x * x + y * y + z * z;
	}

	std::uint32_t PassOrder(const RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_light)
	{
		const auto offset = a_pass->geometry->world.translate - globals::game::shadowState->GetRuntimeData().posAdjust.getEye();
		if (a_light) {
			return OrderedBits(LightDistance(offset, a_technique));
		}
		return OrderedBits(offset.x * offset.x + offset.y * offset.y + offset.z * offset.z);
	}

	bool HasColorTarget()
	{
		const auto& runtime = globals::game::shadowState->GetRuntimeData();
		if (runtime.cubeMapRenderTarget != static_cast<std::uint32_t>(RE::RENDER_TARGET_CUBEMAP::kNONE)) {
			return true;
		}
		return std::ranges::any_of(runtime.renderTargets, [](auto a_target) { return a_target != RE::RENDER_TARGET::kNONE; });
	}

	// Depth test and write with no blending or stencil: any draw order gives the same result
	bool IsPlainDepth(const auto& a_state)
	{
		return a_state.depthMode == static_cast<std::uint32_t>(RE::BSGraphics::DepthStencilDepthMode::kTestWrite) && a_state.stencilMode == 0 && a_state.alphaBlendMode == 0 && a_state.alphaToCoverage == 0;
	}

	std::uint64_t Mix(std::uint64_t a_hash, std::uint64_t a_value)
	{
		a_hash = (a_hash ^ a_value) * 0x9e3779b97f4a7c15ull;
		return a_hash ^ (a_hash >> 32);
	}

	std::uint64_t Pack(float a_low, float a_high)
	{
		return std::bit_cast<std::uint32_t>(a_low) | static_cast<std::uint64_t>(std::bit_cast<std::uint32_t>(a_high)) << 32;
	}

	std::uint64_t HashConstants(const void* a_data, std::size_t a_bytes)
	{
		std::uint64_t hash = a_bytes;
		const auto* bytes = static_cast<const std::uint8_t*>(a_data);
		for (std::size_t i = 0; i + sizeof(std::uint64_t) <= a_bytes; i += sizeof(std::uint64_t)) {
			std::uint64_t word;
			std::memcpy(&word, bytes + i, sizeof(word));
			hash = Mix(hash, word);
		}
		return hash;
	}

	// Leaf meshes are split into chunks of nearby leaf cards, and the main pass draws only the chunks the depth
	// prepass does not hide.
	using Position = std::array<float, 3>;

	struct MeshChunk
	{
		Position center{};
		Position extent{};
		float sway = 0.0f;  // how far the wind can move its vertices, per unit of wind strength
		std::uint32_t startIndex = 0;
		std::uint32_t indexCount = 0;
	};

	struct LeafCard
	{
		Position center{};
		std::vector<std::uint32_t> triangles;
	};

	constexpr std::size_t kTrianglesPerChunk = 384;
	constexpr std::size_t kMaxChunks = 32;

	std::uint32_t FindRoot(std::vector<std::uint32_t>& a_parents, std::uint32_t a_index)
	{
		while (a_parents[a_index] != a_index) {
			a_parents[a_index] = a_parents[a_parents[a_index]];
			a_index = a_parents[a_index];
		}
		return a_index;
	}

	// Triangles joined by vertices at the same position form one card, which is never split
	std::vector<LeafCard> FindLeafCards(const std::vector<Position>& a_positions, const std::vector<std::uint16_t>& a_indices)
	{
		std::vector<std::uint32_t> parents(a_positions.size());
		std::vector<std::uint32_t> order(a_positions.size());
		std::iota(parents.begin(), parents.end(), 0u);
		std::iota(order.begin(), order.end(), 0u);
		std::ranges::sort(order, [&a_positions](std::uint32_t a_left, std::uint32_t a_right) { return a_positions[a_left] < a_positions[a_right]; });
		for (std::size_t i = 1; i < order.size(); ++i) {
			if (a_positions[order[i]] == a_positions[order[i - 1]]) {
				parents[FindRoot(parents, order[i])] = FindRoot(parents, order[i - 1]);
			}
		}
		for (std::size_t i = 0; i + 2 < a_indices.size(); i += 3) {
			const auto root = FindRoot(parents, a_indices[i]);
			parents[FindRoot(parents, a_indices[i + 1])] = root;
			parents[FindRoot(parents, a_indices[i + 2])] = root;
		}

		std::vector<LeafCard> cards;
		std::vector<std::uint32_t> cardOf(a_positions.size(), std::numeric_limits<std::uint32_t>::max());
		for (std::size_t i = 0; i + 2 < a_indices.size(); i += 3) {
			auto& index = cardOf[FindRoot(parents, a_indices[i])];
			if (index == std::numeric_limits<std::uint32_t>::max()) {
				index = static_cast<std::uint32_t>(cards.size());
				cards.emplace_back();
			}
			auto& card = cards[index];
			card.triangles.push_back(static_cast<std::uint32_t>(i / 3));
			for (std::size_t corner = 0; corner < 3; ++corner) {
				for (std::size_t axis = 0; axis < 3; ++axis) {
					card.center[axis] += a_positions[a_indices[i + corner]][axis];
				}
			}
		}
		for (auto& card : cards) {
			for (auto& value : card.center) {
				value /= static_cast<float>(card.triangles.size() * 3);
			}
		}
		return cards;
	}

	// Halves the cards along their widest axis until a_parts are left
	void SplitCards(std::span<const LeafCard*> a_cards, std::size_t a_parts, std::vector<std::vector<std::uint32_t>>& a_chunks)
	{
		if (a_parts > 1 && a_cards.size() > 1) {
			Position low = a_cards.front()->center;
			Position high = low;
			std::size_t total = 0;
			for (const auto* card : a_cards) {
				for (std::size_t axis = 0; axis < 3; ++axis) {
					low[axis] = std::min(low[axis], card->center[axis]);
					high[axis] = std::max(high[axis], card->center[axis]);
				}
				total += card->triangles.size();
			}
			std::size_t widest = 0;
			for (std::size_t axis = 1; axis < 3; ++axis) {
				if (high[axis] - low[axis] > high[widest] - low[widest]) {
					widest = axis;
				}
			}
			std::ranges::stable_sort(a_cards, [widest](const LeafCard* a_left, const LeafCard* a_right) { return a_left->center[widest] < a_right->center[widest]; });
			std::size_t split = 0;
			std::size_t taken = 0;
			while (split + 1 < a_cards.size() && (split == 0 || taken * 2 < total)) {
				taken += a_cards[split]->triangles.size();
				++split;
			}
			SplitCards(a_cards.first(split), a_parts / 2, a_chunks);
			SplitCards(a_cards.subspan(split), a_parts / 2, a_chunks);
			return;
		}
		auto& triangles = a_chunks.emplace_back();
		for (const auto* card : a_cards) {
			triangles.insert(triangles.end(), card->triangles.begin(), card->triangles.end());
		}
		std::ranges::sort(triangles);
	}

	std::vector<MeshChunk> SplitMesh(const std::vector<Position>& a_positions, const std::vector<float>& a_sway, std::vector<std::uint16_t>& a_indices)
	{
		const auto cards = FindLeafCards(a_positions, a_indices);
		std::vector<const LeafCard*> order;
		for (const auto& card : cards) {
			order.push_back(&card);
		}
		const auto parts = std::min(std::bit_floor(std::max<std::size_t>(a_indices.size() / 3 / kTrianglesPerChunk, 1)), kMaxChunks);
		std::vector<std::vector<std::uint32_t>> parted;
		SplitCards(order, parts, parted);

		std::vector<MeshChunk> chunks;
		std::vector<std::uint16_t> sorted;
		sorted.reserve(a_indices.size());
		for (const auto& triangles : parted) {
			MeshChunk chunk;
			Position low;
			Position high;
			low.fill(std::numeric_limits<float>::max());
			high.fill(std::numeric_limits<float>::lowest());
			chunk.startIndex = static_cast<std::uint32_t>(sorted.size());
			chunk.indexCount = static_cast<std::uint32_t>(triangles.size() * 3);
			for (const auto triangle : triangles) {
				for (std::size_t corner = 0; corner < 3; ++corner) {
					const auto index = a_indices[static_cast<std::size_t>(triangle) * 3 + corner];
					sorted.push_back(index);
					chunk.sway = std::max(chunk.sway, a_sway[index]);
					for (std::size_t axis = 0; axis < 3; ++axis) {
						low[axis] = std::min(low[axis], a_positions[index][axis]);
						high[axis] = std::max(high[axis], a_positions[index][axis]);
					}
				}
			}
			for (std::size_t axis = 0; axis < 3; ++axis) {
				chunk.center[axis] = (low[axis] + high[axis]) * 0.5f;
				chunk.extent[axis] = (high[axis] - low[axis]) * 0.5f;
			}
			chunks.push_back(chunk);
		}
		a_indices = std::move(sorted);
		return chunks;
	}

	constexpr UINT kChunkSlot = 8;            // Mirrors register(b8) in TreeInstancing.hlsli
	constexpr UINT kVisibleSlot = 95;         // Mirrors register(t95) in TreeInstancing.hlsli
	constexpr std::uint32_t kChunkRows = 16;  // one chunk's constants; constant buffer offsets step by 16 rows
	constexpr std::uint32_t kChunkCapacity = 2048;
	constexpr std::uint32_t kChunkMemberCapacity = 2048;
	constexpr std::uint32_t kVisibleCapacity = 65536;
	constexpr std::uint32_t kArgumentBytes = 20;
	constexpr std::uint32_t kChunkedMeshFrames = 1200;  // how long an unused split mesh is kept
	constexpr float kChunkPadding = 2.0f;               // game units added around every chunk
	constexpr float kMaxWorldError = 1.0f;              // game units a drawn tree may be from where it was culled

	struct SplitResult
	{
		std::vector<MeshChunk> chunks;
		std::vector<std::uint16_t> indices;
	};

	struct ChunkedMesh
	{
		winrt::com_ptr<ID3D11Buffer> sourceIndices;  // held, so its address cannot be reused while it keys the map
		winrt::com_ptr<ID3D11Buffer> indices;
		std::future<SplitResult> pending;
		std::vector<MeshChunk> chunks;
		std::uint64_t vertexDesc = 0;
		std::uint32_t indexCount = 0;
		std::uint32_t lastFrame = 0;
	};

	// Mirrors Chunk in CullChunksCS.hlsl
	struct ChunkRecord
	{
		Position center{};
		std::uint32_t firstMember = 0;
		Position extent{};
		std::uint32_t memberCount = 0;
		float sway = 0.0f;
		std::uint32_t firstVisible = 0;
		std::uint32_t indexCount = 0;
		std::uint32_t startIndex = 0;
	};
	static_assert(sizeof(ChunkRecord) == 48);

	// Mirrors Member in CullChunksCS.hlsl
	struct ChunkMember
	{
		std::array<std::array<float, 4>, 4> clip{};
		float wind = 0.0f;
		float padding = 0.0f;
	};
	static_assert(sizeof(ChunkMember) == 72);

	// Mirrors CullParams in CullChunksCS.hlsl
	struct alignas(16) ChunkParams
	{
		float pyramidWidth = 0.0f;
		float pyramidHeight = 0.0f;
		std::uint32_t pyramidMips = 0;
		std::uint32_t chunkCount = 0;
	};

	struct ChunkPlan
	{
		const ChunkedMesh* mesh = nullptr;
		std::uint32_t firstChunk = 0;
		std::uint32_t firstMember = 0;
		std::uint32_t memberCount = 0;
	};

	std::unordered_map<const void*, ChunkedMesh> chunkedMeshes;
	std::vector<ChunkPlan> chunkPlans;
	std::vector<ChunkRecord> chunkRecords;
	std::vector<ChunkMember> chunkMembers;
	std::vector<std::array<std::array<float, 4>, 3>> chunkWorlds;
	std::array<float, 16> chunkViewProj{};
	std::unique_ptr<Buffer> chunkBuffer;
	std::unique_ptr<Buffer> chunkMemberBuffer;
	std::unique_ptr<Buffer> chunkArguments;
	std::unique_ptr<Buffer> chunkVisible;
	std::unique_ptr<ConstantBuffer> chunkParams;
	winrt::com_ptr<ID3D11ComputeShader> cullChunksCS;
	bool cullChunksFailed = false;
	std::uint32_t pyramidFrame = std::numeric_limits<std::uint32_t>::max();
	bool batchStatics = true;  // off on alternate frames while the Debug section compares the two

	// Why a group's hidden leaves were or were not skipped
	enum class SkipResult : std::uint8_t
	{
		Drawn,
		TooFew,
		MeshNotReady,
		NoWind,
		NoPyramid,
		DrawDiffers,
		Moved,
		DepthState,
		Viewport,
		Count
	};
	std::array<std::uint32_t, static_cast<std::size_t>(SkipResult::Count)> skipResults{};
	std::array<std::uint32_t, static_cast<std::size_t>(SkipResult::Count)> lastSkipResults{};

	bool Report(SkipResult a_result)
	{
		++skipResults[static_cast<std::size_t>(a_result)];
		return a_result == SkipResult::Drawn;
	}

	void ReleaseChunks()
	{
		chunkedMeshes.clear();
		chunkPlans.clear();
		chunkBuffer = nullptr;
		chunkMemberBuffer = nullptr;
		chunkArguments = nullptr;
		chunkVisible = nullptr;
		chunkParams = nullptr;
		pyramidFrame = std::numeric_limits<std::uint32_t>::max();
	}

	void CreateChunkResources()
	{
		const auto createRecords = [](const D3D11_BUFFER_DESC& a_desc, UINT a_count, const char* a_name) {
			auto buffer = std::make_unique<Buffer>(a_desc, nullptr, a_name);
			D3D11_SHADER_RESOURCE_VIEW_DESC view{};
			view.Format = DXGI_FORMAT_UNKNOWN;
			view.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
			view.Buffer.NumElements = a_count;
			buffer->CreateSRV(view);
			return buffer;
		};
		chunkBuffer = createRecords(StructuredBufferDesc<ChunkRecord>(static_cast<std::uint64_t>(kChunkCapacity), false, true), kChunkCapacity, "TreeInstancing::Chunks");
		chunkMemberBuffer = createRecords(StructuredBufferDesc<ChunkMember>(static_cast<std::uint64_t>(kChunkMemberCapacity), false, true), kChunkMemberCapacity, "TreeInstancing::ChunkMembers");
		chunkParams = std::make_unique<ConstantBuffer>(ConstantBufferDesc<ChunkParams>(), "TreeInstancing::ChunkParams");

		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = kChunkCapacity * kArgumentBytes;
		desc.Usage = D3D11_USAGE_DEFAULT;
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS;
		desc.MiscFlags = D3D11_RESOURCE_MISC_DRAWINDIRECT_ARGS | D3D11_RESOURCE_MISC_BUFFER_ALLOW_RAW_VIEWS;
		chunkArguments = std::make_unique<Buffer>(desc, nullptr, "TreeInstancing::ChunkArguments");
		D3D11_UNORDERED_ACCESS_VIEW_DESC uav{};
		uav.Format = DXGI_FORMAT_R32_TYPELESS;
		uav.ViewDimension = D3D11_UAV_DIMENSION_BUFFER;
		uav.Buffer.NumElements = desc.ByteWidth / sizeof(std::uint32_t);
		uav.Buffer.Flags = D3D11_BUFFER_UAV_FLAG_RAW;
		chunkArguments->CreateUAV(uav);

		desc.ByteWidth = kVisibleCapacity * sizeof(std::uint32_t);
		desc.BindFlags = D3D11_BIND_UNORDERED_ACCESS | D3D11_BIND_SHADER_RESOURCE;
		desc.MiscFlags = 0;
		chunkVisible = std::make_unique<Buffer>(desc, nullptr, "TreeInstancing::ChunkVisible");
		uav.Format = DXGI_FORMAT_R32_UINT;
		uav.Buffer.NumElements = kVisibleCapacity;
		uav.Buffer.Flags = 0;
		chunkVisible->CreateUAV(uav);
		D3D11_SHADER_RESOURCE_VIEW_DESC srv{};
		srv.Format = DXGI_FORMAT_R32_UINT;
		srv.ViewDimension = D3D11_SRV_DIMENSION_BUFFER;
		srv.Buffer.NumElements = kVisibleCapacity;
		chunkVisible->CreateSRV(srv);
	}

	SplitResult SplitMeshAsync(std::vector<Position> a_positions, std::vector<float> a_sway, std::vector<std::uint16_t> a_indices)
	{
		SplitResult result;
		result.indices = std::move(a_indices);
		result.chunks = SplitMesh(a_positions, a_sway, result.indices);
		return result;
	}

	// Copies the mesh's vertices and indices and splits them on another thread
	bool StartSplit(const RE::BSGeometry* a_geometry, ChunkedMesh& a_mesh)
	{
		using Vertex = RE::BSGraphics::Vertex;
		const auto* data = a_geometry->GetGeometryRuntimeData().rendererData;
		const auto& counts = static_cast<const RE::BSTriShape*>(a_geometry)->GetTrishapeRuntimeData();
		const auto desc = data->vertexDesc;
		if (!data->rawVertexData || !data->rawIndexData || !desc.HasFlag(Vertex::VF_NORMAL) || !desc.HasFlag(Vertex::VF_COLORS)) {
			return false;
		}
		const std::uint32_t stride = static_cast<std::uint32_t>(std::bit_cast<std::uint64_t>(desc) & 0xF) * sizeof(float);
		const std::uint32_t normalOffset = desc.GetAttributeOffset(Vertex::VA_NORMAL);
		const std::uint32_t colorOffset = desc.GetAttributeOffset(Vertex::VA_COLOR);
		const std::uint32_t uvOffset = desc.HasFlag(Vertex::VF_UV) ? desc.GetAttributeOffset(Vertex::VA_TEXCOORD0) : 0;
		const bool full = uvOffset ? uvOffset >= 16 : desc.HasFlag(Vertex::VF_FULLPREC);
		const std::uint32_t positionBytes = full ? 12 : 8;
		if (stride < positionBytes || normalOffset < positionBytes || colorOffset < positionBytes || normalOffset + 4 > stride || colorOffset + 4 > stride) {
			return false;
		}
		D3D11_BUFFER_DESC vertexDesc{};
		reinterpret_cast<ID3D11Buffer*>(data->vertexBuffer)->GetDesc(&vertexDesc);
		D3D11_BUFFER_DESC indexDesc{};
		a_mesh.sourceIndices->GetDesc(&indexDesc);
		if (vertexDesc.ByteWidth < static_cast<std::uint32_t>(counts.vertexCount) * stride || indexDesc.ByteWidth < a_mesh.indexCount * sizeof(std::uint16_t)) {
			return false;
		}

		std::vector<std::uint16_t> indices(data->rawIndexData, data->rawIndexData + a_mesh.indexCount);
		if (std::ranges::any_of(indices, [&counts](std::uint16_t a_index) { return a_index >= counts.vertexCount; })) {
			return false;
		}
		std::vector<Position> positions(counts.vertexCount);
		std::vector<float> sway(counts.vertexCount);
		for (std::size_t i = 0; i < positions.size(); ++i) {
			const auto* vertex = data->rawVertexData + i * stride;
			if (full) {
				std::memcpy(positions[i].data(), vertex, sizeof(Position));
			} else {
				std::array<DirectX::PackedVector::HALF, 3> packed;
				std::memcpy(packed.data(), vertex, sizeof(packed));
				for (std::size_t axis = 0; axis < 3; ++axis) {
					positions[i][axis] = DirectX::PackedVector::XMConvertHalfToFloat(packed[axis]);
				}
			}
			if (!std::isfinite(positions[i][0]) || !std::isfinite(positions[i][1]) || !std::isfinite(positions[i][2])) {
				return false;
			}
			float normal = 0.0f;
			for (std::size_t axis = 0; axis < 3; ++axis) {
				normal = std::max(normal, std::abs(static_cast<float>(vertex[normalOffset + axis]) / 127.5f - 1.0f));
			}
			sway[i] = normal * static_cast<float>(vertex[colorOffset + 3]) / 255.0f * 1.101f;
		}
		a_mesh.pending = std::async(std::launch::async, SplitMeshAsync, std::move(positions), std::move(sway), std::move(indices));
		return true;
	}

	void FinishSplit(ChunkedMesh& a_mesh)
	{
		const auto result = a_mesh.pending.get();
		if (result.chunks.size() < 2) {
			return;
		}
		D3D11_BUFFER_DESC desc{};
		desc.ByteWidth = static_cast<UINT>(result.indices.size() * sizeof(std::uint16_t));
		desc.Usage = D3D11_USAGE_IMMUTABLE;
		desc.BindFlags = D3D11_BIND_INDEX_BUFFER;
		const D3D11_SUBRESOURCE_DATA init{ result.indices.data(), 0, 0 };
		if (FAILED(globals::d3d::device->CreateBuffer(&desc, &init, a_mesh.indices.put()))) {
			return;
		}
		Util::SetResourceName(a_mesh.indices.get(), "TreeInstancing::ChunkIndices");
		a_mesh.chunks = result.chunks;
	}

	const ChunkedMesh* FindChunkedMesh(const RE::BSGeometry* a_geometry, std::uint32_t a_frame, bool& a_started)
	{
		const auto* data = a_geometry->GetGeometryRuntimeData().rendererData;
		if (!data->vertexBuffer || !data->indexBuffer) {
			return nullptr;
		}
		const auto vertexDesc = std::bit_cast<std::uint64_t>(data->vertexDesc);
		const std::uint32_t indexCount = static_cast<const RE::BSTriShape*>(a_geometry)->GetTrishapeRuntimeData().triangleCount * 3u;
		auto entry = chunkedMeshes.find(data->indexBuffer);
		if (entry == chunkedMeshes.end()) {
			if (a_started) {
				return nullptr;
			}
			a_started = true;
			entry = chunkedMeshes.try_emplace(data->indexBuffer).first;
			entry->second.sourceIndices.copy_from(reinterpret_cast<ID3D11Buffer*>(data->indexBuffer));
			entry->second.vertexDesc = vertexDesc;
			entry->second.indexCount = indexCount;
			StartSplit(a_geometry, entry->second);
		}
		auto& mesh = entry->second;
		mesh.lastFrame = a_frame;
		if (mesh.pending.valid() && mesh.pending.wait_for(std::chrono::seconds(0)) == std::future_status::ready) {
			FinishSplit(mesh);
		}
		if (!mesh.indices || mesh.vertexDesc != vertexDesc || mesh.indexCount != indexCount) {
			return nullptr;
		}
		return &mesh;
	}

	bool IsCloseWorld(const std::array<std::array<float, 4>, 3>& a_first, const float* a_second, const ChunkedMesh& a_mesh)
	{
		Position reach{};
		for (const auto& chunk : a_mesh.chunks) {
			for (std::size_t axis = 0; axis < 3; ++axis) {
				reach[axis] = std::max(reach[axis], std::abs(chunk.center[axis]) + chunk.extent[axis]);
			}
		}
		for (std::size_t row = 0; row < 3; ++row) {
			float error = std::abs(a_first[row][3] - a_second[row * 4 + 3]);
			for (std::size_t axis = 0; axis < 3; ++axis) {
				error += std::abs(a_first[row][axis] - a_second[row * 4 + axis]) * reach[axis];
			}
			if (!(error <= kMaxWorldError)) {
				return false;
			}
		}
		return true;
	}

	// True when the draw tests against the main depth buffer and a hidden pixel leaves no trace. Reverse Z's hooks report
	// the states the engine asked for, so the comparisons read the same with it on.
	bool IsMainDepthTest(ID3D11DeviceContext* a_context)
	{
		winrt::com_ptr<ID3D11DepthStencilView> view;
		a_context->OMGetRenderTargets(0, nullptr, view.put());
		if (!view) {
			return false;
		}
		winrt::com_ptr<ID3D11Resource> resource;
		view->GetResource(resource.put());
		const auto& depth = globals::game::renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		if (resource.get() != static_cast<ID3D11Resource*>(REX::W32::AsReal(depth.texture))) {
			return false;
		}

		winrt::com_ptr<ID3D11DepthStencilState> state;
		UINT stencilRef = 0;
		a_context->OMGetDepthStencilState(state.put(), &stencilRef);
		if (!state) {
			return false;
		}
		D3D11_DEPTH_STENCIL_DESC desc{};
		state->GetDesc(&desc);
		if (!desc.DepthEnable || (desc.DepthFunc != D3D11_COMPARISON_LESS && desc.DepthFunc != D3D11_COMPARISON_LESS_EQUAL && desc.DepthFunc != D3D11_COMPARISON_EQUAL)) {
			return false;
		}
		if (desc.StencilEnable && (desc.FrontFace.StencilFailOp != D3D11_STENCIL_OP_KEEP || desc.FrontFace.StencilDepthFailOp != D3D11_STENCIL_OP_KEEP || desc.BackFace.StencilFailOp != D3D11_STENCIL_OP_KEEP || desc.BackFace.StencilDepthFailOp != D3D11_STENCIL_OP_KEEP)) {
			return false;
		}

		winrt::com_ptr<ID3D11RasterizerState> raster;
		a_context->RSGetState(raster.put());
		if (!raster) {
			return false;
		}
		D3D11_RASTERIZER_DESC rasterDesc{};
		raster->GetDesc(&rasterDesc);
		return rasterDesc.DepthClipEnable && rasterDesc.DepthBias == 0 && rasterDesc.SlopeScaledDepthBias == 0.0f;
	}

	bool IsPyramidViewport(ID3D11DeviceContext* a_context)
	{
		UINT count = 1;
		D3D11_VIEWPORT viewport{};
		a_context->RSGetViewports(&count, &viewport);
		const auto scale = globals::hiZPyramid->GetUVScale();
		constexpr auto texel = static_cast<float>(HiZPyramid::kDownsampleFactor);
		return count == 1 && viewport.TopLeftX == 0.0f && viewport.TopLeftY == 0.0f && viewport.MinDepth == 0.0f && viewport.MaxDepth == 1.0f &&
		       std::abs(viewport.Width - scale.x * texel) < 0.01f && std::abs(viewport.Height - scale.y * texel) < 0.01f;
	}

	template <class T>
	bool UploadRecords(ID3D11Buffer* a_buffer, const std::vector<T>& a_records)
	{
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(globals::d3d::context->Map(a_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
			return false;
		}
		std::memcpy(mapped.pData, a_records.data(), a_records.size() * sizeof(T));
		globals::d3d::context->Unmap(a_buffer, 0);
		return true;
	}

	bool CullChunks(std::uint32_t a_frame)
	{
		// Under Reverse Z the pyramid holds reversed depths, which only a reversed camera's can be compared with
		if (ReverseZ::IsReversedUploadedProjection(globals::game::frameBufferCached.GetCameraProj()) != globals::features::reverseZ.IsActive()) {
			return false;
		}
		auto* context = globals::d3d::context;
		auto* pyramid = globals::hiZPyramid;
		if (pyramidFrame != a_frame) {
			if (!pyramid->Build(globals::d3d::device, context, true)) {
				return false;
			}
			pyramidFrame = a_frame;
		}
		auto* depth = pyramid->GetSRV();
		if (!depth || !pyramid->HasCurrentSceneDepth()) {
			return false;
		}
		if (!UploadRecords(chunkBuffer->resource.get(), chunkRecords) || !UploadRecords(chunkMemberBuffer->resource.get(), chunkMembers)) {
			return false;
		}
		const auto scale = pyramid->GetUVScale();
		const auto chunkCount = static_cast<std::uint32_t>(chunkRecords.size());
		chunkParams->Update(ChunkParams{ scale.x, scale.y, pyramid->GetMipCount(), chunkCount });

		ID3D11Buffer* params = chunkParams->CB();
		ID3D11ShaderResourceView* views[]{ chunkBuffer->srv.get(), chunkMemberBuffer->srv.get(), depth };
		ID3D11UnorderedAccessView* outputs[]{ chunkArguments->uav.get(), chunkVisible->uav.get() };
		context->CSSetShader(cullChunksCS.get(), nullptr, 0);
		context->CSSetConstantBuffers(0, 1, &params);
		context->CSSetShaderResources(0, 3, views);
		context->CSSetUnorderedAccessViews(0, 2, outputs, nullptr);
		context->Dispatch((chunkCount + 31) / 32, 1, 1);

		ID3D11ShaderResourceView* noViews[3]{};
		ID3D11UnorderedAccessView* noOutputs[2]{};
		context->CSSetUnorderedAccessViews(0, 2, noOutputs, nullptr);
		context->CSSetShaderResources(0, 3, noViews);
		context->CSSetShader(nullptr, nullptr, 0);
		return true;
	}

	void DropUnusedMeshes(std::uint32_t a_frame)
	{
		std::erase_if(chunkedMeshes, [a_frame](const auto& a_entry) { return !a_entry.second.pending.valid() && a_frame - a_entry.second.lastFrame > kChunkedMeshFrames; });
	}
}

struct TreeInstancing::Hooks
{
	static_assert(kTimedViews == kViewCount);

	struct BSShadowLight_RenderMap
	{
		static void thunk(RE::BSShadowLight* a_light, void* a_descriptor, std::uint32_t* a_count, std::uint32_t a_flags)
		{
			if (a_flags & kVolumetricPass) {
				return func(a_light, a_descriptor, a_count, a_flags);
			}
			auto& feature = globals::features::treeInstancing;
			const bool sun = IsSun(a_light);
			auto& depth = sun ? feature.cascadeDepth : feature.lightShadowDepth;
			const ScopedPassTimer timer(static_cast<std::size_t>(sun ? View::Shadow : View::LightShadow));
			feature.viewSource = a_descriptor;
			feature.OnViewEnter(depth);
			func(a_light, a_descriptor, a_count, a_flags);
			OnViewExit(depth);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Main_RenderDepth
	{
		static void thunk(bool a1, bool a2)
		{
			auto& feature = globals::features::treeInstancing;
			const ScopedPassTimer timer(static_cast<std::size_t>(View::Depth));
			feature.OnViewEnter(feature.depthPassDepth);
			func(a1, a2);
			OnViewExit(feature.depthPassDepth);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct Main_RenderWorld
	{
		static void thunk(bool a1)
		{
			auto& feature = globals::features::treeInstancing;
			const ScopedPassTimer timer(static_cast<std::size_t>(View::World));
			pyramidFrame = std::numeric_limits<std::uint32_t>::max();
			feature.OnViewEnter(feature.worldDepth);
			func(a1);
			OnViewExit(feature.worldDepth);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	// The three routines that draw a view's passes. Any of them may be the outermost one, so each is a queueing scope,
	// and everything queued is drawn when the outermost returns, still inside the view's render.
	struct BSShaderAccumulator_RenderBatches
	{
		static void thunk(void* a_accumulator, std::uint32_t a_firstPass, std::uint32_t a_lastPass, std::uint32_t a_renderFlags, int a_groupIndex)
		{
			auto& feature = globals::features::treeInstancing;
			const auto view = feature.CurrentView();
			if (!view) {
				return func(a_accumulator, a_firstPass, a_lastPass, a_renderFlags, a_groupIndex);
			}
			feature.OnScopeEnter(*view, false);
			func(a_accumulator, a_firstPass, a_lastPass, a_renderFlags, a_groupIndex);
			feature.OnScopeExit(false);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSBatchRenderer_RenderBatches
	{
		static bool thunk(void* a_renderer, std::uint32_t* a_currentPass, std::uint32_t* a_bucketIndex, void* a_passIndexList, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			const auto view = feature.CurrentView();
			if (!view) {
				return func(a_renderer, a_currentPass, a_bucketIndex, a_passIndexList, a_renderFlags);
			}
			feature.OnScopeEnter(*view, false);
			const bool result = func(a_renderer, a_currentPass, a_bucketIndex, a_passIndexList, a_renderFlags);
			feature.OnScopeExit(false);
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSShaderAccumulator_RenderPersistentPassList
	{
		static void thunk(void* a_passList, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			const auto view = feature.CurrentView();
			if (!view) {
				return func(a_passList, a_renderFlags);
			}
			feature.OnScopeEnter(*view, true);
			func(a_passList, a_renderFlags);
			feature.OnScopeExit(true);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSBatchRenderer_RenderPassImmediately
	{
		static void thunk(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
		{
			if (globals::features::treeInstancing.TryQueue(a_pass, a_technique, a_alphaTest, a_renderFlags)) {
				return;
			}
			if (globals::features::treeInstancing.IsBrokenDown(a_pass)) {
				return globals::features::treeInstancing.DrawBrokenDown(a_pass, a_technique, a_alphaTest, a_renderFlags);
			}
			func(a_pass, a_technique, a_alphaTest, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSUtilityShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.active.group && !feature.active.geometrySet && a_pass == feature.active.pass && feature.scopeView != View::World) {
				return feature.SetupUtilityGroup(a_shader, a_renderFlags);
			}
			func(a_shader, a_pass, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct BSLightingShader_SetupGeometry
	{
		static void thunk(RE::BSShader* a_shader, RE::BSRenderPass* a_pass, std::uint32_t a_renderFlags)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.active.group && !feature.active.geometrySet && a_pass == feature.active.pass && feature.scopeView == View::World) {
				return feature.SetupLightingGroup(a_shader, a_renderFlags);
			}
			func(a_shader, a_pass, a_renderFlags);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_DrawIndexed
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
		{
			// The detour is on the runtime's own function, so other plugins' devices draw through it too, on any thread.
			// The held rows go up on the game's context, which only its own draws may use
			if (a_context != globals::d3d::context) {
				func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
				return;
			}
			auto& feature = globals::features::treeInstancing;
			if (feature.active.geometrySet) {
				if (feature.OnDrawIndexed(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation)) {
					return;
				}
				feature.UploadHeldRows();
			}
			func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_Map
	{
		static HRESULT thunk(ID3D11DeviceContext* a_context, ID3D11Resource* a_resource, UINT a_subresource, D3D11_MAP a_type, UINT a_flags, D3D11_MAPPED_SUBRESOURCE* a_mapped)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.intercept.active && a_context == globals::d3d::context && feature.OnMap(a_resource, a_mapped)) {
				return S_OK;
			}
			return func(a_context, a_resource, a_subresource, a_type, a_flags, a_mapped);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct ID3D11DeviceContext_Unmap
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Resource* a_resource, UINT a_subresource)
		{
			auto& feature = globals::features::treeInstancing;
			if (feature.intercept.active && a_context == globals::d3d::context && feature.OnUnmap(a_resource)) {
				return;
			}
			func(a_context, a_resource, a_subresource);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};
};

std::optional<TreeInstancing::View> TreeInstancing::CurrentView() const
{
	if (!InAnyView() || GetCurrentThreadId() != renderThread) {
		return std::nullopt;
	}
	if (cascadeDepth) {
		return View::Shadow;
	}
	if (lightShadowDepth) {
		return View::LightShadow;
	}
	if (depthPassDepth) {
		return View::Depth;
	}
	// The deferred world pass: Deferred marks the world render it wraps
	if (globals::state->inWorld) {
		return View::World;
	}
	return std::nullopt;
}

bool TreeInstancing::IsViewEnabled(View a_view) const
{
	if (!settings.Enabled || !loaded || !hooksInstalled || !resourcesReady || shaderUnavailable[KindOf(a_view)] ||
		!globals::shaderCache->IsEnabled() || !globals::game::tes) {
		return false;
	}
	// Interior Sun swaps the pixel shader per draw while it draws the interior sun's cascades, so interiors group only
	// in the shadow maps of local lights
	switch (a_view) {
	case View::Shadow:
		return settings.Shadows && !globals::game::tes->interiorCell && !SunCascades::Draining();
	case View::LightShadow:
		return settings.LightShadows;
	case View::Depth:
		return settings.DepthPrepass && !globals::game::tes->interiorCell;
	case View::World:
		return settings.MainPass && !globals::game::tes->interiorCell;
	default:
		return false;
	}
}

void TreeInstancing::OnViewEnter(std::uint32_t& a_depth)
{
	if (a_depth++ == 0) {
		renderThread = GetCurrentThreadId();
	}
}

void TreeInstancing::OnViewExit(std::uint32_t& a_depth)
{
	if (a_depth > 0) {
		--a_depth;
	}
}

void TreeInstancing::OnScopeEnter(View a_view, bool a_persistent)
{
	// Persistent pass lists hold alpha-blended groups, which must draw over the opaque passes already queued
	if (a_persistent && scopeDepth > 0 && !IsShadowView(scopeView)) {
		Flush();
	}
	if (scopeDepth++ == 0) {
		scopeView = a_view;
		++scopeIndex;
		scopeEnabled = IsViewEnabled(a_view);
		scopeStatics = settings.AllStatics && batchStatics && IsShadowView(a_view);
	}
	if (a_persistent) {
		++persistentDepth;
	}
}

void TreeInstancing::OnScopeExit(bool a_persistent)
{
	if (a_persistent && persistentDepth > 0) {
		--persistentDepth;
	}
	if (scopeDepth > 0 && --scopeDepth == 0) {
		Flush();
		scopeEnabled = false;
	}
}

TreeInstancing::Key TreeInstancing::MakeKey(const RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags, const EntryState& a_entry, bool a_isStatic) const
{
	const auto* property = a_pass->shaderProperty;
	const auto* geometry = a_pass->geometry;
	const auto& data = geometry->GetGeometryRuntimeData();
	const auto type = geometry->GetType();
	const auto lodMode = std::bit_cast<std::uint8_t>(a_pass->LODMode);
	const std::uint32_t noBlend = globals::state->permutationData.ExtraFeatureDescriptor & kTerrainNoBlend;

	// Everything the engine reads from the pass, its property and its geometry while it sets the pass up, other than
	// what is per instance
	Key key{};
	key[0] = reinterpret_cast<std::uintptr_t>(a_pass->shader);
	key[1] = reinterpret_cast<std::uintptr_t>(data.rendererData);
	key[2] = reinterpret_cast<std::uintptr_t>(property->material);
	key[3] = a_technique | static_cast<std::uint64_t>(a_renderFlags) << 32;
	key[4] = a_entry.cullMode | static_cast<std::uint64_t>(a_entry.fillMode) << 8 | static_cast<std::uint64_t>(a_entry.depthBiasMode) << 16 |
	         static_cast<std::uint64_t>(a_entry.depthMode) << 24 | static_cast<std::uint64_t>(a_entry.stencilMode) << 32 | static_cast<std::uint64_t>(a_entry.stencilRef) << 48;
	key[5] = a_entry.alphaBlendMode | static_cast<std::uint64_t>(a_entry.alphaToCoverage) << 8 | static_cast<std::uint64_t>(a_entry.alphaBlendWriteMode) << 16 |
	         static_cast<std::uint64_t>(a_entry.alphaTestEnabled) << 32 | static_cast<std::uint64_t>(a_alphaTest) << 33;
	key[6] = static_cast<std::uint64_t>(property->flags.underlying());
	key[7] = lodMode | static_cast<std::uint64_t>(a_pass->accumulationHint) << 8 | static_cast<std::uint64_t>(a_pass->extraParam) << 16 |
	         static_cast<std::uint64_t>(type.underlying()) << 24;
	if (const auto* alphaProperty = static_cast<const RE::NiAlphaProperty*>(data.alphaProperty.get())) {
		key[8] = alphaProperty->alphaFlags | static_cast<std::uint64_t>(alphaProperty->alphaThreshold) << 16 | 1ull << 24;
	}
	const float fade = a_pass->LODMode.singleLevel && property->fadeNode ? property->fadeNode->GetRuntimeData().currentFade : 1.0f;
	key[9] = Pack(property->alpha, fade);
	key[10] = static_cast<const RE::BSTriShape*>(geometry)->GetTrishapeRuntimeData().triangleCount | static_cast<std::uint64_t>(noBlend) << 32;
	if (a_pass->shader->shaderType.get() == RE::BSShader::Type::Lighting) {
		const auto* lightingProperty = static_cast<const RE::BSLightingShaderProperty*>(property);
		if (const auto* emissive = lightingProperty->emissiveColor) {
			key[11] = Pack(emissive->red, emissive->green);
			key[12] = Pack(emissive->blue, lightingProperty->emissiveMult);
		}
		key[13] = Pack(lightingProperty->specularLODFade, lightingProperty->envmapLODFade);
		key[14] = a_pass->numLights | static_cast<std::uint64_t>(a_pass->numShadowLights) << 8;
		if (a_pass->sceneLights) {
			for (std::uint32_t i = 0; i < a_pass->numLights; ++i) {
				key[15] = Mix(key[15], reinterpret_cast<std::uintptr_t>(a_pass->sceneLights[i]));
			}
		}
		// State::UpdateLightingVariant picks the pixel shader without wetness by each object's height over the water
		const auto& wetnessEffects = globals::features::wetnessEffects;
		if (a_isStatic && wetnessEffects.loaded && wetnessEffects.IsDry(const_cast<RE::BSRenderPass*>(a_pass), a_technique - SIE::ShaderCache::LightingTechniqueStart)) {
			key[14] |= 1ull << 16;
		}
		// Snow Cover flags each object by its height over the snow line, so trees above and below it draw apart
		if (auto& snowCover = globals::features::snowCover; snowCover.loaded) {
			auto& descriptor = globals::state->permutationData.ExtraShaderDescriptor;
			const auto saved = std::exchange(descriptor, 0u);  // leaves only the snow bits to read back
			snowCover.UpdatePassFlags(a_pass);
			key[14] |= static_cast<std::uint64_t>(descriptor) << 32;
			descriptor = saved;
		}
	}
	return key;
}

bool TreeInstancing::TryQueue(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
{
	using Reason = LightingBreakdown::Reason;
	rejection = Reason::Off;
	if (!scopeEnabled || !scopeDepth || replaying || GetCurrentThreadId() != renderThread) {
		return false;
	}
	// Alpha-blended lists draw back to front. Shadow maps keep no draw order worth preserving.
	if (persistentDepth && !IsShadowView(scopeView)) {
		rejection = Reason::Unsupported;
		return false;
	}
	if (!a_pass || !a_pass->shader || !a_pass->shaderProperty || !a_pass->geometry) {
		return false;
	}
	const auto view = CurrentView();
	if (!view || *view != scopeView) {
		return false;
	}

	const bool lighting = scopeView == View::World;
	if (a_pass->shader->shaderType.get() != (lighting ? RE::BSShader::Type::Lighting : RE::BSShader::Type::Utility)) {
		return false;
	}

	auto* property = a_pass->shaderProperty;
	const bool tree = property->flags.any(PropertyFlag::kTreeAnim);
	if (!tree && HasExcludedFlag(property)) {
		// A decal blends over the surface under it, so that has to be drawn first
		if (lighting && staticsQueued && property->flags.any(PropertyFlag::kDecal, PropertyFlag::kDynamicDecal)) {
			Flush();
		}
		rejection = Reason::Unsupported;
		return false;
	}
	if (!tree && lighting && (!settings.MainPassStatics || !globals::deferred->deferredPass || !IsStaticLightingPass(a_technique))) {
		rejection = settings.MainPassStatics ? Reason::Unsupported : Reason::Off;
		return false;
	}
	// In the main pass everything that is not leaves draws with a plain vertex shader, trunks included
	const bool isStatic = !tree && (lighting || !LeafNode(a_pass));
	if (isStatic && !lighting && !scopeStatics && (scopeView == View::LightShadow || IsCutout(a_technique, a_alphaTest))) {
		return false;
	}

	auto* geometry = a_pass->geometry;
	const auto& data = geometry->GetGeometryRuntimeData();
	if (property->flags.any(PropertyFlag::kSkinned) || data.skinInstance || !data.rendererData) {
		rejection = Reason::Unsupported;
		return false;
	}
	const auto type = geometry->GetType();
	if (type != RE::BSGeometry::Type::kTriShape && type != RE::BSGeometry::Type::kMeshLODTriShape) {
		rejection = Reason::Unsupported;
		return false;
	}

	const auto meshHash = Mix(Mix(0, reinterpret_cast<std::uintptr_t>(data.rendererData)), reinterpret_cast<std::uintptr_t>(property->material));
	if (lighting) {
		const auto& skip = skips[meshHash % kSkipSize];
		if (skip.mesh == meshHash && skip.untilFrame > frameIndex) {
			rejection = skip.reason;
			return false;
		}
	}

	if (isStatic && lighting) {
		const auto& cached = StaticEntryOf(geometry);
		if (cached.geometry == geometry && static_cast<std::int32_t>(frameIndex - cached.restFrame) < 0) {
			rejection = cached.restReason;
			return false;
		}
	}

	if (isStatic && (!batchStatics || (!scopeStatics && !IsRepeated(meshHash)))) {
		rejection = Reason::Few;
		return false;
	}

	const auto entry = ReadEntryState();
	if (isStatic && (lighting ? entry.alphaBlendMode != 0 : !IsPlainDepth(entry) || HasColorTarget())) {
		rejection = Reason::Unsupported;
		return false;
	}
	const std::uint32_t noBlend = globals::state->permutationData.ExtraFeatureDescriptor & kTerrainNoBlend;

	const auto key = MakeKey(a_pass, a_technique, a_alphaTest, a_renderFlags, entry, isStatic);
	std::uint64_t hash = 0;
	for (const auto word : key) {
		hash = Mix(hash, word);
	}

	std::uint32_t groupIndex = kNone;
	for (std::size_t probe = 0; probe < 32; ++probe) {
		auto& slot = table[(hash + probe) & (kTableSize - 1)];
		if (slot.generation != generation) {
			slot = { generation, static_cast<std::uint32_t>(groups.size()) };
			auto& group = groups.emplace_back();
			group.key = key;
			group.entry = entry;
			group.meshHash = meshHash;
			group.hash = hash;
			group.technique = a_technique;
			group.renderFlags = a_renderFlags;
			group.alphaTest = a_alphaTest;
			group.isStatic = isStatic;
			group.noBlend = noBlend;
			groupIndex = slot.group;
			break;
		}
		if (groups[slot.group].key == key) {
			groupIndex = slot.group;
			break;
		}
	}
	if (groupIndex == kNone) {
		rejection = Reason::Few;
		return false;
	}

	const auto index = static_cast<std::uint32_t>(queue.size());
	queue.push_back({ a_pass, kNone });
	auto& group = groups[groupIndex];
	if (group.count++ == 0) {
		group.first = index;
	} else {
		queue[group.last].next = index;
	}
	group.last = index;
	staticsQueued |= isStatic && lighting;
	++StatsOf(scopeView).queued;
	if (isStatic && lighting && breakdown.IsRecording()) {
		breakdown.AddObject({ key });
	}
	return true;
}

LightingBreakdown::Kind TreeInstancing::KindOfPass(const RE::BSRenderPass* a_pass) const
{
	using Kind = LightingBreakdown::Kind;
	if (CurrentView() != View::World) {
		constexpr auto reflections = static_cast<std::uint32_t>(State::ExtraShaderDescriptors::IsReflections);
		return globals::state->permutationData.ExtraShaderDescriptor & reflections ? Kind::Reflection : Kind::OtherView;
	}
	const auto& flags = a_pass->shaderProperty->flags;
	if (flags.any(PropertyFlag::kLODLandscape)) {
		return Kind::LodLand;
	}
	if (flags.any(PropertyFlag::kLODObjects, PropertyFlag::kHDLODObjects, PropertyFlag::kCloudLOD)) {
		return Kind::LodObject;
	}
	if (flags.any(PropertyFlag::kMultiTextureLandscape)) {
		return Kind::Land;
	}
	if (flags.any(PropertyFlag::kDecal, PropertyFlag::kDynamicDecal)) {
		return Kind::Decal;
	}
	if (persistentDepth || globals::game::shadowState->GetRuntimeData().alphaBlendMode != 0) {
		return Kind::Blended;
	}
	if (flags.any(PropertyFlag::kSkinned) || a_pass->geometry->GetGeometryRuntimeData().skinInstance) {
		return Kind::Skinned;
	}
	if (flags.any(PropertyFlag::kTreeAnim)) {
		return Kind::Tree;
	}
	return HasExcludedFlag(a_pass->shaderProperty) ? Kind::Special : Kind::Solid;
}

bool TreeInstancing::IsBrokenDown(const RE::BSRenderPass* a_pass) const
{
	return breakdown.IsRecording() && !replaying && a_pass && a_pass->shader && a_pass->shaderProperty && a_pass->geometry &&
	       a_pass->shader->shaderType.get() == RE::BSShader::Type::Lighting && GetCurrentThreadId() == renderThread;
}

void TreeInstancing::DrawBrokenDown(RE::BSRenderPass* a_pass, std::uint32_t a_technique, bool a_alphaTest, std::uint32_t a_renderFlags)
{
	const auto reason = rejection;
	const auto kind = KindOfPass(a_pass);
	const auto type = a_pass->geometry->GetType();
	if (kind == LightingBreakdown::Kind::Solid && (type == RE::BSGeometry::Type::kTriShape || type == RE::BSGeometry::Type::kMeshLODTriShape)) {
		breakdown.AddObject({ MakeKey(a_pass, a_technique, a_alphaTest, a_renderFlags, ReadEntryState(), true) });
	}
	const auto start = TimerClock::now();
	Hooks::BSBatchRenderer_RenderPassImmediately::func(a_pass, a_technique, a_alphaTest, a_renderFlags);
	breakdown.AddDraw(kind, reason, 1, std::chrono::duration<float, std::milli>(TimerClock::now() - start).count());
}

void TreeInstancing::ClearQueue()
{
	queue.clear();
	groups.clear();
	staticsQueued = false;
	if (++generation == 0) {
		std::ranges::fill(table, Slot{});
		generation = 1;
	}
}

void TreeInstancing::DrawPass(const Group& a_group, RE::BSRenderPass* a_pass)
{
	ApplyEntryState(a_group.entry);
	auto& descriptor = globals::state->permutationData.ExtraFeatureDescriptor;
	descriptor |= a_group.noBlend;
	Hooks::BSBatchRenderer_RenderPassImmediately::func(a_pass, a_group.technique, a_group.alphaTest, a_group.renderFlags);
	descriptor &= ~kTerrainNoBlend;
}

void TreeInstancing::ReplayNative(const Group& a_group, RE::BSRenderPass* a_pass, LightingBreakdown::Reason a_reason)
{
	const auto start = TimerClock::now();
	DrawPass(a_group, a_pass);
	++StatsOf(scopeView).single;
	if (scopeView == View::World && breakdown.IsRecording()) {
		breakdown.AddDraw(a_group.isStatic ? LightingBreakdown::Kind::Solid : LightingBreakdown::Kind::Tree, a_reason, 1,
			std::chrono::duration<float, std::milli>(TimerClock::now() - start).count());
	}
}

void TreeInstancing::ReplayMember(const Group& a_group, const Member& a_member, LightingBreakdown::Reason a_reason)
{
	// Setting the pass up a first time moved its node's timer on, which would lose the tree's motion
	if (a_member.previousTimer) {
		if (auto* node = LeafNode(a_member.pass)) {
			node->GetLeafAnimRuntimeData().previousTimer = *a_member.previousTimer;
		}
	}
	ReplayNative(a_group, a_member.pass, a_reason);
}

void TreeInstancing::ReplayGroup(const Group& a_group)
{
	members.clear();
	leftovers.clear();
	memberOrder.clear();
	const bool light = IsShadowView(scopeView);
	const bool sorted = scopeView == View::Depth || (light && IsPlainDepth(a_group.entry) && !HasColorTarget());
	for (auto i = a_group.first; i != kNone; i = queue[i].next) {
		std::uint32_t distance = 0;
		if (sorted) {
			distance = PassOrder(queue[i].pass, a_group.technique, light);
		}
		memberOrder.push_back(OrderKey(distance, i));
	}
	if (sorted) {
		std::ranges::sort(memberOrder);
	}
	for (const auto key : memberOrder) {
		members.push_back({ .pass = queue[static_cast<std::uint32_t>(key)].pass });
	}
	if (scopeView == View::World && a_group.isStatic) {
		// The others are matched to the first member, so it has to be one whose own check still stands
		const auto current = std::ranges::find_if(members, [&](const Member& a_member) {
			const auto* geometry = a_member.pass->geometry;
			return IsStaticEntryCurrent(StaticEntryOf(geometry), geometry, a_group.hash, a_member.pass->shaderProperty->flags.any(PropertyFlag::kProjectedUV));
		});
		if (current != members.end()) {
			std::iter_swap(members.begin(), current);
		}
	}

	active = {};
	active.group = &a_group;
	active.pass = members.front().pass;
	const auto start = TimerClock::now();
	DrawPass(a_group, active.pass);
	const Active result = active;
	active = {};
	const auto misfit = result.variant ? LightingBreakdown::Reason::Moved : LightingBreakdown::Reason::NoShader;
	if (scopeView == View::World && breakdown.IsRecording()) {
		breakdown.AddDraw(a_group.isStatic ? LightingBreakdown::Kind::Solid : LightingBreakdown::Kind::Tree,
			result.drawn ? LightingBreakdown::Reason::Grouped : misfit, result.drawn ? result.instances : 1,
			std::chrono::duration<float, std::milli>(TimerClock::now() - start).count());
	}

	const auto kind = KindOf(scopeView);
	if (result.waiting) {
		if (!globals::shaderCache->IsCompiling() && ++waitingFlushes[kind] >= kWaitingFlushLimit && !shaderUnavailable[kind]) {
			shaderUnavailable[kind] = true;
			logger::warn("[Tree Instancing] The instanced {} shader is unavailable, those passes draw as the game draws them", kind ? "Lighting" : "Utility");
		}
	} else if (result.variant) {
		waitingFlushes[kind] = 0;
	}

	auto& stats = StatsOf(scopeView);
	if (result.drawn) {
		++stats.draws;
		stats.instances += result.instances;
		stats.mismatched += static_cast<std::uint32_t>(leftovers.size());
		for (const auto& member : leftovers) {
			ReplayMember(a_group, member, member.reason);
		}
		return;
	}
	++stats.single;
	for (std::size_t i = 1; i < members.size(); ++i) {
		ReplayMember(a_group, members[i], misfit);
	}
}

void TreeInstancing::PrepareChunks()
{
	chunkPlans.assign(groups.size(), ChunkPlan{});
	if (scopeView != View::World || !chunkVisible || cullChunksFailed) {
		return;
	}
	if (!cullChunksCS) {
		cullChunksCS.attach(static_cast<ID3D11ComputeShader*>(Util::CompileShader(L"Data\\Shaders\\TreeInstancing\\CullChunksCS.hlsl", {}, "cs_5_0")));
		if (!cullChunksCS) {
			cullChunksFailed = true;
			logger::warn("[Tree Instancing] The chunk culling shader is unavailable, grouped trees draw whole");
			return;
		}
	}

	chunkRecords.clear();
	chunkMembers.clear();
	chunkWorlds.clear();
	std::memcpy(chunkViewProj.data(), &globals::game::frameBufferCached.GetCameraViewProj(), sizeof(chunkViewProj));
	std::uint32_t visibleCount = 0;
	bool started = false;
	for (std::size_t i = 0; i < groups.size(); ++i) {
		const auto& group = groups[i];
		if (group.isStatic) {
			continue;  // only leaves are split into chunks
		}
		if (group.count < kMinLightingInstances || group.count > kWindowRows / kLightingProjectedRows) {
			Report(SkipResult::TooFew);
			continue;
		}
		const auto* mesh = FindChunkedMesh(queue[group.first].pass->geometry, frameIndex, started);
		if (!mesh) {
			Report(SkipResult::MeshNotReady);
			continue;
		}
		const auto chunkCount = static_cast<std::uint32_t>(mesh->chunks.size());
		if (chunkRecords.size() + chunkCount > kChunkCapacity || chunkMembers.size() + group.count > kChunkMemberCapacity || visibleCount + chunkCount * group.count > kVisibleCapacity) {
			break;
		}

		const auto firstMember = static_cast<std::uint32_t>(chunkMembers.size());
		for (auto member = group.first; member != kNone; member = queue[member].next) {
			const auto* pass = queue[member].pass;
			const auto* node = LeafNode(pass);
			const float scale = std::abs(pass->geometry->world.scale);
			if (!node || !(scale > 0.01f)) {
				break;
			}
			const float amplitude = std::max(node->GetLeafAnimRuntimeData().leafAmplitudeRefr, 0.0f);
			if (!std::isfinite(amplitude)) {
				break;
			}
			const auto world = PredictWorld(pass);
			ChunkMember record;
			MultiplyClip(chunkViewProj.data(), world.front().data(), record.clip.front().data());
			record.wind = amplitude;
			record.padding = kChunkPadding / scale;
			chunkMembers.push_back(record);
			chunkWorlds.push_back(world);
		}
		if (chunkMembers.size() - firstMember != group.count) {
			chunkMembers.resize(firstMember);
			chunkWorlds.resize(firstMember);
			Report(SkipResult::NoWind);
			continue;
		}

		chunkPlans[i] = { mesh, static_cast<std::uint32_t>(chunkRecords.size()), firstMember, group.count };
		for (const auto& chunk : mesh->chunks) {
			chunkRecords.push_back({ chunk.center, firstMember, chunk.extent, group.count, chunk.sway, visibleCount, chunk.indexCount, chunk.startIndex });
			visibleCount += group.count;
		}
	}
	if (chunkRecords.empty()) {
		return;
	}
	if (!CullChunks(frameIndex)) {
		Report(SkipResult::NoPyramid);
		chunkPlans.assign(groups.size(), ChunkPlan{});
	}
}

bool TreeInstancing::DrawChunks(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
{
	if (scopeView != View::World) {
		return false;
	}
	const auto& plan = chunkPlans[static_cast<std::size_t>(active.group - groups.data())];
	if (!plan.mesh) {
		return false;
	}
	if (!leftovers.empty() || active.instances != plan.memberCount || a_indexCount != plan.mesh->indexCount || a_startIndexLocation != 0 || a_baseVertexLocation != 0) {
		return Report(SkipResult::DrawDiffers);
	}
	winrt::com_ptr<ID3D11Buffer> perFrame;
	a_context->VSGetConstantBuffers(kPerFrameSlot, 1, perFrame.put());
	if (!perFrame || perFrame.get() != *globals::game::perFrame.get() ||
		std::memcmp(chunkViewProj.data(), &globals::game::frameBufferCached.GetCameraViewProj(), sizeof(chunkViewProj)) != 0) {
		return Report(SkipResult::Moved);
	}
	winrt::com_ptr<ID3D11Buffer> savedIndices;
	DXGI_FORMAT savedFormat = DXGI_FORMAT_UNKNOWN;
	UINT savedOffset = 0;
	a_context->IAGetIndexBuffer(savedIndices.put(), &savedFormat, &savedOffset);
	if (savedIndices != plan.mesh->sourceIndices || savedFormat != DXGI_FORMAT_R16_UINT || savedOffset != 0) {
		return Report(SkipResult::DrawDiffers);
	}
	for (std::uint32_t i = 0; i < active.instances; ++i) {
		const auto* row = &rows[static_cast<std::size_t>(i) * active.rowsPerInstance];
		if (!(std::abs(row[3][3]) <= chunkMembers[plan.firstMember + i].wind) || !IsCloseWorld(chunkWorlds[plan.firstMember + i], row->data(), *plan.mesh)) {
			return Report(SkipResult::Moved);
		}
	}
	if (!IsMainDepthTest(a_context)) {
		return Report(SkipResult::DepthState);
	}
	if (!IsPyramidViewport(a_context)) {
		return Report(SkipResult::Viewport);
	}

	const auto chunkCount = static_cast<std::uint32_t>(plan.mesh->chunks.size());
	const auto rowCount = active.instances * active.rowsPerInstance;
	const UINT window = (rowCount + 15) & ~15u;
	const UINT total = window + chunkCount * kChunkRows;
	auto mapType = D3D11_MAP_WRITE_NO_OVERWRITE;
	if (ringRow + total > kRingRows) {
		ringRow = 0;
		mapType = D3D11_MAP_WRITE_DISCARD;
	}
	auto* buffer = ring.get();
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (FAILED(a_context->Map(buffer, 0, mapType, 0, &mapped))) {
		return false;
	}
	auto* out = static_cast<Row*>(mapped.pData) + ringRow;
	std::memcpy(out, rows.data(), rowCount * sizeof(Row));
	for (std::uint32_t i = 0; i < chunkCount; ++i) {
		out[window + i * kChunkRows] = { std::bit_cast<float>(chunkRecords[plan.firstChunk + i].firstVisible + 1), 0.0f, 0.0f, 0.0f };
	}
	a_context->Unmap(buffer, 0);

	winrt::com_ptr<ID3D11ShaderResourceView> savedView;
	a_context->VSGetShaderResources(kVisibleSlot, 1, savedView.put());
	auto* visible = chunkVisible->srv.get();
	a_context->VSSetShaderResources(kVisibleSlot, 1, &visible);
	a_context->IASetIndexBuffer(plan.mesh->indices.get(), DXGI_FORMAT_R16_UINT, 0);
	const UINT firstRow = ringRow;
	context1->VSSetConstantBuffers1(kInstanceSlot, 1, &buffer, &firstRow, &window);
	for (std::uint32_t i = 0; i < chunkCount; ++i) {
		const UINT firstConstant = ringRow + window + i * kChunkRows;
		const UINT constantCount = kChunkRows;
		context1->VSSetConstantBuffers1(kChunkSlot, 1, &buffer, &firstConstant, &constantCount);
		a_context->DrawIndexedInstancedIndirect(chunkArguments->resource.get(), (plan.firstChunk + i) * kArgumentBytes);
	}
	ringRow += total;
	a_context->IASetIndexBuffer(savedIndices.get(), savedFormat, savedOffset);
	auto* restoredView = savedView.get();
	a_context->VSSetShaderResources(kVisibleSlot, 1, &restoredView);
	return Report(SkipResult::Drawn);
}

std::uint64_t TreeInstancing::RepeatKey(std::uint64_t a_meshHash) const
{
	auto key = Mix(a_meshHash, static_cast<std::uint64_t>(scopeView) + 1);
	if (IsShadowView(scopeView)) {
		key = Mix(key, reinterpret_cast<std::uintptr_t>(viewSource));
	}
	return key;
}

std::uint32_t TreeInstancing::MinStaticInstances() const
{
	return scopeView == View::World ? kMinLightingStaticInstances : kMinStaticInstances;
}

bool TreeInstancing::IsRepeated(std::uint64_t a_meshHash)
{
	const auto key = RepeatKey(a_meshHash);
	auto& repeat = repeats[key % kRepeatSize];
	if (repeat.mesh != key) {
		if (repeat.mesh && frameIndex - repeat.repeatFrame <= kRepeatFrames) {
			return false;
		}
		repeat = { key, scopeIndex, 0, frameIndex - kRepeatFrames - 1, frameIndex };
	}
	if (repeat.scope != scopeIndex) {
		repeat.scope = scopeIndex;
		repeat.count = 0;
	}
	if (++repeat.count >= MinStaticInstances()) {
		repeat.repeatFrame = frameIndex;
	}
	return frameIndex - repeat.repeatFrame <= kRepeatFrames && static_cast<std::int32_t>(frameIndex - repeat.restFrame) >= 0;
}

void TreeInstancing::RestShortGroups()
{
	for (const auto& group : groups) {
		if (group.isStatic && group.count < MinStaticInstances()) {
			const auto key = RepeatKey(group.meshHash);
			auto& repeat = repeats[key % kRepeatSize];
			if (repeat.mesh == key) {
				repeat.restFrame = frameIndex + kSkipFrames;
			}
		}
	}
	for (const auto& group : groups) {
		if (group.isStatic && group.count >= MinStaticInstances()) {
			const auto key = RepeatKey(group.meshHash);
			auto& repeat = repeats[key % kRepeatSize];
			if (repeat.mesh == key) {
				repeat.restFrame = frameIndex;
			}
		}
	}
}

void TreeInstancing::SplitGroups()
{
	if (!scopeStatics || HasColorTarget()) {
		return;
	}
	const auto count = groups.size();
	for (std::size_t i = 0; i < count; ++i) {
		const auto group = groups[i];
		if (!group.isStatic || group.count < kMinUtilityInstances || !IsPlainDepth(group.entry)) {
			continue;
		}
		if (scopeView == View::Shadow && !IsCutout(group.technique, group.alphaTest)) {
			continue;
		}
		splitOrder.clear();
		const auto& eye = globals::game::shadowState->GetRuntimeData().posAdjust.getEye();
		for (auto member = group.first; member != kNone; member = queue[member].next) {
			splitOrder.push_back(OrderKey(OrderedBits(LightDepth(queue[member].pass->geometry->world.translate - eye, group.technique)), member));
		}
		std::ranges::sort(splitOrder);
		auto part = static_cast<std::uint32_t>(i);
		groups[part].count = 0;
		float limit = std::numeric_limits<float>::infinity();
		for (const auto key : splitOrder) {
			const auto member = static_cast<std::uint32_t>(key);
			const float distance = LightDepth(queue[member].pass->geometry->world.translate - eye, group.technique);
			if (groups[part].count == 0) {
				limit = SplitDistance(distance, group.technique);
			}
			if (distance > limit) {
				part = static_cast<std::uint32_t>(groups.size());
				groups.push_back(group);
				groups[part].count = 0;
				limit = SplitDistance(distance, group.technique);
			}
			auto& target = groups[part];
			if (target.count++ == 0) {
				target.first = member;
			} else {
				queue[target.last].next = member;
			}
			target.last = member;
			queue[member].next = kNone;
		}
	}
}

void TreeInstancing::Flush()
{
	if (queue.empty() || replaying) {
		return;
	}
	const ScopedPassTimer timer(kTimedViews + static_cast<std::size_t>(scopeView));

	// Terrain Blending leaves its terrain depth target bound until a pass that is not terrain, and the queued ones never
	// reach the call it watches
	auto& terrainBlending = globals::features::terrainBlending;
	if (scopeView == View::Depth && terrainBlending.renderTerrainDepth) {
		terrainBlending.ResetTerrainDepth();
		terrainBlending.renderTerrainDepth = false;
	}

	replaying = true;
	const auto savedState = ReadEntryState();
	PrepareChunks();
	RestShortGroups();
	SplitGroups();
	const auto viewMinimum = scopeView == View::World ? kMinLightingInstances : kMinUtilityInstances;
	groupOrder.clear();
	for (std::uint32_t i = 0; i < groups.size(); ++i) {
		groupOrder.push_back(i);
	}
	if (scopeView != View::World && !HasColorTarget()) {
		std::size_t runStart = 0;
		for (std::uint32_t i = 0; i < groups.size(); ++i) {
			const auto& group = groups[i];
			if (!IsPlainDepth(group.entry)) {
				std::sort(groupOrder.begin() + runStart, groupOrder.begin() + i);
				runStart = static_cast<std::size_t>(i) + 1;
				continue;
			}
			std::uint32_t nearest = kNone;
			for (auto member = group.first; member != kNone; member = queue[member].next) {
				nearest = std::min(nearest, PassOrder(queue[member].pass, group.technique, IsShadowView(scopeView)));
			}
			if (scopeStatics) {
				nearest >>= 1;
				if (IsCutout(group.technique, group.alphaTest)) {
					nearest |= kCutoutOrder;
				}
			}
			groupOrder[i] = OrderKey(nearest, i);
		}
		std::sort(groupOrder.begin() + runStart, groupOrder.end());
	}
	for (const auto key : groupOrder) {
		const auto& group = groups[static_cast<std::uint32_t>(key)];
		auto minInstances = viewMinimum;
		if (group.isStatic && !scopeStatics) {
			minInstances = MinStaticInstances();
		}
		if (group.count >= minInstances && !shaderUnavailable[KindOf(scopeView)]) {
			ReplayGroup(group);
			continue;
		}
		for (auto i = group.first; i != kNone; i = queue[i].next) {
			ReplayNative(group, queue[i].pass, shaderUnavailable[KindOf(scopeView)] ? LightingBreakdown::Reason::NoShader : LightingBreakdown::Reason::Few);
		}
	}
	ApplyEntryState(savedState);
	replaying = false;
	ClearQueue();
}

void TreeInstancing::BeginIntercept(RE::BSGraphics::VertexShader* a_vertexShader, RE::BSGraphics::PixelShader* a_pixelShader)
{
	// The engine and the features inside its setup (Linear Lighting among them) write the per-geometry constants into the
	// mapped buffers, so while it runs those two buffers map to scratch and their unmaps are skipped
	intercept = {};
	const auto prepare = [](RE::BSGraphics::ConstantGroup& a_constants, std::array<float, 1024>& a_scratch, ID3D11Resource*& a_buffer, std::uint32_t& a_bytes) {
		auto* buffer = reinterpret_cast<ID3D11Buffer*>(a_constants.buffer);
		if (!buffer) {
			return;
		}
		D3D11_BUFFER_DESC desc{};
		buffer->GetDesc(&desc);
		if (desc.ByteWidth > sizeof(a_scratch)) {
			return;
		}
		a_buffer = buffer;
		a_bytes = desc.ByteWidth;
		std::memset(a_scratch.data(), 0, a_bytes);
	};
	prepare(a_vertexShader->constantBuffers[kPerGeometry], vertexScratch, intercept.vertexBuffer, intercept.vertexBytes);
	if (a_pixelShader) {
		prepare(a_pixelShader->constantBuffers[kPerGeometry], pixelScratch, intercept.pixelBuffer, intercept.pixelBytes);
	}
	intercept.active = true;
}

void TreeInstancing::UploadIntercepted(ID3D11Resource* a_buffer, const std::array<float, 1024>& a_scratch, std::uint32_t a_bytes)
{
	D3D11_MAPPED_SUBRESOURCE mapped{};
	if (SUCCEEDED(globals::d3d::context->Map(a_buffer, 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped))) {
		std::memcpy(mapped.pData, a_scratch.data(), a_bytes);
		globals::d3d::context->Unmap(a_buffer, 0);
	}
}

void TreeInstancing::UploadHeldRows()
{
	if (scopeView == View::World || !intercept.vertexMapped) {
		return;
	}
	intercept.vertexMapped = false;
	UploadIntercepted(intercept.vertexBuffer, vertexScratch, intercept.vertexBytes);
}

void TreeInstancing::EndIntercept(bool a_upload)
{
	intercept.active = false;
	if (!a_upload) {
		return;
	}
	if (intercept.vertexMapped && scopeView == View::World) {
		UploadIntercepted(intercept.vertexBuffer, vertexScratch, intercept.vertexBytes);
	}
	if (intercept.pixelMapped) {
		UploadIntercepted(intercept.pixelBuffer, pixelScratch, intercept.pixelBytes);
	}
}

bool TreeInstancing::OnMap(ID3D11Resource* a_resource, D3D11_MAPPED_SUBRESOURCE* a_mapped)
{
	if (!a_resource || !a_mapped) {
		return false;
	}
	if (a_resource == intercept.vertexBuffer) {
		*a_mapped = { vertexScratch.data(), intercept.vertexBytes, intercept.vertexBytes };
		intercept.vertexMapped = true;
		return true;
	}
	if (a_resource == intercept.pixelBuffer) {
		*a_mapped = { pixelScratch.data(), intercept.pixelBytes, intercept.pixelBytes };
		intercept.pixelMapped = true;
		return true;
	}
	return false;
}

bool TreeInstancing::OnUnmap(ID3D11Resource* a_resource) const
{
	return a_resource && ((a_resource == intercept.vertexBuffer && intercept.vertexMapped) || (a_resource == intercept.pixelBuffer && intercept.pixelMapped));
}

bool TreeInstancing::StoreUtilityRows(std::size_t a_member, const RE::BSGraphics::VertexShader* a_vertexShader)
{
	constexpr Row kLastRow{ 0.0f, 0.0f, 0.0f, 1.0f };
	const auto* world = vertexScratch.data() + a_vertexShader->constantTable[kUtilityWorldIndex];
	auto* out = &rows[a_member * active.rowsPerInstance];
	std::memcpy(out, world, 3 * sizeof(Row));
	if (active.rowsPerInstance == kUtilityTreeRows) {
		Row wind;
		std::memcpy(wind.data(), vertexScratch.data() + a_vertexShader->constantTable[kUtilityTreeParamsIndex], sizeof(wind));
		out[3] = { Multiply(Multiply(wind[3], wind[1]), wind[0]), 0.0f, wind[2], 0.0f };
		StoreWind(members[a_member].pass, out[3]);
	}
	return std::equal(kLastRow.begin(), kLastRow.end(), world + 12);
}

void TreeInstancing::ReadUtilityRows(RE::BSShader* a_shader, std::uint32_t a_renderFlags, bool a_all)
{
	auto* vertexShader = *globals::game::currentVertexShader;
	auto* pixelShader = *globals::game::currentPixelShader;

	// The engine writes per-geometry constants through the current shaders' group pointers. With no buffer at a level it
	// writes to the group's data pointer and binds nothing, the convention ShaderCache::CreateVertexShader uses for
	// unused levels, so pointing both groups at scratch keeps the values and leaves the GPU buffers alone.
	auto& vertexGroup = vertexShader->constantBuffers[kPerGeometry];
	const auto savedVertexGroup = vertexGroup;
	vertexGroup.buffer = nullptr;
	vertexGroup.data = vertexScratch.data();
	RE::BSGraphics::ConstantGroup savedPixelGroup{};
	if (pixelShader) {
		savedPixelGroup = pixelShader->constantBuffers[kPerGeometry];
		pixelShader->constantBuffers[kPerGeometry].buffer = nullptr;
		pixelShader->constantBuffers[kPerGeometry].data = pixelScratch.data();
	}

	for (std::size_t i = 1; i < members.size(); ++i) {
		if (!a_all && usable[i]) {
			continue;
		}
		std::fill_n(vertexScratch.begin(), 64, 0.0f);
		Hooks::BSUtilityShader_SetupGeometry::func(a_shader, members[i].pass, a_renderFlags);
		usable[i] = StoreUtilityRows(i, vertexShader);
		a_shader->RestoreGeometry(members[i].pass, a_renderFlags);
	}

	vertexGroup = savedVertexGroup;
	if (pixelShader) {
		pixelShader->constantBuffers[kPerGeometry] = savedPixelGroup;
	}
}

std::array<TreeInstancing::Row, 3> TreeInstancing::PredictWorld(const RE::BSRenderPass* a_pass)
{
	const auto& eye = globals::game::shadowState->GetRuntimeData().posAdjust.getEye();
	const auto& world = a_pass->geometry->world;
	const auto& rotate = world.rotate.entry;
	std::array<Row, 3> out;
	out[0] = { rotate[0][0] * world.scale, rotate[0][1] * world.scale, rotate[0][2] * world.scale, world.translate.x - eye.x };
	out[1] = { rotate[1][0] * world.scale, rotate[1][1] * world.scale, rotate[1][2] * world.scale, world.translate.y - eye.y };
	out[2] = { rotate[2][0] * world.scale, rotate[2][1] * world.scale, rotate[2][2] * world.scale, world.translate.z - eye.z };
	return out;
}

std::array<float, 4> TreeInstancing::ReadWindInputs(const RE::BSLeafAnimNode* a_node)
{
	const auto& data = a_node->GetLeafAnimRuntimeData();
	return { data.sqrDistanceToCamera, data.leafAmplitudeRefr, data.leafFrequency, data.runningTime };
}

const TreeInstancing::Row* TreeInstancing::FindWind(const RE::BSRenderPass* a_pass) const
{
	const auto* node = LeafNode(a_pass);
	if (!node) {
		return nullptr;
	}
	const auto& entry = windCache[Mix(0, reinterpret_cast<std::uintptr_t>(node)) % kWindCacheSize];
	if (entry.node != node || entry.frame != frameIndex || entry.inputs != ReadWindInputs(node)) {
		return nullptr;
	}
	return &entry.row;
}

void TreeInstancing::StoreWind(const RE::BSRenderPass* a_pass, const Row& a_row)
{
	if (const auto* node = LeafNode(a_pass)) {
		windCache[Mix(0, reinterpret_cast<std::uintptr_t>(node)) % kWindCacheSize] = { node, frameIndex, ReadWindInputs(node), a_row };
	}
}

bool TreeInstancing::PredictUtilityRows(std::size_t a_member)
{
	const auto* pass = members[a_member].pass;
	auto* out = &rows[a_member * active.rowsPerInstance];
	if (active.rowsPerInstance == kUtilityTreeRows) {
		const auto* wind = FindWind(pass);
		if (!wind) {
			return false;
		}
		out[3] = *wind;
	}
	std::ranges::copy(PredictWorld(pass), out);
	return true;
}

void TreeInstancing::CompactRows()
{
	active.ready = usable[0] != 0;
	if (!active.ready) {
		return;
	}
	const auto stride = active.rowsPerInstance;
	std::uint32_t kept = 0;
	for (std::size_t i = 0; i < members.size(); ++i) {
		if (!usable[i]) {
			leftovers.push_back(members[i]);
			leftovers.back().reason = i < misfits.size() ? misfits[i] : LightingBreakdown::Reason::Moved;
			continue;
		}
		if (kept != i) {
			std::copy_n(rows.begin() + i * stride, stride, rows.begin() + static_cast<std::size_t>(kept) * stride);
		}
		++kept;
	}
	active.instances = kept;
	active.ready = kept >= 2;
}

void TreeInstancing::SetupUtilityGroup(RE::BSShader* a_shader, std::uint32_t a_renderFlags)
{
	active.geometrySet = true;

	auto* state = globals::state;
	auto* vertexShader = *globals::game::currentVertexShader;
	auto* pixelShader = *globals::game::currentPixelShader;
	const auto descriptor = state->modifiedVertexDescriptor;

	std::uint32_t required = Bit(UtilityFlags::RenderShadowmap);
	std::uint32_t excluded = kUtilityRejectedBits;
	if (scopeView == View::Depth) {
		required = Bit(UtilityFlags::RenderDepth);
		excluded |= Bit(UtilityFlags::RenderShadowmap) | Bit(UtilityFlags::RenderShadowmapClamped) | Bit(UtilityFlags::AdditionalAlphaMask);
	} else {
		excluded |= Bit(UtilityFlags::RenderDepth);
		if (scopeView == View::Shadow) {
			excluded |= Bit(UtilityFlags::RenderShadowmapPb);
		}
	}

	const bool treeShader = (descriptor & Bit(UtilityFlags::TreeAnim)) != 0;
	if (vertexShader && state->customVertexShader && (descriptor & required) && !(descriptor & excluded)) {
		active.variant = globals::shaderCache->GetVertexShader(*a_shader, descriptor | Bit(UtilityFlags::TreeInstancing));
		active.waiting = !active.variant || !active.variant->shader;
	}
	if (!active.variant || active.waiting) {
		active.variant = nullptr;
		Hooks::BSUtilityShader_SetupGeometry::func(a_shader, active.pass, a_renderFlags);
		return;
	}

	// CS binds its own vertex shader and leaves the engine's current one in place, which the engine keeps writing
	// constants through. CS's is what draws, and what the instanced variant replaces.
	active.boundVertexShader = reinterpret_cast<ID3D11VertexShader*>(state->customVertexShader->shader);
	active.rowsPerInstance = treeShader ? kUtilityTreeRows : kStaticRows;
	rows.resize(members.size() * active.rowsPerInstance);
	usable.assign(members.size(), 0);

	// The engine sets up only the first member. The others' constants are worked out here, or read from the engine when
	// a tree's wind is not known yet this frame.
	std::uint32_t predicted = 0;
	for (std::size_t i = 1; i < members.size(); ++i) {
		usable[i] = PredictUtilityRows(i);
		predicted += usable[i];
	}
	if (predicted + 1 < members.size()) {
		ReadUtilityRows(a_shader, a_renderFlags, false);
	}

	std::optional<Row> expectedWind;
	if (treeShader) {
		if (const auto* wind = FindWind(active.pass)) {
			expectedWind = *wind;
		}
	}

	BeginIntercept(vertexShader, pixelShader);
	Hooks::BSUtilityShader_SetupGeometry::func(a_shader, active.pass, a_renderFlags);
	const bool stored = intercept.vertexMapped && StoreUtilityRows(0, vertexShader);
	EndIntercept(true);
	usable[0] = stored;
	if (!stored) {
		return;
	}

	// The first member checks the prediction bit for bit; if it differs, the engine sets every member up
	if (predicted) {
		const auto world = PredictWorld(active.pass);
		if (!std::equal(world.begin(), world.end(), rows.begin()) || (expectedWind && *expectedWind != rows[3])) {
			a_shader->RestoreGeometry(active.pass, a_renderFlags);
			intercept.vertexMapped = false;
			ReadUtilityRows(a_shader, a_renderFlags, true);
			Hooks::BSUtilityShader_SetupGeometry::func(a_shader, active.pass, a_renderFlags);
		}
	}
	CompactRows();
}

TreeInstancing::Signature TreeInstancing::ReadSignature() const
{
	const auto& runtime = globals::game::shadowState->GetRuntimeData();
	Signature signature;
	signature.permutation = globals::state->permutationData;
	for (std::size_t i = 0; i < signature.textures.size(); ++i) {
		signature.textures[i] = runtime.PSTexture[i];
		signature.samplers[i] = (runtime.PSTextureAddressMode[i].underlying() << 8) | runtime.PSTextureFilterMode[i].underlying();
	}
	signature.pixelConstants = intercept.pixelMapped ? HashConstants(pixelScratch.data(), intercept.pixelBytes) : 0;
	signature.cullMode = runtime.rasterStateCullMode;
	signature.depthMode = static_cast<std::uint32_t>(runtime.depthStencilDepthMode);
	signature.alphaBlendMode = runtime.alphaBlendMode;
	signature.alphaTestRef = runtime.alphaTestRef;
	if (const auto& lightLimitFix = globals::features::lightLimitFix; lightLimitFix.loaded) {
		signature.roomIndex = lightLimitFix.strictLightDataTemp.RoomIndex;
		signature.shadowBitMask = lightLimitFix.strictLightDataTemp.ShadowBitMask;
		signature.firstPerson = lightLimitFix.strictLightDataTemp.FirstPerson;
	}
	return signature;
}

bool TreeInstancing::StoreLightingRows(std::size_t a_member, const RE::BSGraphics::VertexShader* a_vertexShader, bool a_projected)
{
	if (!intercept.vertexMapped || !intercept.pixelMapped) {
		return false;
	}
	// Strict lights are a per-pass light list: such a pass draws as it is
	if (const auto& lightLimitFix = globals::features::lightLimitFix; lightLimitFix.loaded && lightLimitFix.strictLightDataTemp.NumStrictLights) {
		return false;
	}

	const auto& offsets = a_vertexShader->constantTable;
	std::array<Row, 3> world;
	std::array<Row, 3> previous;
	Row tree;
	std::array<float, 2> timers;
	std::memcpy(world.data(), vertexScratch.data() + offsets[kLightingWorldIndex], sizeof(world));
	std::memcpy(previous.data(), vertexScratch.data() + offsets[kLightingPreviousWorldIndex], sizeof(previous));
	std::memcpy(tree.data(), vertexScratch.data() + offsets[kLightingTreeParamsIndex], sizeof(tree));
	std::memcpy(timers.data(), vertexScratch.data() + offsets[kLightingWindTimersIndex], sizeof(timers));
	// Only the previous position is sent, so a tree that turned or grew since the last frame does not fit
	for (std::size_t i = 0; i < 3; ++i) {
		if (!std::equal(world[i].begin(), world[i].begin() + 3, previous[i].begin())) {
			return false;
		}
	}

	auto* out = &rows[a_member * active.rowsPerInstance];
	std::ranges::copy(world, out);
	if (active.group->isStatic) {
		out[3] = { previous[0][3], previous[1][3], previous[2][3], 0.0f };
		if (a_projected) {
			std::memcpy(out + 4, vertexScratch.data() + offsets[kLightingTextureProjIndex], 3 * sizeof(Row));
		}
		return true;
	}
	const float speed = Multiply(tree[3], tree[1]);
	out[3] = { previous[0][3], previous[1][3], previous[2][3], tree[2] };
	out[4] = { Multiply(speed, timers[0]), Multiply(speed, timers[1]), 0.0f, 0.0f };
	if (a_projected) {
		std::memcpy(out + 5, vertexScratch.data() + offsets[kLightingTextureProjIndex], 3 * sizeof(Row));
	}
	return true;
}

LightingBreakdown::Reason TreeInstancing::CompareToFirst(std::size_t a_member)
{
	using Reason = LightingBreakdown::Reason;
	const auto& own = signatures[a_member];
	const auto& first = signatures[0];
	if (own.textures != first.textures || own.samplers != first.samplers) {
		return Reason::Textures;
	}
	if (!(own.permutation == first.permutation)) {
		if (breakdown.IsRecording()) {
			using Words = std::array<std::uint32_t, sizeof(State::PermutationCB) / sizeof(std::uint32_t)>;
			const auto ownWords = std::bit_cast<Words>(own.permutation);
			breakdown.AddPermutation(static_cast<std::size_t>(std::ranges::mismatch(ownWords, std::bit_cast<Words>(first.permutation)).in1 - ownWords.begin()));
		}
		return Reason::Permutation;
	}
	if (own.pixelConstants != first.pixelConstants) {
		if (const auto* pixelShader = *globals::game::currentPixelShader; breakdown.IsRecording() && pixelShader) {
			const auto& constants = memberConstants[a_member];
			const auto offset = std::ranges::mismatch(constants, memberConstants[0]).in1 - constants.begin();
			// The variable that holds the offset is the one that starts closest before it
			const auto& offsets = pixelShader->constantTable;
			std::size_t variable = 0;
			for (std::size_t i = 1; i < offsets.size(); ++i) {
				if (offsets[i] <= offset && offsets[i] > offsets[variable]) {
					variable = i;
				}
			}
			breakdown.AddConstant(variable);
		}
		return Reason::Constants;
	}
	if (own.cullMode != first.cullMode || own.depthMode != first.depthMode || own.alphaBlendMode != first.alphaBlendMode || own.alphaTestRef != first.alphaTestRef) {
		return Reason::State;
	}
	if (own.roomIndex != first.roomIndex || own.shadowBitMask != first.shadowBitMask || own.firstPerson != first.firstPerson) {
		return Reason::Lights;
	}
	return Reason::Grouped;
}

void TreeInstancing::RunLightingSetup(RE::BSShader* a_shader, std::uint32_t a_renderFlags, std::size_t a_member, bool a_projected)
{
	auto* vertexShader = *globals::game::currentVertexShader;
	auto* pixelShader = *globals::game::currentPixelShader;
	auto& member = members[a_member];
	if (const auto* node = LeafNode(member.pass)) {
		member.previousTimer = node->GetLeafAnimRuntimeData().previousTimer;
	}
	BeginIntercept(vertexShader, pixelShader);
	Hooks::BSLightingShader_SetupGeometry::func(a_shader, member.pass, a_renderFlags);
	usable[a_member] = StoreLightingRows(a_member, vertexShader, a_projected);
	signatures[a_member] = ReadSignature();
	if (breakdown.IsRecording()) {
		memberConstants[a_member] = pixelScratch;
	}
	EndIntercept(a_member == 0);
	if (a_member > 0) {
		a_shader->RestoreGeometry(member.pass, a_renderFlags);
	}
	++StatsOf(scopeView).setups;
}

TreeInstancing::StaticEntry& TreeInstancing::StaticEntryOf(const RE::BSGeometry* a_geometry)
{
	return staticCache[Mix(0, reinterpret_cast<std::uintptr_t>(a_geometry)) % kStaticCacheSize];
}

bool TreeInstancing::IsStaticEntryCurrent(const StaticEntry& a_entry, const RE::BSGeometry* a_geometry, std::uint64_t a_key, bool a_projected) const
{
	if (staticPredictionFailed || a_entry.geometry != a_geometry || a_entry.key != a_key || !a_entry.token) {
		return false;
	}
	const auto spread = static_cast<std::uint32_t>(Mix(1, reinterpret_cast<std::uintptr_t>(a_geometry)) % kStaticCheckSpread);
	if (frameIndex - a_entry.frame > kStaticCheckFrames + spread) {
		return false;
	}
	const auto same = [](const RE::NiTransform& a_left, const RE::NiTransform& a_right) {
		return std::memcmp(&a_left.rotate, &a_right.rotate, sizeof(a_left.rotate)) == 0 && a_left.scale == a_right.scale;
	};
	// PreviousWorld is sent as a position, so the object must not have turned or grown
	if (!same(a_entry.world, a_geometry->world) || !(a_entry.world.translate == a_geometry->world.translate) || !same(a_geometry->previousWorld, a_geometry->world)) {
		return false;
	}
	return !a_projected || a_entry.textureProjStable || a_entry.textureProjEye == globals::game::shadowState->GetRuntimeData().posAdjust.getEye();
}

void TreeInstancing::PredictStaticRows(std::size_t a_member, const RE::NiPoint3& a_previousEye, bool a_projected)
{
	const auto* pass = members[a_member].pass;
	auto* out = &rows[a_member * active.rowsPerInstance];
	std::ranges::copy(PredictWorld(pass), out);
	const auto& previous = pass->geometry->previousWorld.translate;
	out[3] = { previous.x - a_previousEye.x, previous.y - a_previousEye.y, previous.z - a_previousEye.z, 0.0f };
	if (a_projected) {
		std::ranges::copy(StaticEntryOf(pass->geometry).textureProj, out + 4);
	}
}

void TreeInstancing::SetupStaticLighting(RE::BSShader* a_shader, std::uint32_t a_renderFlags, bool a_projected)
{
	// The engine sets up the first member every frame, and the others' state is known to match it while they hold the
	// same token
	const auto key = active.group->hash;
	const auto token = [&](std::size_t a_member) {
		const auto* geometry = members[a_member].pass->geometry;
		const auto& entry = StaticEntryOf(geometry);
		return IsStaticEntryCurrent(entry, geometry, key, a_projected) ? entry.token : 0u;
	};
	const auto reference = token(0);

	for (std::size_t i = members.size(); i-- > 0;) {
		usable[i] = kPredicted;
		if (i == 0 || !reference || token(i) != reference) {
			RunLightingSetup(a_shader, a_renderFlags, i, a_projected);
			usable[i] = usable[i] ? kSetUp : 0;
		}
	}
	if (!usable[0]) {
		StaticEntryOf(members[0].pass->geometry) = { .geometry = members[0].pass->geometry, .restFrame = frameIndex + kSkipFrames };
		return;
	}

	// The first member checks the prediction bit for bit, as the main pass tests its depth for equality
	const auto world = PredictWorld(members[0].pass);
	if (!staticPredictionFailed && !std::equal(world.begin(), world.end(), rows.begin())) {
		staticPredictionFailed = true;
		logger::warn("[Tree Instancing] Object positions did not come out as the game computes them, the main pass sets every object up");
	}

	auto& runtime = globals::game::shadowState->GetRuntimeData();
	const auto eye = runtime.posAdjust.getEye();
	const auto& previous = members[0].pass->geometry->previousWorld.translate;
	RE::NiPoint3 previousEye = runtime.previousPosAdjust.getEye();
	if (const Row row{ previous.x - previousEye.x, previous.y - previousEye.y, previous.z - previousEye.z, 0.0f }; row != rows[3]) {
		previousEye = { previous.x - rows[3][0], previous.y - rows[3][1], previous.z - rows[3][2] };
	}

	const auto newToken = reference ? reference : (++nextToken ? nextToken : ++nextToken);
	for (std::size_t i = 0; i < members.size(); ++i) {
		const auto* geometry = members[i].pass->geometry;
		auto& entry = StaticEntryOf(geometry);
		if (usable[i] == kPredicted) {
			// Another member may have taken the slot since, or the prediction just failed
			if (staticPredictionFailed || token(i) != reference) {
				usable[i] = 0;
				continue;
			}
			PredictStaticRows(i, previousEye, a_projected);
			continue;
		}
		if (i == 0 && reference) {
			continue;  // its own check comes from being compared with another member
		}
		if (usable[i]) {
			misfits[i] = CompareToFirst(i);
		}
		if (!usable[i] || misfits[i] != LightingBreakdown::Reason::Grouped) {
			usable[i] = 0;
			entry = { .geometry = geometry, .restFrame = frameIndex + kSkipFrames, .restReason = misfits[i] };
			continue;
		}

		const bool known = entry.geometry == geometry && entry.key == key && entry.token;
		StaticEntry checked{ .geometry = geometry, .key = key, .world = geometry->world, .token = newToken, .frame = frameIndex, .restFrame = frameIndex };
		if (a_projected) {
			std::copy_n(&rows[i * active.rowsPerInstance + 4], 3, checked.textureProj.begin());
			checked.textureProjEye = eye;
			if (known) {
				const bool sameEye = entry.textureProjEye == eye;
				checked.textureProjStable = NearlyEqual(entry.textureProj, checked.textureProj) && (entry.textureProjStable || !sameEye);
			}
		}
		entry = checked;
	}
}

void TreeInstancing::SetupLightingGroup(RE::BSShader* a_shader, std::uint32_t a_renderFlags)
{
	active.geometrySet = true;

	auto* state = globals::state;
	auto* vertexShader = *globals::game::currentVertexShader;
	auto* pixelShader = *globals::game::currentPixelShader;
	const auto vertexDescriptor = state->modifiedVertexDescriptor;
	const auto pixelDescriptor = state->modifiedPixelDescriptor;

	constexpr auto reflections = static_cast<std::uint32_t>(State::ExtraShaderDescriptors::IsReflections);
	if (vertexShader && pixelShader && state->customVertexShader && (pixelDescriptor & Bit(LightingFlags::Deferred)) &&
		!(pixelDescriptor & Bit(LightingFlags::Reflections)) &&
		!(state->permutationData.ExtraShaderDescriptor & reflections) &&
		(SIE::ShaderCache::GetLightingTechnique(vertexDescriptor) == SIE::ShaderCache::LightingShaderTechniques::TreeAnim) == !active.group->isStatic &&
		SIE::ShaderCache::SupportsInstancing(vertexDescriptor) &&
		!(vertexDescriptor & kLightingRejectedBits)) {
		active.variant = globals::shaderCache->GetVertexShader(*a_shader, vertexDescriptor | Bit(LightingFlags::TreeInstancing));
		active.waiting = !active.variant || !active.variant->shader;
	}
	if (!active.variant || active.waiting) {
		active.variant = nullptr;
		Hooks::BSLightingShader_SetupGeometry::func(a_shader, active.pass, a_renderFlags);
		return;
	}

	const bool projected = (vertexDescriptor & Bit(LightingFlags::ProjectedUV)) != 0;
	active.boundVertexShader = reinterpret_cast<ID3D11VertexShader*>(state->customVertexShader->shader);
	if (active.group->isStatic) {
		active.rowsPerInstance = projected ? kLightingStaticProjectedRows : kLightingStaticRows;
	} else {
		active.rowsPerInstance = projected ? kLightingProjectedRows : kLightingRows;
	}
	rows.resize(members.size() * active.rowsPerInstance);
	usable.assign(members.size(), 0);
	signatures.resize(members.size());
	misfits.assign(members.size(), LightingBreakdown::Reason::Moved);
	memberConstants.resize(breakdown.IsRecording() ? members.size() : 0);

	if (active.group->isStatic) {
		SetupStaticLighting(a_shader, a_renderFlags, projected);
		CompactRows();
		return;
	}

	// Every member runs the engine's setup, the first one last, so its state is what stays set for the draw
	for (std::size_t i = members.size(); i-- > 0;) {
		RunLightingSetup(a_shader, a_renderFlags, i, projected);
	}
	for (std::size_t i = 1; i < members.size(); ++i) {
		if (usable[i]) {
			misfits[i] = CompareToFirst(i);
			usable[i] = misfits[i] == LightingBreakdown::Reason::Grouped;
		}
	}
	CompactRows();

	if (!active.ready || active.instances * 2 <= members.size()) {
		const auto misfit = std::find_if(misfits.begin() + 1, misfits.end(), [](LightingBreakdown::Reason a_reason) { return a_reason != LightingBreakdown::Reason::Grouped; });
		skips[active.group->meshHash % kSkipSize] = { active.group->meshHash, frameIndex + kSkipFrames, misfit != misfits.end() ? *misfit : LightingBreakdown::Reason::Moved };
	}
}

bool TreeInstancing::OnDrawIndexed(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
{
	if (!active.ready || a_context != globals::d3d::context) {
		return false;
	}
	winrt::com_ptr<ID3D11VertexShader> bound;
	a_context->VSGetShader(bound.put(), nullptr, nullptr);
	if (!bound || bound.get() != active.boundVertexShader) {
		return false;
	}

	// Tree Wind binds its wind buffer at b3 for every Lighting and Utility draw and skips the call while its last binding
	// stands, so the slots get back exactly what they held
	winrt::com_ptr<ID3D11Buffer> savedBuffer;
	a_context->VSGetConstantBuffers(kInstanceSlot, 1, savedBuffer.put());
	a_context->VSSetShader(reinterpret_cast<ID3D11VertexShader*>(active.variant->shader), nullptr, 0);

	winrt::com_ptr<ID3D11Buffer> savedChunkBuffer;
	if (scopeView == View::World) {
		a_context->VSGetConstantBuffers(kChunkSlot, 1, savedChunkBuffer.put());
		ID3D11Buffer* noBuffer = nullptr;
		a_context->VSSetConstantBuffers(kChunkSlot, 1, &noBuffer);
	}

	const auto perChunk = kWindowRows / active.rowsPerInstance;
	auto* buffer = ring.get();
	const bool chunked = DrawChunks(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
	for (std::uint32_t first = 0; first < active.instances && !chunked; first += perChunk) {
		const auto count = std::min(perChunk, active.instances - first);
		const auto rowCount = count * active.rowsPerInstance;
		const UINT window = (rowCount + 15) & ~15u;
		auto mapType = D3D11_MAP_WRITE_NO_OVERWRITE;
		if (ringRow + window > kRingRows) {
			ringRow = 0;
			mapType = D3D11_MAP_WRITE_DISCARD;
		}
		D3D11_MAPPED_SUBRESOURCE mapped{};
		if (FAILED(a_context->Map(buffer, 0, mapType, 0, &mapped))) {
			resourcesReady = false;
			active.ready = false;
			break;
		}
		std::memcpy(static_cast<Row*>(mapped.pData) + ringRow, rows.data() + static_cast<std::size_t>(first) * active.rowsPerInstance, rowCount * sizeof(Row));
		a_context->Unmap(buffer, 0);

		const UINT firstConstant = ringRow;
		context1->VSSetConstantBuffers1(kInstanceSlot, 1, &buffer, &firstConstant, &window);
		a_context->DrawIndexedInstanced(a_indexCount, count, a_startIndexLocation, a_baseVertexLocation, 0);
		ringRow += window;
	}

	a_context->VSSetShader(bound.get(), nullptr, 0);
	auto* restored = savedBuffer.get();
	a_context->VSSetConstantBuffers(kInstanceSlot, 1, &restored);
	if (scopeView == View::World) {
		auto* restoredChunk = savedChunkBuffer.get();
		a_context->VSSetConstantBuffers(kChunkSlot, 1, &restoredChunk);
	}
	active.drawn = active.drawn || active.ready;
	return active.drawn;
}

TreeInstancing::EntryState TreeInstancing::ReadEntryState()
{
	const auto& runtime = globals::game::shadowState->GetRuntimeData();
	EntryState state;
	state.alphaTestEnabled = runtime.alphaTestEnabled;
	state.cullMode = runtime.rasterStateCullMode;
	state.fillMode = runtime.rasterStateFillMode;
	state.depthBiasMode = runtime.rasterStateDepthBiasMode;
	state.depthMode = static_cast<std::uint32_t>(runtime.depthStencilDepthMode);
	state.stencilMode = runtime.depthStencilStencilMode;
	state.stencilRef = runtime.stencilRef;
	state.alphaBlendMode = runtime.alphaBlendMode;
	state.alphaToCoverage = runtime.alphaBlendAlphaToCoverage;
	state.alphaBlendWriteMode = runtime.alphaBlendWriteMode;
	return state;
}

void TreeInstancing::ApplyEntryState(const EntryState& a_state)
{
	using enum RE::BSGraphics::ShaderFlags;
	auto& runtime = globals::game::shadowState->GetRuntimeData();
	auto* flags = globals::game::stateUpdateFlags;
	if (runtime.alphaTestEnabled != (a_state.alphaTestEnabled != 0)) {
		runtime.alphaTestEnabled = a_state.alphaTestEnabled != 0;
		flags->set(DIRTY_ALPHA_TEST_REF, DIRTY_ALPHA_ENABLE_TEST);
	}
	if (runtime.rasterStateCullMode != a_state.cullMode || runtime.rasterStateFillMode != a_state.fillMode) {
		runtime.rasterStateCullMode = a_state.cullMode;
		runtime.rasterStateFillMode = a_state.fillMode;
		flags->set(DIRTY_RASTER_CULL_MODE);
	}
	if (runtime.rasterStateDepthBiasMode != a_state.depthBiasMode) {
		runtime.rasterStateDepthBiasMode = a_state.depthBiasMode;
		flags->set(DIRTY_RASTER_DEPTH_BIAS);
	}
	if (static_cast<std::uint32_t>(runtime.depthStencilDepthMode) != a_state.depthMode) {
		runtime.depthStencilDepthMode = static_cast<RE::BSGraphics::DepthStencilDepthMode>(a_state.depthMode);
		flags->set(DIRTY_DEPTH_MODE);
	}
	if (runtime.depthStencilStencilMode != a_state.stencilMode || runtime.stencilRef != a_state.stencilRef) {
		runtime.depthStencilStencilMode = a_state.stencilMode;
		runtime.stencilRef = a_state.stencilRef;
		flags->set(DIRTY_DEPTH_STENCILREF_MODE);
	}
	if (runtime.alphaBlendMode != a_state.alphaBlendMode || runtime.alphaBlendAlphaToCoverage != a_state.alphaToCoverage ||
		runtime.alphaBlendWriteMode != a_state.alphaBlendWriteMode) {
		runtime.alphaBlendMode = a_state.alphaBlendMode;
		runtime.alphaBlendAlphaToCoverage = a_state.alphaToCoverage;
		runtime.alphaBlendWriteMode = a_state.alphaBlendWriteMode;
		flags->set(DIRTY_ALPHA_BLEND);
	}
}

void TreeInstancing::SetupResources()
{
	static bool contextHooksInstalled = false;

	// Instance rows go through a ring of constant buffer memory bound by offset, which needs Direct3D 11.1
	resourcesReady = false;
	passTimers.Release();
	ReleaseChunks();
	ring = nullptr;
	context1 = nullptr;
	if (!hooksInstalled || !globals::d3d::context || !globals::d3d::device) {
		return;
	}

	D3D11_FEATURE_DATA_D3D11_OPTIONS options{};
	if (FAILED(globals::d3d::device->CheckFeatureSupport(D3D11_FEATURE_D3D11_OPTIONS, &options, sizeof(options))) ||
		!options.ConstantBufferOffsetting || !options.MapNoOverwriteOnDynamicConstantBuffer ||
		FAILED(globals::d3d::context->QueryInterface(IID_PPV_ARGS(context1.put())))) {
		logger::warn("[Tree Instancing] The graphics driver does not support constant buffer offsets, trees draw as the game draws them");
		return;
	}

	const auto desc = ConstantBufferDesc(kRingRows * static_cast<std::uint32_t>(sizeof(Row)));
	if (FAILED(globals::d3d::device->CreateBuffer(&desc, nullptr, ring.put()))) {
		logger::warn("[Tree Instancing] Could not create the instance buffer, trees draw as the game draws them");
		return;
	}
	Util::SetResourceName(ring.get(), "TreeInstancing::Instances");
	ringRow = kRingRows;
	try {
		CreateChunkResources();
	} catch (...) {
		ReleaseChunks();
		logger::warn("[Tree Instancing] Could not create the chunk culling buffers, grouped trees draw whole");
	}

	table.assign(kTableSize, Slot{});
	skips.assign(kSkipSize, Skip{});
	repeats.assign(kRepeatSize, Repeat{});
	windCache.assign(kWindCacheSize, WindEntry{});
	staticCache.assign(kStaticCacheSize, StaticEntry{});
	staticPredictionFailed = false;
	generation = 1;
	queue.reserve(4096);
	groups.reserve(2048);

	if (!contextHooksInstalled) {
		contextHooksInstalled = true;
		stl::detour_vfunc<12, Hooks::ID3D11DeviceContext_DrawIndexed>(globals::d3d::context);
		stl::detour_vfunc<14, Hooks::ID3D11DeviceContext_Map>(globals::d3d::context);
		stl::detour_vfunc<15, Hooks::ID3D11DeviceContext_Unmap>(globals::d3d::context);
		logger::info("[Tree Instancing] Installed draw and map hooks");
	}
	resourcesReady = true;
}

void TreeInstancing::Reset()
{
	batchStatics = !passTimers.IsRequested() || (frameIndex / 4) % 2 == 0;
	passTimers.Advance(batchStatics);
	breakdown.NextFrame(passTimers.IsRequested() && batchStatics);
	lastSkipResults = skipResults;
	skipResults = {};
	lastStats = frameStats;
	frameStats = {};
	// A render that never returned (a load screen mid-frame) must not leave queueing on
	cascadeDepth = 0;
	lightShadowDepth = 0;
	depthPassDepth = 0;
	worldDepth = 0;
	scopeDepth = 0;
	persistentDepth = 0;
	scopeEnabled = false;
	replaying = false;
	active = {};
	intercept = {};
	if (!queue.empty()) {
		ClearQueue();
	}
	++frameIndex;
	DropUnusedMeshes(frameIndex);
}

void TreeInstancing::ClearShaderCache()
{
	shaderUnavailable = {};
	waitingFlushes = {};
	cullChunksCS = nullptr;
	cullChunksFailed = false;
}

void TreeInstancing::PostPostLoad()
{
	if (REL::Module::IsVR()) {
		logger::info("[Tree Instancing] Not supported on Skyrim VR");
		return;
	}

	stl::detour_thunk<Hooks::BSShadowLight_RenderMap>(REL::RelocationID(100820, 107604));
	stl::detour_thunk<Hooks::Main_RenderDepth>(REL::RelocationID(100421, 107139));
	stl::detour_thunk<Hooks::Main_RenderWorld>(REL::RelocationID(100424, 107142));
	stl::detour_thunk<Hooks::BSShaderAccumulator_RenderBatches>(REL::RelocationID(99963, 106609));
	stl::detour_thunk<Hooks::BSBatchRenderer_RenderBatches>(REL::RelocationID(100852, 107642));
	stl::detour_thunk<Hooks::BSShaderAccumulator_RenderPersistentPassList>(REL::RelocationID(100840, 107630));
	stl::detour_thunk<Hooks::BSBatchRenderer_RenderPassImmediately>(REL::RelocationID(100854, 107644));
	if (!Hooks::BSShadowLight_RenderMap::func.address() || !Hooks::Main_RenderDepth::func.address() || !Hooks::Main_RenderWorld::func.address() ||
		!Hooks::BSShaderAccumulator_RenderBatches::func.address() || !Hooks::BSBatchRenderer_RenderBatches::func.address() ||
		!Hooks::BSShaderAccumulator_RenderPersistentPassList::func.address() || !Hooks::BSBatchRenderer_RenderPassImmediately::func.address()) {
		logger::warn("[Tree Instancing] A render hook failed, trees draw as the game draws them");
		return;
	}
	stl::write_vfunc<0x6, Hooks::BSUtilityShader_SetupGeometry>(RE::VTABLE_BSUtilityShader[0]);
	stl::write_vfunc<0x6, Hooks::BSLightingShader_SetupGeometry>(RE::VTABLE_BSLightingShader[0]);
	hooksInstalled = true;
	logger::info("[Tree Instancing] Installed render hooks");
}

void TreeInstancing::DrawSettings()
{
	ImGui::Checkbox(T(TKEY("enabled"), "Enable"), &settings.Enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::Text("%s", T(TKEY("enabled_tooltip"), "Groups trees that share a mesh into fewer draw calls. The picture should look the same with it on or off."));
	}

	{
		Util::DisableGuard disabled(!settings.Enabled);
		ImGui::Checkbox(T(TKEY("shadows"), "Sun Shadows"), &settings.Shadows);
		ImGui::Checkbox(T(TKEY("light_shadows"), "Light Shadows"), &settings.LightShadows);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("light_shadows_tooltip"), "Shadows from torches, fires and spotlights, indoors and outdoors."));
		}
		ImGui::Checkbox(T(TKEY("all_statics"), "All Statics in Shadows"), &settings.AllStatics);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("%s", T(TKEY("all_statics_tooltip"), "Groups every repeated rock, wall and piece of clutter in the shadow maps. Off, only solid meshes that repeat many times are grouped."));
		}
		ImGui::Checkbox(T(TKEY("depth_prepass"), "Depth Prepass"), &settings.DepthPrepass);
		ImGui::Checkbox(T(TKEY("main_pass"), "Main Pass"), &settings.MainPass);
		{
			Util::DisableGuard mainPassDisabled(!settings.MainPass);
			ImGui::Checkbox(T(TKEY("main_pass_statics"), "All Statics in Main Pass (Experimental)"), &settings.MainPassStatics);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s", T(TKEY("main_pass_statics_tooltip"), "Groups repeated rocks, walls, plants and clutter in the main pass, outdoors only. Lowers the number of Lighting draw calls."));
			}
		}
	}

	if (!hooksInstalled || !resourcesReady) {
		ImGui::TextWrapped("%s", T(TKEY("unavailable"), "Not available on this system. Trees are drawn as the game draws them."));
	} else if (shaderUnavailable[0] || shaderUnavailable[1]) {
		ImGui::TextWrapped("%s", T(TKEY("shader_unavailable"), "A shader is missing. The trees it would draw are drawn as the game draws them."));
	}
}

void TreeInstancing::DrawDebugSection()
{
	Util::DebugSection section;
	if (!section) {
		return;
	}

	if (ImGui::BeginTable("##TreeInstancingViews", 1 + static_cast<int>(kViewCount), ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit)) {
		ImGui::TableSetupColumn(T(TKEY("column_count"), "Last frame"));
		ImGui::TableSetupColumn(T(TKEY("column_shadows"), "Sun shadows"));
		ImGui::TableSetupColumn(T(TKEY("column_light_shadows"), "Light shadows"));
		ImGui::TableSetupColumn(T(TKEY("column_depth"), "Depth"));
		ImGui::TableSetupColumn(T(TKEY("column_main"), "Main"));
		ImGui::TableHeadersRow();

		const auto row = [this](const char* a_label, auto&& a_value) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(a_label);
			for (std::size_t view = 0; view < kViewCount; ++view) {
				ImGui::TableSetColumnIndex(static_cast<int>(view) + 1);
				ImGui::Text("%u", static_cast<unsigned>(a_value(lastStats[view])));  // i18n-ignore: a number
			}
		};
		row(T(TKEY("queued"), "Trees looked at"), [](const ViewStats& v) { return v.queued; });
		row(T(TKEY("instances"), "Trees drawn in groups"), [](const ViewStats& v) { return v.instances; });
		row(T(TKEY("draws"), "Group draw calls"), [](const ViewStats& v) { return v.draws; });
		row(T(TKEY("draws_saved"), "Draw calls saved"), [](const ViewStats& v) { return v.instances > v.draws ? v.instances - v.draws : 0u; });
		row(T(TKEY("setups"), "Main pass objects set up by the game"), [](const ViewStats& v) { return v.setups; });
		row(T(TKEY("single"), "Trees drawn one by one"), [](const ViewStats& v) { return v.single; });
		row(T(TKEY("mismatched"), "Trees that did not fit their group"), [](const ViewStats& v) { return v.mismatched; });

		passTimers.Request();
		const auto average = passTimers.Average();
		DrawTimerRow(T(TKEY("whole_pass_gpu"), "Whole pass with everything in it, GPU average"), average.gpu, 0);
		DrawTimerRow(T(TKEY("whole_pass_cpu"), "Whole pass with everything in it, CPU average"), average.cpu, 0);
		DrawTimerRow(T(TKEY("trees_gpu"), "Trees only, GPU average"), average.gpu, kTimedViews);
		DrawTimerRow(T(TKEY("trees_cpu"), "Trees only, CPU average"), average.cpu, kTimedViews);

		DrawTimerRow(T(TKEY("batched_cpu"), "Whole pass, CPU, frames with rocks and walls batched"), passTimers.AverageCpu(true), 0);
		DrawTimerRow(T(TKEY("separate_cpu"), "Whole pass, CPU, frames with rocks and walls separate"), passTimers.AverageCpu(false), 0);

		const auto counts = passTimers.AverageCounts();
		DrawCountRow(T(TKEY("whole_pass_vertices"), "Whole pass, vertices drawn"), counts.vertices, 0);
		DrawCountRow(T(TKEY("whole_pass_vertex_runs"), "Whole pass, vertex shader runs"), counts.vertexRuns, 0);
		DrawCountRow(T(TKEY("whole_pass_triangles"), "Whole pass, triangles inside the view"), counts.triangles, 0);
		DrawCountRow(T(TKEY("whole_pass_pixel_runs"), "Whole pass, pixel shader runs"), counts.pixelRuns, 0);
		DrawCountRow(T(TKEY("trees_vertices"), "Trees only, vertices drawn"), counts.vertices, kTimedViews);
		DrawCountRow(T(TKEY("trees_vertex_runs"), "Trees only, vertex shader runs"), counts.vertexRuns, kTimedViews);
		DrawCountRow(T(TKEY("trees_triangles"), "Trees only, triangles inside the view"), counts.triangles, kTimedViews);
		DrawCountRow(T(TKEY("trees_pixel_runs"), "Trees only, pixel shader runs"), counts.pixelRuns, kTimedViews);
		ImGui::EndTable();
	}
	const auto& skip = lastSkipResults;
	ImGui::Text(T(TKEY("leaf_skipping"), "Hidden leaf skipping, tree groups in the main pass: %u working, %u too few trees, %u mesh not ready, %u no wind data, %u no depth, %u different draw, %u moved, %u depth state, %u screen size"), skip[0], skip[1], skip[2], skip[3], skip[4], skip[5], skip[6], skip[7], skip[8]);
	breakdown.Draw();
}

void TreeInstancing::LoadSettings(json& o_json)
{
	settings = o_json;
}

void TreeInstancing::SaveSettings(json& o_json)
{
	o_json = settings;
}

void TreeInstancing::RestoreDefaultSettings()
{
	settings = {};
}

#undef I18N_KEY_PREFIX
