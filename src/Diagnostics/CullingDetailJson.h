#pragma once

#include "CullingDetail.h"
#include <nlohmann/json.hpp>

namespace CSX::ProfilerRecording::CullingDetail
{
	inline constexpr const char* Coverage = "Main render-thread culling observations, correlated by engine frame and capture generation. Native submitted count is admission, not attempted candidates; atCapacity does not prove overflow. Readback is CPU-visible prior GPU output, and final includes temporal retention/recovery. Counts are objects, not draws or saved GPU time. Unknown/failed readbacks are null. RenderDoc result markers carry batch/index identities and full native OBBs only while profiler capture is active. Paths bypassing these hooks are not observed.";
	inline nlohmann::json ToJson(const std::shared_ptr<const Frame>& frame)
	{
		using Json = nlohmann::json;
		if (!frame)
			return { { "available", false }, { "publicationFailures", publicationFailures.load(std::memory_order_relaxed) } };
		Json batches = Json::array();
		for (std::size_t i = 0; i < frame->nativeCount; ++i) {
			const auto& batch = frame->native[i];
			const bool results = batch.valid && batch.stage != NativeStage::Submitted;
			batches.push_back({ { "stage", StageName(batch.stage) },
				{ "culler", batch.culler }, { "results", batch.results }, { "transforms", batch.transforms }, { "count", batch.count },
				{ "capacity", batch.capacity ? Json(batch.capacity) : Json(nullptr) }, { "atCapacity", batch.capacity ? Json(batch.count == batch.capacity) : Json(nullptr) },
				{ "selector", batch.selector }, { "valid", batch.valid }, { "balanced", batch.balanced }, { "uploaded", batch.uploaded },
				{ "sequence", batch.sequence ? Json(batch.sequence) : Json(nullptr) }, { "producerFrame", batch.producerKnown ? Json(batch.producerFrame) : Json(nullptr) },
				{ "hidden", results ? Json(batch.hidden) : Json(nullptr) }, { "visible", results ? Json(batch.visible) : Json(nullptr) } });
		}
		return { { "available", true }, { "frame", frame->frame }, { "generation", frame->generation }, { "coverage", Coverage },
			{ "otherThreadObservations", frame->otherThreadObservations }, { "nativeOmitted", frame->nativeOmitted }, { "native", std::move(batches) } };
	}
}
