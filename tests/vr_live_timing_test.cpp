#include "Utils/FlatFrameTiming.h"
#include "Utils/VRFrameTiming.h"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <iostream>
#include <openvr.h>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <vector>

#include "vr_live_timing_fixture.h"

namespace TestCadence
{
	std::int64_t counter = 1000;
	float engineSeconds = 0.01f;
}
struct LARGE_INTEGER
{
	std::int64_t QuadPart = 0;
};
bool QueryPerformanceFrequency(LARGE_INTEGER* frequency)
{
	frequency->QuadPart = 1000;
	return true;
}
bool QueryPerformanceCounter(LARGE_INTEGER* counter)
{
	counter->QuadPart = TestCadence::counter;
	return true;
}
namespace globals
{
	struct FrameState
	{
		std::uint32_t frameCount = 1;
	} frameState;
	auto* state = &frameState;
}
namespace RE
{
	float GetSecondsSinceLastFrame() { return TestCadence::engineSeconds; }
}

#include "vr_live_timing_under_test.h"

namespace
{
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}

	auto Now()
	{
		return std::chrono::steady_clock::time_point(std::chrono::milliseconds(10000 + TestRuntime::ticks * 10));
	}

	auto Read(bool includeSamples = true)
	{
		ProfilingRenderer::PerformanceTimingSummary summary;
		summary.frameCount = TestRuntime::gameFrame;
		CaptureOpenVRGameTiming(summary, Now(), includeSamples);
		NormalizeGameFrameTiming(summary);
		return summary;
	}

	auto Tick(bool advanceGame = true)
	{
		++TestRuntime::ticks;
		if (advanceGame)
			++TestRuntime::gameFrame;
		if (TestRuntime::mode != TestRuntime::Mode::Stale)
			++TestRuntime::compositorFrame;
		return Read();
	}

	void CheckLive(const ProfilingRenderer::PerformanceTimingSummary& summary)
	{
		Check(summary.frameMs > 0.0f && summary.fps > 0.0f && summary.hasGameGpu && summary.hasGameCpu,
			"all four overview counters must remain live without a measurement or profiler capture");
		Check(std::abs(summary.fps - 100.0f) < 0.001f && std::abs(summary.gameCpuMs - 2.3f) < 0.001f,
			"live updates must retain corrected cadence and CPU definitions");
	}

	void LiveAndRecovery()
	{
		using namespace TestRuntime;
		const auto captureStart = Tick();
		Check(!captureStart.hasFrameSample && captureStart.fps == 0.0f && captureStart.hasGameGpu && captureStart.hasGameCpu,
			"the initial frame must establish cadence without hiding independent CPU/GPU samples");
		for (unsigned i = 0; i < 3000; ++i) {
			auto summary = Tick();
			CheckLive(summary);
			Check(summary.vrTimingEpoch == captureStart.vrTimingEpoch && !summary.vrSamples.empty() &&
					  summary.vrSamples.back().systemTime > captureStart.vrSamples.back().systemTime,
				"polling during a capture must retain its clock epoch and advance the end timestamp");
			Check(summary.sampleFrameCount == compositorFrame - Util::VRFrameTiming::kCompletionLagFrames,
				"live capture must advance continuously beyond ten seconds");
			const auto calls = reads;
			auto repeated = Read();
			Check(reads == calls && repeated.sampleFrameCount == summary.sampleFrameCount,
				"same-frame UI callers must share a capture without extra runtime reads");
			const auto display = Read(false);
			Check(display.vrSamples.empty() && display.frameMs == summary.frameMs && display.gameCpuMs == summary.gameCpuMs &&
					  display.gameGpuMs == summary.gameGpuMs && display.vrTimingEpoch == summary.vrTimingEpoch &&
					  display.sampleFrameCount == summary.sampleFrameCount && display.vrLatestFrameIndex == summary.vrLatestFrameIndex,
				"display-only reads omit sample copies while retaining live timings and frame identities");
			Check(Read().vrSamples.size() == summary.vrSamples.size() && reads == calls,
				"display-only reads preserve the shared sample history for measurements without extra polling");
		}

		for (auto failure : { Mode::ReadFault, Mode::ResolveFault, Mode::Empty, Mode::NoCompositor }) {
			const auto epoch = Read().vrTimingEpoch;
			mode = failure;
			const auto before = resolves;
			for (unsigned i = 0; i < 200; ++i)
				Tick();
			Check(resolves - before <= 8, "failed reads must use a bounded retry rate");
			auto unavailable = Read();
			Check(!unavailable.hasGameGpu && !unavailable.hasGameCpu && unavailable.fps == 0,
				"unavailable timing must not be displayed as a frozen live reading");
			mode = Mode::Live;
			for (unsigned i = 0; i < 30; ++i)
				Tick();
			auto recovered = Read();
			CheckLive(recovered);
			Check(recovered.sampleFrameCount == compositorFrame - Util::VRFrameTiming::kCompletionLagFrames,
				"a failed read must not permanently disable capture");
			if (failure == Mode::ReadFault || failure == Mode::ResolveFault)
				Check(recovered.vrTimingEpoch > epoch, "fault recovery must break comparison sample ownership");
		}

		const auto previous = Read().vrLatestFrameIndex;
		for (unsigned i = 0; i < 2000; ++i)
			CheckLive(Tick(false));
		Check(Read().vrLatestFrameIndex > previous + 1900,
			"live compositor polling must continue when the game-frame counter does not advance");

		mode = Mode::Stale;
		for (unsigned i = 0; i < 150; ++i)
			Tick();
		Check(Read().vrDisplay.frame.count == 0, "duplicate history must expire rather than masquerade as live data");
		mode = Mode::Live;
		CheckLive(Tick());
	}

	void ReprojectedCadence()
	{
		TestRuntime::frameIntervalSeconds = 1.0 / 72.0;
		TestRuntime::clientIntervalMs = 1000.0f / 144.0f;
		TestRuntime::gameFrame += 100;
		Tick();
		const auto summary = Tick();
		Check(std::abs(summary.frameMs - 1000.0f / 72.0f) < 0.001f && std::abs(summary.fps - 72.0f) < 0.001f,
			"reprojected FPS must follow completed frame timestamps, not the shorter client interval");
		Check(summary.hasGameGpu && summary.hasGameCpu && std::abs(summary.gameCpuMs - 2.3f) < 0.001f,
			"reprojection must not change GPU or CPU timing availability");
		TestRuntime::frameIntervalSeconds = 0.01;
		TestRuntime::clientIntervalMs = 10.0f;
	}

	void FlatCadenceAfterMenuClose()
	{
		float sample = 0.0f;
		bool hasSample = false;
		for (int i = 0; i < 60; ++i) {
			++globals::state->frameCount;
			TestCadence::counter += 10;
			Check(std::abs(GetAverageGameFrameMs(sample, hasSample) - 10.0f) < 0.001f && hasSample,
				"flat cadence must average consecutive frames");
		}
		globals::state->frameCount += 500;
		TestCadence::counter += 5000;
		TestCadence::engineSeconds = 0.02f;
		Check(std::abs(GetAverageGameFrameMs(sample, hasSample) - 20.0f) < 0.001f && hasSample && sample == 20.0f,
			"reopening a menu must discard old averages and exclude elapsed closed-menu time");
		++globals::state->frameCount;
		TestCadence::counter += 30;
		Check(std::abs(GetAverageGameFrameMs(sample, hasSample) - 25.0f) < 0.001f && sample == 30.0f,
			"consecutive cadence after reopening must include present intervals");
		TestCadence::counter += 100;
		Check(std::abs(GetAverageGameFrameMs(sample, hasSample) - 25.0f) < 0.001f && sample == 30.0f,
			"same-frame readers must not duplicate cadence samples");
		globals::state->frameCount += 500;
		TestCadence::engineSeconds = 0.0f;
		Check(GetAverageGameFrameMs(sample, hasSample) == 0.0f && !hasSample && sample == 0.0f,
			"an invalid reopening sample must not display a stale average");
	}
}

