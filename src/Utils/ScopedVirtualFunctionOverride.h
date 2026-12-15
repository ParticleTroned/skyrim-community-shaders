#pragma once

#include <Windows.h>
#include <cstdint>

namespace Util
{
	/** Temporarily replace a known slot; retain its page protection until pointer restoration. */
	class ScopedVirtualFunctionOverride
	{
	public:
		ScopedVirtualFunctionOverride(void** slot, void* expected, void* replacement) noexcept :
			slot(slot), expected(expected), replacement(replacement)
		{
			if (!slot || !expected || !replacement || expected == replacement ||
				reinterpret_cast<uintptr_t>(slot) % alignof(void*)) {
				installError = ERROR_INVALID_PARAMETER;
				return;
			}
			MEMORY_BASIC_INFORMATION memory{};
			constexpr DWORD executable = PAGE_EXECUTE | PAGE_EXECUTE_READ | PAGE_EXECUTE_READWRITE | PAGE_EXECUTE_WRITECOPY;
			if (VirtualQuery(slot, &memory, sizeof(memory)) != sizeof(memory) || memory.State != MEM_COMMIT ||
				(memory.Protect & (PAGE_GUARD | PAGE_NOACCESS | executable))) {
				installError = ERROR_NOT_SUPPORTED;
				return;
			}
			if (!VirtualProtect(slot, sizeof(void*), PAGE_READWRITE, &protection)) {
				installError = GetLastError();
				return;
			}
			protectedPage = true;
			installed = InterlockedCompareExchangePointer(slot, replacement, expected) == expected;
			if (!installed)
				installError = ERROR_RETRY;
		}
		~ScopedVirtualFunctionOverride() { Restore(); }
		/** Restore only our pointer; never overwrite a subsequently installed third-party hook. */
		void Restore() noexcept
		{
			if (installed) {
				if (InterlockedCompareExchangePointer(slot, expected, replacement) != replacement)
					restoreError = ERROR_RETRY;
				installed = false;
			}
			if (protectedPage) {
				DWORD unused{};
				if (!VirtualProtect(slot, sizeof(void*), protection, &unused))
					protectionError = GetLastError();
				protectedPage = false;
			}
		}
		ScopedVirtualFunctionOverride(const ScopedVirtualFunctionOverride&) = delete;
		ScopedVirtualFunctionOverride& operator=(const ScopedVirtualFunctionOverride&) = delete;
		bool installed = false;
		DWORD installError = 0, restoreError = 0, protectionError = 0;

	private:
		void** slot;
		void* expected;
		void* replacement;
		DWORD protection = 0;
		bool protectedPage = false;
	};
}
