#pragma once

#include "Features/Upscaling.h"
#include <cstdint>

namespace UpscalingDetail
{
	bool IsVendorUpscalingMethod(Upscaling::UpscaleMethod a_upscaleMethod);

	bool ShouldDeferVRProviderRetirementSuccessor(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_incomingMethod,
		Upscaling::VRUpscalingTransitionOrigin a_origin);

	bool IsRenderScaleQualityMode(uint32_t a_qualityMode);

	bool IsRenderScaleMethodEligible(Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsVRRenderScaleSubmitPathEnabled();

	bool DeferVRPerfModeBootLatchForPendingDLSS(Upscaling& a_upscaling);

	void CompleteDelayedVRPerfModeBootLatchForDLSSAvailability(Upscaling& a_upscaling, const char* a_reason);

	void LogVRRenderScalePresentationPlanIfChanged(
		Upscaling::UpscaleMethod a_method,
		const char* a_context,
		const float2& a_displaySize,
		const float2& a_renderSize);
}
