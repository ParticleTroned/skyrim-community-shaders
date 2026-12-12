#include "Api/ServiceFoundation.h"
#include "RenderMap/CapturePublication.h"
#include "RenderMap/Serialization.h"

#include <algorithm>
#include <functional>
#include <iostream>
#include <iterator>
#include <mutex>
#include <optional>
#include <stdexcept>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

using json = nlohmann::json;
using CSX::RenderMap::ControlStatus;

void Check(bool a_condition, const char* a_message)
{
	if (!a_condition)
		throw std::runtime_error(a_message);
}

struct Profiler
{
	PROFILER_SNAPSHOT_TYPES
	RenderMapTimingSnapshot snapshot;
	std::uint64_t pending{ 0 };
	unsigned copies{ 0 };
	unsigned finishes{ 0 };
	bool enabled{ true };
	bool failCopy{ false };
	bool available{ true };

	void SetRenderMapTimingCapture(bool a_enabled) { enabled = a_enabled; }
	bool IsRenderMapTimingDrained() const { return pending == 0; }
	std::uint64_t GetPendingRenderMapEventTimingCount() const { return pending; }
	bool CopyRenderMapTimingSnapshot(RenderMapTimingSnapshot& a_output)
	{
		++copies;
		if (std::exchange(failCopy, false))
			throw std::bad_alloc();
		a_output = snapshot;
		return available;
	}
	void FinishRenderMapTimingDrain() { ++finishes; }
};

namespace globals
{
	Profiler* profiler{ nullptr };
}

// Interrupt the first stop exactly after timing publication releases its lock.
struct LifecycleMutex
{
	std::mutex mutex;
	std::function<void()> afterUnlock;
	void lock() { mutex.lock(); }
	void unlock()
	{
		auto callback = std::exchange(afterUnlock, {});
		mutex.unlock();
		if (callback)
			callback();
	}
};

struct PublicationCache : std::unordered_map<std::string, CSX::RenderMap::PreparedCapturePublication>
{
	bool failAdmission{ false };
	auto try_emplace(std::string a_id)
	{
		if (std::exchange(failAdmission, false))
			throw std::bad_alloc();
		return std::unordered_map<std::string, CSX::RenderMap::PreparedCapturePublication>::try_emplace(std::move(a_id));
	}
};

CAPTURE_ARTIFACT_STATE
std::mutex g_artifactMutex;
LifecycleMutex g_timingLifecycleMutex;
std::string g_timingDrainCaptureId;
std::unordered_map<std::string, CaptureArtifactState> g_artifactContexts;
PublicationCache g_artifactBundles;
unsigned g_writes{ 0 };
bool g_failWrite{ false };
bool g_failWriteResult{ false };
bool g_failResponse{ false };

std::uint32_t GetCurrentProcessId() { return 42; }

CSX::Api::ServiceFoundation& Foundation()
{
	static CSX::Api::ServiceFoundation foundation({ "render-map-test", 1, 25, 27 });
	return foundation;
}

namespace CSX::RenderMap
{
	CaptureArtifactBundle WriteCaptureArtifacts(const CompletedCapture&, const CaptureArtifactContext& a_context, std::uint32_t)
	{
		++g_writes;
		if (std::exchange(g_failWrite, false))
			throw std::bad_alloc();
		CaptureArtifactBundle result;
		if (std::exchange(g_failWriteResult, false)) {
			result.error = "controlled artifact failure";
			return result;
		}
		result.success = true;
		result.manifestArtifact = a_context.extensions;
		return result;
	}

	json SerializeCaptureSummary(const CompletedCapture& a_capture)
	{
		if (std::exchange(g_failResponse, false))
			throw std::bad_alloc();
		return { { "captureId", a_capture.descriptor.captureId } };
	}

	json SerializeArtifactBundle(const CaptureArtifactBundle& a_bundle)
	{
		return { { "success", a_bundle.success }, { "extensions", a_bundle.manifestArtifact } };
	}
}

PRUNE_ARTIFACT_STATE
CONTROL_FAILURE