int main()
{
	try {
		LiveAndRecovery();
		ReprojectedCadence();
		FlatCadenceAfterMenuClose();
		TestRuntime::mode = TestRuntime::Mode::LatestOnly;
		TestRuntime::gameFrame += 100;
		const auto repeatedLatest = Read();
		Check(!repeatedLatest.hasFrameSample && !repeatedLatest.hasGameGpu && !repeatedLatest.hasGameCpu,
			"latest-only compositor records were mistaken for completed history");
		using namespace Util::OpenCompositeTiming;
		testRuntime = true;
		testSnapshot.epoch = 17;
		testSnapshot.latestFrameIndex = 25;
		testSnapshot.latest = { .frameIndex = 24, .systemTime = 15.0, .frameMs = 10.0f, .gpuMs = 4.0f, .cpuMs = 6.0f, .hasFrame = true, .hasGpu = true, .hasCpu = true };
		testSnapshot.display.frame.Add(10.0f, true);
		testSnapshot.display.gpu.Add(4.0f, true);
		testSnapshot.display.cpu.Add(6.0f, true);
		testSnapshot.samples.push_back(testSnapshot.latest);
		const auto priorReads = TestRuntime::reads;
		const auto measured = Read();
		Check(measured.openCompositeTiming && measured.vrTimingEpoch == 17 && measured.vrLatestFrameIndex == 25 &&
				  measured.fps == 100.0f && measured.gameGpuMs == 4.0f && measured.gameCpuMs == 6.0f && measured.vrSamples.size() == 1,
			"OpenComposite did not use its measured history");
		Check(Read(false).vrSamples.empty() && TestRuntime::reads == priorReads, "OpenComposite read untrusted compositor estimates or copied history for display");
		testSnapshot = {};
		const auto unavailable = Read();
		Check(!unavailable.hasFrameSample && !unavailable.hasGameGpu && !unavailable.hasGameCpu,
			"missing OpenComposite measurements fell back to compositor estimates");
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	std::cout << "VR live timing and recovery tests passed\n";
}
