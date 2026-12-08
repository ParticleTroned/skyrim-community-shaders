#include "Features/UnifiedWater/LoadWatchdog.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	error Production diagnostic isolation requires the developer bridge to be absent.
#endif

int main()
{
	CS_WATER_LOAD_SCOPE(watchdog, unavailable_stage(), unavailable_detail());
	CS_WATER_LOAD_STEP(watchdog, unavailable_stage(), unavailable_detail());
	const auto callback = [value = 7 CS_WATER_LOAD_CAPTURE(watchdog)] { return value; };
	return callback() != 7;
}
