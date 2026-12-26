#pragma once

#include <cstdint>

namespace UpscalingTextures
{
	/// Require a nonempty D3D11 texture before computing dispatch bounds.
	[[nodiscard]] constexpr bool ValidExtent(std::uint32_t width, std::uint32_t height) noexcept
	{
		constexpr std::uint32_t maxTextureDimension = 16384;
		return width && height && width <= maxTextureDimension && height <= maxTextureDimension;
	}
}
