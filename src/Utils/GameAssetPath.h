#pragma once

#include "StringUtils.h"
#include "TexturePath.h"

namespace Util
{
	/** Detects reserved Windows device stems without changing non-ASCII path bytes. */
	inline bool IsWindowsDeviceName(std::string_view segment) noexcept
	{
		const auto stem = segment.substr(0, segment.find('.'));
		const ResourcePathEqual equal;
		if (equal(stem, "con") || equal(stem, "prn") || equal(stem, "aux") || equal(stem, "nul"))
			return true;
		if (stem.size() < 4 || !(equal(stem.substr(0, 3), "com") || equal(stem.substr(0, 3), "lpt")))
			return false;
		const auto number = stem.substr(3);
		// Windows also reserves superscript 1, 2 and 3; paths may contain UTF-8 or legacy bytes.
		return (number.size() == 1 && number[0] >= '1' && number[0] <= '9') ||
		       number == "\xC2\xB9" || number == "\xC2\xB2" || number == "\xC2\xB3" ||
		       number == "\xB9" || number == "\xB2" || number == "\xB3";
	}

	/** Validates a rooted backslash texture key without resolving or removing any input segments. */
	inline bool IsValidTexturePath(std::string_view path) noexcept
	{
		// BSResource prepares resource names in a MAX_PATH-sized byte buffer, including its terminator.
		constexpr size_t ResourcePathCapacity = 260;
		constexpr std::string_view extension = ".dds";
		if (path.size() >= ResourcePathCapacity || !TexturePathDetail::StartsWith(path, TexturePathDetail::TexturesPrefix) ||
			!ResourcePathEqual{}(path.substr(path.size() - extension.size()), extension))
			return false;
		for (const unsigned char c : path)
			if (c < ' ' || c == '/')
				return false;
		auto relative = path.substr(TexturePathDetail::TexturesPrefix.size());
		for (;;) {
			const auto separator = relative.find('\\');
			const auto segment = relative.substr(0, separator);
			if (!IsSinglePathComponent(segment) || IsWindowsDeviceName(segment))
				return false;
			if (separator == std::string_view::npos)
				return !ResourcePathEqual{}(segment, extension);
			relative.remove_prefix(separator + 1);
		}
	}
}
