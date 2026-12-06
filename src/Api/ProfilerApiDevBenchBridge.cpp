#include "Api/ProfilerApiDevBenchBridge.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"

#	include "Api/DevBenchMainThreadDispatch.h"
#	include "Api/ProfilerService.h"
#	include "Api/RuntimeThreadAffinity.h"
#	include "Api/ServiceFoundation.h"
#	include "BuildProvenance.h"
#	include "Features/Upscaling.h"
#	include "Globals.h"
#	include "Profiler.h"

#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>

#	include <algorithm>
#	include <atomic>
#	include <cmath>
#	include <exception>
#	include <functional>
#	include <limits>
#	include <mutex>
#	include <set>
#	include <stdexcept>
#	include <string>

namespace
{
	using json = nlohmann::json;
	using CSX::ProfilerAPI::CaptureMode;
	using CSX::ProfilerAPI::CaptureProgress001;
	using CSX::ProfilerAPI::CaptureRequest001;
	using CSX::ProfilerAPI::CaptureState;
	using CSX::ProfilerAPI::CpuSnapshot001;
	using CSX::ProfilerAPI::Snapshot001;
	using CSX::ProfilerAPI::Status;
	using CSX::ProfilerAPI::TimerDescriptor001;
	using CSX::ProfilerAPI::TimingDomain;
	constexpr std::uint32_t kDevBenchSchemaRevision = 5;
	constexpr std::uint32_t kExportTimerLimit = 128;
	std::atomic_bool g_registered{ false };
	std::mutex g_terminalEventMutex;
	std::set<std::uint64_t> g_reportedTerminalCaptures;

	CSX::Api::ServiceFoundation& Foundation()
	{
		static CSX::Api::ServiceFoundation foundation({ CSX::ProfilerAPI::ServiceName,
			CSX::ProfilerAPI::ServiceMajor, CSX::ProfilerAPI::SourceServiceMinor, kDevBenchSchemaRevision });
		static std::once_flag metadataInitialized;
		std::call_once(metadataInitialized, [&] {
			foundation.SetServerMetadataProvider([] {
				auto producer = BuildProvenance::GetProducer();
				producer["serviceSessionId"] = Foundation().SessionId();
				return producer;
			});
		});
		return foundation;
	}

	const char* StatusName(Status a_status)
	{
		switch (a_status) {
		case Status::kSuccess:
			return "success";
		case Status::kInvalidArgument:
			return "invalid_argument";
		case Status::kStructureTooSmall:
			return "structure_too_small";
		case Status::kUnavailable:
			return "unavailable";
		case Status::kWrongThread:
			return "wrong_thread";
		case Status::kDisabled:
			return "disabled";
		case Status::kBusy:
			return "busy";
		case Status::kCaptureNotFound:
			return "capture_not_found";
		case Status::kTimerNotFound:
			return "timer_not_found";
		default:
			return "internal_error";
		}
	}

	const char* CaptureStateName(CaptureState a_state)
	{
		switch (a_state) {
		case CaptureState::kRunning:
			return "running";
		case CaptureState::kCompleted:
			return "completed";
		case CaptureState::kCancelled:
			return "cancelled";
		default:
			return "none";
		}
	}

	json RunOnMainThread(std::function<json()> a_run)
	{
		return CSX::Api::RunDevBenchMainThreadTask(SKSE::GetTaskInterface(), std::move(a_run), CSX::Api::DevBenchDispatchErrorFormat::profiler);
	}

	json ProgressJson(const CaptureProgress001& a_progress)
	{
		json result{
			{ "captureId", a_progress.captureId },
			{ "state", CaptureStateName(a_progress.state) },
			{ "requestedFrames", a_progress.requestedFrames },
			{ "submittedFrames", a_progress.submittedFrames },
			{ "resolvedFrames", a_progress.resolvedFrames },
		};
		result["quality"] = { { "available", false }, { "gpuComplete", false }, { "cpuComplete", false } };
		if (globals::profiler) {
			const auto progress = globals::profiler->GetBoundedCaptureProgress();
			if (progress.sessionId == a_progress.captureId && progress.sessionId != 0) {
				const bool completed = a_progress.state == CaptureState::kCompleted &&
				                       a_progress.requestedFrames != 0 &&
				                       a_progress.submittedFrames == a_progress.requestedFrames &&
				                       a_progress.resolvedFrames == a_progress.requestedFrames;
				result["quality"] = {
					{ "available", true }, { "maxGpuScopesPerFrame", Profiler::kMaxTimers },
					{ "invalidGpuFrames", progress.invalidGpuFrames },
					{ "invalidCpuFrames", progress.invalidCpuFrames },
					{ "gpuComplete", completed && progress.invalidGpuFrames == 0 },
					{ "cpuComplete", completed && progress.invalidCpuFrames == 0 }
				};
			}
		}
		return result;
	}

