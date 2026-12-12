#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <numeric>
#include <optional>

namespace CSX::ProfilerRecording
{
	inline constexpr std::size_t kJumpBaselineFrames = 60;
	inline constexpr std::size_t kJumpBaselineMinimum = 10;

	struct JumpObservation
	{
		std::optional<double> baselineMs, increaseMs;
		std::optional<bool> jump, capExceeded;
		std::size_t baselineSamples = 0;
	};

	/** Compares each valid observation with the median of preceding eligible samples. */
	class FrameTimeJump
	{
	public:
		void Reset() noexcept { count = next = 0; }

		JumpObservation Observe(double value, bool valid, bool eligible, double jumpMs, bool capEnabled, double capMs)
		{
			JumpObservation result;
			if (!eligible) {
				Reset();
				return result;
			}
			if (!valid || !std::isfinite(value) || value < 0)
				return result;
			result.baselineSamples = count;
			if (count >= kJumpBaselineMinimum) {
				auto sorted = samples;
				auto middle = sorted.begin() + count / 2;
				std::nth_element(sorted.begin(), middle, sorted.begin() + count);
				result.baselineMs = count % 2 ? *middle : std::midpoint(*std::max_element(sorted.begin(), middle), *middle);
				result.increaseMs = value - *result.baselineMs;
				result.jump = *result.increaseMs > jumpMs;
			}
			if (capEnabled)
				result.capExceeded = value > capMs;
			samples[next] = value;
			next = (next + 1) % samples.size();
			count = std::min(count + 1, samples.size());
			return result;
		}

	private:
		std::array<double, kJumpBaselineFrames> samples{};
		std::size_t count = 0, next = 0;
	};
}
