#pragma once

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

namespace VRDepthCullingCapacity
{
	inline constexpr std::uint32_t kMaximumObjects = 8192;
	inline constexpr std::uint32_t kNativeObjects = 4096;
	/** Verified installed capacity; zero means another/unsupported implementation was not verified. */
	std::uint32_t GetEffectiveCapacity() noexcept;

	/** Install before native culler construction; unsupported or modified code retains its capacity. */
	bool TryInstall();

	namespace Detail
	{
		struct ImmediatePatch
		{
			std::uint32_t rva;
			std::array<std::uint8_t, 6> original;
			std::size_t size;
			std::uint32_t replacement;
		};

		// CPU OBB/results allocation and clearing, GPU OBB/results/staging counts, then admission.
		inline constexpr std::array kPatches{
			ImmediatePatch{ 0x1355859, { 0xBA, 0x00, 0x00, 0x04, 0x00 }, 5, kMaximumObjects * 64 },
			ImmediatePatch{ 0x1355898, { 0xBA, 0x00, 0x40, 0x00, 0x00 }, 5, kMaximumObjects * 4 },
			ImmediatePatch{ 0x13558D2, { 0xBA, 0x00, 0x40, 0x00, 0x00 }, 5, kMaximumObjects * 4 },
			ImmediatePatch{ 0x13558EC, { 0x41, 0xB8, 0x00, 0x00, 0x04, 0x00 }, 6, kMaximumObjects * 64 },
			ImmediatePatch{ 0x1355900, { 0x41, 0xB8, 0x00, 0x40, 0x00, 0x00 }, 6, kMaximumObjects * 4 },
			ImmediatePatch{ 0x1355914, { 0x41, 0xB8, 0x00, 0x40, 0x00, 0x00 }, 6, kMaximumObjects * 4 },
			ImmediatePatch{ 0x135593C, { 0x41, 0xB8, 0x00, 0x10, 0x00, 0x00 }, 6, kMaximumObjects },
			ImmediatePatch{ 0x1355973, { 0x41, 0xB8, 0x00, 0x10, 0x00, 0x00 }, 6, kMaximumObjects },
			ImmediatePatch{ 0x13559A9, { 0x41, 0xB8, 0x00, 0x10, 0x00, 0x00 }, 6, kMaximumObjects },
			ImmediatePatch{ 0x1356125, { 0xB9, 0x00, 0x10, 0x00, 0x00 }, 5, kMaximumObjects }
		};
		inline constexpr auto kCodeBegin = kPatches.front().rva;
		inline constexpr auto kCodeSize = kPatches.back().rva + kPatches.back().size - kCodeBegin;
		using Code = std::array<std::uint8_t, kCodeSize>;

		/** Validate every instruction before changing any immediate in the copied code. */
		inline bool PreparePatch(std::span<std::uint8_t> code)
		{
			if (code.size() != kCodeSize)
				return false;
			for (const auto& patch : kPatches)
				if (!std::equal(patch.original.begin(), patch.original.begin() + patch.size, code.begin() + patch.rva - kCodeBegin))
					return false;
			for (const auto& patch : kPatches) {
				const auto immediate = patch.rva - kCodeBegin + patch.size - sizeof(std::uint32_t);
				for (std::size_t byte = 0; byte < sizeof(std::uint32_t); ++byte)
					code[immediate + byte] = static_cast<std::uint8_t>(patch.replacement >> (byte * 8));
			}
			return true;
		}
	}
}
