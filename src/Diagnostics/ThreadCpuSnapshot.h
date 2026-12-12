#pragma once

#include <cstdint>

namespace CSX::ProfilerRecording
{
	/** Cumulative current-thread accounting; cycles are never converted into elapsed time. */
	struct ThreadCpuSnapshot
	{
		uint64_t kernel100ns = 0, user100ns = 0, cycles = 0;
		uint32_t timesError = 0, cyclesError = 0;
		bool requested = false, timesValid = false, cyclesValid = false;
	};
}
