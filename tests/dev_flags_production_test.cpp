#include "Diagnostics/DevFlags.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	error This test must compile without developer machinery.
#endif

static_assert(!DEV_FLAG("unused"));
static_assert(!DEV_FLAG(unavailable_symbol()));

int main()
{
	int evaluations = 0;
	const bool enabled = DEV_FLAG(++evaluations);
	return enabled || evaluations;
}
