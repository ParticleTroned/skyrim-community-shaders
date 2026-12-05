#pragma once

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <optional>

namespace GrassSpatial
{
	inline constexpr double kCellSize = 4096.0;
	inline constexpr uint32_t kMinimumRunInstances = 64;

	/** @brief Classify finite bounds without overflowing a midpoint or narrowing an invalid coordinate. */
	inline std::optional<std::array<int32_t, 2>> Cell(const std::array<float, 3>& lo, const std::array<float, 3>& hi)
	{
		std::array<int32_t, 2> result;
		for (size_t axis = 0; axis < result.size(); ++axis) {
			if (!std::isfinite(lo[axis]) || !std::isfinite(hi[axis]) || lo[axis] > hi[axis])
				return std::nullopt;
			const double cell = std::floor((double(lo[axis]) + double(hi[axis])) * .5 / kCellSize);
			if (cell < std::numeric_limits<int32_t>::min() || cell > std::numeric_limits<int32_t>::max())
				return std::nullopt;
			result[axis] = static_cast<int32_t>(cell);
		}
		return result;
	}

	/** @brief Interleave two normalized 16-bit coordinates for a bounded spatial ordering key. */
	inline uint32_t Morton(uint32_t x, uint32_t y)
	{
		const auto spread = [](uint32_t value) {
			value &= 0xffffu;
			value = (value | (value << 8)) & 0x00ff00ffu;
			value = (value | (value << 4)) & 0x0f0f0f0fu;
			value = (value | (value << 2)) & 0x33333333u;
			return (value | (value << 1)) & 0x55555555u;
		};
		return spread(x) | (spread(y) << 1);
	}
}