json BuildResult(const json& a_args)
{
	const auto action = a_args.value("action", std::string{});
	STOP_HANDLER
	throw std::runtime_error("unexpected test action");
}

json StopRequest(const std::string& a_id, const char* a_command)
{
	return { { "contractMajor", 1 }, { "clientId", a_id }, { "commandId", a_command },
		{ "action", "stop" }, { "captureId", a_id } };
}

std::string StartCapture(Profiler& a_profiler)
{
	using namespace CSX::RenderMap;
	CollectorConfig config;
	config.maxFrames = 2;
	config.maxEvents = 8;
	config.maxScopeDepth = 2;
	config.maxBytes = Collector::RequiredStorageBytes(config);
	CaptureDescriptor descriptor;
	Check(GetCaptureController().Start(config, descriptor) == ControlStatus::kSuccess, "capture did not start");
	g_artifactContexts.try_emplace(descriptor.captureId);
	a_profiler = {};
	a_profiler.snapshot.profilerFrame = 17;
	a_profiler.snapshot.gpuFrameValid = true;
	a_profiler.snapshot.eventTimings.push_back({ 23, 17, 0.75f, Profiler::RenderMapEventTimingStatus::kObserved });
	globals::profiler = &a_profiler;
	return descriptor.captureId;
}

void CheckTiming(const json& a_response)
{
	Check(a_response.value("ok", false), "stop did not complete successfully");
	const auto& extensions = a_response.at("result").at("artifacts").at("extensions");
	const auto& timing = extensions.at("csx.renderMapEventGpuTimings");
	Check(timing.at("availability") == "observed" && timing.at("eventCount") == 1,
		"capture lost its event timings");
	Check(timing.at("events").at(0).at("eventSequence") == 23 &&
			  timing.at("events").at(0).at("gpuMilliseconds") == 0.75f,
		"capture borrowed a different timing snapshot");
	Check(extensions.at("csx.profilerTimingSnapshot").at("profilerFrame") == 17,
		"capture lost its timing header");
}

void TestSameCommandDrainRetry()
{
	for (const bool explicitId : { true, false }) {
		Profiler profiler;
		const auto id = StartCapture(profiler);
		auto request = StopRequest(id, "drain");
		if (!explicitId)
			request.erase("captureId");
		profiler.pending = 2;
		const auto beforeWrites = g_writes;
		const auto pending = Foundation().Dispatch(request, BuildResult);
		Check(!pending.at("ok") && pending.at("error").at("code") == "gpu_timing_draining" &&
				  pending.at("error").at("retryable") &&
				  pending.at("error").at("details").at("captureId") == id &&
				  pending.at("error").at("details").at("pendingEventTimings") == 2,
			"pending GPU drain was not a retryable response with its capture identity");
		Check(g_writes == beforeWrites && profiler.copies == 0, "pending drain published artifacts");
		profiler.pending = 0;
		CheckTiming(Foundation().Dispatch(request, BuildResult));
		CheckTiming(Foundation().Dispatch(request, BuildResult));
		Check(g_writes == beforeWrites + 1 && profiler.copies == 1 && profiler.finishes == 1,
			"same-command retry was cached pending or published twice");
		Check(g_timingDrainCaptureId.empty(), "successful publication retained its drain");
		Check(explicitId ? !g_artifactContexts.contains(id) : !g_artifactContexts.at(id).timingSnapshot,
			"successful publication retained transient timing state");
	}
}

void TestConcurrentStop()
{
	Profiler profiler;
	const auto id = StartCapture(profiler);
	json competing;
	g_timingLifecycleMutex.afterUnlock = [&] { competing = Foundation().Dispatch(StopRequest(id, "second"), BuildResult); };
	const auto beforeWrites = g_writes;
	const auto first = Foundation().Dispatch(StopRequest(id, "first"), BuildResult);
	CheckTiming(competing);
	CheckTiming(first);
	Check(g_writes == beforeWrites + 1 && profiler.copies == 1,
		"concurrent stop replaced the capture-owned snapshot or rewrote artifacts");
}

