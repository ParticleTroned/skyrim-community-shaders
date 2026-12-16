#include "Features/VR/WandInteractionPolicy.h"

namespace
{
	using namespace WandInteractionPolicy;

	constexpr Candidate Hit(float a_distance, bool a_moved = false)
	{
		return { true, a_moved, a_distance, true };
	}

	constexpr bool CoversCaptureAndPreference()
	{
		return SelectActiveHand(Hand::Primary, Hand::Secondary, Hand::Secondary, {}, Hit(0.5f)) == Hand::Primary &&
		       SelectActiveHand(Hand::None, Hand::Secondary, Hand::Primary, Hit(0.3f), Hit(0.8f)) == Hand::Secondary &&
		       SelectActiveHand(Hand::None, Hand::Secondary, Hand::Primary, Hit(0.3f), {}) == Hand::Primary;
	}

	constexpr bool CoversStableOwnership()
	{
		return SelectActiveHand(Hand::None, Hand::None, Hand::Primary, Hit(0.7f), Hit(0.4f, true)) == Hand::Primary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::Secondary, Hit(0.4f, true), Hit(0.7f)) == Hand::Secondary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::Primary, Hit(0.7f, true), Hit(0.4f, true)) == Hand::Primary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::Primary, Hit(0.7f), Hit(0.4f)) == Hand::Primary;
	}

	constexpr bool CoversInitialAndMissSelection()
	{
		return SelectActiveHand(Hand::None, Hand::None, Hand::None, Hit(0.9f), Hit(0.4f)) == Hand::Secondary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::Primary, {}, Hit(0.4f)) == Hand::Secondary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::None, {}, {}) == Hand::None;
	}

	constexpr bool CoversOffSurfaceSelection()
	{
		const Candidate tracked{ false, false, 0, true };
		return SelectActiveHand(Hand::None, Hand::None, Hand::Primary, tracked, tracked) == Hand::Primary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::Primary, tracked, Hit(1)) == Hand::Primary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::Secondary, Hit(1), tracked) == Hand::Secondary &&
		       SelectActiveHand(Hand::None, Hand::Secondary, Hand::Primary, Hit(1), tracked) == Hand::Secondary &&
		       SelectActiveHand(Hand::Primary, Hand::Secondary, Hand::Primary, tracked, tracked) == Hand::Primary &&
		       SelectActiveHand(Hand::None, Hand::None, Hand::None, {}, tracked) == Hand::Secondary;
	}
	static_assert(ShouldShowBeam(Hand::Primary, Hand::Primary, true, false));
	static_assert(!ShouldShowBeam(Hand::Secondary, Hand::Primary, true, false));
	static_assert(ShouldShowBeam(Hand::Secondary, Hand::Primary, true, true));
	static_assert(!ShouldShowBeam(Hand::Secondary, Hand::Primary, false, true));
	static_assert(!ShouldShowBeam(Hand::None, Hand::None, true, true));
	static_assert(CoversOffSurfaceSelection());
	static_assert(CoversCaptureAndPreference());
	static_assert(CoversStableOwnership());
	static_assert(CoversInitialAndMissSelection());
}

int main()
{
	return CoversCaptureAndPreference() && CoversStableOwnership() && CoversInitialAndMissSelection() ? 0 : 1;
}
