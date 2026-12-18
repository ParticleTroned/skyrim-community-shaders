#include "Diagnostics/CubemapDetailJson.h"
#include "Diagnostics/EngineCpuAccountingJson.h"
#include "Diagnostics/EngineUpdateSampler.h"
#include "Diagnostics/FrameTimeJump.h"
#include "Diagnostics/PresentationAnomaly.h"
#include "Diagnostics/ProfilerRecording.h"
#include "Diagnostics/ProfilerReport.h"
#include "Diagnostics/RuntimeDetail.h"
#include "Diagnostics/SkylightingDetailJson.h"
#include "Diagnostics/WorldDetail.h"
#include "Utils/StringUtils.h"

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
	void SkylightingPublication()
	{
		namespace D = CSX::ProfilerRecording::SkylightingDetail;
		namespace W = CSX::ProfilerRecording::WorldDetail;
		static_assert(std::is_empty_v<D::Completion<false>> && std::is_trivially_destructible_v<D::Completion<false>>);
		W::Start(true);
		W::BindOwner();
		auto capture = D::Begin(17);
		Check(capture && CSX::ProfilerRecording::SkylightingSetupDetail::IsCurrent(capture->setupCpu), "capture did not retain its recording generation");
		{
			const D::Completion<true> finish(capture);
			capture->setupCpu.finished = true;
			Check(D::Take(17).unfinishedCaptures == 1, "setup completion published a still-mutable mask capture");
		}
		Check(capture->finished, "capture did not seal at scope exit");
		auto skipped = D::Begin(18);
		try {
			const D::Completion<true> finish(skipped);
			throw std::runtime_error("engine");
		} catch (const std::runtime_error&) {}
		Check(D::Take(18).count == 1 && skipped->finished && !skipped->completed, "exception or scheduling skip lost its completed metadata");
		W::Start(true);
		W::BindOwner();
		Check(!CSX::ProfilerRecording::SkylightingSetupDetail::IsCurrent(capture->setupCpu), "restart revived an old capture");
		Check(D::Take(18).count == 0, "restart published previous capture");
		W::Start(false);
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
	void HtmlLifecycle(const std::filesystem::path& directory)
	{
		const auto destination = directory / "report.jsonl";
		const auto report = directory / "report.html";
		Recorder recorder;
		const auto reader = [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; };
		bool wrote = false;
		const auto writer = [&](const std::filesystem::path& path, std::string_view contents) {
			auto journalPath = path;
			journalPath.replace_extension(".jsonl");
			std::ifstream journal(journalPath);
			const std::string bytes{ std::istreambuf_iterator<char>(journal), {} };
			Check(bytes.find("\"kind\":\"stop\"") != std::string::npos, "HTML generated before journal finalization");
			std::ofstream output(path, std::ios::binary | std::ios::noreplace);
			output << contents;
			output.flush();
			if (!output)
				throw std::runtime_error("Report destination exists or cannot be written");
			wrote = true;
		};
		Check(recorder.Start(destination, {}, { { "qpcFrequency", 10000 } }, reader, {}, writer), "HTML recording start failed");
		Check(recorder.Status()["reportState"] == "pending" && recorder.Status()["htmlReport"] == "", "report exposed before completion");
		Finish(recorder);
		Check(wrote && recorder.Status()["reportState"] == "ready" && std::filesystem::exists(report), "report not published");
		Check(recorder.Status()["reportError"].is_null(), "successful report has an error");
		const auto size = std::filesystem::file_size(report);
		const auto second = directory / "next.jsonl";
		const auto collision = directory / "next.html";
		{
			std::ofstream existing(collision);
			existing << "preserved";
		}
		Check(recorder.Start(second, {}, { { "qpcFrequency", 10000 } }, reader, {}, writer), "second HTML recording start failed");
		Finish(recorder);
		Check(recorder.Status()["reportState"] == "failed" && !recorder.Status()["reportError"].is_null() && recorder.Status()["htmlReport"] == "", "HTML failure was not isolated");
		Check(std::filesystem::file_size(collision) == 9 && std::filesystem::file_size(report) == size, "HTML report overwritten");
		Check(recorder.Status()["finalized"] == true && recorder.Status()["failure"].is_null(), "HTML failure invalidated JSONL");
		for (const auto& file : { destination, report, second, collision }) std::filesystem::remove(file);
	}
	std::vector<Json> Read(const std::filesystem::path& path);
	void StorageFailureFinalization(const std::filesystem::path& directory)
	{
		namespace J = CSX::ProfilerRecording::Journal;
		for (const bool headerFailure : { false, true }) {
			const auto path = directory / (headerFailure ? "header-space-failure.jsonl" : "admission-space-failure.jsonl");
			unsigned probes = 0;
			Recorder recorder({}, [&](const auto&) -> uint64_t {
				if (!headerFailure)
					return J::kMinimumFreeBytes;
				if (++probes > 1)
					throw std::runtime_error("space probe disconnected");
				return 20ull * 1024 * 1024 * 1024;
			});
			Check(recorder.Start(path, {}, { { "qpcFrequency", 1000 } }, [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }) == headerFailure, "storage admission did not fail at the expected stage");
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
			while (!recorder.Finished() && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			Check(recorder.Finished() && !recorder.WantsCapture(), "startup storage failure left recording active");
			const auto status = recorder.Status();
			Check(status["finishReason"] == (headerFailure ? "disk_space_check_failed" : "disk_space_reserve"), "startup storage failure lost its specific reason");
			if (headerFailure)
				Check(status["failure"] == "space probe disconnected", "header failure hid the space query error");
			Check(std::filesystem::remove(path) == headerFailure, "failed disk admission created a file");
		}
		const auto path = directory / "oversized-frame.jsonl";
		Recorder recorder({}, [](const auto&) { return 20ull * 1024 * 1024 * 1024; });
		Check(recorder.Start(path, {}, { { "qpcFrequency", 1000 } }, [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.qpc = 1000 + frame * 100;
			context.nativeOverrun = true;
			if (frame)
				context.engine = { { "testPadding", std::string(J::kMaximumLine, 'x') } };
			return context;
		}),
			"oversized frame fixture did not start");
		for (uint32_t frame = 0; frame < 2; ++frame) {
			recorder.Boundary(frame);
			recorder.Cpu(frame, {}, true);
			recorder.Resolved(frame, {}, true, true);
		}
		const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
		while (!recorder.Finished() && std::chrono::steady_clock::now() < deadline)
			std::this_thread::sleep_for(std::chrono::milliseconds(1));
		const auto status = recorder.Status();
		Check(recorder.Finished() && status["finalized"] == true && status["finishReason"] == "record_size_limit" && status["storageRejectedRecords"] == 1, "oversized frame failed to stop and finalize cleanly");
		Check(!status["failure"].is_null(), "oversized frame diagnostic was hidden");
		std::ifstream input(path, std::ios::binary);
		const auto model = CSX::ProfilerRecording::Report::Read(input);
		Check(model.savedFrames == 1 && model.footer["reason"] == "record_size_limit", "oversized frame made preceding data unreadable");
		input.close();
		std::filesystem::remove(path);
	}
	void RecordingParts(const std::filesystem::path& directory)
	{
		namespace J = CSX::ProfilerRecording::Journal;
		namespace W = CSX::ProfilerRecording::WorldDetail;
		struct Scenario
		{
			const char* name;
			bool limited = false, collision = false, reportSpace = false;
		};
		for (const auto scenario : { Scenario{ "parts.jsonl" }, Scenario{ "parts-limit.jsonl", true }, Scenario{ "parts-report-collision.jsonl", false, true }, Scenario{ "parts-report-space.jsonl", false, false, true } }) {
			const auto path = directory / scenario.name;
			const bool limited = scenario.limited;
			uint64_t available = 20ull * 1024 * 1024 * 1024;
			unsigned probes = 0;
			Recorder recorder({ 256 * 1024, limited ? 2u : 8u, J::kMinimumFreeBytes }, [&](const auto&) { ++probes; return available; });
			recorder.Boundary(0);
			recorder.Cpu(0, {}, true);
			recorder.Resolved(0, {}, true, true);
			Check(recorder.Finished() && recorder.Status()["bytes"] == 0 && probes == 0, "inactive recorder performed storage work");
			if (scenario.collision) {
				auto html = path;
				html.replace_extension(".html");
				std::ofstream sentinel(html);
				sentinel << "preserved";
			}
			CSX::ProfilerRecording::Settings settings;
			settings.worldDetail = true;
			Check(recorder.Start(path, settings, { { "qpcFrequency", 1000 } }, [](uint32_t frame) {
				CSX::ProfilerRecording::FrameContext context;
				context.qpc = 1000 + frame * 100;
				context.nativeOverrun = true;
				context.engine = { { "testPadding", std::string(32 * 1024, 'x') } };
				return context; }, {}, [&](const std::filesystem::path& destination, std::string_view html) {
				Check(!recorder.WantsCapture(), "HTML generation interrupted an active walk");
				std::ofstream output(destination, std::ios::binary | std::ios::noreplace);
				output << html;
				Check(static_cast<bool>(output), "test HTML write failed");
				if (scenario.reportSpace)
					available = J::kMinimumFreeBytes - 1; }), "multipart recording did not start");
			const auto generation = W::generation.load();
			for (uint32_t frame = 0; frame < 30; ++frame) {
				recorder.Boundary(frame);
				recorder.Cpu(frame, {}, true);
				recorder.Resolved(frame, {}, true, true);
			}
			const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(3);
			while ((limited ? !recorder.Finished() : recorder.Status()["completedParts"].get<uint32_t>() == 0) && std::chrono::steady_clock::now() < deadline)
				std::this_thread::sleep_for(std::chrono::milliseconds(1));
			if (!limited) {
				Check(recorder.WantsCapture() && W::enabled && W::generation == generation, "rollover stopped or restarted the capture session");
				Finish(recorder);
			} else {
				Check(recorder.Finished() && !recorder.WantsCapture() && !W::enabled, "session quota did not stop and revoke capture");
				Check(recorder.Status()["finalized"] == true && recorder.Status()["failure"].is_null(), "quota stop failed to finalize cleanly");
				Check(recorder.Status()["finishReason"] == "session_size_limit" && recorder.Status()["storageRejectedRecords"].get<uint64_t>() > 0, "quota stop hid its reason or unsaved tail");
			}
			const auto status = recorder.Status();
			const auto completed = status["completedParts"].get<uint32_t>();
			Check(status["reportsCompleted"] == (scenario.collision ? completed - 1 : scenario.reportSpace ? 1u :
																											 completed),
				"part reports were lost or exceeded the disk limit");
			Check(status["reportState"] == (scenario.collision || scenario.reportSpace ? "partial" : "ready"), "partial report state was hidden");
			Check(status["reportError"].is_null() == (!scenario.collision && !scenario.reportSpace), "report error did not match completed parts");
			auto firstReport = J::PartPath(path, scenario.collision ? 2 : 1);
			firstReport.replace_extension(".html");
			Check(status["htmlReport"] == Util::PathToUtf8(firstReport), "first successful report is not accessible");
			const auto finalProbes = probes;
			recorder.Boundary(99);
			recorder.Cpu(99, {}, true);
			recorder.Resolved(99, {}, true, true);
			Check(probes == finalProbes, "stopped recording performed storage work");
			unsigned saved = 0;
			for (uint32_t part = 1; part <= status["completedParts"].get<uint32_t>(); ++part) {
				const auto current = J::PartPath(path, part);
				for (const auto& row : Read(current))
					if (row["kind"] == "frame")
						Check(row["engineFrame"] == saved++, "part boundary lost or duplicated frames");
				std::filesystem::remove(current);
				auto html = current;
				html.replace_extension(".html");
				if (scenario.collision && part == 1)
					Check(std::filesystem::file_size(html) == 9, "existing report was overwritten");
				Check(std::filesystem::remove(html) == (!scenario.reportSpace || part == 1), "part HTML presence differs from disk admission");
			}
			Check(limited || saved == 30, "multipart recording omitted frames");
		}
	}
	void CubemapMetadataPolicy()
	{
		namespace Detail = CSX::ProfilerRecording::CubemapDetail;
		namespace World = CSX::ProfilerRecording::WorldDetail;
		World::Start(false);
		Check(!Detail::Begin(321), "disabled cubemap capture allocated metadata");
		World::Start(true);
		World::BindOwner();
		auto capture = Detail::Begin(321);
		Check(capture && capture->frame == 321 && capture->ordinal == 0, "cubemap capture identity missing");
		capture->requestedFaceMask = 0x85;
		capture->sceneRootCount = 10;
		capture->Observe(3, 0);
		capture->Observe(6, 4);
		capture->Observe(100);
		std::thread other([&] { capture->Observe(3); });
		other.join();
		std::array<char, 4> shortened{};
		Check(Detail::CopyText(shortened, "abcdef") && std::string(shortened.data()) == "abc", "name truncation was not bounded");
		const auto frame = Detail::Take(321);
		const auto json = Detail::ToJson(frame, 321);
		const auto& saved = json["captures"][0];
		Check(saved["requestedFaces"] == Json::array({ "+X", "+Y" }) && saved["unknownFaceMaskBits"] == 128, "requested face mask was misinterpreted");
		Check(saved["sceneRoots"].size() == 8 && saved["sceneRootsOmitted"] == 2, "root truncation was hidden");
		Check(saved["drawObservations"] == 3 && saved["shaderObservations"]["Water"] == 1 && saved["shaderObservations"]["Unknown"] == 1, "shader observation coverage or thread isolation failed");
		Check(saved["faceWork"]["observedFaceMask"] == 17 && saved["faceWork"]["observedFaceCount"] == 2 &&
				  saved["faceWork"]["unmappedFaceObservations"] == 1,
			"observed faces were confused with requested faces");
		Check(saved["caller"].is_null() && saved["timing"]["gpu"]["inclusiveMs"].is_null(), "unavailable caller or GPU timing was invented");
		Check(saved["timing"]["timestampIssueCpu"]["beginMs"].is_null() && saved["timing"]["timestampIssueCpu"]["endMs"].is_null(),
			"unentered cubemap invented timestamp CPU costs");
		Check(Detail::Take(321).count == 0, "cubemap metadata was published twice");
		Check(Detail::ToJson(frame, 322)["captures"].empty(), "cubemap metadata attached to another frame");
		for (unsigned i = 0; i < Detail::kMaximumCaptures + 2; ++i)
			Check(static_cast<bool>(Detail::Begin(322)) == (i < Detail::kMaximumCaptures), "cubemap metadata limit failed");
		const auto bounded = Detail::Take(322);
		Check(bounded.count == Detail::kMaximumCaptures && bounded.omitted == 2, "omitted captures were not reported");
		Detail::Begin(323);
		World::Start(true);
		World::BindOwner();
		Check(Detail::Take(323).count == 0, "new session inherited cubemap records");
		World::enabled.store(false);
	}
	std::vector<Json> Read(const std::filesystem::path& path)
	{
		std::ifstream file(path);
		std::vector<Json> result;
		for (std::string line; std::getline(file, line);) result.push_back(Json::parse(line));
		return result;
	}
	void CubemapJournal(const std::filesystem::path& path)
	{
		Recorder recorder;
		CSX::ProfilerRecording::Settings settings;
		settings.worldDetail = true;
		Check(recorder.Start(path, settings, Json::object(), [](uint32_t) {
			CSX::ProfilerRecording::FrameContext context;
			context.nativeOverrun = true;
			return context;
		}),
			"cubemap journal did not start");
		recorder.Boundary(0);
		auto capture = CSX::ProfilerRecording::CubemapDetail::Begin(1);
		Check(static_cast<bool>(capture), "journal did not establish the metadata owner");
		capture->requestedFaceMask = 63;
		capture->Observe(6);
		auto batches = CSX::ProfilerRecording::InitialBatchesDetail::Buffer::Begin(1);
		batches->thread = 42;
		batches->start = 100;
		batches->end = 398;
		batches->frequency = 1000;
		batches->completed = batches->finished = batches->collectionComplete = true;
		auto unfinishedBatches = CSX::ProfilerRecording::InitialBatchesDetail::Buffer::Begin(1);
		Check(static_cast<bool>(unfinishedBatches), "unfinished capture fixture allocation failed");
		auto sky = CSX::ProfilerRecording::SkylightingDetail::Begin(1);
		sky->finished = true;
		sky->schedule.decision = "selected";
		sky->schedule.conditionsAvailable = true;
		sky->schedule.cellMoved = true;
		sky->schedule.zenith = false;
		sky->schedule.corner = 2;
		sky->Observe(6);
		sky->entered[CSX::ProfilerRecording::SkylightingDetail::ProjectionSetup] = true;
		sky->setupCpu.requested = sky->setupCpu.finished = sky->setupCpu.completed = sky->setupCpu.collectionComplete = true;
		sky->setupCpu.start = 100;
		sky->setupCpu.end = 103;
		sky->setupCpu.frequency = 1000;
		sky->setupCpu.hooks[4].installed = true;
		sky->setupCpu.outcomes[0] = 42;
		auto unfinishedSky = CSX::ProfilerRecording::SkylightingDetail::Begin(1);
		unfinishedSky->setupCpu.requested = unfinishedSky->setupCpu.finished = true;
		namespace RuntimeDetail = CSX::ProfilerRecording::RuntimeDetail;
		RuntimeDetail::Start();
		RuntimeDetail::SetEnabled(true);
		auto* detail = RuntimeDetail::Buffer::Current(1);
		detail->shadowUploadCount = 1;
		detail->shadowUploads[0].bytes = 128;
		detail->shadowUploads[0].cpuMs[0] = 10.25;
		detail->shaderPreparationCount = 1;
		detail->shaderPreparations.resize(1);
		detail->shaderPreparationMs = detail->shaderPreparations[0].elapsedMs = 250.0;
		detail->shaderPreparations[0].source = "TerrainTessellation.hlsl";
		RuntimeDetail::Publish(1);
		recorder.Boundary(1);
		recorder.Cpu(1, {}, true);
		recorder.Resolved(1, {}, true, true);
		Finish(recorder);
		const auto rows = Read(path);
		Check(rows.front()["cubemapDetail"]["maximumCapturesPerFrame"] == 8, "cubemap journal contract missing");
		Check(rows.front()["cubemapDetail"]["version"] == 3 && rows.front()["cubemapDetail"]["timestampIssueCpu"].is_string(),
			"cubemap timestamp CPU coverage missing from journal");
		bool found = false;
		for (const auto& row : rows) {
			if (row.value("kind", "") != "frame" || row["engineFrame"] != 1)
				continue;
			found = true;
			Check(row["runtimeDetail"]["frame"] == 1 && row["runtimeDetail"]["shadowUploads"][0]["cpuPhasesMs"]["map"] == 10.25, "runtime details lost source frame or writer ownership on stop");
			Check(row["runtimeDetail"]["shaderPreparation"]["requestsDetail"][0]["source"] == "TerrainTessellation.hlsl" &&
					  row["runtimeDetail"]["shaderPreparation"]["elapsedMs"] == 250.0,
				"shader preparation lost writer ownership on stop");
			Check(row["cubemapDetail"]["captures"].size() == 1 && row["cubemapDetail"]["captures"][0]["requestedFaces"].size() == 6,
				"frame publication lost cubemap invocation metadata");
			const auto& savedBatches = row["initialBatchesDetail"]["captures"][0];
			Check(savedBatches["threadId"] == 42 && savedBatches["elapsedMs"] == 298 && savedBatches["sampledStacks"] == "external_trace_required", "journal lost batch spans or invented stacks");
			Check(row["initialBatchesDetail"]["captures"].size() == 1 && row["initialBatchesDetail"]["unfinishedCaptures"] == 1, "journal published an unfinished capture or hid its omission");
			const auto& skySaved = row["skylightingDetail"]["captures"][0];
			Check(row["skylightingDetail"]["captures"].size() == 1 && row["skylightingDetail"]["unfinishedCaptures"] == 1,
				"journal published mutable setup or hid its omission");
			Check(skySaved["setupCpu"]["elapsedMs"] == 3 && skySaved["setupCpu"]["geometryOutcomes"]["accepted"] == 42,
				"journal lost setup timing or geometry outcomes");
			Check(skySaved["conditions"]["cellMoved"] == true && skySaved["captureKind"] == "directional_sky" && skySaved["corner"] == 2 &&
					  skySaved["maskWork"]["shaderObservations"]["Lighting"] == 1,
				"journal lost Skylighting scheduling or mask work");
			Check(skySaved["stages"]["Skylighting::ProjectionSetup"]["cpu"]["reason"] == "scope_budget_exhausted" &&
					  skySaved["stages"]["Skylighting::Restoration"]["cpu"]["reason"] == "not_entered",
				"missing stage reasons were conflated");
			Check(row["cubemapDetail"]["captures"][0]["shaderObservations"]["Lighting"] == 1,
				"journal lost cubemap shader observations");
		}
		Check(found, "cubemap incident frame was not saved");
	}
	void ShaderPreparationWithoutIncident(const std::filesystem::path& path)
	{
		namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
		Recorder recorder;
		Check(recorder.Start(path, {}, Json::object(), [](uint32_t frame) {
			CSX::ProfilerRecording::FrameContext context;
			context.menuOpen = frame < 15;
			context.nativeOverrun = context.menuOpen;
			return context;
		}),
			"shader journal did not start");
		recorder.Boundary(0);
		Detail::Start();
		Detail::SetEnabled(true);
		for (uint32_t frame = 1; frame <= 30; ++frame) {
			auto* detail = Detail::Current(frame);
			if (frame == 5 || frame == 24) {
				detail->shaderPreparationCount = 12;
				detail->shaderPreparations.resize(12);
				for (auto& shader : detail->shaderPreparations)
					shader.defines = std::string(3000, 'x');
			}
			Detail::Publish(frame);
			recorder.Boundary(frame);
			recorder.Cpu(frame, {}, true);
			recorder.Resolved(frame, {}, true, true);
		}
		Finish(recorder);
		const auto rows = Read(path);
		unsigned inventories = 0;
		uint64_t previousOrdinal = 0;
		Check(rows.back()["incidents"] == 0, "shader work invented a stutter");
		for (const auto& row : rows) {
			if (row.value("kind", "") != "frame")
				continue;
			Check(row["ordinal"].get<uint64_t>() > previousOrdinal, "shader journal duplicated or reordered frames");
			previousOrdinal = row["ordinal"];
			if (row["engineFrame"] != 5 && row["engineFrame"] != 24)
				continue;
			++inventories;
			Check(row["eligible"] == (row["engineFrame"] == 24), "menu shader inventory must survive without gameplay eligibility");
			const auto& work = row["runtimeDetail"]["shaderPreparation"];
			Check(row["detected"] == false && work["requestsDetail"].size() == 12 && work["permutationDetailsComplete"] == true &&
					  work["requestsDetail"][11]["defines"].get<std::string>().size() == 3000,
				"fast permutations were omitted or truncated");
		}
		Check(inventories == 2, "shader frames outside incident windows were lost");
	}
	void ExternalGpuJournal(const std::filesystem::path& path)
	{
		Recorder recorder;
		const auto publish = [&] {
			recorder.ExternalGpu(7, "NeuralRendering::Inference", 22, 1.5f);
			recorder.ExternalGpu(7, "NeuralRendering::Inference", 22, 2.5f);
			recorder.ExternalGpu(7, "NeuralRendering::Inference", 21, 0);
		};
		publish();
		Check(recorder.Start(path, {}, { { "qpcFrequency", 1000 } }, [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }), "external journal refused");
		publish();
		Finish(recorder);
		publish();
		const auto rows = Read(path);
		Check(rows.size() == 5 && rows.front()["externalGpuDetail"]["version"] == 1, "GPU completions depended on a frame or incident");
		for (size_t i = 1; i <= 3; ++i)
			Check(rows[i]["kind"] == "external_gpu" && rows[i]["completion"] == i && rows[i]["captureEpoch"] == 7, "completion identity lost");
		Check(rows[1]["frame"] == 22 && rows[2]["gpuMs"] == 2.5 && rows[3]["frame"] == 21 && rows[3]["gpuMs"] == 0, "same-frame, late or zero completion lost");
		Check(rows.back()["externalGpuObserved"] == 3 && rows.back()["externalGpuDropped"] == 0, "completion health incorrect");
		std::ifstream input(path);
		const auto model = CSX::ProfilerRecording::Report::Read(input);
		Check(model.externalGpuSamples == 3 && model.externalGpuPeaks.front()["gpuMs"] == 2.5, "report lost external samples");
		Check(CSX::ProfilerRecording::Report::Html(model).find("Completed external GPU samples") != std::string::npos, "report omitted completions");
		input.close();
		std::filesystem::remove(path);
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
		Check(recorder.Start(path, { 2, 5, true, 2, 5 }, { { "qpcFrequency", 10000 }, { "vr", false } }, [](uint32_t frame) {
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
		namespace Grass = CSX::ProfilerRecording::GrassUploadDetail;
		Grass::SetEnabled(true);
		for (uint32_t frame = 1; frame <= 30; ++frame) {
			if (frame == 20) {
				Grass::UploadProbe<true> upload(frame, 4096);
				upload.Planned(1024, true);
				upload.Submitted(1024);
				upload.Finish();
				Grass::Publish(frame);
			}
			recorder.Boundary(frame);
			timers[0].cpuTimeMs = frame == 20 || frame == 21 ? 3.0f : 1.0f;
			recorder.Cpu(frame, timers, frame != 23);
			if (frame > 1) {
				timers[0].gpuTimeMs = frame - 1 == 20 ? 6.0f : 2.0f;
				recorder.Resolved(frame - 1, timers, true, frame - 1 != 23);
			}
		}
		Grass::SetEnabled(false);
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
				Check(row["grassUploads"]["frame"] == frame && row["grassUploads"]["uploads"][0]["submittedBytes"] == 1024,
					"retained grass upload was lost after capture disabled");
				Check(row["overrun"] == true && row["cpuCapExceeded"] == true && row["gpuCapExceeded"] == true && row["cpu"]["Example::Pass"] == 3 && row["gpu"]["Example::Pass"] == 6, "CPU/GPU timings mismatched source frames");
				Check(row["passDeltas"].size() == 2 && row["passDeltas"][0]["domain"] == "gpu" && row["passDeltas"][0]["deltaMs"] == 4, "pass increase baseline was incorrect");
				found = true;
			}
			if (frame != 20)
				Check(row["grassUploads"]["available"] == false, "grass upload attached to a different frame");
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
		std::ifstream saved(path, std::ios::binary);
		const auto report = CSX::ProfilerRecording::Report::Read(saved);
		Check(report.incidents.size() == 1 && report.incidents[0].worst[1]->frame == 20 && report.incidents[0].worst[1]->increase == 4,
			"HTML aggregation does not match the producer journal");
		Check(CSX::ProfilerRecording::Report::Html(report).find("Example::Pass") != std::string::npos, "producer pass absent from HTML");
		saved.close();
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

	void ExternalGpuSaturation(const std::filesystem::path& path)
	{
		std::latch releaseWriter(1);
		Recorder recorder;
		Check(recorder.Start(path, {}, { { "qpcFrequency", 1000 } }, [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; }, [&] { releaseWriter.wait(); }), "completion saturation fixture failed");
		for (uint32_t frame = 1; frame <= 2048; ++frame)
			recorder.ExternalGpu(1, "Inference", frame, 1);
		const auto status = recorder.Status();
		releaseWriter.count_down();
		recorder.Shutdown();
		const auto rows = Read(path);
		Check(status["externalGpuObserved"] == 2048 && status["externalGpuDropped"] == 1024, "completion saturation was not counted");
		Check(rows.size() == 1026 && rows.back()["externalGpuDropped"] == 1024, "shutdown lost admitted completion tail");
		std::filesystem::remove(path);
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

	void EngineCpuAccounting()
	{
		using namespace CSX::ProfilerRecording;
		EngineUpdateSample sample{ 100, 120, 4, 5, 12 };
		Check(EngineCpuAccountingJson(sample, 1000)["state"] == "disabled", "inactive accounting invented CPU data");
		sample.cpuStart = { 10000, 20000, 100, 0, 0, true, true, true };
		sample.cpuEnd = { 20000, 60000, 1000, 0, 0, true, true, true };
		auto json = EngineCpuAccountingJson(sample, 1000);
		Check(json["accountedCpuMs"] == 5 && json["offCpuEstimateMs"] == 15 && json["executionCycles"] == 900, "CPU accounting delta or off-CPU estimate incorrect");
		sample.cpuEnd.user100ns = 300000;
		json = EngineCpuAccountingJson(sample, 1000);
		Check(json["offCpuEstimateMs"].is_null() && json["offCpuEstimateReason"] == "cpu_exceeds_elapsed", "coarse over-accounting became a negative wait");
		sample.cpuEnd = sample.cpuStart;
		++sample.cpuEnd.cycles;
		json = EngineCpuAccountingJson(sample, 1000);
		Check(json["offCpuEstimateMs"].is_null() && json["offCpuEstimateReason"] == "cpu_accounting_below_resolution", "sub-resolution execution became all wait");
		sample.cpuEnd.user100ns = 1;
		json = EngineCpuAccountingJson(sample, 1000);
		Check(json["timesReason"] == "counter_regressed" && json["accountedCpuMs"].is_null(), "CPU counter regression wrapped");
		sample.cpuEnd = sample.cpuStart;
		sample.cpuEnd.timesValid = false;
		sample.cpuEnd.timesError = 5;
		json = EngineCpuAccountingJson(sample, 1000);
		Check(json["readErrors"]["endTimes"] == 5 && json["offCpuEstimateMs"].is_null(), "accounting API error was hidden");
		sample.cpuEnd = sample.cpuStart;
		--sample.cpuEnd.cycles;
		json = EngineCpuAccountingJson(sample, 1000);
		Check(json["cyclesReason"] == "counter_regressed" && json["executionCycles"].is_null() && json["offCpuEstimateMs"].is_null(), "cycle regression was converted into execution");
		sample.cpuEnd = sample.cpuStart;
		Check(EngineCpuAccountingJson(sample, 0)["offCpuEstimateReason"] == "elapsed_unavailable", "missing clock frequency produced an estimate");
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
		sampler.Start(true, true);
		const auto detailedGeneration = sampler.Generation();
		Check(sampler.WantsCpuAccounting(detailedGeneration) && !sampler.WantsCpuAccounting(generation), "CPU accounting crossed generations");
		token = { detailedGeneration, 100, 4, 12, { 10, 20, 30, 0, 0, true, true, true } };
		sampler.Complete(token, 125, 5, { 15, 25, 50, 0, 0, true, true, true });
		Check(sampler.Drain(result) == 1 && result[0].cpuStart.cycles == 30 && result[0].cpuEnd.cycles == 50, "CPU accounting was lost by the sampler");
		sampler.Stop();
		Check(!sampler.WantsCpuAccounting(detailedGeneration), "stopping retained detailed accounting permission");
		sampler.Start();
		Check(!sampler.WantsCpuAccounting(sampler.Generation()), "ordinary recording enabled detailed CPU accounting");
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
			sample.cpuMs = frame == 12 ? 9.0f : 4.0f;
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
				sample.gpuMs = frame == 13 ? 12.0f : 6.0f;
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
			timer.cpuTimeMs = frame == 11 ? 4.0f : frame == 13            ? 9.0f :
			                                   frame == 14 || frame == 15 ? 10.0f :
			                                   frame >= 18                ? 5.0f :
			                                                                1.0f;
			timer.gpuTimeMs = frame == 12 ? 6.0f : frame == 15 ? 11.0f :
			                                   frame >= 18     ? 6.0f :
			                                                     2.0f;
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
			timer.cpuTimeMs = frame <= 10 ? 1.0f : frame == 81 ? 11.0f :
			                                                     5.0f;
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
			pass.cpuTimeMs = pass.gpuTimeMs = frame == 12 ? 2.0f : 1.0f;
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

	void AsyncShaderJournal(const std::filesystem::path& directory)
	{
		namespace Async = CSX::ProfilerRecording::AsyncShaderDetail;
		namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
		const auto first = directory / "async.jsonl", second = directory / "async-next.jsonl";
		const auto reader = [](uint32_t) { return CSX::ProfilerRecording::FrameContext{}; };
		Recorder recorder;
		Check(recorder.Start(first, {}, { { "qpcFrequency", 1000000 } }, reader), "async recorder failed to start");
		Check(!Async::Job::Create("inactive"), "worker capture admitted before profiler activation");
		Detail::Start();
		Detail::SetEnabled(true);
		const std::array<D3D_SHADER_MACRO, 3> macros{ { { "VR", "1" }, { "DISPLACEMENT", "1" }, { nullptr, nullptr } } };
		const Util::StandaloneShaderRequest request{ L"Data/Shaders/Terrain<test>.hlsl", macros, "ds_5_0" };
		std::vector<std::jthread> workers;
		for (unsigned i = 0; i < 4; ++i) {
			workers.emplace_back([&] {
				for (unsigned j = 0; j < 8; ++j) {
					Async::Scope work(Async::Job::Create("queuedCompiler", j + 1, 3));
					work.Inputs(request);
					work.BytecodeSource("source");
					const auto result = Async::Scope::Measure(&work, Detail::ShaderPreparationPhase::Compiler, [] { return true; });
					Check(result && Async::Scope::Current() == &work, "worker callback or TLS scope changed");
					work.Finish(true);
				}
			});
		}
		workers.clear();
		{
			auto cancelled = Async::Job::Create("queuedCompiler", 100, 3, 10, true);
		}
		try {
			Async::Scope failed(Async::Job::Create("standalone"));
			Async::Scope::Measure(&failed, Detail::ShaderPreparationPhase::Compiler, [] { throw std::runtime_error("compiler failure"); });
		} catch (const std::runtime_error&) {}
		Check(!Async::Scope::Current(), "worker scope leaked through exception unwinding");
		std::latch started(1), release(1);
		std::jthread longCompile([&] {
			Async::Scope work(Async::Job::Create("standalone"));
			work.Inputs(request);
			Async::Scope::Measure(&work, Detail::ShaderPreparationPhase::Compiler, [&] { started.count_down(); release.wait(); });
			work.Finish(true);
		});
		struct ReleaseWorker
		{
			std::latch& gate;
			bool released = false;
			void Release()
			{
				if (!std::exchange(released, true))
					gate.count_down();
			}
			~ReleaseWorker() { Release(); }
		} releaseWorker{ release };
		started.wait();
		Finish(recorder);
		const auto rows = Read(first);
		const auto totals = rows.back()["asyncShaderDetail"];
		Check(totals["jobs"] == 35 && totals["terminalJobs"] == 34 && totals["unfinishedAtStop"] == 1 &&
				  totals["droppedEvents"] == 0 && totals["rejectedJobs"] == 0,
			"async stop accounting is incomplete");
		Check(rows.back()["frames"] == 0 && rows.back()["incidents"] == 0, "worker work invented frame time or an incident");
		unsigned completed = 0, failed = 0, cancelled = 0, inputs = 0;
		for (const auto& row : rows) {
			if (row["kind"] != "shader_job")
				continue;
			Check(row["qpc"].get<int64_t>() > 0 && row["threadId"].get<unsigned>() > 0, "worker clock/thread missing");
			if (row["state"] == "completed") {
				++completed;
				Check(row["preparation"]["compilerCalls"] == 1 && row["preparation"]["cpuPhasesMs"]["compiler"].is_number(), "worker compiler phase missing");
			} else if (row["state"] == "failed") {
				++failed;
				Check(row["preparation"]["completedNormally"] == false, "exception became normal completion");
			} else if (row["state"] == "cancelled")
				++cancelled;
			else if (row["state"] == "inputs") {
				++inputs;
				Check(row["preparation"]["defines"] == Util::ShaderDefines::Serialize(macros), "worker permutation changed");
			}
		}
		Check(completed == 32 && failed == 1 && cancelled == 1 && inputs == 33, "worker lifecycle records missing");
		std::ifstream journal(first);
		const auto model = CSX::ProfilerRecording::Report::Read(journal);
		journal.close();
		const auto html = CSX::ProfilerRecording::Report::Html(model);
		Check(model.shaderJobs.size() == 35 && model.incidents.empty() && html.find("Background shader preparation") != std::string::npos &&
				  html.find("Terrain&lt;test&gt;.hlsl") != std::string::npos && html.find("Terrain<test>.hlsl") == std::string::npos,
			"async HTML missing, unsafe, or treated as a stutter");
		Check(recorder.Start(second, {}, { { "qpcFrequency", 1000000 } }, reader), "async restart failed");
		Detail::Start();
		Detail::SetEnabled(true);
		const auto restartClock = profilerTestClock;
		releaseWorker.Release();
		longCompile.join();
		Check(profilerTestClock == restartClock, "stale worker read the diagnostic clock after stop/restart");
		Finish(recorder);
		Check(Read(second).back()["asyncShaderDetail"]["jobs"] == 0, "old worker leaked into a new recording");
		std::filesystem::remove(first);
		std::filesystem::remove(second);
	}
	void AsyncShaderBounds()
	{
		namespace Async = CSX::ProfilerRecording::AsyncShaderDetail;
		namespace Detail = CSX::ProfilerRecording::RuntimeDetail;
		auto signal = std::make_shared<Async::Signal>();
		auto session = std::make_shared<Async::Session>(signal);
		Async::current.store(session);
		Detail::Start();
		Detail::SetEnabled(true);
		std::vector<std::shared_ptr<Async::Job>> jobs;
		for (size_t i = 0; i < Async::kMaximumJobs; ++i) {
			jobs.push_back(Async::Job::Create("queuedCompiler", i));
			Check(jobs.back() != nullptr, "bounded collector rejected available capacity");
			session->Drain();
		}
		const auto saturatedClock = profilerTestClock;
		Check(!Async::Job::Create("overflow") && session->Counters().rejectedJobs == 1, "unbounded outstanding shader jobs");
		Check(profilerTestClock == saturatedClock, "saturated admission sampled the clock before rejecting work");
		for (size_t i = 0; i < Async::kMaximumEvents; ++i) jobs[0]->Emit("started");
		jobs.clear();
		const auto totals = session->Counters();
		Check(totals.terminal == Async::kMaximumJobs && totals.droppedEvents == Async::kMaximumJobs && totals.unfinished == 0,
			"dropped completion events corrupted lifecycle counts");
		const auto fullQueueClock = profilerTestClock;
		Check(!Async::Job::Create("queue-overflow") && profilerTestClock == fullQueueClock && session->Counters().rejectedJobs == 2,
			"full event queue admitted work or read the clock");
		Check(session->Drain().size() == Async::kMaximumEvents, "event queue exceeded its cap");
		{
			Async::Scope work(Async::Job::Create("oversized"));
			const std::string tooLong(Async::kMaximumMetadataBytes + 1, 'x');
			const std::array<D3D_SHADER_MACRO, 2> macros{ { { "LARGE", tooLong.c_str() }, { nullptr, nullptr } } };
			work.Inputs({ L"test.hlsl", macros, "ps_5_0" });
			work.Finish(true);
		}
		const auto events = session->Drain();
		Check(events.size() == 4 && events[2].preparation.metadataFailed && events[2].preparation.defines.empty(), "oversized permutation copied or hidden");
		{
			auto job = Async::Job::Create("metadata-budget");
			for (unsigned i = 0; i < 40; ++i) {
				Detail::ShaderPreparation metadata;
				metadata.defines.assign(Async::kMaximumMetadataBytes, 'x');
				job->Emit("inputs", std::move(metadata), true);
			}
		}
		const auto bounded = session->Drain();
		Check(bounded.size() == 34 && session->Counters().droppedEvents == Async::kMaximumJobs + 8,
			"metadata byte budget was exceeded or its losses were hidden");
		Async::Stop(session);
		Detail::Stop();
		const auto disabledClock = profilerTestClock;
		Check(!Async::Job::Create("disabled") && !Async::Scope::Current() && !session->Pending(), "inactive diagnostics performed work");
		Check(profilerTestClock == disabledClock, "inactive diagnostics read the clock");
	}

}

int main()
{
	try {
		const auto directory = std::filesystem::temp_directory_path() / ("csx-profiler-recording-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
		PresentationAndDetailPolicy();
		SkylightingPublication();
		AsyncShaderBounds();
		CubemapMetadataPolicy();
		std::filesystem::create_directory(directory);
		AsyncShaderJournal(directory);
		HtmlLifecycle(directory);
		StorageFailureFinalization(directory);
		RecordingParts(directory);
		CubemapJournal(directory / "cubemap.jsonl");
		ShaderPreparationWithoutIncident(directory / "shaders.jsonl");
		Journal(directory / "incidents.jsonl");
		RecordingSegments(directory / "first.jsonl", directory / "second.jsonl");
		MissingAndInvalid(directory / "invalid.jsonl");
		WorkerFailure(directory / "failed.jsonl");
		SaturationAndShutdown(directory / "saturated.jsonl");
		ExternalGpuJournal(directory / "external.jsonl");
		ExternalGpuSaturation(directory / "external-saturated.jsonl");
		JumpBaseline();
		EngineSampler();
		EngineCpuAccounting();
		FinalEngineUpdates(directory / "engine-final.jsonl");
		DelayedEngineIncident(directory / "engine.jsonl");
		FlatJumps(directory / "flat.jsonl");
		IndependentJumps(directory / "thresholds.jsonl");
		PassBaselineDuringIncident(directory / "continuous.jsonl");
		IndependentPassEvidence(directory / "cpu-only.jsonl", true);
		IndependentPassEvidence(directory / "gpu-only.jsonl", false);
		std::filesystem::remove(directory / "incidents.jsonl");
		std::filesystem::remove(directory / "cubemap.jsonl");
		std::filesystem::remove(directory / "shaders.jsonl");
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