void TestFailureRetry()
{
	for (unsigned failure = 0; failure < 5; ++failure) {
		Profiler profiler;
		const auto id = StartCapture(profiler);
		const auto request = StopRequest(id, "failure");
		profiler.failCopy = failure == 0;
		g_artifactBundles.failAdmission = failure == 1;
		g_failWrite = failure == 2;
		g_failResponse = failure == 3;
		g_failWriteResult = failure == 4;
		const auto failed = Foundation().Dispatch(request, BuildResult);
		Check(!failed.at("ok") && failed.at("error").at("retryable"), "publication fault was not retryable");
		Check(g_artifactContexts.contains(id), "publication fault discarded capture-owned context");
		if (failure == 4)
			Check(failed.at("error").at("code") == "artifact_write_failed" &&
					  failed.at("error").at("details").at("captureId") == id &&
					  !g_artifactBundles.contains(id),
				"failed artifact bundle was cached as a completed publication");
		if (failure == 0) {
			Check(g_timingDrainCaptureId == id && profiler.finishes == 0,
				"snapshot copy failure released its drain before retaining timings");
		} else {
			profiler.snapshot = {};
			Check(g_timingDrainCaptureId.empty() && profiler.finishes == 1,
				"retained snapshot did not finish its drain");
		}
		const auto beforeRetryWrites = g_writes;
		CheckTiming(Foundation().Dispatch(request, BuildResult));
		Check(g_writes == beforeRetryWrites + (failure == 3 ? 0u : 1u),
			"retry rewrote a completed publication or failed to recreate missing artifacts");
		Check(!g_artifactContexts.contains(id), "recovered publication retained transient state");
	}
}

void TestCompletedReplayPreservesNextCapture()
{
	for (const bool explicitId : { true, false }) {
		Profiler firstProfiler;
		const auto firstId = StartCapture(firstProfiler);
		g_failWrite = true;
		auto request = StopRequest(firstId, "old");
		if (!explicitId)
			request.erase("captureId");
		Check(!Foundation().Dispatch(request, BuildResult).at("ok"), "writer fault did not occur");
		Profiler nextProfiler;
		const auto nextId = StartCapture(nextProfiler);
		CheckTiming(Foundation().Dispatch(request, BuildResult));
		Check(nextProfiler.enabled && nextProfiler.copies == 0 && nextProfiler.finishes == 0,
			"retrieving the older capture modified the active capture's timings");
		CheckTiming(Foundation().Dispatch(StopRequest(nextId, "new"), BuildResult));
	}
}

void TestUnavailableSource()
{
	Profiler profiler;
	const auto id = StartCapture(profiler);
	globals::profiler = nullptr;
	const auto result = Foundation().Dispatch(StopRequest(id, "unavailable"), BuildResult);
	Check(result.at("ok") && result.at("result").at("artifacts").at("extensions").at("csx.renderMapEventGpuTimings").at("reason") == "gpu_timing_source_unavailable",
		"missing timing source did not preserve the unavailable fallback");
}

void TestImplicitRetryAfterAnotherCommandPublishes()
{
	Profiler firstProfiler;
	const auto firstId = StartCapture(firstProfiler);
	auto implicit = StopRequest(firstId, "implicit");
	implicit.erase("captureId");
	g_failResponse = true;
	Check(!Foundation().Dispatch(implicit, BuildResult).at("ok"), "response fault did not occur");
	CheckTiming(Foundation().Dispatch(StopRequest(firstId, "explicit"), BuildResult));
	Profiler nextProfiler;
	const auto nextId = StartCapture(nextProfiler);
	CheckTiming(Foundation().Dispatch(implicit, BuildResult));
	Check(nextProfiler.enabled && nextProfiler.copies == 0 && nextProfiler.finishes == 0,
		"another stop discarded the implicit command binding and allowed a retry to stop the next capture");
	CheckTiming(Foundation().Dispatch(StopRequest(nextId, "new"), BuildResult));
	const auto status = CSX::RenderMap::GetCaptureController().GetStatus();
	Check(g_artifactContexts.size() <= status.completedCaptureIds.size(), "implicit command bindings exceeded retained history");
	for (const auto& [id, state] : g_artifactContexts) {
		Check(std::find(status.completedCaptureIds.begin(), status.completedCaptureIds.end(), id) != status.completedCaptureIds.end(),
			"implicit command binding outlived retained capture history");
		Check(state.implicitStopCommand && !state.timingSnapshot, "published implicit capture retained its GPU snapshot");
	}
}

