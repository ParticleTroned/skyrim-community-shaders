#pragma once

#include "VRPresentationTypes.h"
#include "VRRenderScaleProfiles.h"
#include <array>
#include <cstddef>
#include <cstdint>

namespace UpscalingContracts
{
	struct VRRenderScalePostLoadRecoverySnapshot
	{
		bool active = false;
		uint64_t recoveryEpoch = 0;
		uint64_t transitionEpoch = 0;
		uint64_t loadingSerial = 0;
		uint32_t startFrame = 0;
		uint32_t lastSampleFrame = 0;
		uint32_t admissionWaitStartFrame = 0;
		uint32_t firstSettledFrame = 0;
		uint32_t lastSettledFrame = 0;
		uint32_t settledSamples = 0;
		uint64_t baselineUsageBytes = 0;
		uint64_t peakUsageBytes = 0;
		uint64_t baselineSystemCommitBytes = 0;
		uint64_t peakSystemCommitBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint64_t baselineProcessPrivateUsageBytes = 0;
		uint64_t peakProcessPrivateUsageBytes = 0;
#endif
		VRRenderScaleMemoryPressure peakPressure = VRRenderScaleMemoryPressure::Unknown;
		bool cleanupArmed = false;
		bool cleanupDrained = false;
		bool trimArmed = false;
		bool trimCompleted = false;
		bool trimSucceeded = false;
		bool settleTimeoutUsed = false;
		bool settleDeadlineExpired = false;
		bool timedAttemptConsumed = false;
		bool timedAttemptInProgress = false;
		uint64_t timedAttemptStartTickMs = 0;
		VRVendorRelatchPolicy::PostLoadVendorTeardownPhase vendorTeardownPhase =
			VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Idle;
		bool vendorTeardownFallbackRequested = false;
		bool engineTargetCreateEntered = false;
		bool relatchAdmitted = false;
		bool cleanupDeferredUntilStable = false;
	};

	struct VRRenderScalePhysicalMutationSnapshot
	{
		uint64_t epoch = 0;
		uint64_t serializationEpoch = 0;
		uint64_t chainSerial = 0;
		uint64_t startTickMs = 0;
		VRVendorRelatchPolicy::PostMutationProgressPhase progressPhase =
			VRVendorRelatchPolicy::PostMutationProgressPhase::None;
		uint64_t lastProgressTickMs = 0;
		bool emergencyAttemptConsumed = false;
		bool emergencyRecoveryRequested = false;
	};

	enum class VRVendorRuntimeLifecyclePhase : uint8_t
	{
		Inactive,
		Dirty,
		WaitingForDrain,
		Destroying,
		Creating,
		Ready,
		Failed
	};

	enum class VRVendorResourceResetResult : uint8_t
	{
		Ready,
		Pending,
		Failed,
		FailedAfterMutation
	};

	struct VRVendorRuntimeLifecycleSnapshot
	{
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		VRVendorRuntimeLifecyclePhase phase = VRVendorRuntimeLifecyclePhase::Inactive;
		uint64_t transitionEpoch = 0;
		uint32_t requestedGeneration = 0;
		uint32_t runtimeGeneration = 0;
		uint32_t stateFrame = 0;
		uint32_t attempts = 0;
		uint32_t deferrals = 0;
		uint32_t failures = 0;
		bool resourcesPresent = false;
		bool readyForContract = false;
	};

	enum class VRRenderScaleRetryKind : uint8_t
	{
		Other,
		Pressure,
		Retirement,
		Backend,
		PreMutationReadiness
	};

	enum class VRRenderScaleFailureKind : uint8_t
	{
		None,
		Unknown,
		Backend,
		OutOfMemory,
		DeviceLost
	};

	struct VRRenderScaleTransitionMetrics
	{
		bool valid = false;
		bool completed = false;
		bool superseded = false;
		uint64_t transitionEpoch = 0;
		uint64_t requestID = 0;
		uint32_t contractGeneration = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleResourceKey resources{};
		uint32_t requestedFrame = 0;
		uint32_t preparingFrame = 0;
		uint32_t applyingFrame = 0;
		uint32_t appliedFrame = 0;
		uint32_t stableFrame = 0;
		uint32_t totalFrames = 0;
		uint32_t retries = 0;
		uint32_t pressureDeferrals = 0;
		uint32_t retirementDeferrals = 0;
		uint32_t backendDeferrals = 0;
		uint32_t readinessDeferrals = 0;
		uint32_t failures = 0;
		uint32_t outOfMemoryFailures = 0;
		uint32_t deviceLostFailures = 0;
		uint32_t fidelityMismatches = 0;
		VRRenderScaleFailureKind lastFailure = VRRenderScaleFailureKind::None;
		VRRenderScaleMemoryPressure peakPressure = VRRenderScaleMemoryPressure::Unknown;
		uint64_t peakUsageBytes = 0;
		uint64_t peakSystemCommitBytes = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint64_t peakProcessPrivateUsageBytes = 0;
#endif
		uint32_t peakRetiredSets = 0;
		uint32_t memoryTrimCount = 0;
		uint32_t memoryTrimFailures = 0;
		uint32_t memoryPreRecreateDrainCount = 0;
		uint32_t memoryPreRecreateDrainFailures = 0;
	};

