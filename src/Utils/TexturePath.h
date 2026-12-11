#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace Util
{
	namespace TexturePathDetail
	{
		inline constexpr std::string_view DataPrefix = "data\\";
		inline constexpr std::string_view TexturesPrefix = "textures\\";

		constexpr unsigned char Fold(unsigned char c) noexcept
		{
			if (c == '/')
				return '\\';
			return static_cast<unsigned char>(c >= 'A' && c <= 'Z' ? c + ('a' - 'A') : c);
		}

		constexpr bool StartsWith(std::string_view path, std::string_view prefix) noexcept
		{
			if (path.size() < prefix.size())
				return false;
			for (size_t i = 0; i < prefix.size(); ++i)
				if (Fold(static_cast<unsigned char>(path[i])) != static_cast<unsigned char>(prefix[i]))
					return false;
			return true;
		}

		constexpr std::string_view Relative(std::string_view path) noexcept
		{
			if (StartsWith(path, DataPrefix))
				path.remove_prefix(DataPrefix.size());
			if (StartsWith(path, TexturesPrefix))
				path.remove_prefix(TexturesPrefix.size());
			return path;
		}
	}

	/** Allocation-free identity for texture paths with optional Data/textures prefixes. */
	struct TexturePathHash
	{
		using is_transparent = void;
		size_t operator()(std::string_view path) const noexcept
		{
			uint64_t hash = 14695981039346656037ull;
			for (unsigned char c : TexturePathDetail::Relative(path)) {
				hash ^= TexturePathDetail::Fold(c);
				hash *= 1099511628211ull;
			}
			return static_cast<size_t>(hash);
		}
	};

	/** Compares ASCII case and separators without allocating or changing non-ASCII bytes. */
	struct ResourcePathEqual
	{
		using is_transparent = void;
		bool operator()(std::string_view left, std::string_view right) const noexcept
		{
			if (left.size() != right.size())
				return false;
			if (left == right)
				return true;
			for (size_t i = 0; i < left.size(); ++i)
				if (TexturePathDetail::Fold(static_cast<unsigned char>(left[i])) != TexturePathDetail::Fold(static_cast<unsigned char>(right[i])))
					return false;
			return true;
		}
	};

	/** Compares texture aliases, including optional Data/textures prefixes. */
	struct TexturePathEqual
	{
		using is_transparent = void;
		bool operator()(std::string_view left, std::string_view right) const noexcept
		{
			return ResourcePathEqual{}(TexturePathDetail::Relative(left), TexturePathDetail::Relative(right));
		}
	};

	/** Normalizes ASCII case and separators below textures, preserving non-ASCII path bytes. */
	inline std::string NormalizeTexturePath(std::string path)
	{
		std::ranges::transform(path, path.begin(), [](unsigned char c) { return static_cast<char>(TexturePathDetail::Fold(c)); });
		if (path.starts_with(TexturePathDetail::DataPrefix))
			path.erase(0, TexturePathDetail::DataPrefix.size());
		if (!path.starts_with(TexturePathDetail::TexturesPrefix))
			path.insert(0, TexturePathDetail::TexturesPrefix);
		return path;
	}
}
