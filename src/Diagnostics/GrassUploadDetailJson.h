#pragma once

#include "Diagnostics/DetailTimingJson.h"
#include "Diagnostics/GrassUploadDetail.h"

namespace CSX::ProfilerRecording::GrassUploadDetail
{
	inline constexpr const char* Coverage = "Owner render-thread grass record uploads and batch reuse, keyed by engine frame and capture generation. Planned bytes describe copy ranges; stagedBytes counts completed CPU copies. Submitted bytes/commands are API submissions, not confirmed GPU completion. Dirty bytes cover visited prepared buckets and may omit later buckets after the byte budget is exhausted. Rebuild counts include each rebuild invocation; dirtyBytesAfterReuse describes retained allocations, not bytes uploaded that frame. Unmatched sizes are a separate native-record upper bound with unknown final stride. Preserved counts include clean intervals after changed groups; preservedPrefixInstances reports only the initial clean prefix. Dirty ranges may include nearby unchanged records to limit copy commands. CPU phases include instrumentation and driver-call wall time, not isolated GPU waiting. Upload timings reuse the existing pass and overlap its totals. Allocation/migration work occurs outside UploadRecords. Missing timings remain unavailable or pending; zero observations does not establish that GO was enabled.";
	inline nlohmann::json ToJson(const std::shared_ptr<const Frame>& frame)
	{
		using Json = nlohmann::json;
		if (!frame)
			return { { "available", false }, { "publicationFailures", Buffer::publicationFailures.load(std::memory_order_relaxed) } };
		Json uploads = Json::array(), examples = Json::array();
		for (std::size_t i = 0; i < frame->uploadCount; ++i) {
			const auto& upload = frame->uploads[i];
			Json phases = Json::object();
			for (std::size_t phase = 0; phase < PhaseNames.size(); ++phase) phases[PhaseNames[phase]] = upload.cpuMilliseconds[phase];
			auto timing = DetailTimingJson(upload.timing, frame->frame, true);
			if (!upload.timing) {
				timing["cpu"]["reason"] = "timing_allocation_failed";
				timing["gpu"]["reason"] = "timing_allocation_failed";
			}
			uploads.push_back({ { "ordinal", i }, { "completedNormally", upload.completed }, { "budgetBytes", upload.budgetBytes }, { "dirtyBytesVisited", upload.dirtyBytes },
				{ "plannedCpuBytes", upload.plannedCpuBytes }, { "plannedSourceBufferBytes", upload.plannedSourceBufferBytes },
				{ "stagedBytes", upload.stagedBytes }, { "submittedBytes", upload.submittedBytes }, { "uploadPageDeferred", upload.pageDeferred },
				{ "bucketsVisited", upload.bucketsVisited }, { "dirtyBucketsVisited", upload.dirtyBuckets }, { "groupsVisited", upload.groupsVisited },
				{ "plannedCopies", upload.plannedCopies }, { "copyCommands", upload.copyCommands }, { "completedBuckets", upload.completedBuckets },
				{ "mapAttempts", upload.mapAttempts }, { "mapResult", upload.mapAttempts ? Json(upload.mapResult) : Json(nullptr) },
				{ "maps", upload.maps }, { "discards", upload.discards }, { "noOverwrites", upload.noOverwrites }, { "cpuPhasesMs", std::move(phases) },
				{ "interruptedPhase", upload.interruptedPhase != Phase::Count ? Json(PhaseNames[static_cast<std::size_t>(upload.interruptedPhase)]) : Json(nullptr) },
				{ "timing", std::move(timing) } });
		}
		for (std::size_t i = 0; i < frame->reuseExampleCount; ++i) {
			const auto& example = frame->reuseExamples[i];
			examples.push_back({ { "kind", example.kind == Reuse::Exact ? "exact" : example.kind == Reuse::Prefix ? "prefix" :
																				example.kind == Reuse::Ranges     ? "ranges" :
																													"unmatched" },
				{ "instances", example.instances }, { "preservedInstances", example.preservedInstances },
				{ "preservedPrefixInstances", example.prefixInstances }, { "dirtyRanges", example.dirtyRanges },
				{ "strideBytes", example.kind != Reuse::Unmatched ? Json(example.stride) : Json(nullptr) },
				{ "strideUpperBoundBytes", example.stride } });
		}
		return { { "available", true }, { "frame", frame->frame }, { "generation", frame->generation }, { "coverage", Coverage },
			{ "otherThreadObservations", frame->otherThreadObservations }, { "timingAllocationFailures", frame->timingAllocationFailures },
			{ "omittedUploads", frame->omittedUploads }, { "uploads", std::move(uploads) },
			{ "rebuilds", frame->rebuilds }, { "rebuiltBuckets", frame->rebuiltBuckets }, { "dirtyRebuiltBuckets", frame->dirtyRebuiltBuckets }, { "exactBuckets", frame->exactBuckets },
			{ "prefixBuckets", frame->prefixBuckets }, { "zeroPrefixBuckets", frame->zeroPrefixBuckets }, { "unmatchedBuckets", frame->unmatchedBuckets },
			{ "rangeBuckets", frame->rangeBuckets }, { "zeroReuseBuckets", frame->zeroReuseBuckets }, { "dirtyRanges", frame->dirtyRanges },
			{ "preservedInstances", frame->preservedInstances }, { "preservedBytes", frame->preservedBytes },
			{ "dirtyBytesAfterReuse", frame->dirtyBytesAfterReuse }, { "unmatchedBytesUpperBound", frame->unmatchedBytesUpperBound },
			{ "reuseExamples", std::move(examples) }, { "omittedReuseExamples", frame->omittedReuseExamples } };
	}
}
