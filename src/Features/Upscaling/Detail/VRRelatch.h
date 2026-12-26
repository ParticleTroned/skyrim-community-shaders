#pragma once

#include "Features/VR/StabilizerIntegration.h"
#include "Utils/OpenCompositeInterop.h"
#include <cstdint>
#include <span>

namespace UpscalingDetail
{
	inline constexpr float kDynamicResolutionUpscalingScaleThreshold = 0.99f;

	extern thread_local bool g_vrNativeRenderTargetRecreateOverrideActive;

	extern thread_local bool g_vrRelatchFrameBoundaryActive;

	inline constexpr uint32_t kDefaultRenderScaleQualityMode = 3u;  // Quality

	inline constexpr uint32_t kVRUpscalingTransitionApplyDelayFrames = 6u;

	inline constexpr uint64_t kVRFpsStabilizerAPIAdmissionMaxMilliseconds = 1000u;

	inline constexpr uint32_t kVRRenderScaleRelatchBusyRetryFrames = 60u;

	inline constexpr uint32_t kVRRenderScaleRelatchD3DFailureRetryFrames = 300u;

	inline constexpr const char* kOpenCompositeRenderScaleBlockWarning =
		"Open Composite owns upscaling. CSX Render Scale and VR FPS Stabilizer Sync are disabled to prevent double upscaling.";

	inline constexpr uint32_t kVRRenderScalePostLoadSettleRetryFrames = kVRUpscalingTransitionApplyDelayFrames;

	inline constexpr uint32_t kVRRenderScaleMenuLifecyclePollRetryFrames = 1u;

	inline constexpr uint32_t kVRSubmitStageVendorRelatchStableFrames = 3u;

	inline constexpr uint32_t kVRSubmitStageVendorDoorHandoffStableFrames = 2u;

	inline constexpr uint64_t kVRPostLoadCompositorMainMenuHoldSoftDeadlineMilliseconds = 6000u;

	inline constexpr uint64_t kVRPostLoadCompositorInGameHoldSoftDeadlineMilliseconds = 3000u;

	inline constexpr uint64_t kVRRenderTransitionCompositorHoldSoftDeadlineMilliseconds = 1000u;

	inline constexpr uint64_t kVRPostLoadCompositorHoldHardDeadlineGraceMilliseconds = 500u;

	inline constexpr bool kVRPostLoadRecoveryLivenessCueCompiled = true;

	inline constexpr uint64_t kVRPostLoadRecoveryLivenessCueDelayMilliseconds = 6500u;

	inline constexpr uint64_t kVRPostLoadRecoveryLivenessCuePeriodMilliseconds = 1800u;

	inline constexpr float kVRPostLoadRecoveryLivenessCueMinimum = 0.002f;

	inline constexpr float kVRPostLoadRecoveryLivenessCueAmplitude = 0.006f;

	inline constexpr uint64_t kVRRenderScalePresentationRetryMilliseconds = 5000u;

	inline constexpr uint64_t kVRRenderScalePostMutationEmergencyAttemptDelayMilliseconds = 2000u;

	inline constexpr uint64_t kVRRenderScalePostMutationStalledDeadlineMilliseconds = 15000u;

	inline constexpr uint64_t kVRRenderScaleRecoverableDebuggerDeadlineMilliseconds = 120000u;

	inline constexpr uint64_t kVRRenderScalePostMutationEmergencyPresentationGraceMilliseconds = 500u;

	inline constexpr uint64_t kVRRenderScalePreMutationNativeFallbackSameGenerationDeadlineMilliseconds = 15000u;

	inline constexpr uint64_t kVRRenderScalePreMutationNativeFallbackAbsoluteDeadlineMilliseconds = 15000u;

	inline constexpr uint32_t kVRPostLoadCompositorStableStereoFrames = 3u;

	inline constexpr uint32_t kVRRenderTransitionCompositorStableStereoFrames = 2u;

	inline constexpr uint64_t kVRPostLoadCompositorQuarantineMaxMilliseconds = 250u;

	inline constexpr uint32_t kVRSubmitStageBoundsFallbackWatchdogFrames = 180u;

	inline constexpr uint32_t kVRSubmitStageBoundsFallbackRecoveryBackoffFrames = 300u;

	inline constexpr uint32_t kVRNativeRestoreRejectedCyclesBeforeRecovery = 3u;

	inline constexpr uint32_t kVRNativeRestoreRecoveryBackoffFrames = 60u;

	inline constexpr uint32_t kVRSubmitStageFoveatedFailureRetryFrames = 30u;

