#include "Features/PerformanceOverlay/FrameStatistics.h"
#include "Features/PerformanceOverlay/FrameTiming.h"
#include "Utils/GraphSampleGate.h"

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

namespace
{
	using PerformanceOverlayTiming::FrameSampler;
	constexpr std::int64_t frequency = 720000;

	void Require(bool condition)
	{
		if (!condition)
			throw std::runtime_error("overlay frame timing contract failed");
	}

	void Near(float value, double expected)
	{
		Require(std::isfinite(value) && std::abs(value - expected) < 1e-4);
	}

	void CheckSteadyRates()
	{
		for (int rate : { 30, 60, 90, 120, 240 }) {
			FrameSampler sampler;
			std::int64_t counter = 1;
			Require(!sampler.Update(0, counter, frequency, 0.5f));
			for (std::uint32_t frame = 1; frame <= 1000; ++frame) {
				counter += frequency / rate;
				Require(sampler.Update(frame, counter, frequency, 0.5f));
				Near(sampler.FrameTimeMs(), 1000.0 / rate);
				Near(sampler.SmoothedFrameTimeMs(), 1000.0 / rate);
			}
		}
	}

	void CheckContinuity()
	{
		FrameSampler sampler;
		Require(!sampler.Update(0, 1000, 1000, 0.25f));
		Require(sampler.Update(1, 1010, 1000, 0.25f));
		Require(sampler.HasFrame(1));
		Require(!sampler.Update(1, 1020, 1000, 0.25f));
		Require(sampler.Update(2, 1030, 1000, 0.25f));
		Near(sampler.FrameTimeMs(), 20);
		const double decay = std::exp(-20.0 / 250.0);
		Near(sampler.SmoothedFrameTimeMs(), (10 * decay + 20) / (decay + 1));
		Require(!sampler.Update(100, 6030, 1000, 0.25f));
		Near(sampler.SmoothedFrameTimeMs(), 0);
		Require(sampler.Update(101, 6040, 1000, 0.25f));
		Near(sampler.SmoothedFrameTimeMs(), 10);

		sampler.Reset();
		constexpr auto last = std::numeric_limits<std::uint32_t>::max();
		Require(!sampler.Update(last - 1, 1000, 1000, 0.5f));
		Require(sampler.Update(last, 1020, 1000, 0.5f));
		Require(sampler.Update(0, 1040, 1000, 0.5f));
		Near(sampler.SmoothedFrameTimeMs(), 20);
	}

	void CheckInvalidInput()
	{
		for (std::int64_t counter : { -1, 0, 999, 1000 }) {
			FrameSampler sampler;
			sampler.Update(0, 1000, 1000, 0.5f);
			Require(!sampler.Update(1, counter, 1000, 0.5f));
			Near(sampler.FrameTimeMs(), 0);
			Require(!sampler.Update(2, 2000, 1000, 0.5f));
			Require(sampler.Update(3, 2020, 1000, 0.5f));
			Near(sampler.FrameTimeMs(), 20);
			Near(sampler.SmoothedFrameTimeMs(), 20);
		}
		for (std::int64_t invalidFrequency : { -1, 0, 2000 }) {
			FrameSampler sampler;
			sampler.Update(0, 1000, 1000, 0.5f);
			Require(!sampler.Update(1, 1020, invalidFrequency, 0.5f));
			Near(sampler.SmoothedFrameTimeMs(), 0);
			Require(!sampler.Update(2, 1040, 1000, 0.5f));
			Require(sampler.Update(3, 1060, 1000, 0.5f));
			Near(sampler.SmoothedFrameTimeMs(), 20);
		}
		for (float smoothing : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			FrameSampler sampler;
			sampler.Update(0, 1000, 1000, 0.5f);
			Require(!sampler.Update(1, 1020, 1000, smoothing));
			Near(sampler.SmoothedFrameTimeMs(), 0);
			Require(sampler.Update(2, 1040, 1000, 0.5f));
			Near(sampler.SmoothedFrameTimeMs(), 20);
		}
		FrameSampler sampler;
		sampler.Update(0, 1, 1, 0.5f);
		Require(sampler.Update(1, std::numeric_limits<std::int64_t>::max(), 1, 0.5f));
		Require(std::isfinite(sampler.FrameTimeMs()) && sampler.FrameTimeMs() > 0);
	}

	void CheckGraphWarmup()
	{
		FrameSampler sampler;
		Util::GraphSampleGate gate;
		for (std::uint32_t frame = 0; frame <= Util::GraphSampleGate::kWarmupFrames; ++frame) {
			const bool valid = sampler.Update(frame, 1000 + 20 * frame, 1000, 0.5f);
			if (!valid)
				gate.Reset();
			Require(gate.ShouldSample(frame, 0) == (frame == Util::GraphSampleGate::kWarmupFrames));
			if (frame > 0)
				Near(sampler.SmoothedFrameTimeMs(), 20);
		}
	}

