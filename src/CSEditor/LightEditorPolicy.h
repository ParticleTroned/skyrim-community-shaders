#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <limits>

namespace CSXLightEditorPolicy
{
	/** Accept only coordinates that remain safe for integer serialization after float narrowing. */
	inline bool TryPosition(double value, float& output)
	{
		constexpr double minimum = std::numeric_limits<int>::lowest();
		constexpr double maximum = std::numeric_limits<int>::max();
		if (!std::isfinite(value) || value < minimum || value > maximum)
			return false;
		const float narrowed = static_cast<float>(value);
		if (static_cast<double>(narrowed) < minimum || static_cast<double>(narrowed) > maximum)
			return false;
		output = narrowed;
		return true;
	}

	/** Keep both panes usable after shrinking a window or changing the UI scale. */
	inline float SplitExtent(float total, float ratio, float minimum)
	{
		if (!std::isfinite(total) || total <= 0.0f)
			return 0.0f;
		if (!std::isfinite(ratio))
			ratio = 0.5f;
		minimum = std::clamp(std::isfinite(minimum) ? minimum : 0.0f, 0.0f, total * 0.45f);
		return std::clamp(total * ratio, minimum, total - minimum);
	}

	/** Map a clipped row to the stable list without copying or rotating its entries. */
	inline size_t PinnedIndex(size_t row, size_t pinned, size_t count)
	{
		if (pinned >= count)
			return row;
		if (row == 0)
			return pinned;
		return row <= pinned ? row - 1 : row;
	}
}