	json ApiFailure(Status a_status)
	{
		return { { "_apiError", StatusName(a_status) }, { "_apiStatus", static_cast<std::uint32_t>(a_status) } };
	}

	json FrameCadenceJson(const Util::FrameCadence::Snapshot& snapshot)
	{
		using CadenceState = Util::FrameCadence::State;
		using StopReason = Util::FrameCadence::StopReason;
		const char* state = "none";
		switch (snapshot.state) {
		case CadenceState::Running:
			state = "running";
			break;
		case CadenceState::Completed:
			state = "completed";
			break;
		case CadenceState::Cancelled:
			state = "cancelled";
			break;
		default:
			break;
		}
		const char* reason = nullptr;
		switch (snapshot.reason) {
		case StopReason::UserCancelled:
			reason = "user_cancelled";
			break;
		case StopReason::ClockUnavailable:
			reason = "clock_unavailable";
			break;
		case StopReason::FrameDiscontinuity:
			reason = "frame_discontinuity";
			break;
		case StopReason::DeviceReleased:
			reason = "device_released";
			break;
		default:
			break;
		}
		const bool hasSamples = snapshot.samples != 0;
		return {
			{ "cadenceCaptureId", snapshot.captureId }, { "state", state },
			{ "reason", reason ? json(reason) : json(nullptr) },
			{ "timingSemantics", "engine_frame_wall_clock" }, { "unit", "ms" },
			{ "source", globals::game::isVR ? "vr_state_reset" : "flat_pre_present" },
			{ "includesGeneratedFrames", false },
			{ "frameGeneration", globals::features::upscaling.IsFrameGenerationActive() },
			{ "frameGenerationScope", "current_at_inspection" },
			{ "requestedFrames", snapshot.requestedFrames }, { "samples", snapshot.samples },
			{ "hasBaseline", snapshot.hasBaseline },
			{ "firstBoundaryFrame", snapshot.hasBaseline ? json(snapshot.firstFrame) : json(nullptr) },
			{ "lastBoundaryFrame", snapshot.hasBaseline ? json(snapshot.lastFrame) : json(nullptr) },
			{ "ms", hasSamples ? json(snapshot.lastMs) : json(nullptr) },
			{ "avgMs", hasSamples ? json(snapshot.statistics.average) : json(nullptr) },
			{ "p95Ms", hasSamples ? json(snapshot.statistics.p95) : json(nullptr) },
			{ "p99Ms", hasSamples ? json(snapshot.statistics.p99) : json(nullptr) }
		};
	}

	json FrameCadenceAction(const std::string& action, const json& args)
	{
		if (!CSX::Api::IsRuntimeMainThread())
			return ApiFailure(Status::kWrongThread);
		if (!globals::profiler)
			return ApiFailure(Status::kUnavailable);
		if (args.contains("captureId"))
			return ApiFailure(Status::kInvalidArgument);
		auto& profiler = *globals::profiler;
		if (action == "cadence_start") {
			const auto frames = args.find("frameCount");
			if (args.contains("cadenceCaptureId") || frames == args.end() || !frames->is_number_unsigned() ||
				frames->get<uint64_t>() == 0 || frames->get<uint64_t>() > Util::FrameCadence::kCapacity)
				return ApiFailure(Status::kInvalidArgument);
			if (profiler.GetFrameCadenceCapture().state == Util::FrameCadence::State::Running)
				return ApiFailure(Status::kBusy);
			if (!profiler.StartFrameCadenceCapture(frames->get<uint32_t>()))
				return ApiFailure(Status::kUnavailable);
		} else {
			const auto id = args.find("cadenceCaptureId");
			if (id == args.end()) {
				if (action == "cadence_cancel")
					return ApiFailure(Status::kInvalidArgument);
			} else {
				if (!id->is_number_unsigned() || id->get<uint64_t>() == 0)
					return ApiFailure(Status::kInvalidArgument);
				if (id->get<uint64_t>() != profiler.GetFrameCadenceCapture().captureId)
					return ApiFailure(Status::kCaptureNotFound);
			}
			if (action == "cadence_cancel")
				profiler.CancelFrameCadenceCapture();
		}
		return FrameCadenceJson(profiler.GetFrameCadenceCapture());
	}

