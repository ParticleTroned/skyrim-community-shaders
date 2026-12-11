#pragma once

#include "Utils/TexturePath.h"

#include <algorithm>
#include <string>
#include <string_view>
#include <unordered_set>

namespace TerrainVariationPolicy
{
	/** @brief Normalizes game texture names to case-insensitive, texture-relative paths. */
	inline std::string CanonicaliseTexturePath(std::string_view a_path)
	{
		std::string canonical(Util::TexturePathDetail::Relative(a_path));
		std::ranges::transform(canonical, canonical.begin(), [](unsigned char c) {
			const auto folded = Util::TexturePathDetail::Fold(c);
			return folded == '\\' ? '/' : static_cast<char>(folded);
		});
		return canonical;
	}

	/** @brief Matches loaded landscape records, using directory fallback only when records are unavailable. */
	inline bool IsLandscapeDiffusePath(const std::string& a_canonical, const std::unordered_set<std::string>& a_landscapePaths, bool a_pathsAvailable)
	{
		if (a_canonical.empty() || a_canonical.ends_with('/') || a_canonical.starts_with('/') || a_canonical.find(':') != std::string::npos ||
			a_canonical.find("//") != std::string::npos || a_canonical.starts_with("./") ||
			a_canonical.starts_with("../") || a_canonical.find("/./") != std::string::npos ||
			a_canonical.find("/../") != std::string::npos || a_canonical.ends_with("/.") || a_canonical.ends_with("/..") ||
			a_canonical.starts_with("landscape/trees/"))
			return false;
		return a_pathsAvailable ? a_landscapePaths.contains(a_canonical) : a_canonical.starts_with("landscape/");
	}
}
