#include <Windows.h>
#include <detours/detours.h>

#include <algorithm>
#include <array>
#include <cstdint>
#include <cstring>
#include <iostream>
#include <stdexcept>

#include "persistent_alpha_draw_scan.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

int main()
try {
	std::array<std::uint8_t, 0x200 + 15> code;
	const auto base = reinterpret_cast<std::uintptr_t>(code.data());
	const auto target = base + 0x200;
	const auto call = [&](std::size_t offset) {
		code[offset] = 0xE8;
		const auto displacement = static_cast<std::int32_t>(target - (base + offset + 5));
		std::memcpy(code.data() + offset + 1, &displacement, sizeof(displacement));
	};
	code.fill(0x90);
	Require(!ScanPersistentPassListDrawCall(base, target, 0x200), "Missing calls must fail closed");
	for (std::size_t offset = 0; offset <= 0x200 - 5; ++offset) {
		code.fill(0x90);
		call(offset);
		Require(ScanPersistentPassListDrawCall(base, target, 0x200) == base + offset, "Every complete direct call must be recognized");
		Require(!ScanPersistentPassListDrawCall(base, target + 1, 0x200), "Mismatched targets must fail closed");
		Require(!ScanPersistentPassListDrawCall(base, target, offset + 4), "Truncated calls must fail closed");
	}
	code.fill(0x90);
	call(16);
	call(64);
	Require(!ScanPersistentPassListDrawCall(base, target, 0x200), "Ambiguous calls must fail closed");
	code.fill(0x90);
	code[0] = 0x48;
	code[1] = 0xB8;
	call(2);
	Require(!ScanPersistentPassListDrawCall(base, target, 0x200), "Call-shaped bytes inside movabs data must never be patched");
	call(16);
	Require(ScanPersistentPassListDrawCall(base, target, 0x200) == base + 16, "Embedded data must not hide a genuine call");
	code.fill(0x90);
	call(16);
	code[0x1FF] = 0x48;
	code[0x200] = 0xB8;
	Require(ScanPersistentPassListDrawCall(base, target, code.size()) == base + 16, "Scan cap may cut a later complete instruction");
	Require(!ScanPersistentPassListDrawCall(base, target, 0x200), "Function end must never cut an instruction");
	code.fill(0x90);
	code[0] = 0xE8;
	const std::int32_t backwards = -5;
	std::memcpy(code.data() + 1, &backwards, sizeof(backwards));
	Require(ScanPersistentPassListDrawCall(base, base, 0x200) == base, "Negative rel32 calls must retain their target");
	std::cout << "Persistent alpha draw scan contracts passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
