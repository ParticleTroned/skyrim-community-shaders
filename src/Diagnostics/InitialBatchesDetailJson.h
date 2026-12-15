#pragma once

#include "Diagnostics/EngineCpuAccountingJson.h"
#include "Diagnostics/InitialBatchesDetail.h"

namespace CSX::ProfilerRecording::InitialBatchesDetail
{
	/** Serialize only matching frames; unavailable timing is never reported as zero. */
	inline nlohmann::json ToJson(const Frame& frame, uint32_t expectedFrame)
	{
		using Json = nlohmann::json;
		Json captures = Json::array();
		auto unfinished = frame.unfinishedCaptures;
		for (uint32_t captureIndex = 0; captureIndex < std::min<size_t>(frame.count, frame.captures.size()); ++captureIndex) {
			const auto& capture = frame.captures[captureIndex];
			if (!capture || capture->frame != expectedFrame)
				continue;
			if (!capture->finished) {
				++unfinished;
				continue;
			}
			const auto& c = *capture;
			const auto ms = [&](int64_t ticks) -> Json { return c.frequency > 0 && ticks >= 0 ? Json(static_cast<double>(ticks) * 1000.0 / static_cast<double>(c.frequency)) : Json(nullptr); };
			const bool rootValid = c.completed && c.start > 0 && c.end >= c.start;
			const bool stagesValid = rootValid && c.collectionComplete && std::none_of(c.stages.begin(), c.stages.end(), [](const auto& stage) { return stage.invalidIntervals != 0; });
			const auto shaderAvailable = [&](size_t slot) {
				if (!c.shaderObserversRequested || !stagesValid || c.omittedShaderScopes)
					return false;
				for (size_t shader = 0; shader < kShaderTypes; ++shader) {
					const auto& hook = c.shaderHooks[shader * kShaderStages + slot];
					if (!hook.installed || hook.installError || hook.restoreError || hook.protectionError)
						return false;
				}
				return true;
			};
			Json stages = Json::array(), longest = Json::array();
			for (size_t stage = 0; stage < c.stages.size(); ++stage) {
				const auto& data = c.stages[stage];
				const bool shaderStage = stage >= static_cast<size_t>(Stage::SetupTechnique);
				const bool available = shaderStage ? shaderAvailable(stage - static_cast<size_t>(Stage::SetupTechnique)) : c.batchHookAvailable && stagesValid;
				const bool observed = shaderStage ? c.shaderObserversRequested : c.batchHookAvailable;
				stages.push_back({ { "name", kStageNames[stage] }, { "calls", observed ? Json(data.calls) : Json(nullptr) }, { "invalidIntervals", observed ? Json(data.invalidIntervals) : Json(nullptr) },
					{ "inclusiveMs", available ? ms(data.inclusiveTicks) : Json(nullptr) }, { "selfMs", available ? ms(data.selfTicks) : Json(nullptr) }, { "longestMs", available ? ms(data.longestTicks) : Json(nullptr) } });
			}
			for (size_t j = 0; j < std::min<size_t>(c.longestCount, c.longest.size()); ++j) {
				const auto& batch = c.longest[j];
				Json shaderStages = Json::array();
				for (size_t slot = 0; slot < kShaderStages; ++slot) {
					const auto& data = batch.shaderStages[slot];
					const bool available = shaderAvailable(slot) && !data.invalidIntervals;
					shaderStages.push_back({ { "name", kStageNames[static_cast<size_t>(Stage::SetupTechnique) + slot] }, { "calls", data.calls },
						{ "inclusiveMs", available ? ms(data.inclusiveTicks) : Json(nullptr) }, { "selfMs", available ? ms(data.selfTicks) : Json(nullptr) } });
				}
				longest.push_back({ { "startQpc", batch.start }, { "endQpc", batch.end }, { "elapsedMs", ms(batch.end - batch.start) }, { "inputTechnique", batch.technique }, { "inputBucket", batch.bucket }, { "shaderStages", std::move(shaderStages) } });
			}
			Json shaderCalls = Json::array(), unavailableHooks = Json::array();
			for (size_t i = 0; i < std::min<size_t>(c.longestShaderCount, c.longestShaders.size()); ++i) {
				const auto& call = c.longestShaders[i];
				const auto stage = static_cast<size_t>(call.stage);
				if (call.shader >= kShaderTypes || stage >= kStageNames.size())
					continue;
				shaderCalls.push_back({ { "shader", kShaderNames[call.shader] }, { "stage", kStageNames[stage] },
					{ "startQpc", call.start }, { "endQpc", call.end }, { "elapsedMs", ms(call.end - call.start) },
					{ "techniqueArgument", call.stage == Stage::SetupMaterial || call.stage == Stage::RestoreMaterial ? Json(nullptr) : Json(call.technique) },
					{ "geometryAddress", call.geometry ? Json(call.geometry) : Json(nullptr) }, { "materialAddress", call.material ? Json(call.material) : Json(nullptr) } });
			}
			for (size_t i = 0; i < c.shaderHooks.size(); ++i) {
				const auto& hook = c.shaderHooks[i];
				if (c.shaderObserversRequested && (!hook.installed || hook.installError || hook.restoreError || hook.protectionError))
					unavailableHooks.push_back({ { "shader", kShaderNames[i / kShaderStages] }, { "stage", kStageNames[static_cast<size_t>(Stage::SetupTechnique) + i % kShaderStages] },
						{ "installed", hook.installed }, { "installError", hook.installError }, { "restoreError", hook.restoreError }, { "protectionError", hook.protectionError } });
			}
			captures.push_back({ { "engineFrame", c.frame }, { "ordinal", c.ordinal }, { "completed", c.completed }, { "collectionComplete", c.collectionComplete },
				{ "processId", c.process }, { "threadId", c.thread }, { "qpcFrequency", c.frequency }, { "startQpc", c.start }, { "endQpc", c.end },
				{ "elapsedMs", rootValid ? ms(c.end - c.start) : Json(nullptr) }, { "batchHookAvailable", c.batchHookAvailable },
				{ "unattributedMs", stagesValid && c.observedTicks <= c.end - c.start ? ms(c.end - c.start - c.observedTicks) : Json(nullptr) },
				{ "firstTechnique", c.firstTechnique }, { "lastTechnique", c.lastTechnique }, { "renderFlags", c.renderFlags }, { "geometryGroup", c.geometryGroup },
				{ "cpuAccounting", ThreadCpuAccountingJson(c.cpuStart, c.cpuEnd, c.start, c.end, c.frequency) },
				{ "shaderObservers", { { "requested", c.shaderObserversRequested }, { "complete", c.shaderObserversRequested && stagesValid && !c.omittedShaderScopes && unavailableHooks.empty() },
										 { "scopes", c.shaderScopes }, { "omittedScopes", c.omittedShaderScopes }, { "hookInstallMs", ms(c.shaderInstallTicks) }, { "hookRestoreMs", ms(c.shaderRestoreTicks) }, { "unavailableHooks", std::move(unavailableHooks) } } },
				{ "longestShaderCalls", std::move(shaderCalls) },
				{ "stages", std::move(stages) }, { "longestBatches", std::move(longest) }, { "sampledStacks", "external_trace_required" } });
		}
		return { { "captures", std::move(captures) }, { "omittedCaptures", frame.omitted }, { "allocationFailures", frame.allocationFailures }, { "unfinishedCaptures", unfinished } };
	}
}