	inline constexpr uint32_t kVRSubmitStageUnderwaterMaskTailFrames = 4u;

	inline constexpr uint32_t kVRRetiredIntermediateTextureTailFrames = 4u;

	inline constexpr uint32_t kVRRenderScaleMemorySampleIntervalFrames = 30u;

	inline constexpr uint32_t kVRRenderScaleMemoryRecoverySamples = 4u;

	inline constexpr uint32_t kVRRenderScalePostLoadMemorySettleSamples = 2u;

	inline constexpr uint32_t kVRRenderScalePostLoadMemorySettleTimeoutFrames = kVRRenderScaleRelatchBusyRetryFrames * 2u;

	inline constexpr uint32_t kVRRenderScaleMemoryTrimMaxFenceFailures = 3u;

	inline constexpr uint32_t kVRRenderScaleProjectedPressureRetryFrames = 120u;

	inline constexpr uint32_t kVRRenderScaleProjectedPressureBackoffFrames = 600u;

	inline constexpr uint32_t kVRRenderScaleProjectedPressureFastRetryLimit = 8u;

	inline constexpr uint64_t kVRRenderScaleProjectedResidencyNumerator = 3u;

	inline constexpr uint64_t kVRRenderScaleProjectedResidencyDenominator = 2u;

	inline constexpr uint64_t kVRRenderScaleProjectedSystemCommitNumerator = 4u;

	inline constexpr uint64_t kVRRenderScaleProjectedNativeRestoreSystemCommitNumerator = 8u;

	inline constexpr uint64_t kVRRenderScaleSystemCommitMinimumReserveBytes = 8ull * 1024ull * 1024ull * 1024ull;

	inline constexpr uint64_t kVRRenderScaleSystemCommitMaximumReserveBytes = 16ull * 1024ull * 1024ull * 1024ull;

	inline constexpr uint64_t kVRRenderScaleSystemCommitReserveScaleDenominator = 8u;

	inline constexpr DWORD kVRRenderScaleTerminalFailureExceptionCode = 0xE0525343u;

	[[noreturn]] void RaiseVRRenderScaleTerminalFailure(std::span<const ULONG_PTR> a_arguments) noexcept;

	inline constexpr uint32_t kVRRenderScaleRecentOutOfMemoryGuardFrames = 1800u;

	inline constexpr uint64_t kVRRenderScaleMiB = 1024u * 1024u;

	inline constexpr uint64_t kVRRenderScaleCriticalHeadroomBytes = 256u * kVRRenderScaleMiB;

	inline constexpr uint64_t kVRRenderScaleHighHeadroomBytes = 512u * kVRRenderScaleMiB;

	inline constexpr uint64_t kVRRenderScaleElevatedHeadroomBytes = 1024u * kVRRenderScaleMiB;

	inline constexpr uint64_t kVRRenderScaleCriticalRecoveryHeadroomBytes = 384u * kVRRenderScaleMiB;

	inline constexpr uint64_t kVRRenderScaleHighRecoveryHeadroomBytes = 768u * kVRRenderScaleMiB;

	inline constexpr uint64_t kVRRenderScaleElevatedRecoveryHeadroomBytes = 1280u * kVRRenderScaleMiB;

	inline constexpr uint32_t kVRStartupNativeFallbackRetryMemorySampleMaxAgeFrames =
		kVRRenderScaleMemorySampleIntervalFrames;

	const char* GetVRRenderScalePostMutationProgressPhaseName(
		VRVendorRelatchPolicy::PostMutationProgressPhase a_phase) noexcept;

	uint64_t GetVRRenderScalePostMutationTerminalDeadlineMilliseconds(
		VRVendorRelatchPolicy::PostMutationProgressPhase a_phase) noexcept;

	uint64_t GetVRRenderScaleRecoverableFallbackDeadlineMilliseconds() noexcept;

	struct VRRenderScaleSystemCommitSample
	{
		bool valid = false;
		uint64_t usageBytes = 0;
		uint64_t limitBytes = 0;
		uint64_t headroomBytes = 0;
		double ratio = 0.0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool processPrivateUsageValid = false;
		uint64_t processPrivateUsageBytes = 0;
#endif
	};

	VRRenderScaleSystemCommitSample QueryVRRenderScaleSystemCommit() noexcept;

	uint64_t GetVRRenderScaleSystemCommitReserve(uint64_t a_commitLimitBytes) noexcept;

	uint64_t GetVRRenderScaleSystemCommitAdmissionLimit(uint64_t a_commitLimitBytes) noexcept;

	inline constexpr uint32_t kVRRaceSexPostClosePresentationTailFrames = 60u;
}