	json TimerJson(std::uint32_t a_index, const TimerDescriptor001& a_timer)
	{
		return { { "index", a_index }, { "name", a_timer.name ? a_timer.name : "" },
			{ "hasGpu", a_timer.hasGpu != 0 }, { "hasCpu", a_timer.hasCpu != 0 },
			{ "activeGpu", a_timer.activeGpu != 0 }, { "activeCpu", a_timer.activeCpu != 0 },
			{ "gpu", { { "ms", a_timer.gpuMs }, { "topLevelMs", a_timer.gpuTopLevelMs },
						 { "averageMs", a_timer.gpuAverageMs }, { "p95Ms", a_timer.gpuP95Ms },
						 { "p99Ms", a_timer.gpuP99Ms }, { "historyCount", a_timer.gpuHistoryCount } } },
			{ "cpu", { { "ms", a_timer.cpuMs }, { "averageMs", a_timer.cpuAverageMs },
						 { "p95Ms", a_timer.cpuP95Ms }, { "p99Ms", a_timer.cpuP99Ms },
						 { "historyCount", a_timer.cpuHistoryCount } } } };
	}

	json ExportCapture(const CSX::ProfilerAPI::Interface001& a_api, const json& a_args)
	{
		const auto captureId = a_args.at("captureId").get<std::uint64_t>();
		CaptureProgress001 progress;
		const auto status = a_api.GetCaptureProgress(a_api.context, captureId, &progress);
		if (status != Status::kSuccess)
			return ApiFailure(status);
		if (progress.state != CaptureState::kCompleted && progress.state != CaptureState::kCancelled)
			return ApiFailure(Status::kBusy);

		const auto count = a_api.GetCaptureTimerCount(a_api.context, captureId);
		const auto offset = a_args.value("offset", 0u);
		const auto limit = a_args.value("limit", kExportTimerLimit);
		if (offset > count)
			return ApiFailure(Status::kInvalidArgument);
		const auto end = offset + std::min(limit, count - offset);
		json timers = json::array();
		for (auto index = offset; index < end; ++index) {
			TimerDescriptor001 timer;
			const auto timerStatus = a_api.GetCaptureTimerDescriptor(a_api.context, captureId, index, &timer);
			if (timerStatus != Status::kSuccess)
				return ApiFailure(timerStatus);
			auto entry = TimerJson(index, timer);
			for (const auto domain : { TimingDomain::kCpu, TimingDomain::kGpu }) {
				const auto key = domain == TimingDomain::kCpu ? "cpu" : "gpu";
				const auto samples = domain == TimingDomain::kCpu ? timer.cpuHistoryCount : timer.gpuHistoryCount;
				if (samples > Profiler::kHistorySize)
					return ApiFailure(Status::kInternalError);
				json history = json::array();
				for (std::uint32_t ordinal = 0; ordinal < samples; ++ordinal) {
					float value = 0.0f;
					const auto sampleStatus = a_api.GetCaptureHistorySample(a_api.context, captureId, index, domain, ordinal, &value);
					if (sampleStatus != Status::kSuccess)
						return ApiFailure(sampleStatus);
					if (!std::isfinite(value) || value < 0.0f)
						return ApiFailure(Status::kInternalError);
					history.push_back(value);
				}
				entry[key]["available"] = samples != 0;
				entry[key]["samplesMs"] = std::move(history);
				if (samples == 0) {
					for (const auto metric : { "ms", "averageMs", "p95Ms", "p99Ms" })
						entry[key][metric] = nullptr;
					if (domain == TimingDomain::kGpu)
						entry[key]["topLevelMs"] = nullptr;
				}
			}
			timers.push_back(std::move(entry));
		}
		return { { "schema", "csx-profiler-capture-export-v1" }, { "captureId", captureId },
			{ "timingSemantics", "gpu_cpu_self_time" }, { "unit", "ms" },
			{ "historyOrder", "oldest_to_newest" }, { "historyHasEngineFrameIds", false },
			{ "progress", ProgressJson(progress) }, { "catalogCount", count },
			{ "offset", offset }, { "returnedCount", timers.size() },
			{ "nextOffset", end < count ? json(end) : json(nullptr) }, { "timers", std::move(timers) } };
	}

