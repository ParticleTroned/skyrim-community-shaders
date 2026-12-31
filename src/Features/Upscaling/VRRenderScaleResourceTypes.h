#pragma once

#include "VRRenderScaleTypes.h"
#include <cstdint>

namespace UpscalingContracts
{
	enum class VRRenderScaleResourceChange : uint32_t
	{
		None = 0,
		RenderTargets = 1u << 0,
		VendorRuntime = 1u << 1,
		Presentation = 1u << 2,
		Options = 1u << 3
	};

	struct VRRenderScaleResourceKey
	{
		bool reversedDepth = false;
		double additionalDepthBytesPerPixel = 0;
		bool valid = false;
		bool active = false;
		UpscaleMethod method = UpscaleMethod::kNONE;
		VRRenderScaleBackendKind backend = VRRenderScaleBackendKind::None;
		uint32_t qualityMode = 0;
		uint32_t dlssPreset = kDLSSPresetK;
		uint32_t displayEyeWidth = 0;
		uint32_t displayEyeHeight = 0;
		uint32_t renderEyeWidth = 0;
		uint32_t renderEyeHeight = 0;
		uint32_t contextCount = 0;
		bool foveatedVendorDispatch = false;
		bool peripheryTAA = false;
	};

	struct VRRenderScaleResourceCompatibility
	{
		uint32_t changeMask = static_cast<uint32_t>(VRRenderScaleResourceChange::None);
		bool exact = false;
		bool canReuseRenderTargets = false;
		bool canReuseVendorRuntime = false;
		bool canReusePresentation = false;
	};

	enum class VRRenderScaleRelatchAction : uint32_t
	{
		None = 0,
		RecreateRenderTargets = 1u << 0,
		ResetDLSS = 1u << 1,
		ResetFSR = 1u << 2,
		RecreateFSR = 1u << 3,
		RefreshPresentation = 1u << 4,
		UpdateOptions = 1u << 5,
		RetireTransientResources = 1u << 6
	};

	enum class VRRenderScaleMemoryPressure : uint8_t
	{
		Unknown,
		Normal,
		Elevated,
		High,
		Critical
	};

	enum class VRRenderScaleSystemCommitAdmissionPolicy : uint8_t
	{
		None,
		BoundedReserve,
		DoorHandoffFixedReserve
	};

	enum class VRRenderScaleMemoryTrimReason : uint8_t
	{
		None,
		RapidRelatch,
		Pressure,
		PostLoad,
		NativeRestore
	};

	struct VRRenderScaleRelatchPlan
	{
		bool valid = false;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		UpscaleMethod previousVendorMethod = UpscaleMethod::kNONE;
		VRRenderScaleResourceKey current{};
		VRRenderScaleResourceKey target{};
		VRRenderScaleResourceCompatibility compatibility{};
		uint32_t actionMask = static_cast<uint32_t>(VRRenderScaleRelatchAction::None);
		bool reuseRenderTargets = false;
		bool reuseStableRenderTargets = false;
		bool reusePublishableInactiveRenderTargets = false;
		bool renderTargetDimensionsMatch = false;
		bool stableContractEvidenceMatches = false;
		bool stateScreenDimensionsMatch = false;
		uint64_t renderTargetMissingMask = 0;
		uint64_t renderTargetRequiredMissingMask = 0;
		uint64_t renderTargetDimensionMismatchMask = 0;
		uint64_t stableContractEvidenceBlockers = 0;
		uint32_t stateScreenWidth = 0;
		uint32_t stateScreenHeight = 0;
		bool vendorDimensionsUnchanged = false;
		bool reuseSharedSubmitResources = false;
		bool preserveDLSSResources = false;
		bool preserveFSRResources = false;
		bool reuseCompatibleFSRResources = false;
		bool preserveCompatibleFSRIntermediates = false;
		bool retainInactiveDLSSResources = false;
		bool retainWarmDLSSResources = false;
		bool retainWarmFSRResources = false;
		bool reuseWarmTargetRuntime = false;
		bool destroyDLSSResources = false;
		bool destroyFSRResources = false;
		bool recreateFSRResources = false;
		bool waitForFSRDrain = false;
		bool lowPeakNativeRestore = false;
		bool preserveStablePresentationResources = false;
		VRRenderScaleMemoryPressure memoryPressure = VRRenderScaleMemoryPressure::Unknown;
		uint64_t estimatedCurrentBytes = 0;
		uint64_t estimatedTargetBytes = 0;
		uint64_t estimatedAdditionalBytes = 0;
		uint64_t projectedAdditionalBytes = 0;
		uint64_t projectedUsageBytes = 0;
		uint64_t admissionUsageLimitBytes = 0;
		uint64_t postTrimAdmissionUsageLimitBytes = 0;
		uint64_t projectedSystemCommitAdditionalBytes = 0;
		uint64_t projectedSystemCommitBytes = 0;
		VRRenderScaleSystemCommitAdmissionPolicy systemCommitAdmissionPolicy =
			VRRenderScaleSystemCommitAdmissionPolicy::None;
		uint64_t systemCommitLimitBytes = 0;
		uint64_t systemCommitReserveBytes = 0;
		uint64_t systemCommitAdmissionLimitBytes = 0;
		bool pressureCleanupRequired = false;
		bool projectedResidencyGuardActive = false;
		bool projectedResidencyPostTrimRelaxed = false;
		bool projectedResidencyDeferred = false;
		bool systemCommitGuardActive = false;
		bool doorHandoffHardReserveOnly = false;
		bool systemCommitDeferred = false;
		bool pressureDeferred = false;
		bool emergencySystemCommitGuardActive = false;
		uint64_t emergencySystemCommitProjectionMultiplier = 0;
		uint64_t emergencySystemCommitMinimumProjectionBytes = 0;
		bool emergencySystemCommitProjectionValid = false;
		uint64_t emergencyProjectedSystemCommitAdditionalBytes = 0;
		uint64_t emergencyProjectedSystemCommitBytes = 0;
		uint64_t emergencySystemCommitReserveBytes = 0;
		uint64_t emergencySystemCommitAdmissionLimitBytes = 0;
		bool emergencySystemCommitSafe = false;
	};

