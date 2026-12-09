#pragma once

#include "Utils/TexturePath.h"
#include <algorithm>
#include <cstddef>
#include <memory>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace StreamingTextures
{
	/** Immutable normalized fragments make settings snapshots cheap on the DDS loading path. */
	class PathExclusions
	{
	public:
		static constexpr std::size_t MaximumPatterns = 64, MaximumPatternLength = 260, MaximumTextLength = 8192;

		PathExclusions() = default;
		explicit PathExclusions(std::vector<std::string> paths)
		{
			if (paths.size() > MaximumPatterns)
				throw std::invalid_argument("Texture exclusions allow at most 64 path fragments");
			std::size_t bytes = 0;
			for (auto& path : paths) {
				if (path.size() > MaximumPatternLength)
					throw std::invalid_argument("Texture exclusion fragments must not exceed 260 characters");
				bytes += path.size() + 1;
				if (bytes > MaximumTextLength)
					throw std::invalid_argument("Texture exclusions allow 260 characters per fragment and 8192 characters total");
				const auto first = path.find_first_not_of(" \t\r\n");
				if (first == std::string::npos)
					throw std::invalid_argument("Texture exclusion fragments must not be empty");
				path = path.substr(first, path.find_last_not_of(" \t\r\n") - first + 1);
				if (path.find("..") != std::string::npos || path.find_first_of(":*?\"<>|") != std::string::npos ||
					std::ranges::any_of(path, [](unsigned char c) { return c < 32 || c == 127; }))
					throw std::invalid_argument("Texture exclusions require plain relative path fragments without wildcards or control characters");
				path = Util::NormalizeTexturePath(std::move(path));
				path.erase(0, std::string_view("textures\\").size());
				if (path.empty() || path.front() == '\\')
					throw std::invalid_argument("Texture exclusions require a path below textures or a nonempty fragment");
			}
			std::ranges::sort(paths);
			paths.erase(std::unique(paths.begin(), paths.end()), paths.end());
			if (!paths.empty())
				patterns = std::make_shared<const std::vector<std::string>>(std::move(paths));
		}

		/** Match an already-normalized texture path without allocating or touching the filesystem. */
		[[nodiscard]] bool Matches(std::string_view path) const noexcept
		{
			return patterns && std::ranges::any_of(*patterns, [&](const auto& fragment) { return path.find(fragment) != std::string_view::npos; });
		}
		[[nodiscard]] const std::vector<std::string>& Paths() const noexcept
		{
			static const std::vector<std::string> empty;
			return patterns ? *patterns : empty;
		}
		bool operator==(const PathExclusions& other) const { return patterns == other.patterns || Paths() == other.Paths(); }

		/** The editor accepts one fragment per line; blank lines do not create catch-all exclusions. */
		static PathExclusions FromText(std::string_view text)
		{
			if (text.size() > MaximumTextLength)
				throw std::invalid_argument("Texture exclusion text exceeds 8192 characters");
			std::vector<std::string> paths;
			while (!text.empty()) {
				const auto end = text.find('\n');
				const auto line = text.substr(0, end);
				if (line.find_first_not_of(" \t\r") != std::string_view::npos) {
					if (paths.size() == MaximumPatterns || line.size() > MaximumPatternLength)
						throw std::invalid_argument("Texture exclusions allow 64 fragments of up to 260 characters");
					paths.emplace_back(line);
				}
				if (end == std::string_view::npos)
					break;
				text.remove_prefix(end + 1);
			}
			return PathExclusions(std::move(paths));
		}

	private:
		std::shared_ptr<const std::vector<std::string>> patterns;
	};
}
