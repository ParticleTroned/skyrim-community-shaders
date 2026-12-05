#pragma once

#include "Utils/Finite.h"

#include <cmath>
#include <cstdint>

namespace PerformanceOverlayTiming
{
	/** Samples contiguous render frames without counting hidden time or repeated draws. */
	class FrameSampler
	{
	public:
		/** Drops clock continuity and the smoothed display history. */
		void Reset() { *this = {}; }

		/** Allows callers to reject repeated draws before reading the clock. */
		bool HasFrame(std::uint32_t frame) const { return hasFrame && frame == lastFrame; }

		/** Accepts positive counter deltas at a stable frequency; gaps establish a new baseline. */
		bool Update(std::uint32_t frame, std::int64_t counter, std::int64_t frequency, float smoothingSeconds)
		{
			if (HasFrame(frame))
				return false;
			const bool contiguous = hasFrame && frame == lastFrame + 1u;
			const bool validCounter = lastCounter > 0 && counter > lastCounter && frequency > 0 && frequency == lastFrequency;
			const auto previousCounter = lastCounter;
			lastFrame = frame;
			lastCounter = counter;
			lastFrequency = frequency;
			hasFrame = true;
			if (counter <= previousCounter)
				lastCounter = 0;
			if (!contiguous || !validCounter || !Util::IsFinite(smoothingSeconds) || smoothingSeconds <= 0) {
				frameTimeMs = smoothTimeSumMs = smoothFrameWeight = 0;
				return false;
			}

			frameTimeMs = 1000.0 * static_cast<double>(counter - previousCounter) / static_cast<double>(frequency);
			// Weight elapsed time and frame count together so the ratio remains time per frame.
			const double decay = std::exp(-frameTimeMs / (static_cast<double>(smoothingSeconds) * 1000.0));
			smoothTimeSumMs = smoothTimeSumMs * decay + frameTimeMs;
			smoothFrameWeight = smoothFrameWeight * decay + 1.0;
			return true;
		}

		/** Returns zero until a complete contiguous frame has been sampled. */
		float FrameTimeMs() const { return static_cast<float>(frameTimeMs); }
		/** Returns the time-weighted mean frame time, or zero without valid history. */
		float SmoothedFrameTimeMs() const { return smoothFrameWeight > 0 ? static_cast<float>(smoothTimeSumMs / smoothFrameWeight) : 0; }

	private:
		std::uint32_t lastFrame = 0;
		std::int64_t lastCounter = 0;
		std::int64_t lastFrequency = 0;
		bool hasFrame = false;
		double frameTimeMs = 0;
		double smoothTimeSumMs = 0;
		double smoothFrameWeight = 0;
	};
}
