#include "Diagnostics/ProfilerReport.h"
#include "Utils/ReportPaths.h"

#include <algorithm>
#include <chrono>
#include <fstream>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <tuple>

namespace
{
	using namespace CSX::ProfilerRecording::Report;
	void Check(bool condition, const char* message)
	{
		if (!condition)
			throw std::runtime_error(message);
	}
	Json Detection(double baseline, double value)
	{
		return { { "baselineMs", baseline }, { "increaseMs", value - baseline }, { "jump", value - baseline > 3 }, { "capExceeded", false }, { "baselineSamples", 30 } };
	}
	Json Frame(unsigned index, bool vr = true)
	{
		const bool first = index >= 60 && index <= 66, second = index >= 150 && index <= 153;
		const double cpu = first ? 18 + (index % 4) * 2.0 : second ? 13.0 :
		                                                             4.0;
		const double gpu = first ? 15.0 : second ? 7.0 :
		                                           6.0;
		Json frame{ { "kind", "frame" }, { "ordinal", index }, { "engineFrame", 1000 + index }, { "qpc", 10000 + index * 111 },
			{ "detected", first || second }, { "eligible", true }, { "cpuComplete", true }, { "gpuComplete", true },
			{ "cpuSelfMs", cpu }, { "gpuSelfMs", gpu }, { "cpuBaselineMs", 4.0 }, { "gpuBaselineMs", 6.0 },
			{ "cpuIncreaseMs", cpu - 4 }, { "gpuIncreaseMs", gpu - 6 }, { "cpuJump", cpu - 4 > 3 }, { "gpuJump", gpu - 6 > 3 } };
		if (vr) {
			frame["native"] = { { "epoch", 1 }, { "frames", Json::array({ { { "frame", index + 2000 }, { "cpuMs", cpu + 2 }, { "gpuMs", gpu + 3 },
																{ "cpuDetection", Detection(6, cpu + 2) }, { "gpuDetection", Detection(9, gpu + 3) }, { "dropped", 0 }, { "misPresentedJump", false } } }) } };
			frame["engineUpdate"] = { { "updates", Json::array({ { { "endFrame", 900 + index }, { "endQpc", 9990 + index * 111 },
													   { "eligible", true }, { "elapsedMs", cpu * 1.4 }, { "detection", Detection(5.6, cpu * 1.4) },
													   { "cpuAccounting", { { "accountedCpuMs", 7.0 }, { "offCpuEstimateMs", cpu * 1.4 - 7 }, { "executionCycles", 1234567 } } } } }) } };
		} else
			frame["flat"] = { { "accepted", true }, { "presentId", 3000 + index }, { "cpuMs", cpu + 1 }, { "gpuMs", gpu + 2 }, { "cpuDetection", Detection(5, cpu + 1) }, { "gpuDetection", Detection(8, gpu + 2) } };
		if (first || second) {
			frame["incident"] = first ? 1 : 2;
			frame["passDeltas"] = Json::array();
			for (const auto& [pass, baseline, value, domain] : std::array<std::tuple<const char*, double, double, const char*>, 4>{ { { "SharedScene::World", 2.0, cpu - 2, "cpu" }, { "WorldDetail::CubemapCapture", 0.6, gpu - 5, "gpu" },
					 { "Skylighting::RenderMask", 0.1, 2.2, "gpu" }, { "Upscaling::Evaluate", 2.04, 2.13, "gpu" } } })
				frame["passDeltas"].push_back({ { "pass", pass }, { "domain", domain }, { "ms", value }, { "baselineMs", baseline }, { "deltaMs", value - baseline }, { "baselineSamples", 30 } });
			const Json timing{ { "cpu", { { "state", "available" }, { "inclusiveMs", 2.0 }, { "selfMs", 1.5 } } }, { "gpu", { { "state", "available" }, { "inclusiveMs", 7.84 }, { "selfMs", 7.7 } } } };
			frame["initialBatchesDetail"] = { { "captures", Json::array({ { { "elapsedMs", 298.0 }, { "collectionComplete", false }, { "unattributedMs", nullptr }, { "threadId", 4567 }, { "startQpc", 123456789 }, { "batchHookAvailable", true },
																{ "stages", Json::array({ { { "name", "NativeBatch" }, { "calls", 200 }, { "inclusiveMs", 290.0 }, { "selfMs", 290.0 }, { "longestMs", 280.0 } } }) } } }) },
				{ "omittedCaptures", 0 }, { "allocationFailures", 0 } };
			frame["runtimeDetail"] = { { "available", true }, { "nrExecutions", Json::array({ { { "ordinal", 0 }, { "cpuPhasesMs", { { "commandBegin", 12.5 } } }, { "cpuWaitCalls", 1 }, { "cpuWaitMs", 12.0 }, { "retainedBackpressureCalls", 1 } } }) },
				{ "shadowUploads", Json::array({ { { "bytes", 128 }, { "completedNormally", true }, { "cpuPhasesMs", { { "map", 10.25 } } } } }) } };
			frame["grassUploads"] = { { "available", true }, { "frame", 1000 + index }, { "preservedBytes", 123456 }, { "uploads", Json::array({ { { "submittedBytes", 4194304 }, { "copyCommands", 3 }, { "timing", timing } } }) } };
			frame["cubemapDetail"] = { { "captures", Json::array({ { { "ordinal", 0 }, { "cameraName", "Cube camera" }, { "caller", { { "module", "SkyrimVR.exe" }, { "offset", 12345 } } },
														 { "requestedFaces", { "+X", "-X", "+Y", "-Y", "+Z", "-Z" } }, { "faceWork", { { "observedFaceCount", 6 } } }, { "drawObservations", 380 }, { "timing", timing } } }) },
				{ "omittedCaptures", 0 }, { "allocationFailures", 0 } };
			frame["skylightingDetail"] = { { "captures", Json::array({ { { "decision", "selected" }, { "captureKind", "directional_sky" }, { "completed", true },
															 { "conditions", { { "cellMoved", true }, { "refreshRequested", false }, { "occlusionCadenceDue", true } } }, { "stages", { { "Projection", timing }, { "MaskRender", timing }, { "Restore", timing } } } } }) },
				{ "omittedCaptures", 0 }, { "allocationFailures", 0 } };
			frame["cubemapDetail"]["captures"][0]["timing"]["timestampIssueCpu"] = {
				{ "state", "ready" }, { "reason", "sample_ready" }, { "beginMs", 3.125 }, { "endMs", 4.25 }, { "totalMs", 7.375 }
			};
		}
		if (frame.contains("skylightingDetail"))
			frame["skylightingDetail"]["captures"][0]["setupCpu"] = { { "elapsedMs", 2.75 }, { "collectionComplete", true }, { "unattributedMs", 0.25 },
				{ "propertyTimingStride", 16 },
				{ "stages", Json::array({ { { "name", "GeometryFilter" }, { "calls", 4588 }, { "inclusiveMs", 1.25 }, { "selfMs", 1.25 }, { "longestMs", 0.05 } },
								{ { "name", "PassBuilder" }, { "calls", 7906 }, { "timedCalls", 494 }, { "timingCoverage", "sampled" }, { "inclusiveMs", nullptr }, { "selfMs", nullptr }, { "longestMs", nullptr },
									{ "sampledInclusiveMs", 0.125 }, { "sampledSelfMs", 0.062 }, { "sampledLongestMs", 0.003 } } }) } };

		if (vr)
			frame["engineUpdate"]["updates"][0]["sampledStacks"] = { { "state", "matched_samples" }, { "samplesWithStacks", 3 }, { "source", "SYNTHETIC_STACK_MARKER" } };
		return frame;
	}
	std::string Fixture(bool vr = true)
	{
		Json header{ { "kind", "start" }, { "schema", "csx-profiler-incidents-v3" }, { "qpcFrequency", 10000 }, { "vr", vr }, { "started", "SYNTHETIC TEST — not a game recording" },
			{ "cpuJumpMs", 3.0 }, { "gpuJumpMs", 3.0 }, { "enableCaps", false }, { "worldDetail", true } };
		std::string journal = header.dump() + "\n";
		for (unsigned i = 0; i < 180; ++i) journal += Frame(i, vr).dump() + "\n";
		return journal + Json{ { "kind", "stop" }, { "incidents", 2 }, { "frames", 180 }, { "droppedPackets", 0 }, { "nativeFrameIndexGaps", 0 }, { "failure", nullptr }, { "reason", "requested" } }.dump() + "\n";
	}
	Model Parse(const std::string& data, std::stop_token stop = {})
	{
		std::istringstream input(data);
		return Read(input, stop);
	}
	template <class F>
	void Reject(F function, const char* message)
	{
		bool failed = false;
		try {
			function();
		} catch (const std::exception&) {
			failed = true;
		}
		Check(failed, message);
	}
	void AsyncShaderLimits(const std::string& header, const std::string& footer)
	{
		std::string journal = header + Frame(60).dump() + "\n";
		for (unsigned id = 1; id <= 140; ++id) {
			Json event{ { "kind", "shader_job" }, { "job", id }, { "task", id + 100 }, { "generation", 2 }, { "threadId", 77 },
				{ "origin", "queuedCompiler" }, { "queueObserved", true }, { "queuedQpc", 9900 }, { "state", "started" }, { "qpc", 10000 } };
			journal += event.dump() + "\n";
			event["state"] = "inputs";
			event["preparation"] = { { "source", "test.hlsl" }, { "defines", std::string(64 * 1024, 'd') } };
			journal += event.dump() + "\n";
			event["state"] = "completed";
			event["qpc"] = 20000;
			event["preparation"] = { { "elapsedMs", 1000.0 }, { "compilerCalls", 1 }, { "cpuPhasesMs", { { "compiler", 800.0 } } } };
			journal += event.dump() + "\n";
		}
		const auto model = Parse(journal + footer);
		Check(model.shaderJobs.size() == 128 && model.shaderInputBytes <= 512 * 1024 && model.omittedShaderEvents > 36,
			"HTML shader retention exceeded its bounds or omitted inputs silently");
		Check(model.incidents.size() == 1 && model.incidents[0].worst[0]->ms < 1000,
			"worker duration entered frame detection or totals");
		const auto html = Html(model);
		Check(html.find("Sample only: 494 timed calls") != std::string::npos && html.find("without extrapolation") != std::string::npos, "sampled CPU times lost their population label");
		Check(html.find("GPU timestamp issue CPU: begin 3.125 ms; end 4.250 ms; total 7.375 ms") != std::string::npos,
			"report hid timestamp API delays");
		auto legacy = model;
		for (auto& incident : legacy.incidents)
			for (auto& detail : incident.details)
				for (auto& capture : detail["cubemapDetail"]["captures"])
					capture["timing"].erase("timestampIssueCpu");
		Check(Html(legacy).find("GPU timestamp issue CPU: begin Unavailable") != std::string::npos, "legacy report invented timestamp cost");
		Check(html.find("Overlapping incident windows: 1") != std::string::npos && html.find("inputsOmitted") != std::string::npos,
			"worker correlation or bounded metadata gaps missing");
	}
	void InvalidAsyncShaderFields(const std::string& header, const std::string& footer)
	{
		const Json event{ { "kind", "shader_job" }, { "job", 1 }, { "origin", "standalone" }, { "state", "completed" }, { "qpc", 1 },
			{ "preparation", { { "elapsedMs", 0.0 }, { "succeeded", false }, { "compilerCalls", 0 }, { "cpuPhasesMs", { { "compiler", 0.0 } } } } } };
		for (const auto* field : { "origin", "task", "generation", "captureGeneration", "queueObserved", "queuedQpc", "qpc", "state" }) {
			auto invalid = event;
			invalid[field] = std::string(256 * 1024, 'x');
			Reject([&] { Parse(header + invalid.dump() + "\n" + footer); }, "unbounded shader identity was retained");
		}
		for (const auto* field : { "elapsedMs", "compilerCalls", "consumerCalls", "consumerRejections", "succeeded", "completedNormally", "metadataFailed", "bytecodeSource", "cpuPhasesMs" }) {
			auto invalid = event;
			invalid["preparation"][field] = std::string(256 * 1024, 'x');
			Reject([&] { Parse(header + invalid.dump() + "\n" + footer); }, "unbounded shader result was retained");
		}
		auto invalid = event;
		invalid["preparation"]["cpuPhasesMs"]["compiler"] = Json::array({ 1, 2, 3 });
		Reject([&] { Parse(header + invalid.dump() + "\n" + footer); }, "non-scalar shader phase was retained");
		invalid = event;
		invalid["qpc"] = -1;
		Reject([&] { Parse(header + invalid.dump() + "\n" + footer); }, "negative job timestamp accepted");
		invalid = event;
		invalid["state"] = "inputs";
		invalid["preparation"] = nullptr;
		Reject([&] { Parse(header + invalid.dump() + "\n" + footer); }, "null input record consumed the metadata budget");
		invalid = event;
		invalid["preparation"]["cpuPhasesMs"]["unknown"] = std::string(256 * 1024, 'x');
		const auto model = Parse(header + invalid.dump() + "\n" + footer);
		const auto& result = model.shaderJobs[0]["result"];
		Check(!result["cpuPhasesMs"].contains("unknown") && result["cpuPhasesMs"]["compiler"] == 0 &&
				  result["cpuPhasesMs"]["bytecodeConsumer"].is_null() && result["compilerCalls"] == 0 && result["succeeded"] == false,
			"bounded result parsing lost zero, false or unavailable values");
	}
	void TriggerSelectionAndEpochs(const std::string& header, const std::string& footer)
	{
		auto cap = Frame(60), later = Frame(61);
		cap.update({ { "cpuSelfMs", 50.0 }, { "cpuBaselineMs", nullptr }, { "cpuIncreaseMs", nullptr }, { "cpuJump", false }, { "cpuCapExceeded", true } });
		later.update({ { "cpuSelfMs", 41.0 }, { "cpuBaselineMs", 40.0 }, { "cpuIncreaseMs", 1.0 }, { "cpuJump", false }, { "cpuCapExceeded", false } });
		cap["native"]["epoch"] = 17;
		later["native"]["epoch"] = 18;
		cap["native"]["frames"][0]["frame"] = later["native"]["frames"][0]["frame"] = 9001;
		const auto model = Parse(header + cap.dump() + "\n" + later.dump() + "\n" + footer);
		Check(model.incidents[0].worst[0]->ms == 50 && model.incidents[0].worst[0]->cap, "non-triggering sample replaced cap evidence");
		Check(model.timeline[2][0].epoch == 17 && model.timeline[2][1].epoch == 18, "timing epochs were conflated");
		const auto html = Html(model);
		Check(html.find("ID 9001; epoch 17") != std::string::npos && html.find("ID 9001; epoch 18") != std::string::npos, "epoch identity not visible");
		Check(html.find("end QPC") != std::string::npos, "engine interval end missing from source reference");
		auto flatHeader = Json::parse(header);
		flatHeader["vr"] = false;
		auto flatFrame = Frame(60, false);
		flatFrame["flat"]["epoch"] = 23;
		Check(Parse(flatHeader.dump() + "\n" + flatFrame.dump() + "\n" + footer).timeline[2][0].epoch == 23, "Present timing epoch missing");
	}
	void ShaderPreparationWithoutPassDelta(const std::string& header, const std::string& footer)
	{
		auto frame = Frame(60);
		frame.erase("passDeltas");
		frame["cpuComplete"] = false;
		frame["runtimeDetail"] = { { "available", true }, { "frame", frame["engineFrame"] },
			{ "shaderPreparation", { { "requests", 12 }, { "elapsedMs", 1000.0 }, { "compilerCalls", 2 }, { "compilerMs", 800.0 },
									   { "omittedRequests", 4 }, { "requestsDetail", Json::array({ { { "source", "<shader>.hlsl" }, { "profile", "hs_5_0" }, { "entryPoint", "main" }, { "bytecodeSource", "source" }, { "elapsedMs", 900.0 }, { "succeeded", true }, { "cpuPhasesMs", { { "compiler", 800.0 }, { "bytecodeConsumer", 10.0 } } } } }) } } } };
		for (int i = 0; i < 11; ++i)
			frame["runtimeDetail"]["shaderPreparation"]["requestsDetail"].push_back({ { "source", "variant" + std::to_string(i) }, { "elapsedMs", i == 10 ? 2000 : i } });
		auto later = frame;
		later["qpc"] = frame["qpc"].get<int>() + 111;
		later["engineFrame"] = frame["engineFrame"].get<int>() + 1;
		later["runtimeDetail"]["frame"] = later["engineFrame"];
		later["runtimeDetail"]["shaderPreparation"]["elapsedMs"] = 1.0;
		const auto model = Parse(header + frame.dump() + "\n" + later.dump() + "\n" + footer);
		Check(model.incidents[0].shaderPreparation["frame"] == frame["engineFrame"] && model.incidents[0].details[0].is_null(), "shader preparation depended on a pass delta or lost the slowest frame");
		const auto& retained = model.incidents[0].shaderPreparation["work"]["requestsDetail"];
		Check(retained.size() == 8 && retained[0]["source"] == "variant10", "HTML did not retain the eight slowest requests");
		const auto html = Html(model);
		Check(html.find("Standalone shader preparation") != std::string::npos && html.find("800.000 ms") != std::string::npos &&
				  html.find("&lt;shader&gt;.hlsl") != std::string::npos && html.find("Journal omissions: 4") != std::string::npos,
			"shader timings, escaping or omissions missing");
		frame["runtimeDetail"]["frame"] = 1;
		Check(Parse(header + frame.dump() + "\n" + footer).incidents[0].shaderPreparation.is_null(), "stale shader frame attributed to incident");
		frame["runtimeDetail"]["frame"] = frame["engineFrame"];
		auto unidentified = frame;
		unidentified.erase("engineFrame");
		unidentified["runtimeDetail"].erase("frame");
		Check(Parse(header + unidentified.dump() + "\n" + footer).incidents[0].shaderPreparation.is_null(), "missing frame identities became a match");
		frame["runtimeDetail"]["shaderPreparation"]["oversized"] = std::string(128 * 1024, 'x');
		Check(Parse(header + frame.dump() + "\n" + footer).incidents[0].shaderPreparation.contains("omitted"), "unbounded shader detail retained by HTML");
	}
}

