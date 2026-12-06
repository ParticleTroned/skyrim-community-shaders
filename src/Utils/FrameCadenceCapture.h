#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "ProfilerTiming.h"

#	include <array>
#	include <cstdint>
#	include <limits>

namespace Util::FrameCadence
{
	inline constexpr uint32_t kCapacity = 300;
	enum class State
	{
		None,
		Running,
		Completed,
		Cancelled
	};
	enum class StopReason
	{
		None,
		UserCancelled,
		ClockUnavailable,
		FrameDiscontinuity,
		DeviceReleased
	};

	struct Snapshot
	{
		uint64_t captureId = 0;
		State state = State::None;
		StopReason reason = StopReason::None;
		uint32_t requestedFrames = 0;
		uint32_t samples = 0;
		uint32_t firstFrame = 0;
		uint32_t lastFrame = 0;
		bool hasBaseline = false;
		float lastMs = 0.0f;
		ProfilerTiming::Statistics statistics;
	};

	/** Owner-thread, bounded engine cadence capture; independent of pass profiling. */
	class Capture
	{
	public:
		/** Starts a fresh capture without replacing an active session or accepting invalid bounds. */
		bool Start(uint32_t frames, int64_t frequency)
		{
			if (snapshot.state == State::Running || frames == 0 || frames > kCapacity || frequency <= 0 ||
				snapshot.captureId == std::numeric_limits<uint64_t>::max())
				return false;
			const auto id = snapshot.captureId + 1;
			snapshot = {};
			snapshot.captureId = id;
			snapshot.state = State::Running;
			snapshot.requestedFrames = frames;
			ticksToMs = 1000.0 / static_cast<double>(frequency);
			lastCounter = 0;
			statisticsDirty = false;
			return true;
		}

		/** Rejects idle and repeated boundaries before the caller reads the clock. */
		bool WantsSample(uint32_t frame) const
		{
			return snapshot.state == State::Running && (!snapshot.hasBaseline || frame != snapshot.lastFrame);
		}

		/** Keeps genuine hitches; invalid clocks or frame gaps terminate the contiguous capture. */
		void Sample(uint32_t frame, int64_t counter)
		{
			if (!WantsSample(frame))
				return;
			if (counter <= 0 || (snapshot.hasBaseline && counter <= lastCounter)) {
				Cancel(StopReason::ClockUnavailable);
				return;
			}
			if (snapshot.hasBaseline && frame != snapshot.lastFrame + uint32_t{ 1 }) {
				Cancel(StopReason::FrameDiscontinuity);
				return;
			}
			if (snapshot.hasBaseline) {
				snapshot.lastMs = static_cast<float>(static_cast<double>(counter - lastCounter) * ticksToMs);
				history[snapshot.samples++] = snapshot.lastMs;
				statisticsDirty = true;
				if (snapshot.samples == snapshot.requestedFrames)
					snapshot.state = State::Completed;
			} else {
				snapshot.firstFrame = frame;
				snapshot.hasBaseline = true;
			}
			snapshot.lastFrame = frame;
			lastCounter = counter;
		}

		/** Retains the valid prefix and its identity while stopping all further sampling. */
		void Cancel(StopReason reason)
		{
			if (snapshot.state == State::Running) {
				snapshot.state = State::Cancelled;
				snapshot.reason = reason;
			}
		}

		/** Inspection never starts capture; both percentiles share one cached statistics calculation. */
		const Snapshot& GetSnapshot() const
		{
			if (statisticsDirty) {
				snapshot.statistics = ProfilerTiming::CalculateStatistics({ history.data(), snapshot.samples });
				statisticsDirty = false;
			}
			return snapshot;
		}

	private:
		std::array<float, kCapacity> history{};
		mutable Snapshot snapshot;
		mutable bool statisticsDirty = false;
		double ticksToMs = 0.0;
		int64_t lastCounter = 0;
	};
}
#endif
