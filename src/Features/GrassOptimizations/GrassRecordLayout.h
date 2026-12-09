#pragma once

#include <algorithm>
#include <cstdint>
#include <span>
#include <utility>
#include <vector>

namespace GrassRecordLayout
{
	using Range = std::pair<uint32_t, uint32_t>;

	/** Plan new addresses without modifying live allocations or occupied ranges. */
	inline std::vector<uint32_t> Place(std::span<const Range> freeRanges,
		std::span<const uint32_t> sizes, bool tryBestFit)
	{
		const auto plan = [&](bool bestFit) {
			std::vector<Range> gaps(freeRanges.begin(), freeRanges.end());
			std::vector<uint32_t> addresses(sizes.size(), UINT32_MAX);
			for (size_t index = 0; index < sizes.size(); ++index) {
				auto chosen = gaps.end();
				for (auto it = gaps.begin(); it != gaps.end(); ++it) {
					if (it->second < sizes[index] || !sizes[index] ||
						uint64_t(it->first) + sizes[index] > UINT32_MAX)
						continue;
					if (chosen == gaps.end() || it->second < chosen->second)
						chosen = it;
					if (!bestFit)
						break;
				}
				if (chosen == gaps.end())
					continue;
				addresses[index] = chosen->first;
				chosen->first += sizes[index];
				chosen->second -= sizes[index];
			}
			return addresses;
		};
		auto first = plan(false);
		if (tryBestFit && std::ranges::find(first, UINT32_MAX) != first.end()) {
			auto best = plan(true);
			if (std::ranges::find(best, UINT32_MAX) == best.end())
				return best;
		}
		return first;
	}
}
