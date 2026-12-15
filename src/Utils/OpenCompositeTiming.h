#pragma once

#include "VRFrameTiming.h"

#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <deque>
#include <mutex>
#include <vector>

namespace Util::OpenCompositeTiming
{
	inline constexpr double kMaximumCadenceGapSeconds = 0.5;
	inline constexpr double kQueryDeadlineSeconds = 0.25;
	inline constexpr std::size_t kQueryCount = 8;
	inline constexpr std::uint32_t kDefinitionVersion = 1;

	struct Snapshot
	{
		VRFrameTiming::Statistics display;
		VRFrameTiming::Sample latest;
		std::vector<VRFrameTiming::Sample> samples;
		std::uint64_t epoch = 0;
		std::uint32_t latestFrameIndex = 0;
	};

	struct QueryResult
	{
		bool complete = false;
		float milliseconds = 0.0f;
	};

	/** Owns observed pose cycles and publishes ordered samples only after both eyes succeed. */
	template <class Queries>
	class Collector
	{
	public:
		explicit Collector(Queries& queries) : queries(queries) {}

		void Request()
		{
			if (!requested)
				restart = true;
			requested = true;
		}

		/** Invalidates published history without touching the renderer-owned queries. */
		void Suspend()
		{
			requested = false;
			restart = true;
		}

		/** Closes an outstanding interval once, without polling pending GPU results. */
		void Stop()
		{
			Reset();
			requested = restart = false;
		}

		/** Abandons old-device state; ownership of the replacement context cannot authorize old-context calls. */
		void DiscardDeviceQueries()
		{
			activeSlot = kQueryCount;
			Reset();
			slots = {};
		}

		Snapshot Read(double now, bool includeSamples) const
		{
			Snapshot result;
			result.epoch = epoch + static_cast<std::uint64_t>(restart);
			if (restart)
				return result;
			result.latestFrameIndex = latestFrameIndex;
			result.display = window.Get(now);
			if (!window.samples.empty() && now >= window.samples.back().systemTime &&
				now - window.samples.back().systemTime < VRFrameTiming::kDisplayWindowSeconds) {
				result.latest = window.samples.back();
				if (includeSamples)
					result.samples.assign(window.samples.begin(), window.samples.end());
			}
			return result;
		}

		void Begin(std::uint64_t cycle, double now, bool posesValid)
		{
			if (!requested)
				return;
			if (restart) {
				Reset();
				restart = false;
			}
			CancelActive();
			if (!posesValid || cycle == 0 || !std::isfinite(now) || now <= 0.0) {
				if (lastStart != 0.0)
					Reset();
				return;
			}
			if (lastStart != 0.0 && (cycle != lastCycle + 1 || static_cast<std::uint32_t>(cycle) <= latestFrameIndex ||
										now <= lastStart || now - lastStart >= kMaximumCadenceGapSeconds))
				Reset();
			Collect(now);
			active = {};
			active.frameIndex = static_cast<std::uint32_t>(cycle);
			active.systemTime = now;
			active.frameMs = static_cast<float>((now - lastStart) * 1000.0);
			active.hasFrame = lastStart > 0.0 && Valid(active.frameMs);
			lastStart = now;
			lastCycle = cycle;
			latestFrameIndex = active.frameIndex;
			eyes = acceptedEyes = 0;
			activeCycle = cycle;
			for (std::size_t i = 0; i < slots.size(); ++i) {
				if (!slots[i].pending && queries.Start(i)) {
					activeSlot = i;
					break;
				}
			}
		}

		void BeforeSubmit(std::uint64_t cycle, unsigned eye, double now)
		{
			if (activeCycle != cycle || !activeCycle || eye > 1)
				return;
			const unsigned bit = 1u << eye;
			if ((eyes & bit) != 0) {
				Reset();
				return;
			}
			eyes |= bit;
			if (eyes != 3)
				return;
			active.cpuMs = static_cast<float>((now - active.systemTime) * 1000.0);
			active.hasCpu = Valid(active.cpuMs);
			FinishQuery();
		}

		void AfterSubmit(std::uint64_t cycle, unsigned eye, bool accepted)
		{
			if (activeCycle != cycle || !activeCycle || eye > 1)
				return;
			if (!accepted || (eyes & (1u << eye)) == 0) {
				Reset();
				return;
			}
			acceptedEyes |= 1u << eye;
			if (acceptedEyes != 3)
				return;
			pending.push_back({ active, epoch, activeSlot == kQueryCount });
			if (activeSlot != kQueryCount) {
				slots[activeSlot].epoch = epoch;
				slots[activeSlot].frame = active.frameIndex;
			}
			activeSlot = kQueryCount;
			activeCycle = 0;
		}

		void Reset()
		{
			CancelActive();
			++epoch;
			window = {};
			pending.clear();
			lastStart = 0.0;
			latestFrameIndex = 0;
		}

