#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <utility>

namespace CSX::ProfilerRecording
{
	using CpuClock = int64_t (*)() noexcept;
	struct CpuStageAggregate
	{
		uint64_t calls = 0, invalidIntervals = 0;
		int64_t inclusiveTicks = 0, selfTicks = 0, longestTicks = 0;
	};

	/** Accounts nested CPU wall intervals once; the caller owns admission and the clock. */
	template <class Capture>
	class CpuStageScope
	{
	public:
		CpuStageScope(Capture& capture, size_t stage) noexcept :
			start(capture.clock()), capture(capture), stage(stage), parent(std::exchange(capture.scope, this))
		{}
		~CpuStageScope() { Finish(); }
		/** Finalize before consuming the interval in a bounded longest-call collector. */
		bool Finish() noexcept
		{
			if (finished)
				return valid;
			finished = true;
			end = capture.clock();
			capture.scope = parent;
			auto& aggregate = capture.stages[stage];
			++aggregate.calls;
			if (start <= 0 || end < start || children > end - start) {
				++aggregate.invalidIntervals;
				return false;
			}
			valid = true;
			const auto elapsed = end - start;
			aggregate.inclusiveTicks += elapsed;
			aggregate.selfTicks += elapsed - children;
			aggregate.longestTicks = std::max(aggregate.longestTicks, elapsed);
			if (parent)
				parent->children += elapsed;
			else
				capture.observedTicks += elapsed;
			return true;
		}
		CpuStageScope(const CpuStageScope&) = delete;
		CpuStageScope& operator=(const CpuStageScope&) = delete;
		int64_t start = 0, end = 0;

	private:
		Capture& capture;
		size_t stage;
		CpuStageScope* parent;
		int64_t children = 0;
		bool finished = false, valid = false;
	};
}
