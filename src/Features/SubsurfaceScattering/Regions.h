#pragma once

#include <algorithm>
#include <array>
#include <cstdint>

namespace SSS
{
	/** Inclusive origin and exclusive end in the packed scene pixel domain. */
	struct Rect
	{
		std::uint32_t left = 0, top = 0, right = 0, bottom = 0;
		bool Empty() const { return left >= right || top >= bottom; }
		std::uint32_t Width() const { return Empty() ? 0 : right - left; }
		std::uint32_t Height() const { return Empty() ? 0 : bottom - top; }
		bool operator==(const Rect&) const = default;
	};
	using Regions = std::array<Rect, 2>;
	static_assert(sizeof(Regions) == 32);

	/** Pack disjoint eye rectangles on group boundaries in one dispatch. */
	struct Dispatch
	{
		std::uint32_t x, y, split;
		explicit Dispatch(const Regions& a_regions) :
			x((a_regions[0].Width() + 7) / 8 + (a_regions[1].Width() + 7) / 8),
			y((std::max(a_regions[0].Height(), a_regions[1].Height()) + 7) / 8),
			split((a_regions[0].Width() + 7) / 8 * 8)
		{}
	};

	/** Horizontal producers retain kernel support; vertical receivers retain every skin pixel. */
	struct DispatchPlan
	{
		Regions producers;
		Regions receivers;
	};

	/** Keep producer columns and split; reduce rows only when a dispatch group is saved. */
	inline Regions SelectReceiverRows(const Regions& a_producers, const Regions& a_receivers)
	{
		Regions result = a_producers;
		for (auto& output : result) {
			const auto producer = output;
			output.top = output.bottom = 0;
			bool found = false;
			for (const auto& receiver : a_receivers) {
				const auto top = std::max(producer.top, receiver.top);
				const auto bottom = std::min(producer.bottom, receiver.bottom);
				if (producer.Empty() || receiver.Empty() || top >= bottom ||
					producer.left >= receiver.right || producer.right <= receiver.left)
					continue;
				output.top = found ? std::min(output.top, top) : top;
				output.bottom = std::max(output.bottom, bottom);
				found = true;
			}
		}
		return Dispatch(result).y < Dispatch(a_producers).y ? result : a_producers;
	}
}