	json ReadSnapshot(const CSX::ProfilerAPI::Interface001& a_api)
	{
		Snapshot001 snapshot;
		const auto status = a_api.GetSnapshot(a_api.context, &snapshot);
		if (status != Status::kSuccess && status != Status::kUnavailable)
			return ApiFailure(status);
		return {
			{ "status", StatusName(status) },
			{ "available", snapshot.available != 0 },
			{ "enabled", snapshot.enabled != 0 },
			{ "capturing", snapshot.capturing != 0 },
			{ "timerCount", snapshot.timerCount },
			{ "limits", { { "historyCapacity", snapshot.historyCapacity }, { "maximumTimers", snapshot.maximumTimers }, { "frameLatency", snapshot.frameLatency } } },
			{ "frame", { { "captured", snapshot.capturedFrameCount }, { "acquiredSlots", snapshot.acquiredSlots }, { "peakAcquiredSlots", snapshot.peakAcquiredSlots }, { "slotRefusals", snapshot.slotRefusals } } },
			{ "totalsMs", { { "gpu", snapshot.gpuTotalMs }, { "cpu", snapshot.cpuTotalMs }, { "resolvedGpu", snapshot.resolvedGpuTotalMs }, { "resolvedCpu", snapshot.resolvedCpuTotalMs } } },
			{ "capabilities", snapshot.capabilities },
			{ "buildId", snapshot.buildId ? snapshot.buildId : "" },
		};
	}

	json ReadCpuSnapshot(const CSX::ProfilerAPI::Interface002& a_api)
	{
		CpuSnapshot001 snapshot;
		const auto status = a_api.GetCpuSnapshot(a_api.paired.context, &snapshot);
		if (status != Status::kSuccess && status != Status::kUnavailable)
			return ApiFailure(status);
		return {
			{ "status", StatusName(status) }, { "view", "independent_cpu" },
			{ "available", snapshot.available != 0 }, { "enabled", snapshot.enabled != 0 },
			{ "capturing", snapshot.capturing != 0 }, { "timerCount", snapshot.timerCount },
			{ "capturedFrameCount", snapshot.capturedFrameCount }, { "publicationCount", snapshot.publicationCount },
			{ "historyCapacity", snapshot.historyCapacity }, { "maximumTimersPerFrame", snapshot.maximumTimersPerFrame },
			{ "slotRefusals", snapshot.slotRefusals }, { "resolvedTotalMs", snapshot.resolvedTotalMs },
			{ "buildId", snapshot.buildId ? snapshot.buildId : "" }
		};
	}

	json ReadProgress(const CSX::ProfilerAPI::Interface001& a_api, std::uint64_t a_captureId)
	{
		CaptureProgress001 progress;
		const auto status = a_api.GetCaptureProgress(a_api.context, a_captureId, &progress);
		if (status != Status::kSuccess)
			return ApiFailure(status);
		if (progress.state == CaptureState::kCompleted || progress.state == CaptureState::kCancelled) {
			std::lock_guard lock(g_terminalEventMutex);
			if (g_reportedTerminalCaptures.insert(progress.captureId).second) {
				Foundation().AppendEvent(std::to_string(progress.captureId), 1,
					progress.state == CaptureState::kCompleted ? "capture.completed" : "capture.cancelled",
					ProgressJson(progress));
			}
		}
		return ProgressJson(progress);
	}

