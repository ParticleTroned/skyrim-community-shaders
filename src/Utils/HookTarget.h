#pragma once

#include "Utils/ImportThunk.h"

#include <Windows.h>
#include <array>
#include <cstddef>
#include <cstdint>
#include <cstring>

namespace Util
{
	/** @brief Recognizes executable code in a loaded module, directly or through one private SKSE relay. */
	inline bool IsHookTargetInModule(std::uintptr_t a_target, HMODULE a_module) noexcept
	{
		if (!a_module)
			return false;

		const auto executablePage = [](std::uintptr_t a_address) noexcept {
			MEMORY_BASIC_INFORMATION page{};
			constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
			if (!a_address || VirtualQuery(reinterpret_cast<const void*>(a_address), &page, sizeof(page)) != sizeof(page) ||
				page.State != MEM_COMMIT || !(page.Protect & executable) || (page.Protect & (PAGE_GUARD | PAGE_NOACCESS)))
				return MEMORY_BASIC_INFORMATION{};
			return page;
		};
		const auto target = executablePage(a_target);
		if (target.Type == MEM_IMAGE)
			return target.AllocationBase == a_module;

		// SKSE stores the pointer inline. Keep the entire read within one executable region.
		constexpr std::size_t jumpSize = 6;
		std::array<std::uint8_t, jumpSize + sizeof(std::uintptr_t)> relay{};
		if (target.Type != MEM_PRIVATE || target.RegionSize < relay.size() ||
			a_target - reinterpret_cast<std::uintptr_t>(target.BaseAddress) > target.RegionSize - relay.size())
			return false;
		SIZE_T read{};
		if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(a_target), relay.data(), relay.size(), &read) ||
			read != relay.size() || !Util::IsImportJumpThunk(relay, a_target, a_target + jumpSize))
			return false;
		std::uintptr_t destination{};
		std::memcpy(&destination, relay.data() + jumpSize, sizeof(destination));
		const auto hook = executablePage(destination);
		return hook.Type == MEM_IMAGE && hook.AllocationBase == a_module;
	}
}
