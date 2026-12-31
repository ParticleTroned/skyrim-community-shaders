#pragma once

#include "../FoveatedRegionPlan.h"
#include "../TextureExtent.h"

#include <array>
#include <cstdint>

namespace FoveatedExterior
{
	/** Packs disjoint exterior rectangles into one bounded compute dispatch. */
	struct Bands
	{
		std::array<std::array<std::uint32_t, 4>, 4> rectangles{};
		std::array<std::uint32_t, 4> groupEnds{};
		std::uint32_t groupsPerRow = 0;
		std::uint32_t rows = 0;

		[[nodiscard]] std::uint32_t GroupCount() const noexcept { return groupEnds.back(); }

		[[nodiscard]] static Bands Build(std::uint32_t width, std::uint32_t height,
			const FoveatedRegionPlan::Rect& hole) noexcept
		{
			Bands result{};
			if (!UpscalingTextures::ValidExtent(width, height) || !hole.IsValid() ||
				hole.maxX > width || hole.maxY > height)
				return result;

			result.rectangles = { {
				{ 0u, 0u, width, hole.minY },
				{ 0u, hole.maxY, width, height - hole.maxY },
				{ 0u, hole.minY, hole.minX, hole.Height() },
				{ hole.maxX, hole.minY, width - hole.maxX, hole.Height() },
			} };
			std::uint32_t total = 0;
			for (std::size_t band = 0; band < result.rectangles.size(); ++band) {
				const auto& rect = result.rectangles[band];
				total += ((rect[2] + 7u) / 8u) * ((rect[3] + 7u) / 8u);
				result.groupEnds[band] = total;
			}
			if (total) {
				// Use the fewest legal rows so padding stays below the row count.
				constexpr std::uint32_t maxGroupsPerAxis = 65535u;
				result.rows = (total + maxGroupsPerAxis - 1u) / maxGroupsPerAxis;
				result.groupsPerRow = (total + result.rows - 1u) / result.rows;
			}
			return result;
		}
	};
}