	json BuildResult(const json& a_args)
	{
		const auto action = a_args.value("action", std::string{});
		const bool cadenceView = action == "cadence_start" || action == "cadence_status" || action == "cadence_cancel";
		const bool cpuView = action == "cpu_snapshot" || action == "cpu_timers" || action == "cpu_history";
		const bool known = action == "registry" || action == "snapshot" || action == "timers" || action == "history" ||
		                   action == "set_enabled" || action == "clear_history" || action == "start_capture" ||
		                   action == "capture_status" || action == "cancel_capture" || action == "events" || action == "acknowledge_events" ||
		                   cpuView || cadenceView || action == "request_capture" || action == "capture_export";
		if (!known)
			return Foundation().MakeError(a_args, "unknown_action", "action is not supported", "validation", false, "action");

		if (action == "registry") {
			auto response = Foundation().MakeEnvelope(a_args, true);
			response["result"] = {
				{ "service", CSX::ProfilerAPI::ServiceName },
				{ "major", CSX::ProfilerAPI::ServiceMajor },
				{ "minor", CSX::ProfilerAPI::SourceServiceMinor },
				{ "schemaRevision", kDevBenchSchemaRevision },
				{ "nativeInterfaceSchemaRevision", CSX::ProfilerAPI::SourceSchemaRevision },
				{ "timingSemantics", "gpu_cpu_self_time" },
				{ "capabilities", CSX::ProfilerAPI::ServiceCapabilities | CSX::ProfilerAPI::kCapabilityIndependentCpu },
				{ "mainThreadAffine", true },
				{ "registryMainThreadAffine", false },
				{ "capture", { { "minimumFrames", 1 }, { "maximumFrames", 300 }, { "singleActiveSession", true }, { "requiresEnabled", true } } },
				{ "cadenceCapture", { { "minimumFrames", 1 }, { "maximumFrames", Util::FrameCadence::kCapacity }, { "singleActiveSession", true }, { "requiresEnabled", false }, { "developerOnly", true }, { "timingSemantics", "engine_frame_wall_clock" } } },
				{ "actions", json::array({ "registry", "snapshot", "timers", "history", "set_enabled", "clear_history", "start_capture", "capture_status", "cancel_capture", "events", "acknowledge_events", "request_capture", "cpu_snapshot", "cpu_timers", "cpu_history", "capture_export", "cadence_start", "cadence_status", "cadence_cancel" }) },
			};
			return response;
		}

		if (action == "events" || action == "acknowledge_events") {
			auto response = Foundation().MakeEnvelope(a_args, true);
			if (action == "events") {
				std::string captureFilter;
				if (const auto found = a_args.find("captureId"); found != a_args.end() && found->is_number_unsigned())
					captureFilter = std::to_string(found->get<std::uint64_t>());
				response["result"] = Foundation().PollEvents(a_args.value("afterEventId", 0ull), a_args.value("limit", 100u), captureFilter);
			} else {
				response["result"] = { { "acknowledgedThroughEventId", Foundation().AcknowledgeEvents(a_args.value("throughEventId", 0ull)) }, { "journal", Foundation().JournalStatus() } };
			}
			return response;
		}

		if ((action == "start_capture") && (!a_args.contains("frameCount") || !a_args["frameCount"].is_number_unsigned()))
			return Foundation().MakeError(a_args, "invalid_field", "frameCount must be an unsigned integer", "validation", false, "frameCount");
		if ((action == "capture_status" || action == "cancel_capture" || action == "capture_export") && (!a_args.contains("captureId") || !a_args["captureId"].is_number_unsigned()))
			return Foundation().MakeError(a_args, "invalid_field", "captureId must be an unsigned integer", "validation", false, "captureId");
		if (action == "capture_export") {
			if (a_args["captureId"].get<std::uint64_t>() == 0 ||
				(a_args.contains("offset") && (!a_args["offset"].is_number_unsigned() || a_args["offset"].get<std::uint64_t>() > std::numeric_limits<std::uint32_t>::max())) ||
				(a_args.contains("limit") && (!a_args["limit"].is_number_unsigned() || a_args["limit"].get<std::uint64_t>() == 0 || a_args["limit"].get<std::uint64_t>() > kExportTimerLimit)))
				return Foundation().MakeError(a_args, "invalid_field", "capture_export requires a positive captureId, uint32 offset and limit 1-128", "validation", false);
		}
		if (cpuView && a_args.contains("captureId"))
			return Foundation().MakeError(a_args, "invalid_field", "independent CPU views do not accept captureId", "validation", false, "captureId");
		if (action == "request_capture") {
			const auto mode = a_args.value("mode", std::string("both"));
			if (mode != "cpu" && mode != "gpu" && mode != "both")
				return Foundation().MakeError(a_args, "invalid_field", "mode must be cpu, gpu or both", "validation", false, "mode");
		}
		if (action == "history" || action == "cpu_history") {
			if (!a_args.contains("timerIndex") || !a_args["timerIndex"].is_number_unsigned())
				return Foundation().MakeError(a_args, "invalid_field", "timerIndex must be an unsigned integer", "validation", false, "timerIndex");
			const auto domain = a_args.value("domain", std::string(cpuView ? "cpu" : "gpu"));
			if ((domain != "gpu" && domain != "cpu") || (cpuView && domain != "cpu"))
				return Foundation().MakeError(a_args, "invalid_field", "domain must be gpu or cpu", "validation", false, "domain");
		}

		auto result = RunOnMainThread([action, a_args, cpuView, cadenceView] {
			if (cadenceView)
				return FrameCadenceAction(action, a_args);
			const auto* api = CSX::Api::GetProfilerService001();
			if (!api)
				return json{ { "_dispatchError", "profiler API unavailable" } };
			const auto* sourceApi = CSX::Api::GetProfilerService002();
			if ((cpuView || action == "request_capture") && !sourceApi)
				return ApiFailure(Status::kUnavailable);
			if (action == "cpu_snapshot")
				return ReadCpuSnapshot(*sourceApi);
			if (action == "request_capture") {
				const auto mode = a_args.value("mode", std::string("both"));
				const auto sources = mode == "cpu" ? CaptureMode::kCpu : mode == "gpu" ? CaptureMode::kGpu :
				                                                                         CaptureMode::kBoth;
				const auto status = sourceApi->RequestCapture(sourceApi->paired.context, sources);
				return status == Status::kSuccess ? json{ { "requested", true }, { "mode", mode } } : ApiFailure(status);
			}
			if (action == "capture_export")
				return ExportCapture(*api, a_args);
			if (action == "snapshot")
				return ReadSnapshot(*api);
			if (action == "timers" || action == "cpu_timers") {
				const auto prefix = a_args.value("prefix", std::string{});
				const auto captureId = a_args.value("captureId", 0ull);
				if (captureId != 0) {
					CaptureProgress001 progress;
					const auto captureStatus = api->GetCaptureProgress(api->context, captureId, &progress);
					if (captureStatus != Status::kSuccess)
						return ApiFailure(captureStatus);
				}
				json timers = json::array();
				const auto count = cpuView        ? sourceApi->GetCpuTimerCount(api->context) :
				                   captureId != 0 ? api->GetCaptureTimerCount(api->context, captureId) :
				                                    api->GetTimerCount(api->context);
				for (std::uint32_t index = 0; index < count; ++index) {
					TimerDescriptor001 timer;
					const auto timerStatus = cpuView ? sourceApi->GetCpuTimerDescriptor(api->context, index, &timer) : captureId != 0 ? api->GetCaptureTimerDescriptor(api->context, captureId, index, &timer) :
					                                                                                                                    api->GetTimerDescriptor(api->context, index, &timer);
					if (timerStatus != Status::kSuccess)
						continue;
					const std::string name = timer.name ? timer.name : "";
					if (!prefix.empty() && !name.starts_with(prefix))
						continue;
					timers.push_back(TimerJson(index, timer));
				}
				json response{ { "captureId", captureId == 0 ? json(nullptr) : json(captureId) }, { "catalogCount", count }, { "returnedCount", timers.size() }, { "prefix", prefix }, { "timers", std::move(timers) } };
				if (cpuView)
					response["snapshot"] = ReadCpuSnapshot(*sourceApi);
				return response;
			}
			if (action == "history" || action == "cpu_history") {
				const auto timerIndex = a_args.value("timerIndex", std::numeric_limits<std::uint32_t>::max());
				const auto domainName = a_args.value("domain", std::string(cpuView ? "cpu" : "gpu"));
				const auto domain = domainName == "cpu" ? TimingDomain::kCpu : TimingDomain::kGpu;
				const auto captureId = a_args.value("captureId", 0ull);
				TimerDescriptor001 timer;
				const auto timerStatus = cpuView ? sourceApi->GetCpuTimerDescriptor(api->context, timerIndex, &timer) : captureId != 0 ? api->GetCaptureTimerDescriptor(api->context, captureId, timerIndex, &timer) :
				                                                                                                                         api->GetTimerDescriptor(api->context, timerIndex, &timer);
				if (timerStatus != Status::kSuccess)
					return ApiFailure(timerStatus);
				const auto count = domain == TimingDomain::kCpu ? timer.cpuHistoryCount : timer.gpuHistoryCount;
				const auto offset = std::min(a_args.value("offset", 0u), count);
				const auto limit = std::min(a_args.value("limit", count), 300u);
				json samples = json::array();
				for (std::uint32_t sample = offset; sample < count && samples.size() < limit; ++sample) {
					float value = 0.0f;
					const auto sampleStatus = cpuView ? sourceApi->GetCpuHistorySample(api->context, timerIndex, sample, &value) : captureId != 0 ? api->GetCaptureHistorySample(api->context, captureId, timerIndex, domain, sample, &value) :
					                                                                                                                                api->GetHistorySample(api->context, timerIndex, domain, sample, &value);
					if (sampleStatus != Status::kSuccess)
						return ApiFailure(sampleStatus);
					if (!std::isfinite(value) || value < 0.0f)
						return ApiFailure(Status::kInternalError);
					samples.push_back(value);
				}
				json response{ { "captureId", captureId == 0 ? json(nullptr) : json(captureId) }, { "timerIndex", timerIndex }, { "name", timer.name ? timer.name : "" }, { "domain", domainName }, { "historyCount", count }, { "offset", offset }, { "samplesMs", std::move(samples) } };
				if (cpuView)
					response["snapshot"] = ReadCpuSnapshot(*sourceApi);
				return response;
			}
			if (action == "set_enabled") {
				if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean())
					return json{ { "_apiError", "enabled_must_be_boolean" }, { "_apiStatus", static_cast<std::uint32_t>(Status::kInvalidArgument) } };
				const auto status = api->SetEnabled(api->context, a_args["enabled"].get<bool>() ? 1u : 0u);
				if (status != Status::kSuccess)
					return ApiFailure(status);
				return json{ { "enabled", a_args["enabled"] }, { "snapshot", ReadSnapshot(*api) } };
			}
			if (action == "clear_history") {
				const auto status = api->ClearHistory(api->context);
				return status == Status::kSuccess ? json{ { "cleared", true }, { "snapshot", ReadSnapshot(*api) } } : ApiFailure(status);
			}
			if (action == "start_capture") {
				CaptureRequest001 request;
				request.frameCount = a_args["frameCount"].get<std::uint32_t>();
				request.clearHistory = a_args.value("clearHistory", false) ? 1u : 0u;
				CaptureProgress001 progress;
				const auto status = api->StartCapture(api->context, &request, &progress);
				if (status != Status::kSuccess)
					return ApiFailure(status);
				Foundation().AppendEvent(std::to_string(progress.captureId), 0, "capture.started", ProgressJson(progress));
				return ProgressJson(progress);
			}
			if (action == "capture_status")
				return ReadProgress(*api, a_args["captureId"].get<std::uint64_t>());
			if (action == "cancel_capture") {
				CaptureProgress001 progress;
				const auto status = api->CancelCapture(api->context, a_args["captureId"].get<std::uint64_t>(), &progress);
				if (status != Status::kSuccess)
					return ApiFailure(status);
				return ReadProgress(*api, progress.captureId);
			}
			return json{ { "_dispatchError", "validated action was not dispatched" } };
		});

