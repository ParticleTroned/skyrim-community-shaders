#include "Features/PerformanceOverlay/FrameTiming.h"
#include "Utils/GraphSampleGate.h"

#include <cmath>
#include <cstdint>
#include <initializer_list>
#include <limits>
#include <stdexcept>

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
}

int main()
{
	CheckSteadyRates();
	CheckContinuity();
	CheckInvalidInput();
	CheckGraphWarmup();
}