	void CheckWindowStatistics()
	{
		using PerformanceOverlayTiming::FrameStatistics;
		for (int rate : { 30, 60, 90, 120, 240 }) {
			FrameStatistics stats;
			stats.SetActive(true);
			for (std::uint32_t frame = 0; frame < rate * 12; ++frame)
				stats.Update(frame, true, 1000.0f / rate, .5f);
			const auto result = stats.GetResult();
			Require(result.ready && !result.capacityLimited);
			Require(result.coverageMs >= 5000 && result.coverageMs < 5000 + 1000.0 / rate + .001);
			Near(result.averageFps, rate);
			Near(result.onePercentLowFps, rate);
			stats.SetActive(false);
			stats.Update(9999, true, 5000, .5f);
			Require(!stats.GetResult().ready && stats.GetResult().samples == 0);
		}
		FrameStatistics stats;
		stats.SetActive(true);
		for (std::uint32_t frame = 0; frame <= 100; ++frame)
			stats.Update(frame, true, 10, .25f);
		Require(stats.GetResult().ready);
		Near(stats.GetResult().averageFps, 100);
		const auto before = stats.GetResult().samples;
		stats.Update(100, false, 5000, .25f);
		Require(stats.GetResult().samples == before);
		stats.Update(102, true, 10000, .25f);
		Require(!stats.GetResult().ready);
		stats.Update(103, true, 1000, .25f);
		Near(stats.GetResult().averageFps, 1);
		Near(stats.GetResult().onePercentLowFps, 1);
		stats.Update(104, false, 10, .25f);
		Require(!stats.GetResult().ready);
		for (float invalid : { 0.0f, -1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
			stats.Reset();
			stats.Update(0, true, 10, .25f);
			stats.Update(1, true, invalid, .25f);
			Require(!stats.GetResult().ready && stats.GetResult().samples == 0);
		}
		stats.Reset();
		stats.Update(UINT32_MAX, true, 10, .25f);
		stats.Update(0, true, 1000, .25f);
		Require(stats.GetResult().ready);
	}

	void CheckPercentileAndCapacity()
	{
		using PerformanceOverlayTiming::FrameStatistics;
		FrameStatistics stats;
		stats.SetActive(true);
		stats.Update(0, true, 250, .25f);
		for (std::uint32_t frame = 1; frame <= 21; ++frame)
			stats.Update(frame, true, frame == 20 ? 500.0f : frame == 21 ? 1000.0f :
																		   250.0f,
				.25f);
		Require(stats.GetResult().samples == 16 && stats.GetResult().coverageMs == 5000);
		Near(stats.GetResult().averageFps, 3.2);
		Near(stats.GetResult().onePercentLowFps, 2);

		stats.Reset();
		stats.Update(0, true, 10, .25f);
		stats.Update(1, true, 1e21f, .25f);
		for (std::uint32_t frame = 2; frame <= 501; ++frame)
			stats.Update(frame, true, 10, .25f);
		Require(stats.GetResult().samples == 500 && stats.GetResult().coverageMs == 5000);
		Near(stats.GetResult().averageFps, 100);

		stats.Reset();
		for (std::uint32_t frame = 0; frame <= FrameStatistics::kCapacity + 1; ++frame)
			stats.Update(frame, true, 1, .001f);
		Require(stats.GetResult().capacityLimited && !stats.GetResult().ready);
		for (std::uint32_t frame = FrameStatistics::kCapacity + 2; frame < FrameStatistics::kCapacity + 202; ++frame)
			stats.Update(frame, true, 10, .001f);
		Require(!stats.GetResult().capacityLimited && stats.GetResult().ready && stats.GetResult().coverageMs >= 5000);

		stats.Reset();
		std::size_t lastCount = 0;
		std::uint32_t lastRefresh = 0;
		for (std::uint32_t frame = 0; frame <= 400; ++frame) {
			stats.Update(frame, true, 10, .001f);
			if (stats.GetResult().samples != lastCount) {
				Require(frame - lastRefresh >= 25);
				lastRefresh = frame;
				lastCount = stats.GetResult().samples;
			}
		}
	}

	void CheckGraphMoments()
	{
		PerformanceOverlayTiming::GraphMoments moments;
		std::mt19937 random(3022);
		for (std::size_t count : { 1u, 120u, 600u, 1800u }) {
			std::vector<float> values(count, 0);
			moments.Rebuild(values);
			for (std::size_t frame = 0; frame < count * 5; ++frame) {
				const auto index = frame % count;
				const float old = values[index];
				values[index] = frame == count ? 1e21f : 1 + (random() % 10000) / 100.0f;
				moments.Replace(old, values[index], values);
				double mean = 0;
				for (double value : values)
					mean += value / count;
				double variance = 0;
				for (double value : values)
					variance += (value - mean) * (value - mean) / count;
				Require(std::abs(moments.Mean() - mean) <= std::max(1e-6, std::abs(mean) * 1e-10));
				Require(std::abs(moments.StandardDeviation(count) - std::sqrt(variance)) <= std::max(1e-6, std::sqrt(variance) * 1e-10));
			}
		}
	}
}

int main()
{
	CheckSteadyRates();
	CheckContinuity();
	CheckInvalidInput();
	CheckGraphWarmup();
	CheckWindowStatistics();
	CheckPercentileAndCapacity();
	CheckGraphMoments();
}
