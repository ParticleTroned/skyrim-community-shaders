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
}
