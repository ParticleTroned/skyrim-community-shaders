#include "Features/Upscaling/VRStartupRenderTargetSize.h"

#include <cstdio>

namespace
{
	using Size = VRStartupRenderTargetSize;

	constexpr Size::Admission kReady{
		.loaded = true,
		.isVR = true,
		.requested = true,
		.shadersRequested = true,
		.renderScaleEligible = true,
	};

	constexpr bool CoversAdmission()
	{
		if (!Size::IsAdmitted(kReady) || Size::IsAdmitted({}))
			return false;
		auto state = kReady;
		state.loaded = false;
		if (Size::IsAdmitted(state))
			return false;
		state = kReady;
		state.isVR = false;
		if (Size::IsAdmitted(state))
			return false;
		state = kReady;
		state.requested = false;
		if (Size::IsAdmitted(state))
			return false;
		state = kReady;
		state.shadersRequested = false;
		if (Size::IsAdmitted(state))
			return false;
		state = kReady;
		state.renderScaleEligible = false;
		if (Size::IsAdmitted(state))
			return false;
		state = kReady;
		state.upscalingBlocked = true;
		if (Size::IsAdmitted(state))
			return false;
		state = kReady;
		state.establishedContract = true;
		return !Size::IsAdmitted(state);
	}
	static_assert(CoversAdmission());

	int failures = 0;
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition) {
			std::puts(a_message);
			++failures;
		}
	}
}

int main()
{
	uint32_t width = 7, height = 9;
	{
		Size size;
		Require(!size.IsReduced(), "No reduced targets exist before the first query");
		Require(!size.IsDecided() && !size.TryGet(width, height) && width == 7 && height == 9,
			"An undecided size must leave the query untouched");
		Require(size.Decide(true, 2940, 2940, 1960, 1960), "The first admitted query must win");
		Require(size.TryGet(width, height) && width == 1960 && height == 1960, "The admitted size must be reported");
		Require(!size.Decide(true, 2940, 2940, 1470, 1470) && size.TryGet(width, height) && width == 1960,
			"A later quality change must not relabel existing targets");
		Require(size.IsReduced(), "Admitted startup targets must count as reduced");
		size.Retire();
		Require(!size.IsReduced(), "Recreated targets must no longer count as reduced");
		Require(!size.TryGet(width, height), "Recreated targets must retire the startup size");
		Require(!size.Decide(true, 2940, 2940, 1960, 1960) && !size.TryGet(width, height),
			"A retired startup size must stay retired");
	}
	{
		Size size;
		Require(!size.Decide(false, 2940, 2940, 1960, 1960) && size.IsDecided(), "A rejected first query is final");
		Require(!size.IsReduced(), "A rejected query leaves native targets");
		Require(!size.Decide(true, 2940, 2940, 1960, 1960) && !size.TryGet(width, height),
			"Enabling the option later must wait for a restart");
	}
	{
		Size full, empty;
		Require(!full.Decide(true, 2940, 2940, 2940, 2940), "A native size is not a reduction");
		Require(!empty.Decide(true, 2940, 2940, 0, 1960), "An empty size must be refused");
	}
	{
		Size size;
		size.Retire();
		Require(!size.Decide(true, 2940, 2940, 1960, 1960), "A rebuild before the first query must block admission");
	}
	return failures ? 1 : 0;
}
