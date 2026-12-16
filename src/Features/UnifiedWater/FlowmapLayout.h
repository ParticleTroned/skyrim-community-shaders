#pragma once

#include "CellBounds.h"
#include "Utils/StringUtils.h"
#include <charconv>
#include <cstddef>
#include <cstdint>
#include <initializer_list>
#include <optional>
#include <string_view>

namespace WaterFlowmapLayout
{
	inline constexpr std::int32_t MaxCells = 256;
	inline constexpr std::uint32_t MipCount = 6;
	inline constexpr std::uint32_t SourceMipCount = 7;
	// Includes a DX10 header and a full 64x64 mip chain at 128 bits per texel.
	inline constexpr std::size_t MaxSourceFileBytes = 148 + 2 * UnifiedWaterBounds::FlowTilePixels * UnifiedWaterBounds::FlowTilePixels * 16;

	struct Layout
	{
		std::int32_t width, height, offsetX, offsetY;
	};

	/** Accepts bounded generated atlas names, including legacy names and Windows filename casing. */
	inline std::optional<Layout> ParseFilename(std::string_view filename)
	{
		constexpr std::string_view prefix = "tamriel-flowmap.";
		constexpr std::string_view suffix = ".dds";
		if (filename.size() <= prefix.size() + suffix.size() || filename.size() > 128)
			return std::nullopt;
		const auto name = Util::ToLowerAscii(filename);
		if (!name.starts_with(prefix) || !name.ends_with(suffix))
			return std::nullopt;

		const auto* cursor = name.data() + prefix.size();
		const auto* end = name.data() + name.size() - suffix.size();
		Layout layout{};
		for (auto* field : { &layout.width, &layout.height, &layout.offsetX, &layout.offsetY }) {
			if (field != &layout.width && (cursor == end || *cursor++ != '.'))
				return std::nullopt;
			const auto [next, error] = std::from_chars(cursor, end, *field);
			if (error != std::errc{})
				return std::nullopt;
			cursor = next;
		}
		if (cursor != end) {
			if (*cursor++ != '.' || end - cursor != 16)
				return std::nullopt;
			std::uint64_t generation{};
			const auto [next, error] = std::from_chars(cursor, end, generation, 16);
			if (error != std::errc{} || next != end)
				return std::nullopt;
		}
		constexpr auto maxOffset = UnifiedWaterBounds::MaxWorldspaceCells / 2;
		if (layout.width <= 0 || layout.height <= 0 || layout.width > MaxCells || layout.height > MaxCells ||
			layout.offsetX < -maxOffset || layout.offsetX > maxOffset ||
			layout.offsetY < -maxOffset || layout.offsetY > maxOffset)
			return std::nullopt;
		return layout;
	}

	/** Texture quality can remove top mips without changing the atlas's cell coordinates. */
	inline bool MatchesTexture(std::uint32_t width, std::uint32_t height, const Layout& layout)
	{
		for (std::uint32_t mip = 0; mip < MipCount; ++mip) {
			if (width == (static_cast<std::uint32_t>(layout.width) * UnifiedWaterBounds::FlowTilePixels >> mip) &&
				height == (static_cast<std::uint32_t>(layout.height) * UnifiedWaterBounds::FlowTilePixels >> mip))
				return true;
		}
		return false;
	}
}
