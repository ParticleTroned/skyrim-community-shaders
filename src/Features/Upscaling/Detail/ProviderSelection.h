#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/UpscalingProviderSelectionPolicy.h"
#include <cstdint>

namespace UpscalingDetail
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	void RecordSubmitFreshnessVendorAttempt(uint32_t a_eye, Upscaling::UpscaleMethod a_method) noexcept;
#endif

	UpscalingProviderSelectionPolicy::Selection GetProviderSelection(
		Upscaling::UpscaleMethod a_primaryMethod);
}
