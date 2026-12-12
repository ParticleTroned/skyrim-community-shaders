#pragma once

#include "FrameTimeJump.h"

#include <cstdint>

namespace CSX::ProfilerRecording
{
	/** Track increases in the number of late presentations, not their absolute presence. */
	class PresentationAnomaly
	{
	public:
		void Reset() noexcept { baseline.Reset(); }
		JumpObservation Observe(uint32_t count, bool eligible)
		{
			return baseline.Observe(count, true, eligible, 0.5, false, 0);
		}

	private:
		FrameTimeJump baseline;
	};
}
