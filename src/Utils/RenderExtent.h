#pragma once

#include <algorithm>
#include <bit>
#include <cstdint>

namespace Util
{
	/** @brief Reject tiny render extents, including the engine's minimized 8x8 target. */
	[[nodiscard]] constexpr bool IsMinimizedExtent(std::uint32_t width, std::uint32_t height) noexcept
	{
		constexpr std::uint32_t minimumExtent = 16;
		return width < minimumExtent || height < minimumExtent;
	}

	/** @brief Bound a D3D mip chain to the largest axis and cap; never request an implicit full chain.
	 *  Texture dimensions must still be positive before allocation. */
	[[nodiscard]] constexpr std::uint32_t MipChainLength(std::uint32_t width, std::uint32_t height, std::uint32_t maximumMips) noexcept
	{
		return std::max(1u, std::min(maximumMips, static_cast<std::uint32_t>(std::bit_width(std::max(width, height)))));
	}
}
