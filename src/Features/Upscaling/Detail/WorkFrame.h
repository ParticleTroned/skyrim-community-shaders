#pragma once

#include "State.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <limits>

namespace UpscalingDetail
{
	bool ShouldDeferHMDClearMask();

	inline uint32_t ElapsedFrames(uint32_t a_startFrame, uint32_t a_frame)
	{
		return a_startFrame != 0 && a_frame >= a_startFrame ? a_frame - a_startFrame : 0u;
	}

	uint32_t ReadFrameEyeMaskState(
		const std::atomic<uint64_t>& a_state,
		uint32_t a_frame);

	uint32_t RecordFrameEyeMaskState(
		std::atomic<uint64_t>& a_state,
		uint32_t a_frame,
		uint32_t a_eyeIndex);

	bool TryRecordFrameEyeMaskState(
		std::atomic<uint64_t>& a_state,
		uint32_t a_frame,
		uint32_t a_eyeIndex);

	inline uint32_t GetFrameScopedUpscalingWorkFrame()
	{
		const auto* state = globals::state;
		return state ? std::max(state->frameCount, 1u) : std::numeric_limits<uint32_t>::max();
	}
}
