#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <Windows.h>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <source_location>
#include <stdexcept>
#include <string>

namespace
{
	std::array<std::uint8_t, 14> relayBytes{ 0xFF, 0x25 };
	MEMORY_BASIC_INFORMATION region{};

	// Simulate the relay's protection without allocating executable memory. Query real image pages normally.
	SIZE_T QueryPage(LPCVOID address, MEMORY_BASIC_INFORMATION* page, SIZE_T length)
	{
		if (address != relayBytes.data())
			return VirtualQuery(address, page, length);
		*page = region;
		return sizeof(region);
	}

	void Check(bool condition, const std::source_location location = std::source_location::current())
	{
		if (!condition)
			throw std::runtime_error("Hook ownership check failed at line " + std::to_string(location.line()));
	}
}

#define VirtualQuery QueryPage
#include "Utils/HookTarget.h"
#undef VirtualQuery

int main()
{
	try {
		const auto module = GetModuleHandleW(nullptr);
		const auto other = GetModuleHandleW(L"kernel32.dll");
		const auto code = reinterpret_cast<std::uintptr_t>(&Check);
		const auto data = reinterpret_cast<std::uintptr_t>(&region);
		const auto target = reinterpret_cast<std::uintptr_t>(relayBytes.data());
		Check(module && other && module != other);
		Check(Util::IsHookTargetInModule(code, module));
		Check(!Util::IsHookTargetInModule(code, other));
		Check(!Util::IsHookTargetInModule(code, nullptr));
		Check(!Util::IsHookTargetInModule(data, module));
		Check(!Util::IsHookTargetInModule(0, module));

		region.BaseAddress = relayBytes.data();
		region.RegionSize = relayBytes.size();
		region.State = MEM_COMMIT;
		region.Protect = PAGE_EXECUTE_READ;
		region.Type = MEM_PRIVATE;
		const auto setDestination = [](std::uintptr_t address) { std::memcpy(relayBytes.data() + 6, &address, sizeof(address)); };
		setDestination(code);
		Check(Util::IsHookTargetInModule(target, module));
		Check(!Util::IsHookTargetInModule(target, other));
		setDestination(data);
		Check(!Util::IsHookTargetInModule(target, module));
		setDestination(target);
		Check(!Util::IsHookTargetInModule(target, module));
		setDestination(code);
		region.Protect |= PAGE_GUARD;
		Check(!Util::IsHookTargetInModule(target, module));
		region.Protect = PAGE_READWRITE;
		Check(!Util::IsHookTargetInModule(target, module));
		region.Protect = PAGE_EXECUTE_READ;
		--region.RegionSize;
		Check(!Util::IsHookTargetInModule(target, module));
		++region.RegionSize;
		relayBytes[2] = 4;
		Check(!Util::IsHookTargetInModule(target, module));
		relayBytes[2] = 0;
		relayBytes[1] = 0x15;
		Check(!Util::IsHookTargetInModule(target, module));
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
	return 0;
}
