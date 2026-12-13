#include "VRDepthCullingCapacity.h"

#include <REL/Module.h>
#include <REL/Relocation.h>
#include <SKSE/Version.h>
#include <atomic>

namespace VRDepthCullingCapacity
{
	namespace
	{
		std::atomic_uint32_t effectiveCapacity{};
	}
	std::uint32_t GetEffectiveCapacity() noexcept { return effectiveCapacity.load(std::memory_order_acquire); }
	bool TryInstall()
	{
		if (!REL::Module::IsVR() || REL::Module::get().version() != SKSE::RUNTIME_VR_1_4_15)
			return false;
		static bool installed = false;
		if (installed)
			return true;

		using namespace Detail;
		const auto base = REL::Module::get().base();
		const auto address = base + kCodeBegin;
		const auto text = REL::Module::get().segment(REL::Segment::textx);
		if (address < text.address() || address - text.address() > text.size() || kCodeSize > text.size() - (address - text.address())) {
			logger::warn("VR: depth-culling capacity code is outside the executable segment; retaining native capacity");
			return false;
		}

		// Existing result pointers can be held by geometry; capacity must change before construction.
		std::uintptr_t culler = 0;
		SIZE_T read = 0;
		if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(base + 0x36F1870), &culler, sizeof(culler), &read) ||
			read != sizeof(culler) || culler != 0) {
			logger::warn("VR: depth culler already constructed or unavailable; retaining native capacity");
			return false;
		}
		const auto readCode = [address](Code& code) {
			SIZE_T count = 0;
			return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address), code.data(), code.size(), &count) && count == code.size();
		};
		Code original{};
		if (!readCode(original)) {
			logger::warn("VR: depth-culling capacity instructions unavailable; retaining native capacity");
			return false;
		}
		auto replacement = original;
		if (!PreparePatch(replacement)) {
			logger::warn("VR: depth-culling capacity instructions modified or unsupported; retaining native capacity");
			return false;
		}
		MEMORY_BASIC_INFORMATION originalPage{};
		if (VirtualQuery(reinterpret_cast<const void*>(address), &originalPage, sizeof(originalPage)) != sizeof(originalPage) ||
			address < reinterpret_cast<std::uintptr_t>(originalPage.BaseAddress) ||
			address - reinterpret_cast<std::uintptr_t>(originalPage.BaseAddress) > originalPage.RegionSize ||
			kCodeSize > originalPage.RegionSize - (address - reinterpret_cast<std::uintptr_t>(originalPage.BaseAddress))) {
			logger::warn("VR: depth-culling capacity code spans incompatible pages; retaining native capacity");
			return false;
		}
		// One verified write keeps allocation, initialization and admission limits consistent.
		if (!REL::safe_write(address, replacement.data(), replacement.size(), original.data(), original.size())) {
			logger::warn("VR: depth-culling capacity instructions changed before installation; retaining native capacity");
			return false;
		}
		Code applied{};
		if (!readCode(applied) || applied != replacement) {
			if (applied == original) {
				logger::error("VR: depth-culling capacity write did not apply");
				return false;
			}
			stl::report_and_fail("The VR depth-culling capacity patch is inconsistent. See CSX.log.");
		}
		MEMORY_BASIC_INFORMATION appliedPage{};
		if (VirtualQuery(reinterpret_cast<const void*>(address), &appliedPage, sizeof(appliedPage)) != sizeof(appliedPage) ||
			appliedPage.Protect != originalPage.Protect ||
			!FlushInstructionCache(GetCurrentProcess(), reinterpret_cast<const void*>(address), replacement.size()))
			stl::report_and_fail("The VR depth-culling capacity patch could not be finalized safely. See CSX.log.");

		installed = true;
		effectiveCapacity.store(kMaximumObjects, std::memory_order_release);
		logger::info("VR: native depth-culling capacity increased to {} objects", kMaximumObjects);
		return true;
	}
}
