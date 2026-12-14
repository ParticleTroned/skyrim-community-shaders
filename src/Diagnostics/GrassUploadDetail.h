#pragma once

#include "Diagnostics/FrameDetailBuffer.h"
#include "Utils/PassTimingCapture.h"
#include <array>
#include <chrono>
#include <type_traits>

namespace CSX::ProfilerRecording::GrassUploadDetail
{
	inline constexpr std::size_t MaximumUploads = 4, MaximumReuseExamples = 16;
	enum class Phase : std::size_t
	{
		Plan,
		Map,
		CpuCopy,
		Unmap,
		SubmitCopies,
		Commit,
		Count
	};
	inline constexpr std::array PhaseNames{ "plan", "map", "cpuCopy", "unmap", "submitCopies", "commit" };
	enum class Reuse : std::uint8_t
	{
		Exact,
		Prefix,
		Ranges,
		Unmatched
	};
	struct ReuseExample
	{
		std::uint32_t instances{}, preservedInstances{}, stride{};
		Reuse kind{};
		std::uint32_t prefixInstances{}, dirtyRanges{};
	};
	struct Upload
	{
		std::uint64_t budgetBytes{}, dirtyBytes{}, plannedCpuBytes{}, plannedSourceBufferBytes{}, stagedBytes{}, submittedBytes{};
		std::uint64_t bucketsVisited{}, dirtyBuckets{}, groupsVisited{}, plannedCopies{}, copyCommands{}, completedBuckets{};
		std::uint64_t mapAttempts{}, maps{}, discards{}, noOverwrites{};
		std::int32_t mapResult{};
		Phase interruptedPhase = Phase::Count;
		bool completed = false, pageDeferred = false;
		std::array<double, static_cast<std::size_t>(Phase::Count)> cpuMilliseconds{};
		Util::PassTimingHandle timing;
	};
	struct Frame
	{
		std::uint32_t frame{}, uploadCount{}, omittedUploads{}, reuseExampleCount{}, omittedReuseExamples{};
		std::uint64_t generation{}, otherThreadObservations{}, timingAllocationFailures{};
		std::uint64_t rebuilds{}, rebuiltBuckets{}, dirtyRebuiltBuckets{}, exactBuckets{}, prefixBuckets{}, zeroPrefixBuckets{}, unmatchedBuckets{};
		std::uint64_t rangeBuckets{}, zeroReuseBuckets{}, dirtyRanges{};
		std::uint64_t preservedInstances{}, preservedBytes{}, dirtyBytesAfterReuse{}, unmatchedBytesUpperBound{};
		std::array<Upload, MaximumUploads> uploads{};
		std::array<ReuseExample, MaximumReuseExamples> reuseExamples{};
	};
	using Buffer = FrameDetailBuffer<Frame>;
	inline void SetEnabled(bool value) noexcept { Buffer::SetEnabled(value); }
	inline bool Enabled() noexcept { return Buffer::Enabled(); }
	inline void Publish(std::uint32_t frame) noexcept { Buffer::Publish(frame); }
	inline std::shared_ptr<const Frame> Latest() noexcept { return Buffer::Latest(); }

	/** Preserved counts include all clean intervals; prefix length is recorded separately. */
	template <bool Detailed>
	class RebuildProbe
	{
		std::conditional_t<Detailed, Frame*, std::nullptr_t> observation{};

	public:
		RebuildProbe(std::uint32_t frame, std::size_t buckets) noexcept
		{
			if constexpr (Detailed) {
				observation = Buffer::Current(frame);
				if (observation) {
					++observation->rebuilds;
					observation->rebuiltBuckets += buckets;
				}
			}
		}
		void Record(Reuse kind, std::uint32_t instances, std::uint32_t preserved, std::uint32_t stride,
			std::uint32_t prefix = UINT32_MAX, std::uint32_t ranges = 0) noexcept
		{
			if constexpr (Detailed) {
				if (prefix == UINT32_MAX)
					prefix = preserved;
				if (!observation || preserved > instances || prefix > preserved)
					return;
				auto& value = *observation;
				if (kind == Reuse::Exact)
					++value.exactBuckets;
				else if (kind == Reuse::Prefix) {
					++value.prefixBuckets;
					value.zeroPrefixBuckets += preserved == 0;
				} else if (kind == Reuse::Ranges) {
					++value.rangeBuckets;
					value.zeroReuseBuckets += preserved == 0;
				} else
					++value.unmatchedBuckets;
				value.preservedInstances += preserved;
				value.dirtyRanges += ranges;
				value.preservedBytes += std::uint64_t(preserved) * stride;
				value.dirtyRebuiltBuckets += instances != preserved;
				(kind == Reuse::Unmatched ? value.unmatchedBytesUpperBound : value.dirtyBytesAfterReuse) += std::uint64_t(instances - preserved) * stride;
				if (value.reuseExampleCount < value.reuseExamples.size())
					value.reuseExamples[value.reuseExampleCount++] = { instances, preserved, stride, kind, prefix, ranges };
				else
					++value.omittedReuseExamples;
			}
		}
	};

