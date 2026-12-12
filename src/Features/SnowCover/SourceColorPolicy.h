#pragma once

#include <array>
#include <cstddef>
#include <cstdint>

namespace SnowSourceColor
{
	inline constexpr uint32_t MaterialFlagShift = 18;
	inline constexpr uint32_t SeamFlagShift = 13;
	inline constexpr uint32_t SeamFlagMask = 3u << SeamFlagShift;
	/** Only an available legacy source may change legacy terrain interpretation. */
	template <class Path>
	bool MatchesLegacy(const Path& path, const std::array<Path, 2>& sources, uint32_t mask)
	{
		if (path.empty())
			return false;
		for (std::size_t i = 0; i < sources.size(); ++i)
			if ((mask & (1u << i)) != 0 && (mask & (4u << i)) == 0 && path == sources[i])
				return true;
		return false;
	}
}