		if (result.contains("_dispatchError"))
			return Foundation().MakeError(a_args, "main_thread_dispatch_failed", result.value("_dispatchError", std::string("dispatch failed")), "dispatch", true);
		if (result.contains("_apiError"))
			return Foundation().MakeError(a_args, result.value("_apiError", std::string("profiler_error")), "profiler operation failed", "execution", result.value("_apiError", std::string{}) == "busy");
		auto response = Foundation().MakeEnvelope(a_args, true);
		response["result"] = std::move(result);
		return response;
	}

	void ToolHandler(void*, const char* a_argsJson, void* a_sink, DevBenchAPI::WriteFn a_write) noexcept
	{
		json output;
		try {
			json args = a_argsJson && *a_argsJson ? json::parse(a_argsJson) : json::object();
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args)) {
				output = Foundation().MakeError(args, mismatch->value("code", std::string("producer_mismatch")), mismatch->value("error", std::string("loaded CSX build does not match the request")), "validation", false, "expectedBuildId");
			} else {
				output = Foundation().Dispatch(args, &BuildResult);
			}
		} catch (const std::exception& e) {
			output = Foundation().MakeError(json::object(), "invalid_request", e.what());
		} catch (...) {
			output = Foundation().MakeError(json::object(), "internal_error", "unknown profiler API error", "dispatch", true);
		}
		try {
			const auto serialized = CSX::Api::DumpForDevBench(output);
			a_write(a_sink, serialized.c_str());
		} catch (...) {
			a_write(a_sink, R"({"ok":false,"error":{"code":"serialization_failed"}})");
		}
	}
}

