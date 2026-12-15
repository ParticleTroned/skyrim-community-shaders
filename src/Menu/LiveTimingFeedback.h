#pragma once

#include "PerformanceTuningStatistics.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

namespace MenuUI
{
	/** Passive edit feedback from unique timing samples; owns no polling or capture work. */
	class LiveTimingFeedback
	{
	public:
		struct Sample
		{
			float milliseconds = 0.0f;
			std::uint64_t identity = 0;
		};
		using Samples = std::array<Sample, 3>;  // Frame, GPU, CPU; FPS follows inverse frame cadence.
		static constexpr double kBlockSeconds = 0.25;
		static constexpr double kSettleSeconds = 1.0;
		static constexpr double kHighlightSeconds = 5.0;
		static constexpr double kMaximumGapSeconds = 0.5;

		/** Start a fresh comparison; rapid edits share the last stable baseline. */
		void Changed(double now)
		{
			if (!std::isfinite(now) || lastObservation < 0.0 || now < lastObservation || now - lastObservation > kMaximumGapSeconds)
				return;
			if (lastChange == now)
				return;
			for (auto& metric : metrics) {
				if (!pending)
					metric.hasBaseline = Statistics(metric, metric.baseline, metric.baselineVariance);
				metric.blocks = {};
				metric.current = {};
				metric.direction = 0;
			}
			lastChange = now;
			settleUntil = now + kSettleSeconds;
			blockStart = -1.0;
			completedBlocks = 0;
			head = 0;
			pending = true;
		}

		/** Consume only new samples while visible; gaps invalidate comparisons. */
		void Observe(double now, const Samples& samples)
		{
			if (!std::isfinite(now)) {
				*this = {};
				return;
			}
			if (lastObservation >= 0.0 && (now < lastObservation || now - lastObservation > kMaximumGapSeconds))
				*this = {};
			lastObservation = now;
			std::array<bool, 3> fresh{};
			for (std::size_t i = 0; i < metrics.size(); ++i) {
				auto& metric = metrics[i];
				const auto& sample = samples[i];
				if (metric.lastSampleTime >= 0.0 && now - metric.lastSampleTime > kMaximumGapSeconds) {
					// Retain the identity so a stalled sample cannot become fresh again.
					const auto identity = metric.lastIdentity;
					metric = {};
					metric.lastIdentity = identity;
				}
				if (!sample.identity || sample.identity == metric.lastIdentity || !PerformanceTuningStatistics::IsValidTiming(sample.milliseconds))
					continue;
				if (sample.identity < metric.lastIdentity)
					metric = {};
				metric.lastIdentity = sample.identity;
				metric.lastSampleTime = now;
				fresh[i] = true;
			}
			if (now < settleUntil)
				return;
			if (blockStart < 0.0)
				blockStart = now;
			while (now - blockStart >= kBlockSeconds) {
				for (auto& metric : metrics) {
					metric.blocks[head] = metric.current;
					metric.current = {};
				}
				head = (head + 1) % kBlockCount;
				completedBlocks = std::min(completedBlocks + 1, kBlockCount);
				blockStart += kBlockSeconds;
				if (pending && completedBlocks == kBlockCount) {
					for (auto& metric : metrics) {
						double mean = 0.0, variance = 0.0;
						if (!metric.hasBaseline || !Statistics(metric, mean, variance))
							continue;
						const double delta = mean - metric.baseline;
						const auto significance = PerformanceTuningStatistics::EvaluateSignificance(delta, std::sqrt(variance + metric.baselineVariance));
						if (std::abs(delta) >= std::max(kMinimumChangeMs, metric.baseline * kMinimumChangeFraction) && significance.significant)
							metric.direction = delta < 0.0 ? -1 : 1;
					}
					pending = false;
					highlightUntil = now + kHighlightSeconds;
				}
			}
			for (std::size_t i = 0; i < metrics.size(); ++i)
				if (fresh[i])
					PerformanceTuningStatistics::AddMoment(metrics[i].current, samples[i].milliseconds, 1.0);
		}

		/** Negative means green, positive magenta; expired or unavailable changes remain neutral. */
		[[nodiscard]] std::array<int, 4> Directions(double now) const
		{
			if (!std::isfinite(now) || now >= highlightUntil || now < lastObservation || now - lastObservation > kMaximumGapSeconds)
				return {};
			return { metrics[0].direction, metrics[0].direction, metrics[1].direction, metrics[2].direction };
		}

	private:
		static constexpr std::size_t kBlockCount = 4;
		static constexpr double kMinimumChangeMs = 0.1;
		static constexpr double kMinimumChangeFraction = 0.02;
		struct Metric
		{
			std::array<PerformanceTuningStatistics::Moments, kBlockCount> blocks{};
			PerformanceTuningStatistics::Moments current;
			double baseline = 0.0, baselineVariance = 0.0;
			double lastSampleTime = -1.0;
			std::uint64_t lastIdentity = 0;
			int direction = 0;
			bool hasBaseline = false;
		};
		static bool Statistics(const Metric& metric, double& mean, double& variance)
		{
			for (const auto& block : metric.blocks)
				if (block.sampleWeight < 2.0)
					return false;
			return PerformanceTuningStatistics::TryGetBlockMeanStatistics(metric.blocks, mean, variance);
		}
		std::array<Metric, 3> metrics{};
		std::size_t head = 0, completedBlocks = 0;
		double blockStart = -1.0, lastObservation = -1.0, lastChange = -1.0;
		double settleUntil = 0.0, highlightUntil = 0.0;
		bool pending = false;
	};
}
