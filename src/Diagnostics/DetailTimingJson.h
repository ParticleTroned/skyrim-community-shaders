#pragma once

#include "Utils/PassTimingCapture.h"
#include <cmath>
#include <nlohmann/json.hpp>

namespace CSX::ProfilerRecording
{
	/** Serialize retained invocation timing only for its exact engine frame; never wait for the GPU. */
	inline nlohmann::json DetailTimingJson(const Util::PassTimingHandle& handle, uint32_t frame, bool admitted, bool entered = true)
	{
		using Json = nlohmann::json;
		const auto timing = Util::ReadPassTiming(handle);
		const auto sample = [&](Util::PassTimingState state, const char* reason, float inclusive, float self,
								const char* inclusiveKey = "inclusiveMs", const char* selfKey = "selfMs") {
			const bool frameMatches = timing.capturedFrame == frame;
			const bool ready = entered && admitted && state == Util::PassTimingState::Ready && frameMatches &&
			                   std::isfinite(inclusive) && std::isfinite(self) && inclusive >= 0 && self >= 0 && self <= inclusive;
			if (state == Util::PassTimingState::Ready && !ready) {
				state = Util::PassTimingState::Failed;
				reason = frameMatches ? "invalid_timing" : "frame_mismatch";
			}
			return Json{ { "state", Util::PassTimingStateName(state) }, { "reason", !entered ? "not_entered" : (admitted ? reason : "scope_budget_exhausted") },
				{ inclusiveKey, ready ? Json(inclusive) : Json(nullptr) }, { selfKey, ready ? Json(self) : Json(nullptr) } };
		};
		Json result{ { "captureId", timing.captureId },
			{ "capturedEngineFrame", timing.capturedFrame != std::numeric_limits<uint32_t>::max() ? Json(timing.capturedFrame) : Json(nullptr) },
			{ "cpu", sample(timing.cpuState, timing.cpuReason, timing.cpuInclusiveMs, timing.cpuSelfMs) },
			{ "gpu", sample(timing.gpuState, timing.gpuReason, timing.gpuInclusiveMs, timing.gpuSelfMs) } };
		if (timing.timestampIssueRequested) {
			const float total = timing.timestampBeginCpuMs + timing.timestampEndCpuMs;
			auto issue = sample(timing.timestampIssueState, timing.timestampIssueReason, total, timing.timestampBeginCpuMs, "totalMs", "beginMs");
			const bool ready = issue["totalMs"].is_number();
			issue["endMs"] = ready ? Json(timing.timestampEndCpuMs) : Json(nullptr);
			result["timestampIssueCpu"] = std::move(issue);
		}
		return result;
	}

}
