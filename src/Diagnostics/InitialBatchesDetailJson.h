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
		for (uint32_t i = 0; i < std::min<size_t>(frame.count, frame.captures.size()); ++i) {
			const auto& capture = frame.captures[i];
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
			Json stages = Json::array(), longest = Json::array();
			for (size_t stage = 0; stage < c.stages.size(); ++stage) {
				const auto& data = c.stages[stage];
				const bool available = c.batchHookAvailable && stagesValid;
				stages.push_back({ { "name", kStageNames[stage] }, { "calls", c.batchHookAvailable ? Json(data.calls) : Json(nullptr) }, { "invalidIntervals", c.batchHookAvailable ? Json(data.invalidIntervals) : Json(nullptr) },
					{ "inclusiveMs", available ? ms(data.inclusiveTicks) : Json(nullptr) }, { "selfMs", available ? ms(data.selfTicks) : Json(nullptr) }, { "longestMs", available ? ms(data.longestTicks) : Json(nullptr) } });
			}
			for (size_t j = 0; j < std::min<size_t>(c.longestCount, c.longest.size()); ++j) {
				const auto& batch = c.longest[j];
				longest.push_back({ { "startQpc", batch.start }, { "endQpc", batch.end }, { "elapsedMs", ms(batch.end - batch.start) }, { "inputTechnique", batch.technique }, { "inputBucket", batch.bucket } });
			}
			captures.push_back({ { "engineFrame", c.frame }, { "ordinal", c.ordinal }, { "completed", c.completed }, { "collectionComplete", c.collectionComplete },
				{ "processId", c.process }, { "threadId", c.thread }, { "qpcFrequency", c.frequency }, { "startQpc", c.start }, { "endQpc", c.end },
				{ "elapsedMs", rootValid ? ms(c.end - c.start) : Json(nullptr) }, { "batchHookAvailable", c.batchHookAvailable },
				{ "unattributedMs", stagesValid && c.observedTicks <= c.end - c.start ? ms(c.end - c.start - c.observedTicks) : Json(nullptr) },
				{ "firstTechnique", c.firstTechnique }, { "lastTechnique", c.lastTechnique }, { "renderFlags", c.renderFlags }, { "geometryGroup", c.geometryGroup },
				{ "cpuAccounting", ThreadCpuAccountingJson(c.cpuStart, c.cpuEnd, c.start, c.end, c.frequency) },
				{ "stages", std::move(stages) }, { "longestBatches", std::move(longest) }, { "sampledStacks", "external_trace_required" } });
		}
		return { { "captures", std::move(captures) }, { "omittedCaptures", frame.omitted }, { "allocationFailures", frame.allocationFailures }, { "unfinishedCaptures", unfinished } };
	}
}
