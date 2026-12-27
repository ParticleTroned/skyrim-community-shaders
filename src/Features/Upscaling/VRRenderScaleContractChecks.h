#pragma once

#include "VRPresentationTypes.h"
#include "VRRenderScaleProfiles.h"
#include <cstdint>

namespace UpscalingDetail
{
	bool HasSameVRRenderScaleRequestTarget(
		const UpscalingContracts::VRRenderScaleDesiredProfile& a_left,
		const UpscalingContracts::VRRenderScaleDesiredProfile& a_right);

	bool HasSameVRRenderScaleResourceKey(
		const UpscalingContracts::VRRenderScaleResourceKey& a_left,
		const UpscalingContracts::VRRenderScaleResourceKey& a_right);

	bool HasSameVRRenderScaleProfileContract(
		const UpscalingContracts::VRRenderScaleProfileSnapshot& a_left,
		const UpscalingContracts::VRRenderScaleProfileSnapshot& a_right);

	bool HasMatchingVRStableResourceKey(const UpscalingContracts::VRRenderScaleProfileSnapshot& stable);

	bool HasExactVRRenderScaleStableStereoPresentation(
		const UpscalingContracts::VRRenderScaleProfileSnapshot& a_stable,
		const UpscalingContracts::VRRenderScalePresentationSnapshot& a_presentation,
		uintptr_t a_deviceIdentity,
		uint64_t a_resourceRevision);
}
