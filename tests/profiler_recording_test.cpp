#include "Diagnostics/EngineUpdateSampler.h"
#include "Diagnostics/FrameTimeJump.h"
#include "Diagnostics/PresentationAnomaly.h"
#include "Diagnostics/ProfilerRecording.h"
#include "Diagnostics/WorldDetail.h"

#include <chrono>
#include <fstream>
#include <iostream>
#include <iterator>
#include <latch>
#include <limits>
#include <stdexcept>
#include <thread>

namespace
{
	using CSX::ProfilerRecording::Recorder;
	using Json = nlohmann::json;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	void PresentationAndDetailPolicy()
	{
		CSX::ProfilerRecording::PresentationAnomaly anomaly;
		for (unsigned i = 0; i < 80; ++i)
			Check(!anomaly.Observe(1, true).jump.value_or(false), "stable mispresentations triggered an incident");
		Check(anomaly.Observe(2, true).jump.value_or(false), "worsening mispresentation was not detected");
		for (unsigned i = 0; i < 60; ++i)
			anomaly.Observe(2, true);
		Check(!anomaly.Observe(2, true).jump.value_or(true), "mispresentation baseline did not adapt");
		anomaly.Observe(0, false);
		Check(!anomaly.Observe(3, true).jump.has_value(), "ineligible context retained presentation baseline");
		using namespace CSX::ProfilerRecording::WorldDetail;
		Start(false);
		for (unsigned i = 0; i < 1000; ++i)
			Check(!IsActiveOnOwnerThread(), "inactive detail scope admitted");
		Check(skippedScopes.load() == 0 && ownerThread.load() == nullptr && !budget.initialized,
			"inactive detail checked ownership or changed scope state");
		Start(true);
		Check(!OnOwnerThread(), "detail ran before an owner was established");
		BindOwner();
		Check(OnOwnerThread(), "profiler owner thread rejected");
		std::atomic_bool otherAccepted{ true };
		std::thread other([&] { otherAccepted.store(OnOwnerThread()); });
		other.join();
		Check(!otherAccepted.load(), "non-owner thread admitted");
		Check(skippedScopes.load() == 2, "unowned detail scopes were not counted");
		skippedScopes.store(0);
		for (unsigned i = 0; i < kMaximumScopesPerFrame; ++i)
			Check(Admit(100), "detail budget rejected an allowed scope");
		Check(!Admit(100) && skippedScopes.load() == 1, "detail budget failed to report saturation");
		Start(true);
		BindOwner();
		Check(Admit(100), "new capture inherited an exhausted detail budget in the same frame");
		Check(Admit(101), "detail budget did not reset for the next frame");
		enabled.store(false);
	}
	void Finish(Recorder& recorder)
	{
		recorder.Stop("test_stop");
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!recorder.Finished() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		Check(recorder.Finished(), "recording did not finalize");
		Check(recorder.Status()["failure"].is_null(), "recording failed");
		Check(recorder.Status()["finalized"] == true, "journal was not flushed");
	}
	std::vector<Json> Read(const std::filesystem::path& path)
	{
		std::ifstream file(path);
		std::vector<Json> result;
		for (std::string line; std::getline(file, line);) result.push_back(Json::parse(line));
		return result;
	}
	std::string ReadBytes(const std::filesystem::path& path)
	{
		std::ifstream file(path, std::ios::binary);
		return std::string(std::istreambuf_iterator<char>(file), {});
	}
	void Journal(const std::filesystem::path& path)
	{
		Recorder recorder;
		Check(recorder.Finished() && !recorder.WantsCapture(), "recorder is not dormant initially");
		Check(!recorder.Start(path, { std::numeric_limits<double>::quiet_NaN(), 0.5 }, {}, [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }), "invalid CPU threshold accepted");
		Check(!recorder.Start(path, { 10, std::numeric_limits<double>::infinity() }, {}, [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }), "invalid GPU threshold accepted");
		Check(!std::filesystem::exists(path), "invalid start touched disk");
		Check(recorder.Start(path, { 2, 5, true, 2, 5 }, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.qpc = frame * 100;
			context.intervalMs = frame == 20 || frame == 21 ? 10.6 : frame == 24 || frame == 25 ? 200 :
			                                                                                      9;
			context.loading = frame == 21;
			context.menuOpen = frame == 24;
			context.nativeOverrun = frame == 22;
			return context;
		}),
			"start failed");
		std::vector<Profiler::TimerResult> timers(1);
		timers[0].name = "Example::Pass";
		timers[0].hasCpu = timers[0].hasGpu = true;
		for (uint32_t frame = 1; frame <= 30; ++frame) {
			recorder.Boundary(frame);
			timers[0].cpuTimeMs = frame == 20 || frame == 21 ? 3.0f : 1.0f;
			recorder.Cpu(frame, timers, frame != 23);
			if (frame > 1) {
				timers[0].gpuTimeMs = frame - 1 == 20 ? 6.0f : 2.0f;
				recorder.Resolved(frame - 1, timers, true, frame - 1 != 23);
			}
		}
		Finish(recorder);
		const auto rows = Read(path);
		Check(rows.front()["kind"] == "start" && rows.back()["kind"] == "stop", "journal boundaries missing");
		Check(rows.front()["worldDetailScopes"].is_object() && rows.front()["worldDetail"] == false &&
				  rows.back()["worldDetailSkippedScopes"] == 0,
			"detail recording metadata missing");
		bool found = false, invalid = false, native = false, missing = false, macro = false;
		for (const auto& row : rows) {
			if (row["kind"] != "frame")
				continue;
			const auto frame = row["engineFrame"].get<uint32_t>();
			if (frame == 20) {
				Check(row["overrun"] == true && row["cpuCapExceeded"] == true && row["gpuCapExceeded"] == true && row["cpu"]["Example::Pass"] == 3 && row["gpu"]["Example::Pass"] == 6, "CPU/GPU timings mismatched source frames");
				Check(row["passDeltas"].size() == 2 && row["passDeltas"][0]["domain"] == "gpu" && row["passDeltas"][0]["deltaMs"] == 4, "pass increase baseline was incorrect");
				found = true;
			}
			if (frame == 21)
				Check(row["overrun"] == false && row["eligible"] == false && row["cpuCapExceeded"].is_null(), "loading eligibility or threshold evidence was incorrect");
			if (frame == 22) {
				Check(row["nativeOverrun"] == true && row["engineOverrun"] == false && row["passDeltas"].empty(), "unmatched HMD observation blamed engine passes");
				native = true;
			}
			if (frame == 23) {
				Check(row["cpuSelfMs"].is_null() && row["gpuSelfMs"].is_null(), "invalid measurements became zero");
				invalid = true;
			}
			if (frame == 24)
				Check(row["overrun"] == false && row["eligible"] == false, "CSX menu frame triggered a gameplay incident");
			if (frame == 25) {
				Check(row["engineOverrun"] == false && row["intervalMs"] == 200, "frame interval triggered a threshold incident");
				macro = true;
			}
			if (frame == 30) {
				Check(row["gpuComplete"] == false && row["gpuSelfMs"].is_null(), "missing delayed GPU result became valid");
				missing = true;
			}
		}
		Check(found && invalid && native && missing && macro, "incident context or incomplete evidence missing");
		const auto original = ReadBytes(path);
		Check(!recorder.Start(path, {}, Json::object(), [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }), "journal was overwritten");
		Check(recorder.Status()["finalized"] == false && !recorder.Status()["failure"].is_null(), "failed restart retained a successful completion state");
		Check(ReadBytes(path) == original, "existing recording changed");
	}

	void RecordingSegments(const std::filesystem::path& first, const std::filesystem::path& second)
	{
		Recorder recorder;
		const auto context = [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; };
		Check(recorder.Start(first, { 2, 3 }, Json::object(), context), "first recording failed to start");
		Finish(recorder);
		const auto original = ReadBytes(first);
		Check(recorder.Start(second, { 4, 5 }, Json::object(), context), "second recording failed to start");
		Finish(recorder);
		Check(ReadBytes(first) == original, "a later recording changed the first file");
		Check(Read(first).front()["cpuJumpMs"] == 2 && Read(second).front()["cpuJumpMs"] == 4,
			"recording segments did not retain their own thresholds");
	}

	void MissingAndInvalid(const std::filesystem::path& path)
	{
		Recorder recorder;
		Check(recorder.Start(path, { 8, 8 }, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.intervalMs = 9;
			context.nativeOverrun = true;
			return context;
		}),
			"second recording failed to start");
		Profiler::TimerResult timer;
		timer.name = "Invalid";
		timer.hasGpu = timer.hasCpu = true;
		timer.cpuTimeMs = -1;
		timer.gpuTimeMs = std::numeric_limits<float>::quiet_NaN();
		recorder.Boundary(7);
		recorder.Cpu(7, { timer }, true);
		recorder.Resolved(7, { timer }, true, true);
		Finish(recorder);
		const auto rows = Read(path);
		const auto& frame = rows.at(1);
		Check(frame["engineFrame"] == 7 && frame["cpuComplete"] == false && frame["gpuComplete"] == false,
			"invalid data was accepted despite successful caller flags");
		Check(frame["cpu"]["Invalid"].is_null() && frame["gpu"]["Invalid"].is_null(), "invalid pass values leaked");
		Check(frame["cpuJump"].is_null() && frame["gpuJump"].is_null(), "missing threshold evidence was reported as a negative");
		Check(rows.back()["incompleteCpuFrames"] == 1 && rows.back()["incompleteGpuFrames"] == 1, "missing evidence counts incorrect");
	}

	void WorkerFailure(const std::filesystem::path& path)
	{
		std::latch releaseWriter(1);
		Recorder recorder;
		Check(recorder.Start(path, {}, Json::object(), [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }, [&] { releaseWriter.wait(); throw std::runtime_error("injected worker failure"); }), "worker failure fixture did not start");
		recorder.Boundary(1);
		releaseWriter.count_down();
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!recorder.Finished() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		Check(recorder.Finished() && !recorder.WantsCapture(), "failed worker left captures active");
		Check(recorder.Status()["finalized"] == false && recorder.Status()["failure"] == "injected worker failure", "worker failure was swallowed");
		Check(recorder.Status()["droppedPackets"] == 1, "failed worker retained queued data instead of retiring it");
	}

	void SaturationAndShutdown(const std::filesystem::path& path)
	{
		std::latch releaseWriter(1);
		Recorder recorder;
		Check(recorder.Start(path, {}, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			return context; }, [&] { releaseWriter.wait(); }), "saturation fixture failed to start");
		for (uint32_t frame = 1; frame <= 2048; ++frame)
			recorder.Boundary(frame);
		const auto dropped = recorder.Status()["droppedPackets"].get<uint64_t>();
		releaseWriter.count_down();
		recorder.Shutdown();
		Check(dropped > 0 && recorder.Status()["finalized"] == true, "overloaded writer failed to drop or finalize");
		const auto rows = Read(path);
		Check(rows.back()["kind"] == "stop" && rows.back()["frames"].get<uint64_t>() + dropped == 2048,
			"shutdown discarded the final accepted packet batch");
		Check(rows.back()["incompleteCpuFrames"] == rows.back()["frames"], "unreceived timings looked complete");
	}

	void JumpBaseline()
	{
		using CSX::ProfilerRecording::FrameTimeJump;
		FrameTimeJump cpu, gpu;
		CSX::ProfilerRecording::Settings settings;
		settings.cpuJumpMs = 2;
		settings.gpuJumpMs = 4;
		settings.frameCpuJumpMs = 7;
		settings.engineCpuJumpMs = 8;
		settings.csxGpuJumpMs = 9;
		Check(settings.FrameCpuJump() == 2 && settings.EngineCpuJump() == 2 && settings.CsxGpuJump() == 4, "disabled advanced thresholds affected detection");
		settings.advanced = true;
		Check(settings.FrameCpuJump() == 7 && settings.EngineCpuJump() == 8 && settings.CsxGpuJump() == 9, "advanced thresholds were not independent");
		for (int i = 0; i < 10; ++i) {
			auto observation = cpu.Observe(4, true, true, 3, false, 8);
			Check(!observation.jump && !observation.capExceeded, "warm-up or disabled cap produced a result");
			gpu.Observe(6, true, true, 2, false, 8);
		}
		auto boundary = cpu.Observe(7, true, true, 3, false, 8);
		Check(boundary.jump == false && boundary.increaseMs == 3, "jump threshold boundary fired");
		auto spike = cpu.Observe(9, true, true, 3, false, 8);
		Check(spike.jump == true && spike.baselineMs == 4 && spike.increaseMs == 5 && !spike.capExceeded, "CPU spike or disabled cap incorrect");
		Check(gpu.Observe(6, true, true, 2, false, 8).jump == false, "CPU baseline contaminated GPU baseline");
		Check(!cpu.Observe(100, false, true, 3, true, 8).capExceeded, "invalid timing triggered a cap");
		cpu.Observe(0, true, false, 3, true, 8);
		auto capped = cpu.Observe(9, true, true, 3, true, 8);
		Check(!capped.jump && capped.capExceeded == true && capped.baselineSamples == 0, "cap did not operate during warm-up");
	}

	void EngineSampler()
	{
		using namespace CSX::ProfilerRecording;
		EngineEligibility eligibility;
		eligibility.Observe(100, true);
		eligibility.Observe(200, true);
		eligibility.Observe(300, false);
		eligibility.Observe(400, true);
		Check(!eligibility.Eligible(50, 150) && !eligibility.Eligible(350, 450), "unknown update eligibility was inferred");
		Check(eligibility.Eligible(150, 250) == true && eligibility.Eligible(250, 350) == false && eligibility.Eligible(310, 390) == false,
			"update interval crossed a pause or menu transition incorrectly");
		eligibility.Observe(90, true);
		Check(!eligibility.Eligible(100, 200), "backward clock retained stale eligibility");
		EngineUpdateSampler sampler;
		sampler.Start();
		const auto generation = sampler.Generation();
		EngineUpdateSampler::Token token{ generation, 100, 4, 12 };
		sampler.Complete(token, 125, 5);
		std::array<EngineUpdateSample, EngineUpdateSampler::kCapacity> result{};
		Check(sampler.Drain(result) == 1 && result[0].start == 100 && result[0].end == 125 &&
				  result[0].startFrame == 4 && result[0].endFrame == 5 && result[0].thread == 12,
			"engine interval was not preserved");
		sampler.Complete(token, 225, 6);
		sampler.Complete(token, 175, 7);
		Check(sampler.Drain(result, 200) == 1 && result[0].end == 175,
			"future engine update blocked an eligible update");
		Check(sampler.Drain(result, 224) == 0 && sampler.Drain(result, 225) == 1 && result[0].end == 225,
			"engine update was not retained until its end was covered by context");
		for (size_t i = 0; i < EngineUpdateSampler::kCapacity + 1; ++i)
			sampler.Complete(token, 125, 5);
		Check(sampler.Lost() == 1, "engine queue overflow was not reported");
		sampler.Stop();
		Check(sampler.DrainFinal(result) == EngineUpdateSampler::kCapacity, "stop did not retain pending update intervals");
		sampler.Start();
		sampler.Complete(token, 125, 5);
		Check(sampler.Drain(result) == 0 && sampler.Lost() == 0, "stale engine update crossed recording generations");
		sampler.Stop();
	}

	void FinalEngineUpdates(const std::filesystem::path& path)
	{
		using namespace CSX::ProfilerRecording;
		auto& sampler = GetEngineUpdateSampler();
		sampler.Start();
		Recorder recorder;
		Check(recorder.Start(path, {}, Json::object(), [](uint32_t) { return FrameContext{}; }), "engine drain fixture failed to start");
		const EngineUpdateSampler::Token token{ sampler.Generation(), 100, 4, 12 };
		sampler.Complete(token, 125, 5);
		Finish(recorder);
		const auto rows = Read(path);
		Check(rows.size() == 3 && rows[1]["kind"] == "engine_update_unclassified" && rows[1]["startQpc"] == 100 &&
				  rows[1]["endQpc"] == 125 && rows.back()["engineUpdateUndrained"] == 1,
			"completed update was lost at stop or assigned an unverified context");
	}

	void DelayedEngineIncident(const std::filesystem::path& path)
	{
		Recorder recorder;
		Check(recorder.Start(path, {}, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.menuOpen = frame == 2;
			context.engineOverrun = frame == 2;
			return context;
		}),
			"delayed engine fixture failed to start");
		for (uint32_t frame = 1; frame <= 3; ++frame)
			recorder.Boundary(frame);
		Finish(recorder);
		const auto rows = Read(path);
		bool found = false;
		for (const auto& row : rows)
			if (row["kind"] == "frame" && row["engineFrame"] == 2) {
				Check(row["eligible"] == false && row["engineUpdateOverrun"] == true && row["detected"] == true,
					"eligible prior engine update was discarded on menu arrival");
				found = true;
			}
		Check(found, "delayed engine incident not retained");
	}

	void FlatJumps(const std::filesystem::path& path)
	{
		Recorder recorder;
		CSX::ProfilerRecording::Settings settings;
		settings.advanced = true;
		settings.frameCpuJumpMs = 3;
		settings.frameGpuJumpMs = 4;
		settings.csxCpuJumpMs = settings.csxGpuJumpMs = 20;
		Check(recorder.Start(path, settings, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.flatExpected = true;
			return context;
		}),
			"flat fixture failed to start");
		Profiler::TimerResult pass;
		pass.name = "Example::Pass";
		pass.hasCpu = pass.hasGpu = true;
		pass.cpuTimeMs = pass.gpuTimeMs = 1;
		for (uint32_t frame = 1; frame <= 16; ++frame) {
			recorder.Boundary(frame);
			recorder.Cpu(frame, { pass }, true);
			recorder.Resolved(frame, { pass }, true, true);
			Util::FlatFrameTiming::Sample sample;
			sample.frame = frame;
			sample.presentId = frame + 100;
			sample.hasCpu = true;
			sample.cpuMs = frame == 12 ? 9 : 4;
			sample.resolved = false;
			if (frame == 12) {
				auto stale = sample;
				stale.resolved = stale.hasGpu = true;
				stale.gpuMs = 99;
				recorder.FlatTiming(stale, 1, true, true);
			}
			recorder.FlatTiming(sample, 2, frame != 14, false);
			if (frame != 14) {
				sample.resolved = sample.hasGpu = true;
				sample.gpuMs = frame == 13 ? 12 : 6;
				if (frame == 12) {
					auto stale = sample;
					++stale.presentId;
					stale.gpuMs = 99;
					recorder.FlatTiming(stale, 2, true, true);
				}
				recorder.FlatTiming(sample, 2, true, true);
			}
		}
		Finish(recorder);
		const auto rows = Read(path);
		unsigned checked = 0;
		for (const auto& row : rows) {
			if (row["kind"] != "frame")
				continue;
			const auto frame = row["engineFrame"].get<uint32_t>();
			const auto& flat = row.at("flat");
			if (frame == 12) {
				Check(flat["presentId"] == 112 && flat["cpuDetection"]["jump"] == true && flat["gpuDetection"]["jump"] == false && row["cpuJump"] == false,
					"flat CPU jump or frame identity missing");
				++checked;
			} else if (frame == 13) {
				Check(flat["gpuDetection"]["jump"] == true && flat["cpuDetection"]["jump"] == false, "flat GPU jump missing");
				++checked;
			} else if (frame == 14) {
				Check(flat["accepted"] == false && flat["cpuMs"].is_null() && flat["gpuMs"].is_null(), "rejected Present produced timing");
				++checked;
			} else if (frame == 15) {
				Check(flat["cpuDetection"]["jump"].is_null() && flat["gpuDetection"]["jump"].is_null(), "rejected Present failed to reset baseline");
				++checked;
			}
		}
		Check(checked == 4 && rows.back()["incompleteFlatCpuFrames"] == 1 && rows.back()["incompleteFlatGpuFrames"] == 1,
			"flat incident evidence or missing counters incorrect");
	}

	void IndependentJumps(const std::filesystem::path& path)
	{
		Recorder recorder;
		Check(recorder.Start(path, { 2, 3, true, 9, 10 }, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.intervalMs = 100;
			context.paused = frame == 16;
			context.nativeOverrun = frame == 82;
			return context;
		}),
			"jump fixture failed to start");
		Profiler::TimerResult timer;
		timer.name = "Example::Pass";
		timer.hasCpu = timer.hasGpu = true;
		for (uint32_t frame = 1; frame <= 82; ++frame) {
			timer.cpuTimeMs = frame == 11 ? 4 : frame == 13            ? 9 :
			                                frame == 14 || frame == 15 ? 10 :
			                                frame >= 18                ? 5 :
			                                                             1;
			timer.gpuTimeMs = frame == 12 ? 6 : frame == 15 ? 11 :
			                                frame >= 18     ? 6 :
			                                                  2;
			recorder.Boundary(frame);
			recorder.Cpu(frame, { timer }, frame != 15);
			recorder.Resolved(frame, { timer }, true, frame != 15);
		}
		Finish(recorder);
		const auto rows = Read(path);
		unsigned checked = 0;
		for (const auto& row : rows) {
			if (row["kind"] != "frame")
				continue;
			const auto frame = row["engineFrame"].get<uint32_t>();
			if (frame == 10) {
				Check(row["cpuJump"].is_null() && row["cpuBaselineSamples"] == 9, "baseline warm-up was not respected");
				++checked;
			} else if (frame == 11) {
				Check(row["cpuJump"] == true && row["gpuJump"] == false && row["cpuBaselineMs"] == 1 && row["cpuIncreaseMs"] == 3, "CPU-only jump missing");
				++checked;
			} else if (frame == 12) {
				Check(row["cpuJump"] == false && row["gpuJump"] == true && row["gpuBaselineMs"] == 2 && row["gpuIncreaseMs"] == 4, "GPU-only jump missing");
				++checked;
			} else if (frame == 13) {
				Check(row["cpuCapExceeded"] == false, "cap fired on its exact boundary");
				++checked;
			} else if (frame == 14) {
				Check(row["cpuCapExceeded"] == true && row["gpuCapExceeded"] == false, "independent CPU cap missing");
				++checked;
			} else if (frame == 15) {
				Check(row["cpuJump"].is_null() && row["gpuJump"].is_null() && row["cpuCapExceeded"].is_null() && row["gpuCapExceeded"].is_null(), "incomplete timings were accepted");
				++checked;
			} else if (frame == 17) {
				Check(row["cpuJump"].is_null() && row["gpuJump"].is_null() && row["cpuBaselineSamples"] == 0, "pause did not reset the baseline");
				++checked;
			} else if (frame == 81) {
				Check(row["cpuJump"] == false && row["gpuJump"] == false && row["cpuBaselineMs"] == 5 && row["gpuBaselineMs"] == 6, "baseline did not adapt to sustained changes");
				++checked;
			}
		}
		Check(checked == 8, "jump evidence missing from the journal");
	}

	void PassBaselineDuringIncident(const std::filesystem::path& path)
	{
		Recorder recorder;
		CSX::ProfilerRecording::Settings settings;
		settings.worldDetail = true;
		Check(recorder.Start(path, settings, Json::object(), [](uint32_t) {
			CSX::ProfilerRecording::FrameContext context;
			context.nativeOverrun = true;
			return context;
		}),
			"continuous incident fixture failed to start");
		Check(CSX::ProfilerRecording::WorldDetail::enabled.load(), "world detail did not arm with recording");
		Profiler::TimerResult timer;
		timer.name = "Example::Pass";
		timer.hasCpu = timer.hasGpu = true;
		for (uint32_t frame = 1; frame <= 81; ++frame) {
			timer.cpuTimeMs = frame <= 10 ? 1 : frame == 81 ? 11 :
			                                                  5;
			timer.gpuTimeMs = 1;
			recorder.Boundary(frame);
			recorder.Cpu(frame, { timer }, true);
			recorder.Resolved(frame, { timer }, true, true);
		}
		Finish(recorder);
		Check(!CSX::ProfilerRecording::WorldDetail::enabled.load(), "world detail remained active after stop");
		bool found = false;
		for (const auto& row : Read(path)) {
			if (row.value("kind", "") != "frame")
				continue;
			if (row["engineFrame"] == 80) {
				Check(row["nativeOverrun"] == true && row["engineOverrun"] == false &&
						  !row["passDeltas"].empty() && row["passDeltaContext"].is_string(),
					"unmatched native trigger lost its labeled engine-frame context");
			}
			if (row["engineFrame"] != 81)
				continue;
			Check(row["cpuJump"] == true && row["passDeltas"][0]["baselineMs"] == 5 &&
					  row["passDeltas"][0]["deltaMs"] == 6,
				"pass baseline did not adapt during continuous incident");
			found = true;
		}
		Check(found, "continuous incident evidence missing");
	}

	void IndependentPassEvidence(const std::filesystem::path& path, bool cpuValid)
	{
		Recorder recorder;
		Check(recorder.Start(path, {}, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.nativeOverrun = frame == 12;
			return context;
		}),
			"independent pass fixture failed to start");
		Profiler::TimerResult pass;
		pass.name = "Example::Pass";
		pass.hasCpu = pass.hasGpu = true;
		for (uint32_t frame = 1; frame <= 12; ++frame) {
			pass.cpuTimeMs = pass.gpuTimeMs = frame == 12 ? 2 : 1;
			recorder.Boundary(frame);
			recorder.Cpu(frame, { pass }, cpuValid);
			recorder.Resolved(frame, { pass }, cpuValid, !cpuValid);
		}
		recorder.Cpu(500, { pass }, true);
		recorder.Resolved(500, { pass }, true, true);
		Finish(recorder);
		const auto rows = Read(path);
		const auto& incident = rows.at(rows.size() - 2);
		const auto& deltas = incident.at("passDeltas");
		Check(incident["engineFrame"] == 12 && deltas.size() == 1 &&
				  deltas[0]["domain"] == (cpuValid ? "cpu" : "gpu") && deltas[0]["deltaMs"] == 1 &&
				  deltas[0]["baselineSamples"] == 11,
			"missing domain suppressed valid pass evidence or invented a baseline");
		Check(rows.back()["unmatchedTimingPackets"] == 2 && recorder.Status()["unmatchedTimingPackets"] == 2,
			"timing packets without context were silently discarded");
	}

}

