#pragma once

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <optional>

namespace Util::ShaderDebugInfo
{
	/** Inspect bounded DXBC chunk headers without allocating or copying their payloads. */
	inline std::optional<bool> Inspect(const void* a_data, size_t a_size)
	{
		constexpr size_t headerSize = 32;
		constexpr size_t partHeaderSize = 8;
		if (!a_data || a_size < headerSize || std::memcmp(a_data, "DXBC", 4) != 0)
			return std::nullopt;
		const auto* bytes = static_cast<const uint8_t*>(a_data);
		const auto read = [bytes](size_t offset) {
			return uint32_t(bytes[offset]) | (uint32_t(bytes[offset + 1]) << 8) |
			       (uint32_t(bytes[offset + 2]) << 16) | (uint32_t(bytes[offset + 3]) << 24);
		};
		if (read(20) != 1 || read(24) != a_size)
			return std::nullopt;
		const auto count = read(28);
		if (!count || count > (a_size - headerSize) / sizeof(uint32_t))
			return std::nullopt;
		const size_t tableEnd = headerSize + size_t(count) * sizeof(uint32_t);
		bool debugInfo = false;
		for (size_t index = 0; index < count; ++index) {
			const size_t offset = read(headerSize + index * sizeof(uint32_t));
			if (offset < tableEnd || offset > a_size - partHeaderSize)
				return std::nullopt;
			const size_t size = read(offset + 4);
			if (size > a_size - offset - partHeaderSize)
				return std::nullopt;
			if (std::memcmp(bytes + offset, "SPDB", 4) == 0 || std::memcmp(bytes + offset, "SDBG", 4) == 0) {
				if (!size)
					return std::nullopt;
				debugInfo = true;
			}
		}
		return debugInfo;
	}

	/** Reject invalid chunk bounds and embedded symbol presence that differs from the request. */
	inline bool Matches(const void* a_data, size_t a_size, bool a_expected)
	{
		const auto observed = Inspect(a_data, a_size);
		return observed && *observed == a_expected;
	}
}
