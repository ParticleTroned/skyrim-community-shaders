#pragma once

#include <cstdint>

namespace CSX::ProfilerRecording
{
	/** The scheduler's observed conditions, including overlapping refresh reasons. */
	struct SkylightingSchedule
	{
		const char* decision = "not_evaluated";
		bool conditionsAvailable = false, cellMoved = false, refreshRequested = false;
		bool occlusionCadenceDue = false, probeCadenceDue = false, incremental = false, zenith = false;
		uint32_t recoveryFrames = 0, occlusionInterval = 0, probeInterval = 0, corner = 0;
	};
}
