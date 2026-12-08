#ifdef DEVBENCH_BRIDGE_ENABLED
#	error Production exclusion test must not enable the developer bridge
#endif
#include "Diagnostics/DevelopmentConditions.h"
#include "Diagnostics/DevelopmentConditionsPolicy.h"

int main() { return 0; }
