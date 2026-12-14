#pragma once

#include "Diagnostics/DetailCaptureBuffer.h"
#include "Diagnostics/ThreadCpuSnapshot.h"
#include <algorithm>

namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	inline constexpr size_t kMaximumCaptures = 4, kMaximumLongestBatches = 8;
	inline constexpr const char* kCoverage = "Initial engine BSShaderAccumulator::RenderBatches call, after StartDeferred. VR batch steps are observed through the existing BSBatchRenderer hook; SE/AE have root timing only. Inclusive stage times overlap and must not be added. BatchStep self time includes CSX ownership acquisition/release, retirement and instrumentation; it is not a measured lock wait. NativeBatch includes engine work and downstream hooks, not just original engine instructions. Unattributed root time includes batch selection, special skip paths, final cleanup and diagnostic overhead. All timings are CPU wall intervals, not GPU timings. Root elapsed remains independent of invalid child intervals; unfinished captures are omitted. A stopped or restarted recording marks child collection incomplete. PID/TID and QPC spans permit correlation with a concurrently running WPR SampledProfile/CSwitch/ReadyThread trace; this journal does not collect stacks. No conclusion about Grass Optimizations causation follows from these scopes alone.";
	using Clock = int64_t (*)() noexcept;
	enum class Stage : size_t
	{
		BatchStep,
		StateLookup,
		NativeBatch,
		Count
	};
	inline constexpr std::array kStageNames{ "BatchStep", "StateLookup", "NativeBatch" };
	struct Aggregate
	{
		uint64_t calls = 0, invalidIntervals = 0;
		int64_t inclusiveTicks = 0, selfTicks = 0, longestTicks = 0;
	};
	struct BatchInterval
	{
		int64_t start = 0, end = 0;
		uint32_t technique = 0, bucket = 0;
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
		Clock clock = nullptr;
		StageScope* scope = nullptr;
	};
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
			capture(capture), stage(stage), parent(std::exchange(capture.scope, this)), interval{ capture.clock(), 0, technique, bucket }
		{}
		~StageScope()
		{
			interval.end = capture.clock();
			capture.scope = parent;
			auto& aggregate = capture.stages[static_cast<size_t>(stage)];
			++aggregate.calls;
			if (interval.start <= 0 || interval.end < interval.start || children > interval.end - interval.start) {
				++aggregate.invalidIntervals;
				return;
			}
			const auto elapsed = interval.end - interval.start;
			aggregate.inclusiveTicks += elapsed;
			aggregate.selfTicks += elapsed - children;
			aggregate.longestTicks = std::max(aggregate.longestTicks, elapsed);
			if (parent)
				parent->children += elapsed;
			else
				capture.observedTicks += elapsed;
			if (stage != Stage::BatchStep)
				return;
			if (capture.longestCount < capture.longest.size()) {
				capture.longest[capture.longestCount++] = interval;
				if (capture.longestCount < capture.longest.size())
					return;
			} else {
				auto& shortest = capture.longest[capture.shortestRetained];
				if (elapsed <= shortest.end - shortest.start)
					return;
				shortest = interval;
			}
			const auto shortest = std::min_element(capture.longest.begin(), capture.longest.end(), [](const auto& a, const auto& b) { return a.end - a.start < b.end - b.start; });
			capture.shortestRetained = static_cast<uint32_t>(shortest - capture.longest.begin());
		}
		StageScope(const StageScope&) = delete;
		StageScope& operator=(const StageScope&) = delete;

	private:
		Capture& capture;
		Stage stage;
		StageScope* parent;
		BatchInterval interval;
		int64_t children = 0;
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
