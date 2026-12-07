#include "Utils/ShaderDebugInfo.h"

#include <cassert>
#include <string_view>
#include <vector>

namespace
{
	void Write(std::vector<uint8_t>& bytes, size_t offset, uint32_t value)
	{
		for (size_t byte = 0; byte < 4; ++byte)
			bytes.at(offset + byte) = static_cast<uint8_t>(value >> (byte * 8));
	}

	std::vector<uint8_t> Container(std::string_view tag, size_t payloadSize = 4)
	{
		std::vector<uint8_t> bytes(44 + payloadSize);
		std::memcpy(bytes.data(), "DXBC", 4);
		Write(bytes, 20, 1);
		Write(bytes, 24, static_cast<uint32_t>(bytes.size()));
		Write(bytes, 28, 1);
		Write(bytes, 32, 36);
		std::memcpy(bytes.data() + 36, tag.data(), 4);
		Write(bytes, 40, static_cast<uint32_t>(payloadSize));
		return bytes;
	}
}

int main()
{
	using Util::ShaderDebugInfo::Inspect;
	using Util::ShaderDebugInfo::Matches;
	assert(!Inspect(nullptr, 0));
	for (const auto tag : { "SPDB", "SDBG", "SHEX", "STAT" }) {
		const auto bytes = Container(tag);
		const bool debug = std::string_view(tag) == "SPDB" || std::string_view(tag) == "SDBG";
		assert(Matches(bytes.data(), bytes.size(), debug));
		assert(!Matches(bytes.data(), bytes.size(), !debug));
		for (size_t size = 0; size < bytes.size(); ++size)
			assert(!Inspect(bytes.data(), size));
		for (const size_t field : { 20, 24, 28, 32, 40 }) {
			auto malformed = bytes;
			Write(malformed, field, UINT32_MAX);
			assert(!Inspect(malformed.data(), malformed.size()));
		}
		auto unaligned = bytes;
		unaligned.insert(unaligned.begin(), 0);
		assert(Matches(unaligned.data() + 1, bytes.size(), debug));
	}
	const auto empty = Container("SPDB", 0);
	assert(!Inspect(empty.data(), empty.size()));
	const auto large = Container("SPDB", 1024 * 1024);
	assert(Matches(large.data(), large.size(), true));
	auto embedded = Container("SHEX");
	std::memcpy(embedded.data() + 44, "SPDB", 4);
	assert(Matches(embedded.data(), embedded.size(), false));
	auto invalidAfterDebug = Container("SPDB");
	invalidAfterDebug.insert(invalidAfterDebug.begin() + 36, 4, 0);
	Write(invalidAfterDebug, 24, static_cast<uint32_t>(invalidAfterDebug.size()));
	Write(invalidAfterDebug, 28, 2);
	Write(invalidAfterDebug, 32, 40);
	Write(invalidAfterDebug, 36, UINT32_MAX);
	assert(!Inspect(invalidAfterDebug.data(), invalidAfterDebug.size()));
}
