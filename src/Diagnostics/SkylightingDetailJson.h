#pragma once

#include "Diagnostics/DetailTimingJson.h"
#include "Diagnostics/ShaderWorkJson.h"
#include "Diagnostics/SkylightingDetail.h"
#include "Diagnostics/SkylightingSetupDetailJson.h"
#include <algorithm>
#include <string_view>

namespace CSX::ProfilerRecording::SkylightingDetail
{
	inline nlohmann::json ToJson(const Frame& frame, uint32_t expectedFrame)
	{
		using Json = nlohmann::json;
		Json captures = Json::array();
		for (size_t i = 0; i < std::min<size_t>(frame.count, frame.captures.size()); ++i) {
			const auto& capture = frame.captures[i];
			if (!capture || capture->frame != expectedFrame)
				continue;
			const auto& s = capture->schedule;
			Json conditions = nullptr;
			if (s.conditionsAvailable)
				conditions = { { "cellMoved", s.cellMoved }, { "refreshRequested", s.refreshRequested }, { "recoveryFramesRemaining", s.recoveryFrames },
					{ "occlusionCadenceDue", s.occlusionCadenceDue }, { "probeCadenceDue", s.probeCadenceDue }, { "incrementalProbeUpdates", s.incremental },
					{ "occlusionIntervalFrames", s.occlusionInterval }, { "probeIntervalFrames", s.probeInterval } };
			Json stages = Json::object();
			for (size_t stage = 0; stage < StageCount; ++stage)
				stages[kStageNames[stage]] = DetailTimingJson(capture->timings[stage], capture->frame, capture->admitted[stage], capture->entered[stage]);
			const bool selected = std::string_view(s.decision) == "selected";
			captures.push_back({ { "engineFrame", capture->frame }, { "ordinal", capture->ordinal }, { "decision", s.decision }, { "conditions", std::move(conditions) },
				{ "captureKind", selected ? Json(s.zenith ? "zenith_roof" : "directional_sky") : Json(nullptr) },
				{ "corner", selected && !s.zenith ? Json(s.corner) : Json(nullptr) }, { "completed", capture->completed },
				{ "stages", std::move(stages) }, { "maskWork", ShaderWorkJson(*capture) }, { "setupCpu", SkylightingSetupDetail::ToJson(capture->setupCpu) } });
		}
		return { { "captures", std::move(captures) }, { "omittedCaptures", frame.omitted }, { "allocationFailures", frame.allocationFailures }, { "unfinishedCaptures", frame.unfinishedCaptures } };
	}
}
