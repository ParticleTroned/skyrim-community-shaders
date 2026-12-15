#pragma once

#include "Diagnostics/CpuStageTiming.h"
#include "Diagnostics/DetailCaptureBuffer.h"
#include "Diagnostics/ThreadCpuSnapshot.h"
#include <algorithm>

namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	inline constexpr size_t kMaximumCaptures = 4, kMaximumLongestBatches = 8;
	inline constexpr const char* kCoverage = "Initial engine BSShaderAccumulator::RenderBatches call, after StartDeferred. VR batch steps are observed through the existing BSBatchRenderer hook; SE/AE have root and shader-interface timing but no batch-step hook. Inclusive stage times overlap and must not be added. BatchStep self time includes CSX ownership acquisition/release, retirement and instrumentation; it is not a measured lock wait. NativeBatch includes engine work and downstream hooks, not just original engine instructions. Temporary shader observers separate technique, material and geometry setup/restoration for eight scene shader classes, including existing hooks. NativeBatch self includes all unobserved work, including shader calls outside these interfaces or skipped by incomplete coverage; it is not a GPU-wait measurement. Root elapsed and unattributed time include separately reported observer installation/restoration. Shader calls are bounded to 65536 scopes; missing hooks and saturation leave aggregate timings unavailable. Longest shader calls retain raw technique arguments (geometry calls use passEnum) and opaque addresses, not asset names or stack samples. Unattributed root time includes batch selection, special skip paths, final cleanup and diagnostic overhead. All timings are CPU wall intervals, not GPU timings. Root elapsed remains independent of invalid child intervals; unfinished captures are omitted. A stopped or restarted recording marks child collection incomplete. PID/TID and QPC spans permit correlation with a concurrently running WPR SampledProfile/CSwitch/ReadyThread trace; this journal does not collect stacks. No conclusion about Grass Optimizations causation follows from these scopes alone.";
	using Clock = CpuClock;
	enum class Stage : size_t
	{
		BatchStep,
		StateLookup,
		NativeBatch,
		SetupTechnique,
		RestoreTechnique,
		SetupMaterial,
		RestoreMaterial,
		SetupGeometry,
		RestoreGeometry,
		Count
	};
	inline constexpr std::array kStageNames{ "BatchStep", "StateLookup", "NativeBatch", "SetupTechnique", "RestoreTechnique", "SetupMaterial", "RestoreMaterial", "SetupGeometry", "RestoreGeometry" };
	inline constexpr size_t kShaderStages = 6, kShaderTypes = 8, kMaximumShaderCalls = 8, kMaximumShaderScopes = 65536;
	inline constexpr std::array kShaderNames{ "Lighting", "Grass", "DistantTree", "Effect", "Water", "Sky", "Particle", "BloodSplatter" };
	using Aggregate = CpuStageAggregate;
	struct BatchInterval
	{
		int64_t start = 0, end = 0;
		uint32_t technique = 0, bucket = 0;
		std::array<Aggregate, kShaderStages> shaderStages{};
	};
	struct ShaderInterval
	{
		int64_t start = 0, end = 0;
		uint32_t shader = 0, technique = 0;
		Stage stage = Stage::SetupTechnique;
		uintptr_t geometry = 0, material = 0;
	};
	struct ShaderHookStatus
	{
		bool installed = false;
		uint32_t installError = 0, restoreError = 0, protectionError = 0;
	};
	class StageScope;
	struct Capture
	{
		uint32_t frame = 0, ordinal = 0, process = 0, thread = 0;
		uint32_t firstTechnique = 0, lastTechnique = 0, renderFlags = 0;
		int geometryGroup = 0;
		uint64_t generation = 0;
		int64_t start = 0, end = 0, frequency = 0, observedTicks = 0;
		bool finished = false, completed = false, collectionComplete = false, batchHookAvailable = false;
		ThreadCpuSnapshot cpuStart, cpuEnd;
		std::array<Aggregate, static_cast<size_t>(Stage::Count)> stages{};
		std::array<BatchInterval, kMaximumLongestBatches> longest{};
		uint32_t longestCount = 0, shortestRetained = 0;
		std::array<ShaderInterval, kMaximumShaderCalls> longestShaders{};
		uint32_t longestShaderCount = 0, shortestShader = 0, shaderScopes = 0, omittedShaderScopes = 0;
		bool shaderObserversRequested = false, shaderObserversActive = false;
		int64_t shaderInstallTicks = -1, shaderRestoreTicks = -1;
		std::array<ShaderHookStatus, kShaderTypes * kShaderStages> shaderHooks{};
		Clock clock = nullptr;
		CpuStageScope<Capture>* scope = nullptr;
	};
	/** Retain bounded longest intervals without allocating on observed calls. */
	template <class T, size_t N>
	void RetainLongest(std::array<T, N>& values, uint32_t& count, uint32_t& shortest, const T& interval)
	{
		if (count < N) {
			values[count++] = interval;
			if (count < N)
				return;
		} else {
			if (interval.end - interval.start <= values[shortest].end - values[shortest].start)
				return;
			values[shortest] = interval;
		}
		shortest = static_cast<uint32_t>(std::min_element(values.begin(), values.end(), [](const auto& a, const auto& b) { return a.end - a.start < b.end - b.start; }) - values.begin());
	}
	using Buffer = DetailCaptureBuffer<Capture, kMaximumCaptures>;
	struct Frame : Buffer::Frame
	{
		uint32_t unfinishedCaptures = 0;
	};

	/** Never hand the writer a capture still being mutated by a re-entrant engine call. */
	inline Frame Take(uint32_t frame) noexcept
	{
		Frame result;
		static_cast<Buffer::Frame&>(result) = Buffer::Take(frame);
		const auto count = std::exchange(result.count, 0u);
		for (uint32_t i = 0; i < count; ++i) {
			auto capture = std::move(result.captures[i]);
			if (capture && capture->finished)
				result.captures[result.count++] = std::move(capture);
			else
				++result.unfinishedCaptures;
		}
		return result;
	}
	inline thread_local Capture* active = nullptr;

	/** Disabled calls avoid TLS; threads without a capture do not consume scope-loss counters. */
	inline Capture* Active() noexcept
	{
		if (!WorldDetail::enabled.load(std::memory_order_acquire))
			return nullptr;
		return active && WorldDetail::OnOwnerThread() && active->generation == WorldDetail::generation.load(std::memory_order_relaxed) ? active : nullptr;
	}

	/** Restores nested captures without changing engine control flow. */
	class Activation
	{
	public:
		explicit Activation(Capture* capture) noexcept : previous(active) { Set(capture); }
		/** Publish only initialized captures, or suspend observation during final accounting. */
		void Set(Capture* capture) noexcept
		{
			if (capture)
				capture->generation = WorldDetail::generation.load(std::memory_order_relaxed);
			active = capture;
		}
		~Activation() { active = previous; }
		Activation(const Activation&) = delete;
		Activation& operator=(const Activation&) = delete;

	private:
		Capture* previous;
	};

	/** Bounded CPU aggregates and longest batch spans; no allocation or GPU query per batch. */
	class StageScope
	{
	public:
		StageScope(Capture& capture, Stage stage, uint32_t technique = 0, uint32_t bucket = 0) noexcept :
			capture(capture), stage(stage), timing(capture, static_cast<size_t>(stage)), interval{ timing.start, 0, technique, bucket }
		{
			if (stage == Stage::BatchStep)
				std::copy_n(capture.stages.begin() + static_cast<size_t>(Stage::SetupTechnique), kShaderStages, interval.shaderStages.begin());
		}
		~StageScope()
		{
			if (!timing.Finish())
				return;
			interval.end = timing.end;
			if (stage != Stage::BatchStep)
				return;
			for (size_t i = 0; i < kShaderStages; ++i) {
				const auto& after = capture.stages[static_cast<size_t>(Stage::SetupTechnique) + i];
				auto& before = interval.shaderStages[i];
				before = { after.calls - before.calls, after.invalidIntervals - before.invalidIntervals, after.inclusiveTicks - before.inclusiveTicks, after.selfTicks - before.selfTicks, 0 };
			}
			RetainLongest(capture.longest, capture.longestCount, capture.shortestRetained, interval);
		}
		StageScope(const StageScope&) = delete;
		StageScope& operator=(const StageScope&) = delete;

	private:
		Capture& capture;
		Stage stage;
		CpuStageScope<Capture> timing;
		BatchInterval interval;
	};

	/** The normal specialization contains only the original operation. */
	template <bool Detailed, class F>
	decltype(auto) Measure(Capture* capture, Stage stage, F&& operation, uint32_t technique = 0, uint32_t bucket = 0)
	{
		if constexpr (Detailed) {
			const StageScope scope(*capture, stage, technique, bucket);
			return std::forward<F>(operation)();
		} else {
			return std::forward<F>(operation)();
		}
	}
}
