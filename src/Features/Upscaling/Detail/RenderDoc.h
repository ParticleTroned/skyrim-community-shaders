#pragma once

#include <cstdint>

namespace UpscalingDetail
{
	bool IsRenderDocUpscalingBlocked(bool a_probeProcessForDll = false);

	const char* GetRenderDocUpscalingBlockReason();

	inline constexpr uint32_t kVRSaveLoadTransitionTailFrames = 30;
}