int main(int argc, char** argv)
{
	try {
		const auto model = Parse(Fixture());
		Check(model.incidents.size() == 2 && model.triggeredFrames == 11 && model.savedFrames == 180, "incident aggregation failed");
		Check(model.incidents[0].worst[2]->frame != model.incidents[0].worst[0]->frame, "OpenVR identities were conflated");
		Check(model.incidents[0].passes[1][0]["pass"] == "WorldDetail::CubemapCapture", "GPU ranking failed");
		Check(model.incidents[0].worst[0]->increase == 20 && model.incidents[0].peak[0] == 24, "largest source increase lost");
		const auto html = Html(model);
		for (const auto* expected : { "OpenVR CPU", "Engine update CPU", "24.000 ms", "CubemapCapture", "not a proven cause", "Off-CPU", "first saved observation", "incident-2", "cellMoved", "Grass upload work and batch reuse", "4194304", "123456", "Initial engine batches", "298.000 ms", "NativeBatch", "123456789", "No stacks are collected", "collection complete: false", "unfinished captures:", "Mask setup CPU breakdown", "GeometryFilter", "2.750 ms", "NR CPU stages and shadow uploads", "12.500 ms", "10.250 ms", "SYNTHETIC_STACK_MARKER" })
			Check(html.find(expected) != std::string::npos, expected);
		Check(html.find("https://") == std::string::npos && html.find("<script") == std::string::npos, "report has external or executable content");
		const auto flat = Parse(Fixture(false));
		Check(flat.timeline[4].empty() && flat.timeline[2][0].frame == 3000 && Html(flat).find("Present interval CPU") != std::string::npos, "flat timing source failed");
		auto escaped = model;
		escaped.incidents[0].passes[0][0]["pass"] = "</td><script>alert('x')</script>";
		escaped.header["started"] = "<img src=x onerror=alert(1)>";
		const auto safe = Html(escaped);
		Check(safe.find("<script>") == std::string::npos && safe.find("&lt;script&gt;") != std::string::npos && safe.find("<img") == std::string::npos, "HTML labels are not escaped");
		escaped.header["presentation"]["theme"]["Palette"]["Text"] = { 1, 0, 0, 1 };
		Check(Html(escaped).find("--text:rgb(255,0,0)") != std::string::npos, "saved CSX theme ignored");
		const auto header = model.header.dump() + "\n", footer = model.footer.dump() + "\n";
		InvalidAsyncShaderFields(header, footer);
		AsyncShaderLimits(header, footer);
		TriggerSelectionAndEpochs(header, footer);
		ShaderPreparationWithoutPassDelta(header, footer);
		auto invalid = Frame(60);
		invalid["cpuComplete"] = false;
		const auto incomplete = Parse(header + invalid.dump() + "\n" + footer);
		Check(incomplete.incidents[0].passes[0].empty() && !incomplete.incidents[0].worst[0], "incomplete CPU treated as valid");
		invalid = Frame(60);
		invalid["passDeltas"][0]["deltaMs"] = -1;
		invalid["cpuBaselineMs"] = nullptr;
		invalid["cpuIncreaseMs"] = nullptr;
		const auto missing = Parse(header + invalid.dump() + "\n" + footer);
		Check(missing.incidents[0].passes[0].empty() && !missing.incidents[0].worst[0]->baseline, "missing baseline or negative pass delta misrepresented");
		Check(Html(missing).find("Baseline unavailable") != std::string::npos, "missing baseline shown as zero");
		invalid = Frame(60);
		invalid["engineUpdate"]["updates"][0]["eligible"] = nullptr;
		const auto unclassified = Parse(header + invalid.dump() + "\n" + footer);
		Check(unclassified.timeline[4].empty() && !unclassified.incidents[0].worst[4], "unclassified engine update entered charts");
		invalid["eligible"] = false;
		Check(Parse(header + invalid.dump() + "\n" + footer).timeline[0].empty(), "ineligible frame entered charts");
		invalid["engineUpdate"]["updates"][0]["eligible"] = true;
		const auto delayed = Parse(header + invalid.dump() + "\n" + footer);
		Check(delayed.timeline[4].size() == 1 && delayed.incidents[0].worst[4].has_value() && delayed.incidents[0].passes[0].empty(), "eligible engine update lost at ineligible arrival frame");
		auto gaps = model;
		gaps.footer["nativeFrameIndexGaps"] = 42;
		gaps.footer["incompleteFlatCpuFrames"] = 7;
		gaps.footer["incompleteFlatGpuFrames"] = 8;
		Check(Html(gaps).find("42 missing OpenVR frame IDs") != std::string::npos, "data loss not visible");
		Check(Html(gaps).find("7 incomplete Present CPU frames") != std::string::npos && Html(gaps).find("8 incomplete Present GPU frames") != std::string::npos, "Present coverage gaps hidden");
		std::string longJournal = header;
		for (unsigned i = 0; i < 5000; ++i) {
			auto frame = Frame(i, false);
			frame["cpuSelfMs"] = i == 1212 ? 99 : 1;
			longJournal += frame.dump() + "\n";
		}
		const auto sampled = Parse(longJournal + footer);
		Check(sampled.timeline[0].size() <= kTimelinePoints && std::ranges::any_of(sampled.timeline[0], [](const auto& s) { return s.ms == 99; }), "timeline bounds lost peak");
		Check(Html(Parse(header + footer)).find("No incidents detected") != std::string::npos, "empty report failed");
		Reject([&] { Parse(header); }, "incomplete journal accepted");
		Reject([&] { Parse(header + std::string(2 * 1024 * 1024 + 1, 'x')); }, "oversized line accepted");
		Reject([&] { Parse(header + footer + footer); }, "records after footer accepted");
		Reject([&] { Parse(header.substr(0, header.size() - 1) + std::string(1, '\0') + "unparsed suffix\n" + footer); }, "NUL-truncated record accepted");
		Check(Parse(header + footer.substr(0, footer.size() - 1)).footer["kind"] == "stop", "footer without trailing newline rejected");
		Reject([&] { Parse("{\"kind\":\"start\",\"schema\":\"unknown\"}\n" + footer); }, "unsupported schema accepted");
		std::stop_source stop;
		stop.request_stop();
		Reject([&] { Parse(Fixture(), stop.get_token()); }, "shutdown cancellation ignored");
		Reject([&] { Html(Parse(header + footer), stop.get_token()); }, "empty report ignored shutdown cancellation");
		Check(Util::ReportDirectory("SKSE", Util::ReportKind::Stutter) == std::filesystem::path("SKSE/CSX/Stutter") && Util::ReportDirectory("SKSE", Util::ReportKind::Tuning) == std::filesystem::path("SKSE/CSX/Tuning"), "report directory layout changed");
		if (argc > 1) {
			std::ofstream preview(argv[1], std::ios::binary | std::ios::noreplace);
			preview << html;
			preview.flush();
			Check(static_cast<bool>(preview), "preview destination already exists or could not be written");
		}
		std::cout << "Stutter report aggregation, charts, safety and limits passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
