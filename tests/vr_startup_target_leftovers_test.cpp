#include "Features/Upscaling/VRStartupTargetLeftovers.h"

#include <iostream>
#include <stdexcept>

namespace
{
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}

	constexpr std::size_t kRenderTargetPointers = 125 * VRStartupTargetLeftovers::kPointersPerRenderTarget;

	void SlotPattern()
	{
		static_assert(!VRStartupTargetLeftovers::IsSkippedByCleanup(0, kRenderTargetPointers));
		static_assert(!VRStartupTargetLeftovers::IsSkippedByCleanup(4, kRenderTargetPointers));
		static_assert(VRStartupTargetLeftovers::IsSkippedByCleanup(5, kRenderTargetPointers));
		static_assert(VRStartupTargetLeftovers::IsSkippedByCleanup(kRenderTargetPointers - 1, kRenderTargetPointers));
		static_assert(VRStartupTargetLeftovers::IsSkippedByCleanup(kRenderTargetPointers, kRenderTargetPointers));
	}

	void ReleasesOnce()
	{
		int a = 0, b = 0;
		VRStartupTargetLeftovers leftovers;
		leftovers.Add(&a, true);
		leftovers.Add(nullptr, false);
		leftovers.Add(&b, true);
		Require(leftovers.Settle().size() == 2, "both references are handed over");
		Require(leftovers.IsSettled(), "startup is over");
		leftovers.Add(&a, true);
		Require(leftovers.Settle().empty(), "nothing is handed over twice");
	}

	void AbandonsUnknownPatterns()
	{
		int a = 0, b = 0;
		VRStartupTargetLeftovers unexpected;
		unexpected.Add(&a, true);
		unexpected.Add(&b, false);
		unexpected.Add(&b, true);
		Require(unexpected.IsAbandoned() && unexpected.Settle().empty(), "an unexpected slot keeps everything");

		VRStartupTargetLeftovers repeated;
		repeated.Add(&a, true);
		repeated.Add(&a, true);
		Require(repeated.IsAbandoned() && repeated.Settle().empty(), "a repeated reference keeps everything");
	}
}

int main()
{
	try {
		SlotPattern();
		ReleasesOnce();
		AbandonsUnknownPatterns();
	} catch (const std::exception& e) {
		std::cerr << e.what() << '\n';
		return 1;
	}
	return 0;
}