namespace CSX::Api::ProfilerApiDevBenchBridge
{
	void Install()
	{
		if (g_registered.load(std::memory_order_acquire))
			return;
		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench) {
			logger::info("ProfilerApiDevBenchBridge: devbench host not present; profiler API tool not registered");
			return;
		}
		const char* descriptor = R"({
			"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. If the first D3D11 GPU frame acquisition fails, that entire frame has no D3D11 GPU sample; independent CPU timing continues. Bounded captures can require more rendered frames under query pressure. Versioned CSX profiler API with paired snapshots and bounded captures, plus an independent CPU view. All timer values and histories are self time. snapshot/timers/history preserve their paired-frame semantics. cpu_snapshot/cpu_timers/cpu_history publish at each CPU capture frame boundary without waiting for GPU queries; use their own capturedFrameCount and publicationCount, and separate catalog indices. CPU views retain the last publication while idle and do not accept captureId. request_capture queues one next-frame request for mode cpu, gpu or both; requests combine, so another consumer or a bounded capture can require both sources. CPU-only requests issue no GPU timestamps unless another consumer requests GPU work. capture_export returns a bounded page of both CPU/GPU histories from one completed or cancelled capture; offset/limit select up to 128 timers, nextOffset continues the frozen catalog. Missing histories have null statistics. Progress quality distinguishes resolved frames from complete timings; invalid GPU frames prohibit self-time comparison. All inspection is non-mutating. On VR, VR::NativeDepthReadback records CPU self time around the native visibility-result readback routine, excluding Advanced recovery. It includes native mapping, CPU copy and result-reset work; it does not isolate GPU waiting. VR::DepthCullingRecovery separately records Advanced coherence checks, validation and bounded recovery, including early exits. VR::DepthCullingProducerValidation records producer evidence/projection validation and pose capture after native downscaling; it excludes native downscaling, GPU culling and the separate submission hook. These scopes are available only in DevBench builds and require an active CPU capture; absent scopes do not prove zero cost. cadence_start requires frameCount 1-300 and starts an independent developer-only engine-frame wall-clock capture without enabling CPU/GPU pass profiling. It needs one initial boundary plus frameCount consecutive intervals; duplicates are ignored. Invalid clocks, frame gaps or device release cancel it with a reason and retain its valid prefix, including genuine long hitches. cadence_status reads the current or retained capture; optional cadenceCaptureId rejects stale IDs. cadence_cancel requires cadenceCaptureId. These actions reject pass captureId; only the latest cadence capture is retained. Before any valid sample, ms/avgMs/p95Ms/p99Ms are null. Percentiles use linear interpolation over at most 300 intervals, not a long-run FPS benchmark. On VR the source is State::Reset; on flat runtimes it is the pre-Present boundary, not accepted/displayed Presents. This is neither CPU busy time, full GPU duration nor HMD/compositor FPS. frameGeneration describes current state at inspection, not the capture window or a measured output multiplier. Sampling is independent of overlay visibility, stops automatically, and is absent from production builds. The legacy communityshaders.profiler tool remains available.",
			"inputSchema":{"type":"object","required":["contractMajor","clientId","commandId","action"],"properties":{
				"contractMajor":{"type":"integer","const":1},"clientId":{"type":"string","minLength":1,"maxLength":128},
				"commandId":{"type":"string","minLength":1,"maxLength":128},"expectedBuildId":{"type":"string"},
				"action":{"type":"string","enum":["registry","snapshot","timers","history","set_enabled","clear_history","start_capture","capture_status","cancel_capture","events","acknowledge_events","request_capture","cpu_snapshot","cpu_timers","cpu_history","capture_export","cadence_start","cadence_status","cadence_cancel"]},
				"mode":{"type":"string","enum":["cpu","gpu","both"],"default":"both","description":"Sources requested by request_capture for one next frame; concurrent requests combine."},
				"prefix":{"type":"string","description":"Timer-name prefix filter; VR::NativeDepthReadback selects native readback, VR::DepthCullingRecovery selects Advanced validation and recovery, and VR::DepthCullingProducerValidation selects post-downscale producer validation."},"timerIndex":{"type":"integer","minimum":0},"domain":{"type":"string","enum":["gpu","cpu"],"description":"Timing domain for self-time history samples."},
				"offset":{"type":"integer","minimum":0},"limit":{"type":"integer","minimum":1,"maximum":300,"description":"History samples or export timer page size; capture_export accepts at most 128 timers."},"enabled":{"type":"boolean"},
				"frameCount":{"type":"integer","minimum":1,"maximum":300},"clearHistory":{"type":"boolean"},"captureId":{"type":"integer","minimum":1},
				"cadenceCaptureId":{"type":"integer","minimum":1,"description":"Separate cadence session identity, required to cancel; optional on cadence_status. Replaced on the next cadence_start."},
				"afterEventId":{"type":"integer","minimum":0},"throughEventId":{"type":"integer","minimum":0}
			}},
			"outputSchema":{"type":"object","description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged. If the first D3D11 GPU frame acquisition fails, that entire frame has no D3D11 GPU sample; independent CPU timing continues. Bounded captures can require more rendered frames under query pressure."}
		})";
		devBench->RegisterTool("communityshaders.profiler_api", descriptor, &ToolHandler, nullptr);
		g_registered.store(true, std::memory_order_release);
		logger::info("ProfilerApiDevBenchBridge: registered communityshaders.profiler_api with devbench build {}", devBench->GetBuildNumber());
	}

	bool IsRegistered() { return g_registered.load(std::memory_order_acquire); }
}

#else

namespace CSX::Api::ProfilerApiDevBenchBridge
{
	void Install() {}
	bool IsRegistered() { return false; }
}

#endif
