#pragma once

#include <algorithm>
#include <array>
#include <cstdint>
#include <span>
#include <stdexcept>

namespace GrassRecordRanges
{
	inline constexpr uint32_t kMaximumRanges = 64, kMergeGapBytes = 32 * 1024;
	struct Range
	{
		uint32_t first, end;
		uint32_t Count() const noexcept { return end - first; }
	};

	/** Bounded, ordered dirty intervals in instance units; omitted intervals contain retained records. */
	class Dirty
	{
		std::array<Range, kMaximumRanges> ranges{};
		uint32_t total = 0, count = 0;

	public:
		explicit Dirty(uint32_t instances = 0) noexcept : total(instances) {}
		static Dirty Full(uint32_t instances)
		{
			Dirty result(instances);
			result.Add(0, instances);
			return result;
		}
		bool Empty() const noexcept { return count == 0; }
		uint32_t Total() const noexcept { return total; }
		uint32_t Prefix() const noexcept { return count ? ranges[0].first : total; }
		std::span<const Range> Ranges() const noexcept { return { ranges.data(), count }; }
		uint32_t Count() const noexcept
		{
			uint32_t result = 0;
			for (const auto& range : Ranges()) result += range.Count();
			return result;
		}
		/** Append in order, coalescing inexpensive gaps; excess fragmentation becomes one dirty suffix. */
		void Add(uint32_t first, uint32_t end, uint32_t mergeGap = 0)
		{
			if (first > end || end > total || (count && first < ranges[count - 1].first))
				throw std::length_error("Invalid grass record interval");
			if (first == end)
				return;
			if (count && (first <= ranges[count - 1].end || first - ranges[count - 1].end <= mergeGap)) {
				ranges[count - 1].end = std::max(end, ranges[count - 1].end);
				return;
			}
			if (count == ranges.size()) {
				ranges[0].end = total;
				count = 1;
				return;
			}
			ranges[count++] = { first, end };
		}
		/** Commit successfully submitted instances from the front of the dirty work list. */
		void Consume(uint32_t instances)
		{
			if (instances > Count())
				throw std::length_error("Grass upload progress exceeds dirty records");
			uint32_t completed = 0;
			while (completed < count && instances >= ranges[completed].Count()) {
				instances -= ranges[completed].Count();
				++completed;
			}
			if (completed < count)
				ranges[completed].first += instances;
			if (completed)
				std::move(ranges.begin() + completed, ranges.begin() + count, ranges.begin());
			count -= completed;
		}
		/** Enumerate the count + 1 clean intervals, including empty boundary intervals. */
		Range CleanRange(uint32_t index) const
		{
			if (index > count)
				throw std::out_of_range("Invalid grass clean interval");
			return { index ? ranges[index - 1].end : 0, index < count ? ranges[index].first : total };
		}
	};
}
