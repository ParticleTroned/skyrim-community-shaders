#pragma once

#include "Diagnostics/RuntimeDetail.h"
#include "Features/Upscaling/NeuralRendering/ExecutionEvidence.h"
#include <nlohmann/json.hpp>
#include <string_view>

namespace CSX::ProfilerRecording::RuntimeDetail
{
	inline constexpr const char* Coverage = "Recording-only CPU wall phases including driver calls and waits. NR executions retain source frame, route and generation; retries and multiple routes remain separate. Phase durations overlap enclosing profiler passes; fence waits overlap command begin or retirement. GPU inference is reported separately in externalGpu and must not be added to D3D11 pass totals. Missing phases and incomplete wait totals are null, not zero. Wait counts and retained samples remain partial when cpuWaitComplete is false. Shadow phases cover the existing WRITE_DISCARD upload, not shadow rendering. No extra GPU waits or stack sampling are introduced.";
	inline nlohmann::json ToJson(const std::shared_ptr<const Frame>& frame)
	{
		using Json = nlohmann::json;
		if (!frame)
			return { { "available", false }, { "publicationFailures", Buffer::publicationFailures.load(std::memory_order_relaxed) } };
		const auto milliseconds = [](const std::optional<std::uint64_t>& value) -> Json { return value ? Json(*value / 1000.0) : Json(nullptr); };
		Json executions = Json::array(), uploads = Json::array();
		for (std::size_t i = 0; i < frame->executionCount; ++i) {
			const auto& execution = frame->executions[i];
			if (!execution)
				continue;
			const auto& descriptor = execution->Descriptor();
			const auto snapshot = execution->Snapshot();
			const bool waitsComplete = snapshot.finished && !snapshot.evidenceFailed;
			Json regions = Json::array(), waits = Json::array();
			for (std::size_t j = 0; j < descriptor.regionCount && j < snapshot.regions.size(); ++j) {
				const auto& runtime = snapshot.regions[j].runtime;
				regions.push_back({ { "slot", descriptor.regions[j].physicalSlot }, { "createAttempted", runtime.createAttempted }, { "createSucceeded", runtime.createSucceeded },
					{ "evaluateAttempted", runtime.evaluateAttempted }, { "evaluateSucceeded", runtime.evaluateSucceeded },
					{ "createResult", runtime.createAttempted ? Json(runtime.createResult) : Json(nullptr) },
					{ "evaluateResult", runtime.evaluateAttempted ? Json(runtime.evaluateResult) : Json(nullptr) },
					{ "createCpuMs", milliseconds(runtime.createCpuMicroseconds) }, { "evaluateCpuMs", milliseconds(runtime.evaluateCpuMicroseconds) } });
			}
			std::uint32_t backpressureCalls = 0;
			for (std::size_t j = 0; j < snapshot.cpuWaitSampleCount && j < snapshot.cpuWaitSamples.size(); ++j) {
				const auto& wait = snapshot.cpuWaitSamples[j];
				backpressureCalls += wait.operation && std::string_view(wait.operation) == "BeginD3D12 backpressure";
				waits.push_back({ { "operation", wait.operation ? Json(wait.operation) : Json(nullptr) }, { "ms", wait.microseconds / 1000.0 },
					{ "result", wait.result }, { "error", wait.error }, { "timeoutMs", wait.timeoutMilliseconds } });
			}
			executions.push_back({ { "ordinal", i }, { "frame", descriptor.frame }, { "sourceWorldFrame", descriptor.sourceWorldFrame }, { "generation", descriptor.generation },
				{ "route", static_cast<std::uint32_t>(descriptor.route) }, { "logicalEyeCount", descriptor.logicalEyeCount },
				{ "insertion", static_cast<std::uint32_t>(descriptor.insertion) }, { "slotMask", descriptor.plannedPhysicalSlotMask },
				{ "finished", snapshot.finished }, { "succeeded", snapshot.succeeded }, { "failureStage", snapshot.failureStage }, { "evidenceFailed", snapshot.evidenceFailed },
				{ "cpuPhasesMs", { { "preparation", milliseconds(snapshot.preparationCpuMicroseconds) }, { "commandBegin", milliseconds(snapshot.commandBeginCpuMicroseconds) },
									 { "submission", milliseconds(snapshot.submissionCpuMicroseconds) }, { "outputCommit", milliseconds(snapshot.commitCpuMicroseconds) },
									 { "resourceRetirement", milliseconds(snapshot.resourceRetirementCpuMicroseconds) } } },
				{ "regions", std::move(regions) }, { "cpuWaitComplete", waitsComplete },
				{ "cpuWaitMs", waitsComplete ? Json(snapshot.cpuWaitMicroseconds.value_or(0) / 1000.0) : Json(nullptr) }, { "cpuWaitCalls", snapshot.cpuWaitCalls },
				{ "retainedBackpressureCalls", backpressureCalls }, { "cpuWaitSamplesOmitted", snapshot.cpuWaitSamplesDropped }, { "cpuWaits", std::move(waits) } });
		}
		for (std::size_t i = 0; i < frame->shadowUploadCount; ++i) {
			const auto& upload = frame->shadowUploads[i];
			Json phases = Json::object();
			for (std::size_t j = 0; j < ShadowPhaseNames.size(); ++j) phases[ShadowPhaseNames[j]] = upload.cpuMs[j] ? Json(*upload.cpuMs[j]) : Json(nullptr);
			uploads.push_back({ { "bytes", upload.bytes }, { "mapType", "WRITE_DISCARD" }, { "mapResult", upload.mapResult ? Json(*upload.mapResult) : Json(nullptr) },
				{ "completedNormally", upload.completed }, { "cpuPhasesMs", std::move(phases) } });
		}
		return { { "available", true }, { "frame", frame->frame }, { "generation", frame->generation },
			{ "nrExecutions", std::move(executions) }, { "shadowUploads", std::move(uploads) }, { "omittedExecutions", frame->omittedExecutions },
			{ "omittedShadowUploads", frame->omittedShadowUploads }, { "allocationFailures", frame->allocationFailures }, { "otherThreadObservations", frame->otherThreadObservations } };
	}
}
