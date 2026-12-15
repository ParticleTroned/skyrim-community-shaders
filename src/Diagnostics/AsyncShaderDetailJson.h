#pragma once

#include "Diagnostics/AsyncShaderDetail.h"
#include "Diagnostics/RuntimeDetailJson.h"

namespace CSX::ProfilerRecording::AsyncShaderDetail
{
	inline constexpr const char* Coverage = "Recording-only queued compiler and off-owner standalone preparation. shader_job events retain a session-local job ID, QPC timestamp and emitting thread ID. Queued/observed, started, inputs and completed/failed/cancelled events are independent of frame records and never added to frame totals or stutter triggers. Jobs already running when recording starts are not reconstructed. Queue timestamps may precede recording; queueObserved distinguishes observed admission. Inputs precede compilation and use the same length-prefixed defines encoding as standalone preparation. Compiler phases measure calls; cache hits and shared bytecode are not source compiles. Elapsed wall time includes preparation, cache lookup, preprocessing, shared-compile waits, object creation and publication, not CPU utilization. D3D consumer time is a subset, not render-thread activation time. Unfinished jobs at stop are not cancelled by recording. Dropped events, rejected jobs and metadataFailed expose gaps. Ordinary profiling alone does not enable collection; recording stop never waits for compiler jobs. Capture-generation changes revoke existing probes; re-enabling capture does not revive their clocks. Saturated admission rejects new jobs before clocks and allocations.";
	inline nlohmann::json ToJson(const Event& event)
	{
		using Json = nlohmann::json;
		Json result{ { "kind", "shader_job" }, { "job", event.id }, { "origin", event.origin }, { "state", event.state },
			{ "task", event.task }, { "generation", event.generation }, { "captureGeneration", event.captureGeneration }, { "qpc", event.qpc }, { "threadId", event.thread },
			{ "queuedQpc", event.queuedQpc ? Json(event.queuedQpc) : Json(nullptr) }, { "queueObserved", event.queueObserved } };
		if (event.hasPreparation)
			result["preparation"] = RuntimeDetail::ShaderJson(event.preparation);
		return result;
	}
	inline nlohmann::json ToJson(const Session::Totals& totals)
	{
		return { { "jobs", totals.jobs }, { "terminalJobs", totals.terminal }, { "unfinishedAtStop", totals.unfinished },
			{ "droppedEvents", totals.droppedEvents }, { "rejectedJobs", totals.rejectedJobs } };
	}
}