int main()
{
	try {
		const auto directory = std::filesystem::temp_directory_path() / ("csx-profiler-recording-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		PresentationAndDetailPolicy();
		std::filesystem::create_directory(directory);
		Journal(directory / "incidents.jsonl");
		RecordingSegments(directory / "first.jsonl", directory / "second.jsonl");
		MissingAndInvalid(directory / "invalid.jsonl");
		WorkerFailure(directory / "failed.jsonl");
		SaturationAndShutdown(directory / "saturated.jsonl");
		JumpBaseline();
		EngineSampler();
		FinalEngineUpdates(directory / "engine-final.jsonl");
		DelayedEngineIncident(directory / "engine.jsonl");
		FlatJumps(directory / "flat.jsonl");
		IndependentJumps(directory / "thresholds.jsonl");
		PassBaselineDuringIncident(directory / "continuous.jsonl");
		IndependentPassEvidence(directory / "cpu-only.jsonl", true);
		IndependentPassEvidence(directory / "gpu-only.jsonl", false);
		std::filesystem::remove(directory / "incidents.jsonl");
		std::filesystem::remove(directory / "first.jsonl");
		std::filesystem::remove(directory / "second.jsonl");
		std::filesystem::remove(directory / "invalid.jsonl");
		std::filesystem::remove(directory / "failed.jsonl");
		std::filesystem::remove(directory / "saturated.jsonl");
		std::filesystem::remove(directory / "thresholds.jsonl");
		std::filesystem::remove(directory / "continuous.jsonl");
		std::filesystem::remove(directory / "cpu-only.jsonl");
		std::filesystem::remove(directory / "gpu-only.jsonl");
		std::filesystem::remove(directory / "flat.jsonl");
		std::filesystem::remove(directory / "engine.jsonl");
		std::filesystem::remove(directory / "engine-final.jsonl");
		std::filesystem::remove(directory);
		std::cout << "Profiler recording frame matching, incident and failure tests passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
