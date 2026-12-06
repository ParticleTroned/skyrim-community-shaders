#pragma once

#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <span>

#ifdef _MSC_VER
// Compensated sums require ordered operations even in fast-math release builds.
#	pragma float_control(precise, on, push)
#endif

namespace PerformanceOverlayTiming
{
	/** Owner-thread statistics for contiguous, visible render frames, including hitches. */
	class FrameStatistics
	{
	public:
		static constexpr double kWindowMs = 5000;
		static constexpr double kMinimumMs = 1000;
		static constexpr std::size_t kCapacity = 4096;
		struct Result
		{
			double coverageMs = 0;
			std::size_t samples = 0;
			float averageFps = 0;
			float onePercentLowFps = 0;
			bool ready = false;
			bool capacityLimited = false;
		};

		/** Visibility changes discard history without touching the independent A/B sampler. */
		void SetActive(bool value)
		{
			if (active != value) {
				Reset();
				active = value;
			}
		}
		bool IsActive() const { return active; }
		const Result& GetResult() const { return result; }
		std::uint64_t Revision() const { return revision; }

		/** Clears logical storage and timing continuity; allocated storage remains reusable. */
		void Reset()
		{
			ClearWindow();
			hasFrame = false;
		}

		/** Updates at most once per frame; invalid samples and gaps establish a new baseline. */
		void Update(std::uint32_t frame, bool valid, float frameMs, float refreshSeconds)
		{
			if (!active || (hasFrame && frame == lastFrame))
				return;
			const bool contiguous = hasFrame && frame == lastFrame + 1u;
			lastFrame = frame;
			hasFrame = true;
			if (!contiguous || !valid || !Util::IsFinite(frameMs) || frameMs <= 0) {
				ClearWindow();
				return;
			}

			if (count == kCapacity) {
				RemoveOldest();
				lostCoverage = true;
			}
			frames[(head + count) % kCapacity] = frameMs;
			++count;
			AddDuration(frameMs);
			while (count > 1 && (sumMs - frames[head]) + compensationMs >= kWindowMs)
				RemoveOldest();
			const double totalMs = sumMs + compensationMs;
			if (totalMs >= kWindowMs)
				lostCoverage = false;
			if (lostCoverage) {
				++revision;
				result = {};
				result.coverageMs = totalMs;
				result.samples = count;
				result.capacityLimited = true;
			}

			elapsedMs += frameMs;
			const double intervalMs = 1000.0 * Util::ClampFinite(refreshSeconds, 0.25f, 2.0f, 0.5f);
			if (elapsedMs >= intervalMs) {
				elapsedMs = 0;
				Refresh();
			}
		}

	private:
		void ClearWindow()
		{
			++revision;
			head = count = 0;
			sumMs = compensationMs = elapsedMs = 0;
			lostCoverage = false;
			result = {};
		}
		void RemoveOldest()
		{
			AddDuration(-static_cast<double>(frames[head]));
			head = (head + 1) % kCapacity;
			if (--count == 0)
				sumMs = compensationMs = 0;
		}
		void AddDuration(double duration)
		{
			// Preserve small frame durations while a very long hitch is in the window.
			const double next = sumMs + duration;
			compensationMs += std::abs(sumMs) >= std::abs(duration) ? (sumMs - next) + duration : (duration - next) + sumMs;
			sumMs = next;
		}
		void Refresh()
		{
			++revision;
			const double totalMs = sumMs + compensationMs;
			result = {};
			result.coverageMs = totalMs;
			result.samples = count;
			result.capacityLimited = lostCoverage;
			if (lostCoverage || count == 0 || totalMs < kMinimumMs)
				return;
			const auto firstCount = std::min(count, kCapacity - head);
			std::copy_n(frames.begin() + head, firstCount, scratch.begin());
			std::copy_n(frames.begin(), count - firstCount, scratch.begin() + firstCount);
			const auto percentile = (99 * (count - 1)) / 100;
			std::nth_element(scratch.begin(), scratch.begin() + percentile, scratch.begin() + count);
			result.averageFps = static_cast<float>(1000.0 * count / totalMs);
			result.onePercentLowFps = 1000.0f / scratch[percentile];
			result.ready = true;
		}

		std::array<float, kCapacity> frames{}, scratch{};
		std::size_t head = 0, count = 0;
		double sumMs = 0, compensationMs = 0, elapsedMs = 0;
		std::uint32_t lastFrame = 0;
		std::uint64_t revision = 0;
		bool active = false, hasFrame = false, lostCoverage = false;
		Result result;
	};

	/** Centered moments for a graph's entire buffer, including zero-filled warmup entries. */
	class GraphMoments
	{
	public:
		/** Rebuild after resizing or a full rotation to bound accumulated rounding error. */
		void Rebuild(std::span<const float> values)
		{
			mean = squaredDeviations = 0;
			std::size_t count = 0;
			for (double value : values) {
				const double delta = value - mean;
				mean += delta / ++count;
				squaredDeviations += delta * (value - mean);
			}
			replacements = 0;
		}

		/** Call after replacing one value; the span is the updated graph population. */
		void Replace(float oldValue, float newValue, std::span<const float> values)
		{
			if (values.empty()) {
				Rebuild(values);
				return;
			}
			const double oldMean = mean;
			const double previousDeviations = squaredDeviations;
			const double delta = static_cast<double>(newValue) - oldValue;
			mean += delta / values.size();
			squaredDeviations += delta * ((newValue - mean) + (oldValue - oldMean));
			// Removing a dominant hitch can cancel almost all significant bits.
			if (++replacements >= values.size() || squaredDeviations < 0 ||
				(previousDeviations > 0 && squaredDeviations < previousDeviations * 1e-8))
				Rebuild(values);
		}
		double Mean() const { return mean; }
		double StandardDeviation(std::size_t count) const { return count ? std::sqrt(std::max(0.0, squaredDeviations) / count) : 0; }

	private:
		double mean = 0, squaredDeviations = 0;
		std::size_t replacements = 0;
	};
}

#ifdef _MSC_VER
#	pragma float_control(pop)
#endif