	inline constexpr std::size_t kVRRenderScaleTransitionMetricRetentionCapacity = 50;

	inline constexpr std::size_t kVRRenderScaleStressEventRetentionCapacity =
		(kVRRenderScaleTransitionMetricRetentionCapacity * 6) + 2;

	struct VRRenderScaleMetricsSnapshot
	{
		VRRenderScaleTransitionMetrics current{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::array<VRRenderScaleTransitionMetrics, kVRRenderScaleTransitionMetricRetentionCapacity> recent{};
		uint32_t nextIndex = 0;
		uint32_t count = 0;
#endif
	};

	enum class VRRenderScaleFidelityMismatch : uint32_t
	{
		None = 0,
		Evaluation = 1u << 0,
		Epoch = 1u << 1,
		Method = 1u << 2,
		Generation = 1u << 3,
		InputDimensions = 1u << 4,
		OutputDimensions = 1u << 5,
		EyeAsymmetry = 1u << 6
	};

	struct VRRenderScaleFidelityEyeSnapshot
	{
		uint32_t frame = 0;
		uint32_t generation = 0;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		bool evaluated = false;
		bool valid = false;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool fsrDispatchPathValid = false;
		VRRenderScaleBackendKind fsrDispatchBackend = VRRenderScaleBackendKind::None;
		bool fsrRuntimeFallback = false;
		uint64_t fsrDispatchSerial = 0;
#endif
	};

	struct VRRenderScaleFidelitySnapshot
	{
		bool active = false;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		uint32_t expectedInputWidth = 0;
		uint32_t expectedInputHeight = 0;
		uint32_t expectedOutputWidth = 0;
		uint32_t expectedOutputHeight = 0;
		uint32_t observationEyeMask = 0;
		uint32_t evaluationEyeMask = 0;
		uint32_t invariantEyeMask = 0;
		uint32_t lastMismatchMask = static_cast<uint32_t>(VRRenderScaleFidelityMismatch::None);
		uint32_t mismatchCount = 0;
		uint32_t consecutiveValidFrames = 0;
		uint32_t lastBothEyesFrame = 0;
		bool bothEyesValid = false;
		std::array<VRRenderScaleFidelityEyeSnapshot, 2> eyes{};
	};

	struct VRRenderScaleTransitionSnapshot
	{
		VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Idle;
		uint64_t targetEpoch = 0;
		uint64_t transitionStartEpoch = 0;
		uint32_t transitionStartFrame = 0;
		uint32_t stateFrame = 0;
		uint64_t revision = 0;
		VRRenderScaleProfileSnapshot requested{};
		VRRenderScaleProfileSnapshot applying{};
		VRRenderScaleProfileSnapshot applied{};
		VRRenderScaleProfileSnapshot stable{};
		VRRenderScaleRelatchPlan relatchPlan{};
		VRRenderScaleRetirementSnapshot retirement{};
		VREngineTargetRetirementSnapshot engineTargetRetirement{};
		VRRenderScaleMemorySnapshot memory{};
		VRRenderScaleMemoryTrimSnapshot memoryTrim{};
		VRRenderScalePostLoadRecoverySnapshot postLoadRecovery{};
		VRVendorRuntimeLifecycleSnapshot dlssLifecycle{};
		VRVendorRuntimeLifecycleSnapshot fsrLifecycle{};
		VRRenderScaleMetricsSnapshot metrics{};
		VRRenderScaleFidelitySnapshot fidelity{};
		VRRenderScalePresentationSnapshot presentation{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleOwnerKey desiredOwner{};
		VRRenderScaleOwnerKey physicalOwner{};
		VRRenderScaleOwnerKey presentationOwner{};
		VRRenderScalePhysicalPhase physicalPhase =
			VRRenderScalePhysicalPhase::None;
		VRRenderScalePresentationPhase presentationPhase =
			VRRenderScalePresentationPhase::Idle;
#endif
	};
}
