#pragma once

#include "Diagnostics/SkylightingSetupDetail.h"
#include <nlohmann/json.hpp>

namespace CSX::ProfilerRecording::SkylightingSetupDetail
{
	/** Missing, interrupted or saturated measurements remain explicit in the journal. */
	inline nlohmann::json ToJson(const Capture& c)
	{
		using Json = nlohmann::json;
		if (!c.requested)
			return nullptr;
		const auto ms = [&](int64_t ticks) -> Json { return ticks >= 0 && c.frequency > 0 ? Json(static_cast<double>(ticks) * 1000.0 / static_cast<double>(c.frequency)) : Json(nullptr); };
		const bool rootValid = c.finished && c.completed && c.start > 0 && c.end >= c.start;
		const bool valid = rootValid && c.collectionComplete && !c.omittedScopes &&
		                   std::none_of(c.stages.begin(), c.stages.end(), [](const auto& stage) { return stage.invalidIntervals != 0; });
		const bool sampled = c.untimedCalls[kPropertyHook] != 0;
		Json stages = Json::array(), hooks = Json::array(), outcomes = Json::object();
		for (size_t index = 0; index < c.stages.size(); ++index) {
			const auto& s = c.stages[index];
			const bool available = c.hooks[std::min(index, kPropertyHook)].installed;
			const bool partial = c.untimedCalls[index] != 0;
			const bool timed = available && valid && (!partial || s.calls != 0);
			const char* coverage = !available || !valid ? "unavailable" : partial ? "sampled" :
			                                                                        "complete";
			stages.push_back({ { "name", kStageNames[index] }, { "available", available }, { "calls", available ? Json(s.calls + c.untimedCalls[index]) : Json(nullptr) },
				{ "timedCalls", available ? Json(s.calls) : Json(nullptr) }, { "timingCoverage", coverage },
				{ "inclusiveMs", timed && !partial ? ms(s.inclusiveTicks) : Json(nullptr) }, { "selfMs", timed && !partial ? ms(s.selfTicks) : Json(nullptr) },
				{ "longestMs", timed && !partial ? ms(s.longestTicks) : Json(nullptr) }, { "invalidIntervals", s.invalidIntervals },
				{ "sampledInclusiveMs", timed && partial ? ms(s.inclusiveTicks) : Json(nullptr) }, { "sampledSelfMs", timed && partial ? ms(s.selfTicks) : Json(nullptr) },
				{ "sampledLongestMs", timed && partial ? ms(s.longestTicks) : Json(nullptr) } });
		}
		for (size_t index = 0; index < c.hooks.size(); ++index) {
			const auto& h = c.hooks[index];
			hooks.push_back({ { "name", kStageNames[index] }, { "installed", h.installed }, { "installError", h.installError }, { "restoreError", h.restoreError }, { "protectionError", h.protectionError } });
		}
		for (size_t index = 0; index < c.outcomes.size(); ++index)
			outcomes[kOutcomeNames[index]] = c.hooks[kPropertyHook].installed ? Json(c.outcomes[index]) : Json(nullptr);
		return { { "completed", c.completed }, { "collectionComplete", c.collectionComplete }, { "processId", c.process }, { "threadId", c.thread },
			{ "startQpc", c.start }, { "endQpc", c.end }, { "qpcFrequency", c.frequency }, { "elapsedMs", rootValid ? ms(c.end - c.start) : Json(nullptr) },
			{ "unattributedMs", valid && !sampled && c.observedTicks <= c.end - c.start ? ms(c.end - c.start - c.observedTicks) : Json(nullptr) },
			{ "propertyTimingStride", kPropertyTimingStride },
			{ "hookInstallMs", ms(c.hookInstallTicks) }, { "hookRestoreMs", ms(c.hookRestoreTicks) }, { "omittedScopes", c.omittedScopes },
			{ "hooks", std::move(hooks) }, { "stages", std::move(stages) }, { "geometryOutcomes", std::move(outcomes) } };
	}
}