	/** The inactive specialization has no clock, capture storage, allocations or per-copy counters. */
	template <bool Detailed>
	class UploadProbe;
	template <>
	class UploadProbe<false>
	{
	public:
		UploadProbe(std::uint32_t, std::uint32_t) noexcept {}
		Util::PassTimingHandle Timing() const noexcept { return {}; }
		void Step(Phase) noexcept {}
		void Visit() noexcept {}
		void Dirty(std::uint64_t) noexcept {}
		void Group() noexcept {}
		void Planned(std::uint32_t, bool) noexcept {}
		void Mapped(std::int32_t, bool) noexcept {}
		void Deferred() noexcept {}
		void Staged(std::uint32_t) noexcept {}
		void Submitted(std::uint32_t) noexcept {}
		void BucketCompleted() noexcept {}
		void Finish() noexcept {}
	};
	template <>
	class UploadProbe<true>
	{
		using Clock = std::chrono::steady_clock;
		Upload* observation{};
		Clock::time_point started{};
		Phase phase = Phase::Plan;
		void EndPhase() noexcept
		{
			if (observation) {
				const auto now = Clock::now();
				observation->cpuMilliseconds[static_cast<std::size_t>(phase)] += std::chrono::duration<double, std::milli>(now - started).count();
				started = now;
			}
		}

	public:
		UploadProbe(std::uint32_t frame, std::uint32_t budget) noexcept
		{
			auto* pending = Buffer::Current(frame);
			if (!pending)
				return;
			if (pending->uploadCount == pending->uploads.size()) {
				++pending->omittedUploads;
				return;
			}
			observation = &pending->uploads[pending->uploadCount++];
			observation->budgetBytes = budget;
			try {
				observation->timing = std::make_shared<Util::PassTimingCapture>();
			} catch (...) {
				++pending->timingAllocationFailures;
			}
			started = Clock::now();
		}
		~UploadProbe()
		{
			EndPhase();
			if (observation)
				observation->interruptedPhase = phase;
		}
		UploadProbe(const UploadProbe&) = delete;
		UploadProbe& operator=(const UploadProbe&) = delete;
		Util::PassTimingHandle Timing() const noexcept { return observation ? observation->timing : Util::PassTimingHandle{}; }
		void Step(Phase next) noexcept
		{
			EndPhase();
			phase = next;
		}
		void Visit() noexcept
		{
			if (observation)
				++observation->bucketsVisited;
		}
		void Dirty(std::uint64_t bytes) noexcept
		{
			if (observation) {
				++observation->dirtyBuckets;
				observation->dirtyBytes += bytes;
			}
		}
		void Group() noexcept
		{
			if (observation)
				++observation->groupsVisited;
		}
		void Planned(std::uint32_t bytes, bool cpu) noexcept
		{
			if (observation) {
				++observation->plannedCopies;
				(cpu ? observation->plannedCpuBytes : observation->plannedSourceBufferBytes) += bytes;
			}
		}
		void Mapped(std::int32_t result, bool discard) noexcept
		{
			if (observation) {
				++observation->mapAttempts;
				observation->mapResult = result;
				if (result >= 0) {
					++observation->maps;
					(discard ? observation->discards : observation->noOverwrites)++;
				}
			}
		}
		void Staged(std::uint32_t bytes) noexcept
		{
			if (observation)
				observation->stagedBytes += bytes;
		}
		void Deferred() noexcept
		{
			if (observation)
				observation->pageDeferred = true;
		}
		void Submitted(std::uint32_t bytes) noexcept
		{
			if (observation) {
				++observation->copyCommands;
				observation->submittedBytes += bytes;
			}
		}
		void BucketCompleted() noexcept
		{
			if (observation)
				++observation->completedBuckets;
		}
		void Finish() noexcept
		{
			EndPhase();
			if (observation)
				observation->completed = true;
			observation = nullptr;
		}
	};
}
