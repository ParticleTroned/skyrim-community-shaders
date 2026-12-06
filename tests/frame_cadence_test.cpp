#include "Utils/FrameCadenceCapture.h"

#include <cmath>
#include <iostream>
#include <limits>
#include <stdexcept>

namespace
{
	using namespace Util::FrameCadence;

	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	void Near(float actual, float expected, const char* message)
	{
		Check(std::isfinite(actual) && std::abs(actual - expected) < 0.001f, message);
	}

	void BoundariesAndStatistics()
	{
		Capture capture;
		Check(!capture.WantsSample(0) && capture.GetSnapshot().captureId == 0, "inspection started an idle capture");
		Check(!capture.Start(0, 1000) && !capture.Start(301, 1000) && !capture.Start(2, 0) && !capture.Start(2, -1), "invalid request admitted");
		Check(capture.Start(3, 1000) && !capture.Start(1, 1000), "active capture was replaced");
		capture.Sample(10, 100);
		Check(capture.GetSnapshot().samples == 0 && !capture.WantsSample(10), "baseline became an interval");
		capture.Sample(10, 9999);
		capture.Sample(11, 110);
		capture.Sample(12, 130);
		capture.Sample(13, 160);
		const auto result = capture.GetSnapshot();
		Check(result.state == State::Completed && result.samples == 3 && result.firstFrame == 10 && result.lastFrame == 13, "capture boundaries are incorrect");
		Near(result.lastMs, 30, "last interval is incorrect");
		Near(result.statistics.average, 20, "mean is incorrect");
		Near(result.statistics.p95, 29, "p95 must interpolate");
		Near(result.statistics.p99, 29.8f, "p99 must interpolate");
		capture.Sample(14, 500);
		capture.Cancel(StopReason::UserCancelled);
		Check(!capture.WantsSample(14) && capture.GetSnapshot().samples == 3 && capture.GetSnapshot().state == State::Completed, "terminal capture changed on inspection or cancellation");
		Check(capture.Start(1, 1000), "completed capture cannot restart");
		Check(capture.GetSnapshot().captureId == result.captureId + 1 && capture.GetSnapshot().samples == 0 && !capture.GetSnapshot().hasBaseline, "new capture reused stale identity or history");
		capture.Sample(42, 500);
		capture.Sample(43, 510);
		Near(capture.GetSnapshot().statistics.p99, 10, "single-sample percentile is incorrect");
	}

	void FailuresAndHitches()
	{
		for (const auto invalid : { int64_t{ 0 }, int64_t{ -1 }, int64_t{ 100 }, int64_t{ 99 } }) {
			Capture capture;
			Check(capture.Start(2, 1000), "start failed");
			capture.Sample(1, 100);
			capture.Sample(2, invalid);
			Check(capture.GetSnapshot().state == State::Cancelled && capture.GetSnapshot().reason == StopReason::ClockUnavailable && capture.GetSnapshot().samples == 0, "invalid clock became timing data");
		}
		Capture capture;
		Check(capture.Start(3, 1000), "start failed");
		capture.Sample(10, 100);
		capture.Sample(11, 5100);
		Near(capture.GetSnapshot().lastMs, 5000, "genuine long hitch was clipped");
		capture.Sample(13, 5120);
		Check(capture.GetSnapshot().state == State::Cancelled && capture.GetSnapshot().reason == StopReason::FrameDiscontinuity && capture.GetSnapshot().samples == 1, "discontinuity combined separate frame windows");
		for (const auto reason : { StopReason::UserCancelled, StopReason::DeviceReleased }) {
			Check(capture.Start(3, 1000), "restart failed");
			capture.Sample(20, 200);
			capture.Sample(21, 215);
			capture.Cancel(reason);
			Check(!capture.WantsSample(22) && capture.GetSnapshot().reason == reason && capture.GetSnapshot().samples == 1, "cancellation lost prefix or continued sampling");
		}
	}

	void BoundsAndWrap()
	{
		Capture capture;
		Check(capture.Start(kCapacity, 1000), "capacity rejected");
		const uint32_t first = std::numeric_limits<uint32_t>::max() - 150;
		for (uint32_t interval = 0; interval <= kCapacity + 10; ++interval)
			capture.Sample(first + interval, 1000 + interval * 10);
		Check(capture.GetSnapshot().state == State::Completed && capture.GetSnapshot().samples == kCapacity, "capacity or frame wrap changed sample count");
		Near(capture.GetSnapshot().statistics.average, 10, "frame wrap corrupted intervals");
		Check(capture.Start(1, 1), "extreme clock start failed");
		capture.Sample(0, 1);
		capture.Sample(1, std::numeric_limits<int64_t>::max());
		Check(std::isfinite(capture.GetSnapshot().statistics.average) && capture.GetSnapshot().state == State::Completed, "valid positive clock range overflowed");
	}
}

int main()
{
	try {
		BoundariesAndStatistics();
		FailuresAndHitches();
		BoundsAndWrap();
		std::cout << "Frame cadence capture cases passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