	struct VRRenderScaleRetirementSnapshot
	{
		uint32_t pendingSets = 0;
		uint64_t oldestEpoch = 0;
		uint64_t newestEpoch = 0;
		uint32_t nextCleanupFrame = 0;
		bool fencePending = false;
		bool capacityBlocked = false;
	};

	struct VREngineTargetRetirementSnapshot
	{
		bool supported = false;
		bool pending = false;
		uint64_t oldestEpoch = 0;
		uint64_t newestEpoch = 0;
		uint32_t pendingGenerations = 0;
		uint32_t capturedPointerCount = 0;
		uint32_t aliasedPointerCount = 0;
		uint32_t provenPointerCount = 0;
		uint32_t retainedUnprovenPointerCount = 0;
		uint32_t replacedPointerCount = 0;
		uint32_t poisonReferenceCount = 0;
		uint32_t restoredPointerCount = 0;
		uint32_t pendingReleaseCount = 0;
		uint32_t lastReleasedPointerCount = 0;
		uint64_t totalReleasedPointerCount = 0;
		uint32_t completedCount = 0;
		uint32_t fenceFailures = 0;
		bool fencePending = false;
		bool capacityBlocked = false;
	};

	struct VRRenderScaleMemorySnapshot
	{
		bool valid = false;
		uint32_t sampleFrame = 0;
		uint64_t transitionEpoch = 0;
		uint64_t budgetBytes = 0;
		uint64_t currentUsageBytes = 0;
		uint64_t currentReservationBytes = 0;
		uint64_t availableForReservationBytes = 0;
		uint64_t headroomBytes = 0;
		double usageRatio = 0.0;
		bool systemCommitValid = false;
		uint64_t systemCommitBytes = 0;
		uint64_t systemCommitLimitBytes = 0;
		uint64_t systemCommitHeadroomBytes = 0;
		double systemCommitRatio = 0.0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		bool processPrivateUsageValid = false;
		uint64_t processPrivateUsageBytes = 0;
#endif
		VRRenderScaleMemoryPressure observedPressure = VRRenderScaleMemoryPressure::Unknown;
		VRRenderScaleMemoryPressure pressure = VRRenderScaleMemoryPressure::Unknown;
		uint32_t pressureSinceFrame = 0;
		uint32_t recoverySamples = 0;
	};

	struct VRRenderScaleMemoryTrimSnapshot
	{
		bool pending = false;
		VRRenderScaleMemoryTrimReason reason = VRRenderScaleMemoryTrimReason::None;
		uint64_t ownerEpoch = 0;
		uint32_t requestedFrame = 0;
		uint32_t completedFrame = 0;
		uint32_t fenceFailures = 0;
		uint32_t completedCount = 0;
		uint32_t failures = 0;
		bool lastSucceeded = false;
		uint32_t preRecreateDrainCount = 0;
		uint32_t preRecreateDrainFailures = 0;
		uint32_t lastOfferedResourceCount = 0;
		bool lastOfferUsedDecommit = false;
	};
}
