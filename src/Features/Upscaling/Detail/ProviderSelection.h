#pragma once

#include "Features/Upscaling/VRRenderScaleTypes.h"
#include "Features/Upscaling/UpscalingProviderSelectionPolicy.h"
#include <cstdint>

namespace UpscalingDetail
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	void RecordSubmitFreshnessVendorAttempt(uint32_t a_eye, UpscalingContracts::UpscaleMethod a_method) noexcept;
#endif

	UpscalingProviderSelectionPolicy::Selection GetProviderSelection(
		UpscalingContracts::UpscaleMethod a_primaryMethod);
}
