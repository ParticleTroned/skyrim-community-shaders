#include "MappedBufferCopy.h"

#include <cstdint>
#include <cstring>
#include <immintrin.h>
#include <intrin.h>

namespace
{
	bool HasStreamingLoads()
	{
		static const bool supported = [] {
			int cpu[4]{};
			__cpuidex(cpu, 0, 0);
			if (cpu[0] < 1)
				return false;
			__cpuidex(cpu, 1, 0);
			return (cpu[2] & (1 << 19)) != 0;
		}();
		return supported;
	}

	// Keep SSE4.1 instructions behind the runtime capability check.
#if defined(__clang__) || defined(__GNUC__)
	__attribute__((target("sse4.1"), noinline))
#else
	__declspec(noinline)
#endif
	void CopyStreaming(void* destination, const void* source, std::size_t bytes)
	{
		const auto* input = static_cast<const std::byte*>(source);
		auto* output = static_cast<std::byte*>(destination);
		// Complete the caller's WC stores before streaming from this mapping.
		_mm_mfence();
		const auto chunks = bytes / sizeof(__m128i);
		for (std::size_t i = 0; i < chunks; ++i)
			_mm_storeu_si128(reinterpret_cast<__m128i*>(output + i * sizeof(__m128i)),
				_mm_stream_load_si128(reinterpret_cast<const __m128i*>(input + i * sizeof(__m128i))));
		const auto copied = chunks * sizeof(__m128i);
		if (copied != bytes)
			std::memcpy(output + copied, input + copied, bytes - copied);
	}
}

void Util::CopyFromMappedBuffer(void* destination, const void* source, std::size_t bytes)
{
	if (bytes == 0)
		return;
	if (bytes >= sizeof(__m128i) && reinterpret_cast<std::uintptr_t>(source) % alignof(__m128i) == 0 && HasStreamingLoads())
		CopyStreaming(destination, source, bytes);
	else
		std::memcpy(destination, source, bytes);
}