void FailHistoryAdmission()
{
	CSX::RenderMap::CaptureController::SetHistoryAdmissionTestHook(nullptr);
	throw std::bad_alloc();
}

void TestHistoryAdmissionFailurePreservesRetry()
{
	using namespace CSX::RenderMap;
	for (const bool explicitId : { true, false }) {
		const auto previous = GetCaptureController().GetStatus().completedCaptureIds;
		Check(!previous.empty(), "history failure needs a retained capture to verify preservation");
		Profiler profiler;
		const auto id = StartCapture(profiler);
		auto request = StopRequest(id, "history-admission");
		if (!explicitId)
			request.erase("captureId");
		profiler.pending = 2;
		CaptureController::SetHistoryAdmissionTestHook(FailHistoryAdmission);
		const auto failed = Foundation().Dispatch(request, BuildResult);
		Check(!failed.at("ok") && failed.at("error").at("code") == "allocation_failed" &&
				  failed.at("error").at("retryable"),
			"history allocation failure was not retryable");
		const auto active = GetCaptureController().GetStatus();
		Check(active.active && active.active->captureId == id && active.accepting && GetRuntime().IsCapturing(),
			"history allocation failure finalized the capture before retaining it");
		Check(active.completedCaptureIds == previous && !GetCaptureController().GetCompleted(id),
			"failed history admission evicted a completed capture or exposed an unfinished one");
		Check(profiler.enabled && profiler.copies == 0 && profiler.finishes == 0 && g_timingDrainCaptureId.empty(),
			"failed controller stop changed GPU timing ownership");

		const auto pending = Foundation().Dispatch(request, BuildResult);
		Check(!pending.at("ok") && pending.at("error").at("code") == "gpu_timing_draining",
			"identical stop retry did not proceed to GPU draining");
		const auto retained = GetCaptureController().GetCompleted(id);
		Check(retained && g_timingDrainCaptureId == id, "GPU drain has no retained completed capture");
		CheckTiming(Foundation().Dispatch(StopRequest(previous.back(), "prune-during-drain"), BuildResult));
		Check(g_artifactContexts.contains(id), "an unrelated stop pruned the draining capture's artifact state");
		profiler.pending = 0;
		g_failResponse = true;
		Check(!Foundation().Dispatch(request, BuildResult).at("ok"), "response fault did not occur");
		Check(g_timingDrainCaptureId.empty() && GetCaptureController().GetCompleted(id) == retained,
			"drain finalization lost controller ownership before response retry");
		Profiler nextProfiler;
		const auto nextId = StartCapture(nextProfiler);
		CheckTiming(Foundation().Dispatch(request, BuildResult));
		Check(nextProfiler.enabled && nextProfiler.copies == 0 && nextProfiler.finishes == 0,
			"recovered history-admission retry modified a newer active capture");
		CheckTiming(Foundation().Dispatch(StopRequest(nextId, "new-after-history-failure"), BuildResult));
		Check(GetCaptureController().GetStatus().completedCaptureIds.size() <= 4,
			"history-admission retry exceeded the completed-capture limit");
	}
}

int main()
{
	try {
		TestSameCommandDrainRetry();
		TestConcurrentStop();
		TestFailureRetry();
		TestCompletedReplayPreservesNextCapture();
		TestUnavailableSource();
		TestImplicitRetryAfterAnotherCommandPublishes();
		TestHistoryAdmissionFailurePreservesRetry();
		std::cout << "RenderMap GPU timing stop retry and retention checks passed\n";
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
}
