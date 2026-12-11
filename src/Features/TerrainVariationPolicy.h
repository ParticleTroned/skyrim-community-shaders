#pragma once

#include "Utils/TexturePath.h"

#include <algorithm>
#include <functional>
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

	struct TexturePathHash
	{
		using is_transparent = void;
		size_t operator()(std::string_view a_path) const noexcept { return std::hash<std::string_view>{}(a_path); }
	};
	using TexturePathSet = std::unordered_set<std::string, TexturePathHash, std::equal_to<>>;

	/** @brief Rejects ambiguous paths and tree textures before indexing or matching them. */
	inline bool IsMeshDiffusePathAllowed(std::string_view a_canonical)
	{
		return !a_canonical.empty() && !a_canonical.ends_with('/') && !a_canonical.starts_with('/') &&
		       a_canonical.find(':') == std::string_view::npos && a_canonical.find("//") == std::string_view::npos &&
		       !a_canonical.starts_with("./") && !a_canonical.starts_with("../") &&
		       a_canonical.find("/./") == std::string_view::npos && a_canonical.find("/../") == std::string_view::npos &&
		       !a_canonical.ends_with("/.") && !a_canonical.ends_with("/..") && a_canonical != "." && a_canonical != ".." &&
		       !a_canonical.starts_with("landscape/trees/") && a_canonical.find("/landscape/trees/") == std::string_view::npos;
	}

	/** @brief Returns a view into a canonical texture path without copying its filename. */
	inline std::string_view GetTextureFileName(std::string_view a_canonical)
	{
		const auto separator = a_canonical.rfind('/');
		return separator == std::string_view::npos ? a_canonical : a_canonical.substr(separator + 1);
	}

	/** @brief Matches recorded diffuse paths or same-filename copies in landscape directories. */
	inline bool IsLandscapeDiffusePath(std::string_view a_canonical, const TexturePathSet& a_landscapePaths, const TexturePathSet& a_landscapeFileNames)
	{
		if (!IsMeshDiffusePathAllowed(a_canonical))
			return false;
		return a_landscapePaths.contains(a_canonical) ||
		       ((a_canonical.starts_with("landscape/") || a_canonical.find("/landscape/") != std::string_view::npos) &&
				   a_landscapeFileNames.contains(GetTextureFileName(a_canonical)));
	}
}
