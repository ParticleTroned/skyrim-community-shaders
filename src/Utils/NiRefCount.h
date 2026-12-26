#pragma once

#include <atomic>
#include <cstdint>

namespace Util
{
	/** Acquire one live NiRefObject reference. The caller must protect the storage and release the reference. */
	[[nodiscard]] inline bool TryIncrementNiRefCount(std::atomic_ref<std::uint32_t> a_refs) noexcept
	{
		auto count = a_refs.load();
		// Never resurrect a deleting object or exhaust the increment needed by a NiPointer handoff.
		while (count && count < UINT32_MAX - 1) {
			if (a_refs.compare_exchange_weak(count, count + 1))
				return true;
		}
		return false;
	}
}
