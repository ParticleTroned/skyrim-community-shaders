#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/VR/StabilizerIntegration.h"
#include <atomic>
#include <cstdint>

namespace UpscalingDetail
{
	bool IsVRRenderScaleRecoveryOrigin(Upscaling::VRUpscalingTransitionOrigin a_origin);

	bool IsVRRenderScaleDesiredProfileActive(
		const Upscaling::VRRenderScaleDesiredProfile& a_desiredProfile,
		Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsVRRenderScaleDesiredProfileActive(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsVRStartupRenderScaleBootSizingContractExact(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleDesiredProfile& a_desiredProfile);

	bool UsesVRRenderScalePostLoadSettle(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod, Upscaling::VRUpscalingTransitionOrigin a_origin);

	Upscaling::VRUpscalingTransitionOrigin LoadVRUpscalingTransitionOrigin(const std::atomic<uint32_t>& a_origin);

	bool ShouldStoreVRUpscalingTransitionOrigin(
		Upscaling::VRUpscalingTransitionOrigin a_current,
		Upscaling::VRUpscalingTransitionOrigin a_next,
		bool a_transitionAlreadyQueued);

	bool HasSameVRRenderScaleProfileContract(
		const Upscaling::VRRenderScaleProfileSnapshot& a_left,
		const Upscaling::VRRenderScaleProfileSnapshot& a_right);

	bool HasMatchingVRStableResourceKey(const Upscaling::VRRenderScaleProfileSnapshot& stable);

	bool HasExactVRRenderScaleStableStereoPresentation(
		const Upscaling::VRRenderScaleProfileSnapshot& a_stable,
		const Upscaling::VRRenderScalePresentationSnapshot& a_presentation,
		uintptr_t a_deviceIdentity,
		uint64_t a_resourceRevision);

	bool IsBufferedVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleDesiredProfile& a_profile);

	bool IsCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		uint64_t a_currentLoadingSerial);

	bool IsCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile);

	bool ShouldAcceptVRUpscalingTransitionRequest(
		const Upscaling& a_upscaling,
		Upscaling::VRUpscalingTransitionOrigin a_origin);

	bool IsVRRenderScaleNativeRecoveryProfile(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		uint64_t a_transitionEpoch);

	bool ShouldPreserveActiveVRRenderScaleContractForRecovery(
		const Upscaling& a_upscaling,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		const Upscaling::PerfModeState::BootSnapshot& a_snapshot);

	bool IsVRRenderScaleRelatchActivationTarget(
		const Upscaling& a_upscaling,
		const Upscaling::Settings& a_settings,
		Upscaling::UpscaleMethod a_upscaleMethod,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		const Upscaling::PerfModeState::BootSnapshot& a_recoverySnapshot);

	bool ShouldStoreVRRenderScalePostLoadSettle(
		bool a_recreateAlreadyQueued,
		Upscaling::VRUpscalingTransitionOrigin a_currentOrigin,
		Upscaling::VRUpscalingTransitionOrigin a_nextOrigin);
	Upscaling::VRRenderScaleProfileSnapshot BuildVRRenderScaleRequestProfile(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleDesiredProfile& a_request);

	Upscaling::VRRenderScaleProfileSnapshot BuildVRRenderScaleAppliedProfile(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleProfileSnapshot& a_source,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		uint32_t a_relatchContractGeneration = 0);

	Upscaling::VRRenderScaleProfileSnapshot BuildCurrentVRRenderScaleProfile(
		const Upscaling& a_upscaling);

}
