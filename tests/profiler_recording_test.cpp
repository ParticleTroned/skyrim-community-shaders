#include "Diagnostics/ProfilerRecording.h"

#include <chrono>
#include <fstream>
#include <iostream>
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
	void Journal(const std::filesystem::path& path)
	{
		Recorder recorder;
		Check(recorder.Finished() && !recorder.WantsCapture(), "recorder is not dormant initially");
		Check(!recorder.Start(path, { std::numeric_limits<double>::quiet_NaN(), 0.5 }, {}, [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }), "invalid budget accepted");
		Check(!std::filesystem::exists(path), "invalid start touched disk");
		Check(recorder.Start(path, { 10, 0.25 }, Json::object(), [](uint32_t frame) {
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
			timers[0].cpuTimeMs = frame == 20 ? 3.0f : 1.0f;
			recorder.Cpu(frame, timers, frame != 23);
			if (frame > 1) {
				timers[0].gpuTimeMs = frame - 1 == 20 ? 6.0f : 2.0f;
				recorder.Resolved(frame - 1, timers, true, frame - 1 != 23);
			}
		}
		Finish(recorder);
		const auto rows = Read(path);
		Check(rows.front()["kind"] == "start" && rows.back()["kind"] == "stop", "journal boundaries missing");
		bool found = false, invalid = false, native = false, missing = false, macro = false;
		for (const auto& row : rows) {
			if (row["kind"] != "frame")
				continue;
			const auto frame = row["engineFrame"].get<uint32_t>();
			if (frame == 20) {
				Check(row["overrun"] == true && row["cpu"]["Example::Pass"] == 3 && row["gpu"]["Example::Pass"] == 6, "CPU/GPU timings mismatched source frames");
				Check(row["passDeltas"].size() == 2 && row["passDeltas"][0]["domain"] == "gpu" && row["passDeltas"][0]["deltaMs"] == 4, "pass increase baseline was incorrect");
				found = true;
			}
			if (frame == 21)
				Check(row["overrun"] == false && row["eligible"] == false, "loading was reported as gameplay stutter");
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
				Check(row["engineOverrun"] == true && row["intervalMs"] == 200, "large stall was filtered out");
				macro = true;
			}
			if (frame == 30) {
				Check(row["gpuComplete"] == false && row["gpuSelfMs"].is_null(), "missing delayed GPU result became valid");
				missing = true;
			}
		}
		Check(found && invalid && native && missing && macro, "incident context or incomplete evidence missing");
		Check(!recorder.Start(path, {}, Json::object(), [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }), "journal was overwritten");
		Check(recorder.Status()["finalized"] == false && !recorder.Status()["failure"].is_null(), "failed restart retained a successful completion state");
		Check(Read(path).size() == rows.size(), "existing recording changed");
	}

	void MissingAndInvalid(const std::filesystem::path& path)
	{
		Recorder recorder;
		Check(recorder.Start(path, { 8, 0 }, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.intervalMs = 9;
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

	void WithinBudgetJumps(const std::filesystem::path& path, bool enabled, double margin)
	{
		Recorder recorder;
		Check(recorder.Start(path, { 10, margin, enabled }, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.frame = frame;
			context.intervalMs = frame == 9 || frame >= 15 ? 9 : frame == 13 ? 5.5 :
			                                                 frame == 14     ? 5.6 :
			                                                                   5;
			context.paused = frame == 86;
			return context;
		}),
			"within-budget fixture failed to start");
		Profiler::TimerResult timer;
		timer.name = "Example::Pass";
		timer.hasCpu = timer.hasGpu = true;
		timer.cpuTimeMs = 1;
		for (uint32_t frame = 1; frame <= 88; ++frame) {
			timer.gpuTimeMs = frame == 15 ? 4.0f : 2.0f;
			recorder.Boundary(frame);
			recorder.Cpu(frame, { timer }, true);
			recorder.Resolved(frame, { timer }, true, true);
		}
		Finish(recorder);
		const auto rows = Read(path);
		if (!enabled || margin == 5) {
			Check(rows.size() == 2 && rows.back()["incidents"] == 0, "disabled or low sensitivity within-budget detection still triggered");
			return;
		}
		bool jump = false, adapted = false, reset = false;
		for (const auto& row : rows) {
			if (row["kind"] != "frame")
				continue;
			const auto frame = row["engineFrame"].get<uint32_t>();
			if (frame == 9 || frame == 13)
				Check(row["detected"] == false, "baseline warmup or threshold boundary triggered an incident");
			if (frame == 14)
				Check(row["withinBudgetJump"] == true, "small within-budget increase was missed");
			if (frame == 15) {
				Check(row["withinBudgetJump"] == true && row["detected"] == true && row["overrun"] == false,
					"within-budget jump was missed or mislabeled as an overrun");
				Check(row["intervalBaselineMs"] == 5 && !row["passDeltas"].empty(), "jump baseline or pass correlation missing");
				jump = true;
			}
			if (frame == 85) {
				Check(row["withinBudgetJump"] == false && row["intervalBaselineMs"] == 9, "baseline did not adapt to sustained change");
				adapted = true;
			}
			if (frame == 87) {
				Check(row["withinBudgetJump"] == false && row["intervalBaselineMs"].is_null(), "paused context retained the old baseline");
				reset = true;
			}
		}
		Check(jump && adapted && reset, "within-budget incident evidence missing");
	}
}

int main()
{
	try {
		const auto directory = std::filesystem::temp_directory_path() / ("csx-profiler-recording-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		std::filesystem::create_directory(directory);
		Journal(directory / "incidents.jsonl");
		MissingAndInvalid(directory / "invalid.jsonl");
		WorkerFailure(directory / "failed.jsonl");
		SaturationAndShutdown(directory / "saturated.jsonl");
		WithinBudgetJumps(directory / "within-off.jsonl", false, 0.5);
		WithinBudgetJumps(directory / "within-on.jsonl", true, 0.5);
		WithinBudgetJumps(directory / "within-insensitive.jsonl", true, 5);
		std::filesystem::remove(directory / "incidents.jsonl");
		std::filesystem::remove(directory / "invalid.jsonl");
		std::filesystem::remove(directory / "failed.jsonl");
		std::filesystem::remove(directory / "saturated.jsonl");
		std::filesystem::remove(directory / "within-off.jsonl");
		std::filesystem::remove(directory / "within-on.jsonl");
		std::filesystem::remove(directory / "within-insensitive.jsonl");
		std::filesystem::remove(directory);
		std::cout << "Profiler recording frame matching, incident and failure tests passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