	private:
		struct Slot
		{
			bool pending = false;
			std::uint64_t epoch = 0;
			std::uint32_t frame = 0;
		};
		struct Pending
		{
			VRFrameTiming::Sample sample;
			std::uint64_t epoch;
			bool resolved;
		};
		static bool Valid(float ms) { return ms > 0.0f && ProfilerTiming::IsValidSample(ms); }
		void FinishQuery()
		{
			if (activeSlot != kQueryCount && !slots[activeSlot].pending) {
				queries.Finish(activeSlot);
				slots[activeSlot] = { true, 0, 0 };
			}
		}
		void CancelActive()
		{
			FinishQuery();
			activeSlot = kQueryCount;
			if (activeCycle != 0) {
				activeCycle = 0;
				// A missing eye breaks the cadence and ownership of the next comparison.
				lastStart = 0.0;
				++epoch;
				window = {};
				pending.clear();
			}
		}
		void Collect(double now)
		{
			for (std::size_t i = 0; i < slots.size(); ++i) {
				auto& slot = slots[i];
				if (!slot.pending)
					continue;
				const auto result = queries.Read(i);
				if (!result.complete)
					continue;
				for (auto& item : pending) {
					if (item.epoch != slot.epoch || item.sample.frameIndex != slot.frame)
						continue;
					item.resolved = true;
					item.sample.hasGpu = now >= item.sample.systemTime &&
					                     now - item.sample.systemTime < kQueryDeadlineSeconds && Valid(result.milliseconds);
					item.sample.gpuMs = item.sample.hasGpu ? result.milliseconds : 0.0f;
					break;
				}
				slot = {};
			}
			while (!pending.empty()) {
				const auto& item = pending.front();
				if (!item.resolved && now - item.sample.systemTime < kQueryDeadlineSeconds && pending.size() < VRFrameTiming::kMaxWindowSamples)
					break;
				window.Push(item.sample);
				pending.pop_front();
			}
		}
		Queries& queries;
		std::array<Slot, kQueryCount> slots{};
		std::deque<Pending> pending;
		VRFrameTiming::Window window;
		VRFrameTiming::Sample active;
		std::uint64_t epoch = 0, lastCycle = 0, activeCycle = 0;
		std::uint32_t latestFrameIndex = 0;
		double lastStart = 0.0;
		std::size_t activeSlot = kQueryCount;
		unsigned eyes = 0, acceptedEyes = 0;
		bool requested = false, restart = false;
	};

	/** Reader-frame demand with renderer-only query ownership and nonblocking observations. */
	template <class Queries>
	class SamplingSession
	{
	public:
		SamplingSession(Queries& queries, std::atomic_bool& observationRequired) : collector(queries), observationRequired(observationRequired) {}

		template <class Clock>
		Snapshot Read(Clock&& clock, bool includeSamples)
		{
			const std::scoped_lock lock(mutex);
			if (resetPending.load(std::memory_order_acquire))
				collector.Suspend();
			collector.Request();
			readThisFrame = true;
			stopping = false;
			observationRequired.store(true, std::memory_order_release);
			return collector.Read(clock(), includeSamples);
		}

		void FinishReadFrame()
		{
			if (!observationRequired.load(std::memory_order_acquire))
				return;
			const std::scoped_lock lock(mutex);
			if (!readThisFrame && !stopping) {
				collector.Suspend();
				stopping = true;
			}
			readThisFrame = false;
		}

		template <class AcquireOwnership, class Prepare, class Action>
		void Observe(AcquireOwnership&& acquireOwnership, Prepare&& prepare, Action&& action)
		{
			if (!observationRequired.load(std::memory_order_acquire))
				return;
			const auto ownership = acquireOwnership();
			if (!ownership) {
				resetPending.store(true, std::memory_order_release);
				return;
			}
			const std::unique_lock lock(mutex, std::try_to_lock);
			if (!lock) {
				resetPending.store(true, std::memory_order_release);
				return;
			}
			prepare(collector);
			if (stopping) {
				collector.Stop();
				resetPending.store(false, std::memory_order_release);
				observationRequired.store(false, std::memory_order_release);
				return;
			}
			if (resetPending.exchange(false, std::memory_order_acq_rel))
				collector.Reset();
			action(collector);
		}

	private:
		std::mutex mutex;
		Collector<Queries> collector;
		std::atomic_bool& observationRequired;
		std::atomic_bool resetPending{ false };
		bool readThisFrame = false, stopping = false;
	};

	namespace detail
	{
		inline std::atomic_bool observationRequired{ false };
	}

	/** Cold and idle hooks perform only this atomic load, without constructing sampler state. */
	inline bool NeedsObservation() { return detail::observationRequired.load(std::memory_order_acquire); }
	/** Uses cached runtime detection; no compositor timing fields are trusted on OpenComposite. */
	bool IsRuntime();
	/** Requests sampling for this overlay update without making graphics calls or enabling pass profiling. */
	Snapshot RequestSnapshot(bool includeSamples);
	/** Ends reader demand after every overlay update, including hidden-menu measurement updates. */
	void FinishReadFrame();
	/** Called under the VR presentation-work lock after pose waiting and around actual eye submission. */
	void BeginFrame(std::uint64_t cycle, bool posesValid);
	void BeforeSubmit(std::uint64_t cycle, unsigned eye);
	void AfterSubmit(std::uint64_t cycle, unsigned eye, bool accepted);
}
