#include "Deferred.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRProof.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Menu.h"
#include "State.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include <Windows.h>
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <utility>

using namespace UpscalingDetail;

bool Upscaling::EnsureVRRenderScaleProviderNeutralNativeRecovery(
	const char* a_reason,
	bool a_allowSuccessor)
{
	// Keep queue and hold ownership through native admission so retirement
	// cannot invalidate the source before its successor is reserved.
	const std::scoped_lock recoveryOwnershipLock(
		perfModeRenderTargetRecreateQueueMutex,
		vrPostLoadCompositorHoldMutex);
	return EnsureVRRenderScaleProviderNeutralNativeRecoveryLocked(
		a_reason, a_allowSuccessor);
}

bool Upscaling::EnsureVRRenderScaleProviderNeutralNativeRecoveryLocked(
	const char* a_reason,
	bool a_allowSuccessor)
{
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire);
	if (serializationEpoch == 0) {
		return false;
	}
	const uint64_t inProgressEpoch =
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
			std::memory_order_acquire);
	if (inProgressEpoch != 0 &&
		inProgressEpoch == serializationEpoch &&
		(!a_allowSuccessor ||
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire))) {
		// The exact native successor has consumed its queue and may be calling
		// SetupResources from inside the creator. Do not supersede it recursively.
		return true;
	}
	if (inProgressEpoch != 0) {
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) &&
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire) == inProgressEpoch &&
			IsVRRenderScaleRecoveryOrigin(
				LoadVRUpscalingTransitionOrigin(
					pendingPerfModeRenderTargetRecreateOrigin)) &&
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_acquire) &&
			!pendingVRRenderScaleRecoverySnapshot.valid) {
			// The immutable native tuple exists but has not transferred the source
			// serialization epoch yet. It remains the exact successor.
			return true;
		}
	}

	if (ShouldDeferVRRenderScalePresentationSuccessor())
		return false;

	uint64_t existingRequestEpoch = 0;
	{
		const std::scoped_lock requestLock(
			pendingVRRenderScaleRequestMutex);
		if (pendingVRRenderScaleRequest &&
			IsVRRenderScaleRecoveryOrigin(
				pendingVRRenderScaleRequest->origin) &&
			pendingVRRenderScaleRequest->method == UpscaleMethod::kNONE &&
			!pendingVRRenderScaleRequest->renderScaleModeEnabled &&
			!pendingVRRenderScaleRequest->perfModeEnabled) {
			existingRequestEpoch =
				pendingVRRenderScaleRequest->transitionEpoch;
		}
	}
	if (existingRequestEpoch != 0) {
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) &&
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire) == existingRequestEpoch &&
			IsVRRenderScaleRecoveryOrigin(
				LoadVRUpscalingTransitionOrigin(
					pendingPerfModeRenderTargetRecreateOrigin)) &&
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_acquire) &&
			!pendingVRRenderScaleRecoverySnapshot.valid) {
			vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
				existingRequestEpoch,
				std::memory_order_release);
			return true;
		}
	}

	const auto request = QueueVRRenderScaleRequest(
		UpscaleMethod::kNONE,
		false,
		ClampQualityModeUInt(settings.qualityMode),
		ClampDLSSPresetUInt(settings.dlssPreset),
		false,
		VRUpscalingTransitionOrigin::RecoveryRelatch,
		0);
	if (!request.Accepted() || request.Deferred())
		return false;

	// Reserve the immutable provider-neutral request before replacing the
	// recovery controller/global owner. The hold lock keeps the source
	// serialization alive across this ordering, so rejection cannot strand a
	// newly published recovery without a request or physical tuple.
	const uint64_t recoveryEpoch =
		BeginVRRenderScalePostLoadRecovery();
	if (recoveryEpoch == 0)
		return false;
	pendingPostLoadRuntimeResetEpoch.store(
		recoveryEpoch,
		std::memory_order_release);

	RequestPerfModeRenderTargetRecreate(
		a_reason,
		VRUpscalingTransitionOrigin::RecoveryRelatch,
		nullptr,
		0,
		true);

	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	const bool queued = pendingPerfModeRenderTargetRecreate.load(
							std::memory_order_acquire) &&
	                    pendingPerfModeRenderTargetRecreateEpoch.load(
							std::memory_order_acquire) == request.transitionEpoch &&
	                    pendingPerfModeRenderTargetRecreateForcePhysical.load(
							std::memory_order_acquire) &&
	                    !pendingVRRenderScaleRecoverySnapshot.valid;
	if (queued) {
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
			request.transitionEpoch,
			std::memory_order_release);
	}
	return queued;
}

bool Upscaling::HasLiveVRRenderScaleProviderNeutralRecoveryWorker() const
{
	const uint64_t providerEpoch =
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
			std::memory_order_acquire);
	if (providerEpoch == 0 ||
		pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire) != providerEpoch) {
		return false;
	}
	// Apply sets in-progress before consuming pending, so publication transfers
	// between these two flags without a false idle gap.
	return pendingPerfModeRenderTargetRecreate.load(
			   std::memory_order_acquire) ||
	       perfModeRenderTargetRecreateInProgress.load(
			   std::memory_order_acquire);
}

void Upscaling::ClearVRRenderScalePreMutationNativeFallback(
	uint64_t a_expectedTransitionEpoch)
{
	uint64_t observedTransitionEpoch =
		vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
			std::memory_order_acquire);
	if (observedTransitionEpoch == 0 ||
		(a_expectedTransitionEpoch != 0 &&
			observedTransitionEpoch != a_expectedTransitionEpoch)) {
		return;
	}
	if (!vrRenderScalePreMutationNativeFallbackTransitionEpoch.compare_exchange_strong(
			observedTransitionEpoch,
			0,
			std::memory_order_acq_rel,
			std::memory_order_acquire)) {
		return;
	}
	// The transition epoch is the sole publication authority. Leave the inactive
	// payload untouched: zeroing it after the CAS could race a newer publisher and
	// erase that publisher's already-complete tuple. The next publisher overwrites
	// every payload field before releasing its nonzero transition epoch.
}

bool Upscaling::PromoteVRRenderScalePreMutationToNativeRecovery(
	uint64_t a_expectedHoldEpoch,
	uint64_t a_expectedLoadingSerial,
	uint64_t a_supersededTransitionEpoch,
	uint64_t a_supersededRecoveryEpoch,
	const char* a_reason)
{
	if (a_supersededTransitionEpoch == 0 ||
		a_supersededRecoveryEpoch == 0) {
		return false;
	}

	// Apply already owns the recursive queue in the deadline path. Retain queue
	// and compositor ownership across the successor publication so neither a new
	// physical worker nor a hold reset can split this one-shot handoff.
	const std::scoped_lock promotionLock(
		perfModeRenderTargetRecreateQueueMutex,
		vrPostLoadCompositorHoldMutex);
	VRRenderScaleProfileSnapshot supersededProfile{};
	{
		const std::scoped_lock exactOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex,
			vrRenderScalePhysicalMutationMutex,
			vrRenderScaleTransitionControllerMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		const auto& controller = vrRenderScaleTransitionController;
		const auto& recovery = controller.postLoadRecovery;
		const auto* transitionOwner =
			controller.applying.valid &&
					controller.applying.transitionEpoch ==
						a_supersededTransitionEpoch ?
				std::addressof(controller.applying) :
			controller.requested.valid &&
					controller.requested.transitionEpoch ==
						a_supersededTransitionEpoch ?
				std::addressof(controller.requested) :
				nullptr;
		const bool presentationOwnerRequired = a_expectedHoldEpoch != 0;
		if ((presentationOwnerRequired &&
				!VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
					a_expectedHoldEpoch,
					vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed),
					a_expectedLoadingSerial,
					currentLoadingSerial)) ||
			vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_relaxed) != 0 ||
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_relaxed) != 0 ||
			controller.targetEpoch != a_supersededTransitionEpoch ||
			!transitionOwner ||
			!VRVendorRelatchPolicy::CanClaimPostLoadRecoveryStableFallback({
				.recoveryActive = recovery.active,
				.physicalMutationStarted = recovery.engineTargetCreateEntered,
				.recoveryEpoch = recovery.recoveryEpoch,
				.expectedRecoveryEpoch = a_supersededRecoveryEpoch,
				.transitionEpoch = recovery.transitionEpoch,
				.expectedTransitionEpoch = a_supersededTransitionEpoch,
				.loadingSerial = recovery.loadingSerial,
				.currentLoadingSerial = currentLoadingSerial,
			})) {
			return false;
		}
		supersededProfile = *transitionOwner;
	}

	// Block ordinary request publication during the small controller handoff.
	// QueueVRRenderScaleRequest treats this reservation like physical recovery and
	// places any racing user/API profile in the existing latest-wins replay slot.
	vrRenderScalePreMutationNativeFallbackAdmissionActive.store(
		true,
		std::memory_order_release);
	ScopeExit clearAdmission([&]() {
		vrRenderScalePreMutationNativeFallbackAdmissionActive.store(
			false,
			std::memory_order_release);
	});

	{
		std::scoped_lock requestLock(pendingVRRenderScaleRequestMutex);
		if (pendingVRRenderScaleRequest) {
			(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(
				*pendingVRRenderScaleRequest);
			pendingVRRenderScaleRequest.reset();
		}
		const bool deferredRequestIsNewer =
			deferredVRRenderScaleRequestAfterPhysicalRecovery &&
			deferredVRRenderScaleRequestAfterPhysicalRecovery->requestID >
				supersededProfile.requestID;
		if (!deferredRequestIsNewer) {
			VRRenderScaleDesiredProfile replay{};
			replay.pending = true;
			replay.method = supersededProfile.method;
			replay.qualityMode = supersededProfile.qualityMode;
			replay.renderScaleModePreference = supersededProfile.renderScaleModePreference;
			replay.renderScaleModeEnabled =
				supersededProfile.renderScaleModeEnabled;
			replay.dlssPreset = supersededProfile.dlssPreset;
			replay.perfModeEnabled = supersededProfile.perfModeEnabled;
			replay.fsr4RuntimeEnabled = supersededProfile.fsr4RuntimeEnabled;
			replay.dlssSharpener = supersededProfile.dlssSharpener;
			replay.dlssSharpness = supersededProfile.dlssSharpness;
			replay.fsrSharpness = supersededProfile.fsrSharpness;
			replay.requestID = nextVRRenderScaleRequestID.fetch_add(
				1,
				std::memory_order_acq_rel);
			if (replay.requestID == 0) {
				replay.requestID = nextVRRenderScaleRequestID.fetch_add(
					1,
					std::memory_order_acq_rel);
			}
			replay.transitionEpoch = AllocateVRRenderScaleTransitionEpoch();
			replay.preparationOptionsGeneration =
				AllocateVRRenderScalePreparationOptionsGeneration();
			replay.queuedFrame = globals::state ?
			                         std::max(globals::state->frameCount, 1u) :
			                         supersededProfile.queuedFrame;
			replay.origin = supersededProfile.origin;
			replay.directMenuEdit = supersededProfile.directMenuEdit;
			replay.stabilizerDoorHandoff =
				supersededProfile.stabilizerDoorHandoff;
			replay.stabilizerDoorHandoffSerial =
				supersededProfile.stabilizerDoorHandoffSerial;
			(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(replay);
		}
	}

	const auto request = QueueVRRenderScaleRequest(
		UpscaleMethod::kNONE,
		false,
		ClampQualityModeUInt(settings.qualityMode),
		ClampDLSSPresetUInt(settings.dlssPreset),
		false,
		VRUpscalingTransitionOrigin::RecoveryRelatch,
		0);
	if (!request.Accepted() || request.Deferred())
		return false;

	const uint64_t recoveryEpoch = BeginVRRenderScalePostLoadRecovery();
	if (recoveryEpoch == 0)
		return false;
	pendingPostLoadRuntimeResetEpoch.store(
		recoveryEpoch,
		std::memory_order_release);
	postLoadRuntimeResetPending.store(true, std::memory_order_release);
	RequestPerfModeRenderTargetRecreate(
		a_reason,
		VRUpscalingTransitionOrigin::RecoveryRelatch,
		nullptr,
		0,
		true);

	const bool queued =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) &&
		pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire) == request.transitionEpoch &&
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
			std::memory_order_acquire) == recoveryEpoch &&
		pendingPerfModeRenderTargetRecreateForcePhysical.load(
			std::memory_order_acquire) &&
		!pendingVRRenderScaleRecoverySnapshot.valid;
	if (!queued)
		return false;

	// Publish the provider-neutral worker before its optional deadline-waiver
	// tuple. Consumers may safely treat this marker alone as an ordinary gated
	// native recovery; the transition epoch below is the stronger fast-path
	// authority and must therefore become visible last.
	vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
		request.transitionEpoch,
		std::memory_order_release);

	bool exactPreMutationOwner = false;
	{
		const std::scoped_lock exactOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex,
			vrRenderScalePhysicalMutationMutex,
			vrRenderScaleTransitionControllerMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		const auto& controller = vrRenderScaleTransitionController;
		const auto& recovery = controller.postLoadRecovery;
		exactPreMutationOwner =
			a_expectedHoldEpoch != 0 &&
			VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
				a_expectedHoldEpoch,
				vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed),
				a_expectedLoadingSerial,
				currentLoadingSerial) &&
			vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_relaxed) == 0 &&
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_relaxed) == 0 &&
			controller.targetEpoch == request.transitionEpoch &&
			recovery.active &&
			!recovery.engineTargetCreateEntered &&
			recovery.recoveryEpoch == recoveryEpoch &&
			recovery.transitionEpoch == request.transitionEpoch &&
			recovery.loadingSerial == currentLoadingSerial;
		// Every successfully queued provider-neutral worker owns the absolute
		// pre-creator clock. Both an exact surviving hold/menu tuple and a raced
		// generation now receive the recoverable-state ceiling; debugger wall time
		// is treated separately by the watchdog.
		vrRenderScalePreMutationNativeFallbackHoldEpoch.store(
			exactPreMutationOwner ? a_expectedHoldEpoch : 0,
			std::memory_order_relaxed);
		vrRenderScalePreMutationNativeFallbackLoadingSerial.store(
			exactPreMutationOwner ? a_expectedLoadingSerial : 0,
			std::memory_order_relaxed);
		vrRenderScalePreMutationNativeFallbackRecoveryEpoch.store(
			recoveryEpoch,
			std::memory_order_relaxed);
		vrRenderScalePreMutationNativeFallbackStartTickMs.store(
			std::max<uint64_t>(::GetTickCount64(), 1u),
			std::memory_order_relaxed);
		// Publish the complete immutable tuple last.
		vrRenderScalePreMutationNativeFallbackTransitionEpoch.store(
			request.transitionEpoch,
			std::memory_order_release);
	}

	// The physical worker carries a local native override whether or not the
	// original hold generation survived publication. Remove only its synthetic
	// desired-settings request so user-visible fidelity settings remain intact.
	{
		std::scoped_lock requestLock(pendingVRRenderScaleRequestMutex);
		if (pendingVRRenderScaleRequest &&
			pendingVRRenderScaleRequest->requestID == request.requestID &&
			pendingVRRenderScaleRequest->transitionEpoch == request.transitionEpoch) {
			pendingVRRenderScaleRequest.reset();
		}
	}

	logger::warn(
		"[VRRenderScale][PostLoad] Promoted expired pre-mutation fallback to {} provider-neutral native recovery epoch={} recoveryEpoch={} holdEpoch={} loadingSerial={}; the superseded fidelity profile is deferred for replay.",
		exactPreMutationOwner ? "an exact internal" : "an absolute-deadline internal",
		request.transitionEpoch,
		recoveryEpoch,
		a_expectedHoldEpoch,
		a_expectedLoadingSerial);
	return true;
}

void Upscaling::ServiceVRRenderScalePreMutationNativeFallbackWatchdog(
	const char* a_context)
{
	const uint64_t transitionEpoch =
		vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
			std::memory_order_acquire);
	if (transitionEpoch == 0)
		return;

	const uint64_t holdEpoch =
		vrRenderScalePreMutationNativeFallbackHoldEpoch.load(
			std::memory_order_acquire);
	const uint64_t loadingSerial =
		vrRenderScalePreMutationNativeFallbackLoadingSerial.load(
			std::memory_order_acquire);
	const uint64_t publishedStartTickMs =
		vrRenderScalePreMutationNativeFallbackStartTickMs.load(
			std::memory_order_acquire);
	// Once creator entry publishes the physical chain, its progress-sensitive
	// watchdog owns convergence. The same mandatory worker retains a 15 s
	// pre-creator bound for each exact closed LoadingMenu generation while it
	// returns to ordinary safe-point gates; an attached debugger receives the
	// provisional 120 s recoverable-state ceiling. Time under a physically owned
	// load is never charged.
	if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0) {
		ClearVRRenderScalePreMutationNativeFallback(transitionEpoch);
		return;
	}
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
	const bool currentLoadingSerialOpen =
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire);
	const uint64_t currentLoadingCloseTickMs =
		g_vrLoadingTransitionCloseTickMs.load(std::memory_order_acquire);
	const uint64_t effectiveStartTickMs =
		VRVendorRelatchPolicy::SelectPreMutationNativeFallbackStartTick({
			.fallbackLoadingSerial = loadingSerial,
			.currentLoadingSerial = currentLoadingSerial,
			.fallbackStartTickMs = publishedStartTickMs,
			.currentLoadingCloseTickMs = currentLoadingCloseTickMs,
			.currentLoadingSerialOpen = currentLoadingSerialOpen,
		});
	// A newer real LoadingMenu owns renderer mutation. Its serial transfers the
	// longer budget to the authoritative close edge; a zero close tick means that
	// the close transaction has not been completely published yet.
	if (effectiveStartTickMs == 0 && currentLoadingSerialOpen) {
		return;
	}
	const bool sameDeadlineGeneration =
		vrPostLoadCompositorDeadlineFallbackHoldEpoch.load(
			std::memory_order_acquire) == holdEpoch &&
		vrPostLoadCompositorDeadlineFallbackLoadingSerial.load(
			std::memory_order_acquire) == loadingSerial &&
		VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
			holdEpoch,
			vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire),
			loadingSerial,
			currentLoadingSerial);
	const uint64_t terminalDeadlineMs =
		::IsDebuggerPresent() != FALSE ?
			kVRRenderScaleRecoverableDebuggerDeadlineMilliseconds :
		sameDeadlineGeneration ?
			kVRRenderScalePreMutationNativeFallbackSameGenerationDeadlineMilliseconds :
			kVRRenderScalePreMutationNativeFallbackAbsoluteDeadlineMilliseconds;
	const uint64_t currentTickMs = ::GetTickCount64();
	if (effectiveStartTickMs != 0 &&
		!VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
			effectiveStartTickMs,
			currentTickMs,
			terminalDeadlineMs)) {
		return;
	}

	bool releasedExpiredPresentationOwner = false;
	{
		const std::scoped_lock exactOwnerLock(
			perfModeRenderTargetRecreateQueueMutex,
			pendingVRRenderScaleRequestMutex,
			vrPostLoadCompositorHoldMutex,
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex,
			vrRenderScalePhysicalMutationMutex,
			vrRenderScaleTransitionControllerMutex);
		if (vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
				std::memory_order_relaxed) != transitionEpoch) {
			return;
		}
		// Adoption republishes the same physical transition token with a new loading
		// owner. Reload its complete payload only after acquiring the queue so an
		// outer stale read cannot shorten the transferred generation's deadline.
		const uint64_t exactHoldEpoch =
			vrRenderScalePreMutationNativeFallbackHoldEpoch.load(
				std::memory_order_relaxed);
		const uint64_t exactLoadingSerial =
			vrRenderScalePreMutationNativeFallbackLoadingSerial.load(
				std::memory_order_relaxed);
		const uint64_t exactPublishedStartTickMs =
			vrRenderScalePreMutationNativeFallbackStartTickMs.load(
				std::memory_order_relaxed);
		if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_relaxed) != 0 ||
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_relaxed) != 0) {
			ClearVRRenderScalePreMutationNativeFallback(transitionEpoch);
			return;
		}
		const uint64_t exactCurrentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		const bool exactCurrentLoadingSerialOpen =
			g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed);
		const uint64_t exactCurrentLoadingCloseTickMs =
			g_vrLoadingTransitionCloseTickMs.load(std::memory_order_relaxed);
		const uint64_t exactEffectiveStartTickMs =
			VRVendorRelatchPolicy::SelectPreMutationNativeFallbackStartTick({
				.fallbackLoadingSerial = exactLoadingSerial,
				.currentLoadingSerial = exactCurrentLoadingSerial,
				.fallbackStartTickMs = exactPublishedStartTickMs,
				.currentLoadingCloseTickMs = exactCurrentLoadingCloseTickMs,
				.currentLoadingSerialOpen = exactCurrentLoadingSerialOpen,
			});
		if (exactEffectiveStartTickMs == 0 && exactCurrentLoadingSerialOpen) {
			return;
		}
		const bool initializeClosedGenerationClock =
			exactEffectiveStartTickMs == 0 &&
			exactCurrentLoadingSerial != 0 &&
			exactCurrentLoadingSerial != exactLoadingSerial;
		const bool desiredRequestCompatible =
			!pendingVRRenderScaleRequest ||
			pendingVRRenderScaleRequest->transitionEpoch == transitionEpoch;
		const bool sameDeadlineGenerationStillOwned =
			vrPostLoadCompositorDeadlineFallbackHoldEpoch.load(
				std::memory_order_relaxed) == exactHoldEpoch &&
			vrPostLoadCompositorDeadlineFallbackLoadingSerial.load(
				std::memory_order_relaxed) == exactLoadingSerial &&
			VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
				exactHoldEpoch,
				vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed),
				exactLoadingSerial,
				exactCurrentLoadingSerial);
		const bool exactWorkerStillOwned =
			vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
				std::memory_order_relaxed) == transitionEpoch &&
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_relaxed) == transitionEpoch &&
			(pendingPerfModeRenderTargetRecreate.load(
				 std::memory_order_relaxed) ||
				perfModeRenderTargetRecreateInProgress.load(
					std::memory_order_relaxed)) &&
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_relaxed) &&
			!pendingVRRenderScaleRecoverySnapshot.valid &&
			IsVRRenderScaleRecoveryOrigin(LoadVRUpscalingTransitionOrigin(
				pendingPerfModeRenderTargetRecreateOrigin)) &&
			desiredRequestCompatible &&
			vrRenderScaleTransitionController.targetEpoch == transitionEpoch;
		if (!exactWorkerStillOwned) {
			ClearVRRenderScalePreMutationNativeFallback(transitionEpoch);
			return;
		}
		if (initializeClosedGenerationClock) {
			// Serial-close publication is authoritative even if shutdown/startup state
			// made its diagnostic close tick unavailable. Initialize this generation
			// once under the complete owner transaction so zero can never become an
			// unbounded waiver and repeated service cannot move the clock.
			uint64_t expectedFallbackEpoch = transitionEpoch;
			if (!vrRenderScalePreMutationNativeFallbackTransitionEpoch
					.compare_exchange_strong(
						expectedFallbackEpoch,
						0,
						std::memory_order_acq_rel,
						std::memory_order_relaxed)) {
				return;
			}
			vrRenderScalePreMutationNativeFallbackHoldEpoch.store(
				0,
				std::memory_order_relaxed);
			vrRenderScalePreMutationNativeFallbackLoadingSerial.store(
				exactCurrentLoadingSerial,
				std::memory_order_relaxed);
			vrRenderScalePreMutationNativeFallbackStartTickMs.store(
				std::max<uint64_t>(::GetTickCount64(), 1u),
				std::memory_order_relaxed);
			vrRenderScalePreMutationNativeFallbackTransitionEpoch.store(
				transitionEpoch,
				std::memory_order_release);
			return;
		}
		const uint64_t exactTerminalDeadlineMs =
			::IsDebuggerPresent() != FALSE ?
				kVRRenderScaleRecoverableDebuggerDeadlineMilliseconds :
			sameDeadlineGenerationStillOwned ?
				kVRRenderScalePreMutationNativeFallbackSameGenerationDeadlineMilliseconds :
				kVRRenderScalePreMutationNativeFallbackAbsoluteDeadlineMilliseconds;
		if (exactEffectiveStartTickMs != 0 &&
			!VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
				exactEffectiveStartTickMs,
				::GetTickCount64(),
				exactTerminalDeadlineMs)) {
			return;
		}
		ClearVRRenderScalePreMutationNativeFallback(transitionEpoch);
		releasedExpiredPresentationOwner = true;
	}

	if (releasedExpiredPresentationOwner) {
		// No physical boundary was crossed. A scheduling timeout cannot prove an
		// unsafe resource table and therefore cannot authorize process termination.
		// Drop only the expired cover/deadline owner; the queued desired intent and
		// provider-neutral worker remain eligible for a later safe point.
		ResetVRPostLoadCompositorHold();
		logger::error(
			"[VRRenderScale] Released expired pre-mutation presentation owner without terminating. epoch={} context={}; desired recovery remains queued.",
			transitionEpoch,
			a_context && *a_context ?
				a_context :
				"pre-mutation native fallback watchdog");
	}
}

uint64_t Upscaling::BeginVRRenderScalePostLoadRecoveryLocked(
	uint64_t a_currentLoadingSerial,
	uint32_t a_frame)
{
	const auto memory = vrRenderScaleTransitionController.memory;
	auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
	const uint64_t unresolvedPhysicalMutationEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_relaxed);
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_relaxed);
	const uint64_t postMutationOwnerEpoch =
		unresolvedPhysicalMutationEpoch != 0 ?
			unresolvedPhysicalMutationEpoch :
			serializationEpoch;
	if (ShouldDeferVRRenderScalePresentationSuccessor())
		return recovery.recoveryEpoch;

	if (postMutationOwnerEpoch != 0) {
		// A new load may begin while a previous physical generation is still
		// converging, including after coherent physical publication but before
		// controller/presentation retirement. The serialization owner is
		// authoritative for that complete chain; reconstruct it without touching
		// the original wall-clock budget.
		const bool exactActiveOwner =
			recovery.active &&
			recovery.engineTargetCreateEntered &&
			recovery.recoveryEpoch != 0 &&
			recovery.transitionEpoch == postMutationOwnerEpoch &&
			recovery.loadingSerial == a_currentLoadingSerial;
		if (exactActiveOwner)
			return recovery.recoveryEpoch;
	}
	if (recovery.cleanupDeferredUntilStable &&
		recovery.recoveryEpoch != 0) {
		uint64_t expectedDeferredEpoch = recovery.recoveryEpoch;
		deferredVRRenderScalePostLoadRecoveryEpoch.compare_exchange_strong(
			expectedDeferredEpoch,
			0,
			std::memory_order_acq_rel);
	}

	uint64_t recoveryEpoch =
		nextVRRenderScalePostLoadRecoveryEpoch.fetch_add(
			1,
			std::memory_order_acq_rel);
	if (recoveryEpoch == 0) {
		recoveryEpoch =
			nextVRRenderScalePostLoadRecoveryEpoch.fetch_add(
				1,
				std::memory_order_acq_rel);
	}
	recovery = {};
	recovery.active = true;
	recovery.recoveryEpoch = recoveryEpoch;
	recovery.transitionEpoch = postMutationOwnerEpoch;
	recovery.engineTargetCreateEntered = postMutationOwnerEpoch != 0;
	recovery.loadingSerial = a_currentLoadingSerial;
	recovery.startFrame = a_frame;
	recovery.baselineUsageBytes = memory.currentUsageBytes;
	recovery.peakUsageBytes = memory.currentUsageBytes;
	recovery.baselineSystemCommitBytes = memory.systemCommitBytes;
	recovery.peakSystemCommitBytes = memory.systemCommitBytes;
#ifdef DEVBENCH_BRIDGE_ENABLED
	recovery.baselineProcessPrivateUsageBytes = memory.processPrivateUsageBytes;
	recovery.peakProcessPrivateUsageBytes = memory.processPrivateUsageBytes;
#endif
	recovery.peakPressure = memory.pressure;
	++vrRenderScaleTransitionController.revision;
	return recoveryEpoch;
}

uint64_t Upscaling::BeginVRRenderScalePostLoadRecovery()
{
	const uint32_t frame =
		globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	const std::scoped_lock ownerLock(
		perfModeRenderTargetRecreateQueueMutex,
		g_vrLoadingMenuGateReconciliationMutex,
		g_vrLoadingTransitionSerialMutex);
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	const std::scoped_lock physicalLock(
		vrRenderScalePhysicalMutationMutex);
	const std::scoped_lock controllerLock(
		vrRenderScaleTransitionControllerMutex);
	return BeginVRRenderScalePostLoadRecoveryLocked(
		currentLoadingSerial,
		frame);
}

void Upscaling::PrepareVRRenderScalePostLoadRecovery(uint64_t a_recoveryEpoch)
{
	if (a_recoveryEpoch == 0)
		return;
	// LoadingMenu owns renderer mutation. Enforce the direct owner at the physical
	// cleanup entry because the broader Stabilizer handoff state can lag an event
	// edge by one render callback.
	if (IsLoadingMenuPhysicallyOpen())
		return;

	// Keep load ownership through cleanup; nested readiness queries borrow
	// only this thread's held serial lock without weakening menu-edge exclusion.
	std::unique_lock queueLock(perfModeRenderTargetRecreateQueueMutex, std::defer_lock);
	std::unique_lock loadingGateLock(g_vrLoadingMenuGateReconciliationMutex, std::defer_lock);
	std::unique_lock loadingSerialLock(g_vrLoadingTransitionSerialMutex, std::defer_lock);
	std::lock(queueLock, loadingGateLock, loadingSerialLock);
	const ScopedVRLoadingSerialReadOwner loadingSerialReadOwner(loadingSerialLock);
	if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
		IsLoadingMenuContextActive()) {
		return;
	}
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);

	bool active = false;
	bool cleanupArmed = false;
	bool trimArmed = false;
	bool preserveActiveIntermediates = false;
	uint64_t transitionEpoch = 0;
	VRRenderScaleProfileSnapshot stableProfile{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const auto& controller = vrRenderScaleTransitionController;
		const auto& recovery = controller.postLoadRecovery;
		active =
			recovery.active &&
			recovery.recoveryEpoch == a_recoveryEpoch &&
			recovery.loadingSerial == currentLoadingSerial;
		cleanupArmed = recovery.cleanupArmed;
		trimArmed = recovery.trimArmed;
		transitionEpoch = recovery.transitionEpoch;
		stableProfile = controller.stable;
	}
	if (!active)
		return;
	preserveActiveIntermediates =
		HasTruthfulStableVRVendorResources(stableProfile);

	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	if (!IsVRRenderScaleMemoryReliefActive()) {
		vrRenderScaleMemoryReliefEndFrame.store(frame + kVRRenderScaleMemoryReliefFrames, std::memory_order_release);
		vrRenderScaleMemoryReliefCleanEyeMask.store(0, std::memory_order_release);
		vrRenderScaleMemoryReliefLogged.store(false, std::memory_order_release);
	}

	if (!cleanupArmed && CanAdmitVRIntermediateRetirement(transitionEpoch)) {
		ApplyVRRenderScaleMemoryReliefTransitionCleanup(
			"post-load recovery",
			preserveActiveIntermediates);
		cleanupArmed = true;
	}
	ServiceVRIntermediateTextureCleanup(true);
	if (!trimArmed) {
		trimArmed = ArmVRRenderScaleMemoryTrim(a_recoveryEpoch, VRRenderScaleMemoryTrimReason::PostLoad);
	}
	if (HasPendingVRRenderScaleMemoryTrim())
		ServiceVRRenderScaleMemoryTrim("post-load recovery");
	SampleVRRenderScaleMemory(true, "post-load recovery");

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
	if (!recovery.active ||
		recovery.recoveryEpoch != a_recoveryEpoch ||
		recovery.loadingSerial != currentLoadingSerial) {
		return;
	}
	// Start the absolute recovery deadline on the first post-loading cleanup
	// service, before any cleanup/fence can drain. Time spent while LoadingMenu
	// still owns renderer mutation is deliberately excluded.
	if (recovery.admissionWaitStartFrame == 0)
		recovery.admissionWaitStartFrame = frame;
	recovery.cleanupArmed = cleanupArmed;
	recovery.trimArmed = recovery.trimArmed || trimArmed;
	const auto& trim = vrRenderScaleTransitionController.memoryTrim;
	if (recovery.trimArmed &&
		!trim.pending &&
		trim.reason == VRRenderScaleMemoryTrimReason::PostLoad &&
		trim.ownerEpoch == a_recoveryEpoch) {
		recovery.trimCompleted = true;
		recovery.trimSucceeded = trim.lastSucceeded;
	}
	recovery.cleanupDrained =
		cleanupArmed &&
		!HasPendingVRIntermediateTextureCleanup() &&
		recovery.trimCompleted;
	++vrRenderScaleTransitionController.revision;
}

bool Upscaling::CanAdmitVRRenderScalePostLoadRecoveryRelatch(
	uint64_t& a_recoveryEpoch,
	uint64_t a_transitionEpoch)
{
	PrepareVRRenderScalePostLoadRecovery(a_recoveryEpoch);
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	const uint32_t requiredSettledSamples = kVRRenderScalePostLoadMemorySettleSamples;
	bool admitted = false;
	bool staleOwner = false;
	uint64_t currentOwnerRecoveryEpoch = 0;
	VRRenderScalePostLoadRecoverySnapshot recoverySnapshot{};
	VRRenderScaleMemorySnapshot memorySnapshot{};
	{
		const std::scoped_lock ownerLock(
			perfModeRenderTargetRecreateQueueMutex,
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex,
			vrRenderScalePhysicalMutationMutex);
		if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
			IsLoadingMenuContextActive()) {
			return false;
		}
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		const uint64_t serializationEpoch =
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_relaxed);
		const auto selectOwnerAction = [&](uint64_t a_expectedRecoveryEpoch) {
			return VRVendorRelatchPolicy::SelectPostLoadRecoveryRelatchOwnerAction({
				.recoveryActive = recovery.active,
				.physicalMutationStarted = recovery.engineTargetCreateEntered,
				.recoveryEpoch = recovery.recoveryEpoch,
				.expectedRecoveryEpoch = a_expectedRecoveryEpoch,
				.transitionEpoch = recovery.transitionEpoch,
				.targetTransitionEpoch = a_transitionEpoch,
				.serializationEpoch = serializationEpoch,
				.loadingSerial = recovery.loadingSerial,
				.currentLoadingSerial = currentLoadingSerial,
			});
		};
		const auto ownerAction = selectOwnerAction(a_recoveryEpoch);
		if (ownerAction ==
			VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::RejectStale) {
			staleOwner = true;
			// Adopt a different exact live recovery owner, but never preserve an
			// internally inconsistent owner: Begin will reconstruct that case from
			// the immutable physical serialization source on the retry below.
			if (recovery.recoveryEpoch != 0 &&
				selectOwnerAction(recovery.recoveryEpoch) !=
					VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::RejectStale) {
				currentOwnerRecoveryEpoch = recovery.recoveryEpoch;
			}
		} else {
			if (ownerAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::BindTarget) {
				recovery.transitionEpoch = a_transitionEpoch;
			}
			// EvaluateTransferSource deliberately leaves recovery.transitionEpoch
			// unchanged. The queue consumer atomically transfers the serialization
			// owner and recovery transition after this preview admits the successor.
			const auto& memory = vrRenderScaleTransitionController.memory;
			const uint64_t systemCommitAdmissionLimit =
				GetVRRenderScaleSystemCommitAdmissionLimit(memory.systemCommitLimitBytes);
			const bool systemCommitSettled =
				memory.systemCommitValid &&
				systemCommitAdmissionLimit != 0 &&
				memory.systemCommitBytes < systemCommitAdmissionLimit;
			const bool pressureSettled =
				memory.valid &&
				memory.sampleFrame == frame &&
				(memory.pressure == VRRenderScaleMemoryPressure::Normal ||
					memory.pressure == VRRenderScaleMemoryPressure::Elevated);
			const bool memorySettled =
				pressureSettled &&
				memory.systemCommitValid &&
				systemCommitSettled;
			if (recovery.cleanupDrained && memorySettled) {
				if (recovery.firstSettledFrame == 0)
					recovery.firstSettledFrame = frame;
				// Relatch admission is polled after a deliberate frame delay. Consecutive
				// samples therefore mean fresh successful polls, not adjacent game frames.
				if (recovery.lastSettledFrame != frame) {
					recovery.settledSamples = std::min(
						recovery.settledSamples + 1u,
						requiredSettledSamples);
					recovery.lastSettledFrame = frame;
				}
			} else {
				recovery.settledSamples = 0;
				recovery.lastSettledFrame = 0;
			}
			const auto settleAction =
				VRVendorRelatchPolicy::SelectPostLoadRecoverySettleAction({
					.cleanupDrained = recovery.cleanupDrained,
					.currentFrame = frame,
					// The deadline begins on the first post-loading cleanup service and
					// cannot be restarted or hidden by cleanup/fence stalls.
					.admissionWaitStartFrame = recovery.admissionWaitStartFrame,
					.settledSamples = recovery.settledSamples,
					.requiredSettledSamples = requiredSettledSamples,
					.timeoutFrames = kVRRenderScalePostLoadMemorySettleTimeoutFrames,
				});
			recovery.settleDeadlineExpired =
				settleAction == VRVendorRelatchPolicy::PostLoadRecoverySettleAction::EvaluateDeadlineOnce;
			recovery.settleTimeoutUsed = recovery.settleDeadlineExpired;
			admitted =
				settleAction == VRVendorRelatchPolicy::PostLoadRecoverySettleAction::UseSettledSamples ||
				recovery.settleDeadlineExpired;
			recovery.relatchAdmitted = admitted;
			recoverySnapshot = recovery;
			memorySnapshot = memory;
			++vrRenderScaleTransitionController.revision;
		}
	}

	if (staleOwner) {
		const uint64_t previousRecoveryEpoch = a_recoveryEpoch;
		uint64_t replacementRecoveryEpoch = currentOwnerRecoveryEpoch;
		if (replacementRecoveryEpoch == 0)
			replacementRecoveryEpoch = BeginVRRenderScalePostLoadRecovery();
		if (replacementRecoveryEpoch != 0) {
			const std::scoped_lock queueLock(
				perfModeRenderTargetRecreateQueueMutex);
			a_recoveryEpoch = replacementRecoveryEpoch;
			if (pendingPerfModeRenderTargetRecreateEpoch.load(
					std::memory_order_acquire) == a_transitionEpoch &&
				pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
					std::memory_order_acquire) == previousRecoveryEpoch) {
				pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
					replacementRecoveryEpoch,
					std::memory_order_release);
			}
			uint64_t expectedGlobalRecoveryEpoch = previousRecoveryEpoch;
			(void)pendingPostLoadRuntimeResetEpoch.compare_exchange_strong(
				expectedGlobalRecoveryEpoch,
				replacementRecoveryEpoch,
				std::memory_order_acq_rel,
				std::memory_order_acquire);
			logger::debug(
				"[VRRenderScale][PostLoad] Replaced stale recovery owner {} with {} for transitionEpoch={}.",
				previousRecoveryEpoch,
				replacementRecoveryEpoch,
				a_transitionEpoch);
		}
		return false;
	}

	if (!admitted && ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][PostLoad] Waiting recoveryEpoch={} transitionEpoch={} cleanupArmed={} cleanupDrained={} trimArmed={} trimCompleted={} trimSucceeded={} pressure={} systemCommit={}MiB systemHeadroom={}MiB settledSamples={}/{} waitAge={} firstSettledAge={} timeoutUsed={} peak={}MiB peakSystemCommit={}MiB",
			a_recoveryEpoch,
			a_transitionEpoch,
			BoolText(recoverySnapshot.cleanupArmed),
			BoolText(recoverySnapshot.cleanupDrained),
			BoolText(recoverySnapshot.trimArmed),
			BoolText(recoverySnapshot.trimCompleted),
			BoolText(recoverySnapshot.trimSucceeded),
			GetVRRenderScaleMemoryPressureName(memorySnapshot.pressure),
			memorySnapshot.systemCommitBytes / kVRRenderScaleMiB,
			memorySnapshot.systemCommitHeadroomBytes / kVRRenderScaleMiB,
			recoverySnapshot.settledSamples,
			requiredSettledSamples,
			recoverySnapshot.admissionWaitStartFrame != 0 ? frame - recoverySnapshot.admissionWaitStartFrame : 0u,
			recoverySnapshot.firstSettledFrame != 0 ? frame - recoverySnapshot.firstSettledFrame : 0u,
			BoolText(recoverySnapshot.settleTimeoutUsed),
			recoverySnapshot.peakUsageBytes / kVRRenderScaleMiB,
			recoverySnapshot.peakSystemCommitBytes / kVRRenderScaleMiB);
	}
	if (!admitted) {
		RecordVRRenderScaleTransitionRetry(
			recoverySnapshot.cleanupDrained ? VRRenderScaleRetryKind::Pressure : VRRenderScaleRetryKind::Retirement
#ifdef DEVBENCH_BRIDGE_ENABLED
			,
			recoverySnapshot.cleanupDrained ? "post_load_memory_settle" : "post_load_cleanup_drain"
#endif
		);
	}
	return admitted;
}

void Upscaling::DeferVRRenderScalePostLoadRecoveryUntilStable(
	uint64_t a_recoveryEpoch,
	uint64_t a_transitionEpoch)
{
	if (a_transitionEpoch == 0)
		return;

	auto recoveryEpochUsable = [&](uint64_t a_epoch) {
		if (a_epoch == 0)
			return false;
		const std::scoped_lock ownerLock(
			perfModeRenderTargetRecreateQueueMutex,
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
			IsLoadingMenuContextActive()) {
			return false;
		}
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		const auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		return recovery.active &&
		       recovery.recoveryEpoch == a_epoch &&
		       recovery.loadingSerial == currentLoadingSerial;
	};

	uint64_t recoveryEpoch = a_recoveryEpoch;
	if (!recoveryEpochUsable(recoveryEpoch))
		recoveryEpoch = BeginVRRenderScalePostLoadRecovery();

	{
		const std::scoped_lock ownerLock(
			perfModeRenderTargetRecreateQueueMutex,
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
			IsLoadingMenuContextActive()) {
			return;
		}
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (!recovery.active ||
			recovery.recoveryEpoch != recoveryEpoch ||
			recovery.loadingSerial != currentLoadingSerial) {
			return;
		}
		recovery.transitionEpoch = a_transitionEpoch;
		recovery.relatchAdmitted = true;
		recovery.cleanupDeferredUntilStable = true;
		++vrRenderScaleTransitionController.revision;
		deferredVRRenderScalePostLoadRecoveryEpoch.store(
			recoveryEpoch,
			std::memory_order_release);
	}
	logger::debug(
		"[VRRenderScale][PostLoad] Deferred cleanup recoveryEpoch={} until door transitionEpoch={} is stable and visible.",
		recoveryEpoch,
		a_transitionEpoch);
}

void Upscaling::AbandonDeferredVRRenderScalePostLoadRecovery(
	uint64_t a_expectedRecoveryEpoch,
	const char* a_reason)
{
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	uint64_t abandonedRecoveryEpoch = 0;
	uint64_t abandonedTransitionEpoch = 0;
	{
		const std::scoped_lock loadingOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		const std::scoped_lock physicalLock(
			vrRenderScalePhysicalMutationMutex);
		const std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (!recovery.active ||
			!recovery.cleanupDeferredUntilStable ||
			recovery.recoveryEpoch == 0 ||
			(a_expectedRecoveryEpoch != 0 &&
				recovery.recoveryEpoch != a_expectedRecoveryEpoch)) {
			return;
		}
		const uint64_t unresolvedPhysicalMutationEpoch =
			vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_acquire);
		const uint64_t serializationEpoch =
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire);
		const uint64_t mandatoryOwnerEpoch =
			unresolvedPhysicalMutationEpoch != 0 ?
				unresolvedPhysicalMutationEpoch :
				serializationEpoch;
		if (mandatoryOwnerEpoch != 0) {
			// Presentation has not accepted the physical generation yet. A newer
			// LoadingMenu must not erase the only recovery owner while the mutation
			// watchdog remains active. Recovery epochs are immutable to the loading
			// serial assigned by BeginVRRenderScalePostLoadRecovery; the newer menu
			// obtains a fresh epoch instead of rebinding this one and making stale
			// epoch-only callers authoritative again.
			recovery.transitionEpoch = mandatoryOwnerEpoch;
			recovery.engineTargetCreateEntered = true;
			++vrRenderScaleTransitionController.revision;
			return;
		}

		abandonedRecoveryEpoch = recovery.recoveryEpoch;
		abandonedTransitionEpoch = recovery.transitionEpoch;
		recovery.active = false;
		recovery.cleanupDeferredUntilStable = false;
		++vrRenderScaleTransitionController.revision;
	}
	uint64_t expectedDeferredEpoch = abandonedRecoveryEpoch;
	deferredVRRenderScalePostLoadRecoveryEpoch.compare_exchange_strong(
		expectedDeferredEpoch,
		0,
		std::memory_order_acq_rel);

	// Door-created recoveries normally have no pending runtime-reset owner. Use a
	// compare/exchange so a newer save-load epoch can never be cleared here.
	uint64_t expectedRecoveryEpoch = abandonedRecoveryEpoch;
	pendingPostLoadRuntimeResetEpoch.compare_exchange_strong(
		expectedRecoveryEpoch,
		0,
		std::memory_order_acq_rel);
	logger::debug(
		"[VRRenderScale][PostLoad] Superseded deferred recoveryEpoch={} transitionEpoch={}{}{}; no renderer cleanup was executed.",
		abandonedRecoveryEpoch,
		abandonedTransitionEpoch,
		a_reason && *a_reason ? " reason=" : "",
		a_reason && *a_reason ? a_reason : "");
}

void Upscaling::ServiceDeferredVRRenderScalePostLoadRecovery()
{
	const uint64_t publishedRecoveryEpoch =
		deferredVRRenderScalePostLoadRecoveryEpoch.load(
			std::memory_order_acquire);
	if (publishedRecoveryEpoch == 0) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::DeferredRecoveryFastSkips);
#endif
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::DeferredRecoveryCandidates);
#endif

	VRRenderScalePostLoadRecoverySnapshot recovery{};
	VRRenderScaleTransitionState controllerState =
		VRRenderScaleTransitionState::Idle;
	VRRenderScaleProfileSnapshot stable{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		recovery = vrRenderScaleTransitionController.postLoadRecovery;
		controllerState = vrRenderScaleTransitionController.state;
		stable = vrRenderScaleTransitionController.stable;
	}
	if (!recovery.active ||
		!recovery.cleanupDeferredUntilStable ||
		!recovery.relatchAdmitted ||
		recovery.recoveryEpoch != publishedRecoveryEpoch ||
		recovery.transitionEpoch == 0) {
		return;
	}

	const bool loadingMenuOwnsMutation =
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire) ||
		IsLoadingMenuContextActive() ||
		IsLoadingMenuPhysicallyOpen();
	if (loadingMenuOwnsMutation)
		return;

	const uint64_t loadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
	if (loadingSerial != recovery.loadingSerial) {
		AbandonDeferredVRRenderScalePostLoadRecovery(
			recovery.recoveryEpoch,
			"newer LoadingMenu generation superseded recovery owner");
		return;
	}

	if (controllerState != VRRenderScaleTransitionState::Active ||
		!stable.valid ||
		stable.transitionEpoch == 0) {
		return;
	}

	if (stable.transitionEpoch != recovery.transitionEpoch) {
		// Cleanup may retire only the contract which created it. A newer stable
		// profile supersedes the old owner; never transfer destructive cleanup onto
		// the replacement contract.
		AbandonDeferredVRRenderScalePostLoadRecovery(
			recovery.recoveryEpoch,
			"stable transition superseded recovery owner");
		return;
	}

	PrepareVRRenderScalePostLoadRecovery(recovery.recoveryEpoch);
	VRRenderScalePostLoadRecoverySnapshot updatedRecovery{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		updatedRecovery =
			vrRenderScaleTransitionController.postLoadRecovery;
	}
	if (updatedRecovery.active &&
		updatedRecovery.cleanupDeferredUntilStable &&
		updatedRecovery.recoveryEpoch == recovery.recoveryEpoch &&
		updatedRecovery.transitionEpoch == recovery.transitionEpoch &&
		updatedRecovery.cleanupDrained) {
		CompleteVRRenderScalePostLoadRecovery(
			updatedRecovery.recoveryEpoch,
			updatedRecovery.transitionEpoch);
	}
}

void Upscaling::CompleteVRRenderScalePostLoadRecovery(uint64_t a_recoveryEpoch, uint64_t a_transitionEpoch)
{
	if (a_recoveryEpoch == 0)
		return;
	const std::scoped_lock ownerLock(
		perfModeRenderTargetRecreateQueueMutex,
		g_vrLoadingMenuGateReconciliationMutex,
		g_vrLoadingTransitionSerialMutex);
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	const uint64_t globalRecoveryEpoch =
		pendingPostLoadRuntimeResetEpoch.load(std::memory_order_acquire);
	if (postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
		globalRecoveryEpoch == a_recoveryEpoch) {
		// This exact epoch has been republished as a new load owner. A stale
		// deferred-cleanup snapshot may not consume the new publication.
		return;
	}
	const bool tupleOwnsRecovery =
		(pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) &&
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
			std::memory_order_acquire) == a_recoveryEpoch;
	if (tupleOwnsRecovery) {
		const uint64_t tupleEpoch =
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire);
		if (a_transitionEpoch == 0 ||
			a_transitionEpoch != tupleEpoch) {
			return;
		}
	}

	VRRenderScalePostLoadRecoverySnapshot completed{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (recovery.recoveryEpoch != a_recoveryEpoch ||
			recovery.loadingSerial != currentLoadingSerial) {
			return;
		}
		recovery.active = false;
		recovery.transitionEpoch = a_transitionEpoch != 0 ? a_transitionEpoch : recovery.transitionEpoch;
		recovery.relatchAdmitted = recovery.relatchAdmitted || a_transitionEpoch != 0;
		recovery.cleanupDeferredUntilStable = false;
		completed = recovery;
		++vrRenderScaleTransitionController.revision;
	}
	uint64_t expectedDeferredEpoch = a_recoveryEpoch;
	deferredVRRenderScalePostLoadRecoveryEpoch.compare_exchange_strong(
		expectedDeferredEpoch,
		0,
		std::memory_order_acq_rel);
	uint64_t expectedEpoch = a_recoveryEpoch;
	pendingPostLoadRuntimeResetEpoch.compare_exchange_strong(expectedEpoch, 0, std::memory_order_acq_rel);
	logger::debug(
		"[VRRenderScale][PostLoad] Completed recoveryEpoch={} transitionEpoch={} duration={} frame(s) baseline={}MiB peak={}MiB baselineSystemCommit={}MiB peakSystemCommit={}MiB peakPressure={} trimCompleted={} trimSucceeded={}",
		completed.recoveryEpoch,
		completed.transitionEpoch,
		globals::state ? ElapsedFrames(completed.startFrame, std::max(globals::state->frameCount, 1u)) : 0u,
		completed.baselineUsageBytes / kVRRenderScaleMiB,
		completed.peakUsageBytes / kVRRenderScaleMiB,
		completed.baselineSystemCommitBytes / kVRRenderScaleMiB,
		completed.peakSystemCommitBytes / kVRRenderScaleMiB,
		GetVRRenderScaleMemoryPressureName(completed.peakPressure),
		BoolText(completed.trimCompleted),
		BoolText(completed.trimSucceeded));
}

bool Upscaling::HasVRRenderScaleMemoryReliefCleanupPending() const
{
	return HasPendingVRIntermediateTextureCleanup();
}

bool Upscaling::ApplyVRRenderScaleMemoryReliefTransitionCleanup(const char* a_reason, bool a_preserveVRIntermediateTextures)
{
	if (!IsVRRenderScaleMemoryReliefActive())
		return true;
	const uint64_t transitionEpoch = GetVRRenderScaleTransitionSnapshot().targetEpoch;
	if (!CanAdmitVRIntermediateRetirement(transitionEpoch))
		return false;

	UnbindUpscalingResources();
	if (a_preserveVRIntermediateTextures) {
		// Preserve every texture submitted directly to FSR. Geometry and temporal
		// state are invalidated independently and rebuilt for the new active rect.
		submitStageFoveatedCenterState = {};
		if (!submitStageNeuralStereoState.IsCycleLatched())
			submitStageNeuralStereoState = {};
		foveatedRectCache.Reset();
		DestroyPeripheryTAAResources();
	} else {
		DestroyFoveatedResources();
		if (!DestroyVRIntermediateTextures(false))
			return false;
	}
	ServiceVRIntermediateTextureCleanup();

	logger::debug(
		"[VRRenderScale] Applied memory relief cleanup{}{} retiredSets={} intermediatesPreserved={}",
		a_reason && *a_reason ? ": " : "",
		a_reason && *a_reason ? a_reason : "",
		retiredVRIntermediateTextures.size(),
		BoolText(a_preserveVRIntermediateTextures));
	return true;
}

void Upscaling::MaybeArmVRRenderScaleMemoryRelief(const VRRenderScaleRelatchSignature& a_signature, VRUpscalingTransitionOrigin a_origin, uint32_t a_frame)
{
	if (!globals::game::isVR || !a_signature.valid)
		return;

	const bool trackedTransitionScope =
		a_origin == VRUpscalingTransitionOrigin::CSMenu ||
		a_origin == VRUpscalingTransitionOrigin::VRAPI ||
		a_origin == VRUpscalingTransitionOrigin::PostLoadSync ||
		IsSaveLoadMutationContextActive(globals::state);
	if (!trackedTransitionScope) {
		vrRenderScaleRapidRelatchFrame.store(0, std::memory_order_release);
		vrRenderScaleRapidRelatchCount.store(0, std::memory_order_release);
		ClearVRRenderScaleRelatchSignature(vrRenderScaleLastRapidRelatchSignature);
		return;
	}

	const bool signatureSizeKnown =
		a_signature.renderEyeWidth != 0 &&
		a_signature.renderEyeHeight != 0 &&
		a_signature.displayEyeWidth != 0 &&
		a_signature.displayEyeHeight != 0;
	if (!signatureSizeKnown)
		return;

	if (vrRenderScaleLastRapidRelatchSignature.valid &&
		VRRenderScaleRelatchSignatureEquals(vrRenderScaleLastRapidRelatchSignature, a_signature)) {
		return;
	}

	const uint32_t currentFrame = std::max(a_frame, 1u);
	const uint32_t previousRelatchFrame = vrRenderScaleRapidRelatchFrame.load(std::memory_order_acquire);
	const bool rapidRelatch =
		previousRelatchFrame != 0 &&
		currentFrame >= previousRelatchFrame &&
		currentFrame - previousRelatchFrame <= kVRRenderScaleRapidRelatchWindowFrames;
	const uint32_t previousRelatchCount = vrRenderScaleRapidRelatchCount.load(std::memory_order_acquire);
	const uint32_t relatchCount = rapidRelatch ? std::min(previousRelatchCount + 1u, 255u) : 1u;
	vrRenderScaleRapidRelatchFrame.store(currentFrame, std::memory_order_release);
	vrRenderScaleRapidRelatchCount.store(relatchCount, std::memory_order_release);
	vrRenderScaleLastRapidRelatchSignature = a_signature;

	if (relatchCount < 2u)
		return;

	const uint32_t reliefEndFrame = currentFrame + kVRRenderScaleMemoryReliefFrames;
	vrRenderScaleMemoryReliefEndFrame.store(reliefEndFrame, std::memory_order_release);
	vrRenderScaleMemoryReliefCleanEyeMask.store(0, std::memory_order_release);
	vrRenderScaleMemoryReliefLogged.store(false, std::memory_order_release);
	ClearSubmitStageFoveatedVendorRetryBackoff();
	RequestHistoryReset();

	logger::debug(
		"[VRRenderScale] Armed memory relief after {} distinct relatch target(s). origin={} method={} active={} quality={} dlssPreset={} render={}x{} display={}x{} frame={} reliefUntil={}",
		relatchCount,
		magic_enum::enum_name(a_origin),
		magic_enum::enum_name(a_signature.method),
		BoolText(a_signature.renderScaleActive),
		a_signature.qualityMode,
		a_signature.method == UpscaleMethod::kDLSS ? a_signature.dlssPreset : 0u,
		a_signature.renderEyeWidth,
		a_signature.renderEyeHeight,
		a_signature.displayEyeWidth,
		a_signature.displayEyeHeight,
		currentFrame,
		reliefEndFrame);
}

bool Upscaling::MarkVRRenderScalePhysicalMutationUnresolved(
	uint64_t a_mutationEpoch)
{
	if (a_mutationEpoch == 0)
		return false;

	const std::scoped_lock lock(vrRenderScalePhysicalMutationMutex);
	if (submitStageDeviceLost.load(std::memory_order_acquire) ||
		vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire)) {
		return false;
	}
	const uint64_t currentEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire);
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire);
	if (currentEpoch != 0 && currentEpoch != a_mutationEpoch)
		return false;
	if (serializationEpoch != 0 && serializationEpoch != a_mutationEpoch)
		return false;
	if (serializationEpoch == 0) {
		const uint64_t chainStartTickMs =
			std::max<uint64_t>(::GetTickCount64(), 1u);
		uint64_t chainSerial =
			nextVRRenderScalePostMutationChainSerial.fetch_add(
				1,
				std::memory_order_acq_rel);
		if (chainSerial == 0) {
			chainSerial =
				nextVRRenderScalePostMutationChainSerial.fetch_add(
					1,
					std::memory_order_acq_rel);
		}
		vrRenderScalePostMutationChainSerial.store(
			chainSerial,
			std::memory_order_release);
		vrRenderScaleUnresolvedPhysicalMutationStartTickMs.store(
			chainStartTickMs,
			std::memory_order_release);
		vrRenderScalePostMutationProgressPhase.store(
			VRVendorRelatchPolicy::PostMutationProgressPhase::MutationEntered,
			std::memory_order_release);
		vrRenderScalePostMutationLastProgressTickMs.store(
			chainStartTickMs,
			std::memory_order_release);
		vrRenderScaleTerminalFailureSignaled.store(
			false,
			std::memory_order_release);
		vrRenderScalePostMutationEmergencyAttemptConsumed.store(
			false,
			std::memory_order_release);
		vrRenderScalePostMutationEmergencyAttemptFrame.store(
			0,
			std::memory_order_release);
		vrRenderScalePostMutationEmergencyAttemptGraceDeadlineTickMs.store(
			0,
			std::memory_order_release);
		vrRenderScaleEmergencyRecoveryRequested.store(
			false,
			std::memory_order_release);
		vrRenderScaleEmergencyCommitRejectionLogged.store(
			false,
			std::memory_order_release);
		vrRenderScaleEmergencyClaimCommitRejectionLogged.store(
			false,
			std::memory_order_release);
		vrRenderScaleExtendedRecoveryDeadlineLogged.store(
			false,
			std::memory_order_release);
		vrRenderScaleTerminalDeadlineFailOpenLogged.store(
			false,
			std::memory_order_release);
		vrRenderScalePresentationRecoveryStage.store(VRVendorRelatchPolicy::PresentationRecoveryStage::None, std::memory_order_release);
		vrRenderScaleNativeFallbackAttemptConsumed.store(false, std::memory_order_release);
		vrRenderScalePostMutationSerializationEpoch.store(
			a_mutationEpoch,
			std::memory_order_release);
	}
	// Recovery can enter the same creator epoch, but it never renews the original
	// wall-clock budget armed above.
	vrRenderScaleUnresolvedPhysicalMutationEpoch.store(
		a_mutationEpoch,
		std::memory_order_release);
	ClearVRRenderScalePreMutationNativeFallback(a_mutationEpoch);
	return true;
}

bool Upscaling::ClearVRRenderScalePhysicalMutationLocked(
	uint64_t a_expectedMutationEpoch)
{
	const uint64_t mutationEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire);
	if (mutationEpoch == 0 ||
		(a_expectedMutationEpoch != 0 &&
			mutationEpoch != a_expectedMutationEpoch)) {
		return false;
	}
	// Once terminal ownership is claimed, do not let a concurrent stale stereo
	// completion clear the evidence immediately before RaiseException.
	if (vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire)) {
		return false;
	}

	vrRenderScaleUnresolvedPhysicalMutationEpoch.store(
		0,
		std::memory_order_release);
	return true;
}

bool Upscaling::ClearVRRenderScalePhysicalMutation(
	uint64_t a_expectedMutationEpoch)
{
	const std::scoped_lock lock(vrRenderScalePhysicalMutationMutex);
	return ClearVRRenderScalePhysicalMutationLocked(a_expectedMutationEpoch);
}

bool Upscaling::ClearVRRenderScalePostMutationSerializationLocked(
	uint64_t a_expectedSerializationEpoch)
{
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire);
	if (!VRVendorRelatchPolicy::CanRetirePostMutationSerialization({
			.serializationEpoch = serializationEpoch,
			.expectedSerializationEpoch = a_expectedSerializationEpoch,
			.unresolvedPhysicalMutationEpoch =
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_acquire),
			.terminalFailureClaimed =
				vrRenderScaleTerminalFailureSignaled.load(
					std::memory_order_acquire),
		})) {
		return false;
	}
	vrRenderScalePostMutationSerializationEpoch.store(
		0,
		std::memory_order_release);
	vrRenderScalePostMutationChainSerial.store(
		0,
		std::memory_order_release);
	vrRenderScaleUnresolvedPhysicalMutationStartTickMs.store(
		0,
		std::memory_order_release);
	vrRenderScalePostMutationProgressPhase.store(
		VRVendorRelatchPolicy::PostMutationProgressPhase::None,
		std::memory_order_release);
	vrRenderScalePostMutationLastProgressTickMs.store(
		0,
		std::memory_order_release);
	vrRenderScalePostMutationEmergencyAttemptConsumed.store(
		false,
		std::memory_order_release);
	vrRenderScalePostMutationEmergencyAttemptFrame.store(
		0,
		std::memory_order_release);
	vrRenderScalePostMutationEmergencyAttemptGraceDeadlineTickMs.store(
		0,
		std::memory_order_release);
	vrRenderScaleEmergencyRecoveryRequested.store(
		false,
		std::memory_order_release);
	vrRenderScaleEmergencyCommitRejectionLogged.store(
		false,
		std::memory_order_release);
	vrRenderScaleEmergencyClaimCommitRejectionLogged.store(
		false,
		std::memory_order_release);
	vrRenderScaleExtendedRecoveryDeadlineLogged.store(
		false,
		std::memory_order_release);
	vrRenderScaleTerminalDeadlineFailOpenLogged.store(
		false,
		std::memory_order_release);
	vrRenderScalePresentationRecoveryStage.store(VRVendorRelatchPolicy::PresentationRecoveryStage::None, std::memory_order_release);
	vrRenderScaleNativeFallbackAttemptConsumed.store(false, std::memory_order_release);
	vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
		0,
		std::memory_order_release);
	ClearVRRenderScalePreMutationNativeFallback(
		a_expectedSerializationEpoch);
	return true;
}

bool Upscaling::TryRetireVRRenderScalePostMutationSerializationLocked(
	uint64_t a_expectedSerializationEpoch)
{
	if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrInitialLoadPresentationProtectionActive.load(
			std::memory_order_acquire) ||
		static_cast<VRPostLoadCompositorHoldState>(
			vrPostLoadCompositorHoldState.load(
				std::memory_order_acquire)) !=
			VRPostLoadCompositorHoldState::Idle) {
		return false;
	}
	const auto transitionState = vrRenderScaleTransitionState.load(
		std::memory_order_acquire);
	if (transitionState != VRRenderScaleTransitionState::Idle &&
		transitionState != VRRenderScaleTransitionState::Active) {
		return false;
	}
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire);
	if (serializationEpoch == 0)
		return true;
	if (a_expectedSerializationEpoch != 0 &&
		serializationEpoch != a_expectedSerializationEpoch) {
		return false;
	}
	return ClearVRRenderScalePostMutationSerializationLocked(
		serializationEpoch);
}

bool Upscaling::TryRetireVRRenderScalePostMutationSerialization(
	uint64_t a_expectedSerializationEpoch)
{
	const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
	const std::scoped_lock physicalLock(
		vrRenderScalePhysicalMutationMutex);
	return TryRetireVRRenderScalePostMutationSerializationLocked(
		a_expectedSerializationEpoch);
}

bool Upscaling::TransferVRRenderScalePostMutationOwner(
	uint64_t a_expectedSourceEpoch,
	uint64_t a_destinationEpoch,
	uint64_t a_expectedRecoveryEpoch)
{
	if (a_expectedSourceEpoch == 0 ||
		a_destinationEpoch == 0 ||
		a_expectedRecoveryEpoch == 0)
		return false;

	const std::scoped_lock loadingOwnerLock(
		g_vrLoadingMenuGateReconciliationMutex,
		g_vrLoadingTransitionSerialMutex);
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	const std::scoped_lock physicalLock(
		vrRenderScalePhysicalMutationMutex);
	const uint64_t physicalMutationEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire);
	if ((physicalMutationEpoch != 0 &&
			physicalMutationEpoch != a_expectedSourceEpoch) ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != a_expectedSourceEpoch ||
		vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire)) {
		return false;
	}

	std::scoped_lock controllerLock(
		vrRenderScaleTransitionControllerMutex);
	auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
	const bool alreadyTransferred =
		recovery.active &&
		recovery.engineTargetCreateEntered &&
		recovery.recoveryEpoch == a_expectedRecoveryEpoch &&
		recovery.transitionEpoch == a_destinationEpoch &&
		recovery.loadingSerial == currentLoadingSerial;
	const bool canTransfer =
		VRVendorRelatchPolicy::CanTransferPostMutationRecoveryTransition({
			.recoveryActive = recovery.active,
			.physicalMutationStarted = recovery.engineTargetCreateEntered,
			.recoveryEpoch = recovery.recoveryEpoch,
			.expectedRecoveryEpoch = a_expectedRecoveryEpoch,
			.transitionEpoch = recovery.transitionEpoch,
			.expectedSourceTransitionEpoch = a_expectedSourceEpoch,
			.destinationTransitionEpoch = a_destinationEpoch,
			.loadingSerial = recovery.loadingSerial,
			.currentLoadingSerial = currentLoadingSerial,
		});
	if (!alreadyTransferred && !canTransfer)
		return false;

	if (physicalMutationEpoch != 0) {
		vrRenderScaleUnresolvedPhysicalMutationEpoch.store(
			a_destinationEpoch,
			std::memory_order_release);
	}
	vrRenderScalePostMutationSerializationEpoch.store(
		a_destinationEpoch,
		std::memory_order_release);
	if (canTransfer) {
		recovery.transitionEpoch = a_destinationEpoch;
		++vrRenderScaleTransitionController.revision;
	}
	return true;
}

bool Upscaling::RecordVRRenderScalePostMutationProgress(
	uint64_t a_expectedSerializationEpoch,
	VRVendorRelatchPolicy::PostMutationProgressPhase a_phase)
{
	using Phase = VRVendorRelatchPolicy::PostMutationProgressPhase;
	if (a_expectedSerializationEpoch == 0 || a_phase == Phase::None)
		return false;

	const std::scoped_lock lock(vrRenderScalePhysicalMutationMutex);
	if (vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != a_expectedSerializationEpoch ||
		vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire)) {
		return false;
	}

	const Phase currentPhase =
		vrRenderScalePostMutationProgressPhase.load(
			std::memory_order_acquire);
	if (a_phase <= currentPhase)
		return a_phase == currentPhase;

	vrRenderScalePostMutationProgressPhase.store(
		a_phase,
		std::memory_order_release);
	vrRenderScalePostMutationLastProgressTickMs.store(
		std::max<uint64_t>(::GetTickCount64(), 1u),
		std::memory_order_release);
	return true;
}

Upscaling::VRRenderScalePhysicalMutationSnapshot
Upscaling::GetVRRenderScalePhysicalMutationSnapshot() const
{
	const std::scoped_lock lock(vrRenderScalePhysicalMutationMutex);
	return {
		.epoch = vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire),
		.serializationEpoch =
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire),
		.chainSerial =
			vrRenderScalePostMutationChainSerial.load(
				std::memory_order_acquire),
		.startTickMs =
			vrRenderScaleUnresolvedPhysicalMutationStartTickMs.load(
				std::memory_order_acquire),
		.progressPhase =
			vrRenderScalePostMutationProgressPhase.load(
				std::memory_order_acquire),
		.lastProgressTickMs =
			vrRenderScalePostMutationLastProgressTickMs.load(
				std::memory_order_acquire),
		.emergencyAttemptConsumed =
			vrRenderScalePostMutationEmergencyAttemptConsumed.load(
				std::memory_order_acquire),
		.emergencyRecoveryRequested =
			vrRenderScaleEmergencyRecoveryRequested.load(
				std::memory_order_acquire),
	};
}

bool Upscaling::TryClaimVRRenderScalePostMutationEmergencyAttempt(
	uint64_t a_expectedMutationEpoch,
	uint64_t a_expectedRecoveryEpoch)
{
	if (a_expectedMutationEpoch == 0 ||
		a_expectedRecoveryEpoch == 0)
		return false;

	const std::scoped_lock loadingOwnerLock(
		g_vrLoadingMenuGateReconciliationMutex,
		g_vrLoadingTransitionSerialMutex);
	const std::scoped_lock physicalLock(
		vrRenderScalePhysicalMutationMutex);
	const uint64_t physicalMutationEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire);
	if ((physicalMutationEpoch != 0 &&
			physicalMutationEpoch != a_expectedMutationEpoch) ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != a_expectedMutationEpoch ||
		vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire) ||
		IsVRRenderScalePostMutationAttemptConsumed(a_expectedMutationEpoch)) {
		return false;
	}
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	const std::scoped_lock controllerLock(
		vrRenderScaleTransitionControllerMutex);
	const auto& recovery =
		vrRenderScaleTransitionController.postLoadRecovery;
	if (!recovery.active ||
		!recovery.engineTargetCreateEntered ||
		recovery.recoveryEpoch != a_expectedRecoveryEpoch ||
		recovery.transitionEpoch != a_expectedMutationEpoch ||
		recovery.loadingSerial != currentLoadingSerial) {
		return false;
	}

	if (vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire) ==
			VRVendorRelatchPolicy::PresentationRecoveryStage::NativeFallback &&
		a_expectedMutationEpoch == vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(std::memory_order_acquire)) {
		vrRenderScaleNativeFallbackAttemptConsumed.store(true, std::memory_order_release);
	} else {
		vrRenderScalePostMutationEmergencyAttemptConsumed.store(true, std::memory_order_release);
	}
	const auto currentPhase =
		vrRenderScalePostMutationProgressPhase.load(
			std::memory_order_acquire);
	if (currentPhase <
		VRVendorRelatchPolicy::PostMutationProgressPhase::EmergencyCreatorClaimed) {
		vrRenderScalePostMutationProgressPhase.store(
			VRVendorRelatchPolicy::PostMutationProgressPhase::EmergencyCreatorClaimed,
			std::memory_order_release);
		vrRenderScalePostMutationLastProgressTickMs.store(
			std::max<uint64_t>(::GetTickCount64(), 1u),
			std::memory_order_release);
	}
	return true;
}

bool Upscaling::TryArmVRRenderScalePostMutationPresentationGrace(
	uint64_t a_expectedMutationEpoch,
	bool a_replaceResumeGrace)
{
	if (a_expectedMutationEpoch == 0)
		return false;

	const std::scoped_lock lock(vrRenderScalePhysicalMutationMutex);
	if (vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != a_expectedMutationEpoch ||
		vrRenderScaleTerminalFailureSignaled.load(
			std::memory_order_acquire) ||
		(a_replaceResumeGrace &&
			!vrRenderScalePostMutationEmergencyAttemptConsumed.load(
				std::memory_order_acquire)) ||
		(!a_replaceResumeGrace &&
			vrRenderScalePostMutationEmergencyAttemptFrame.load(
				std::memory_order_acquire) != 0)) {
		return false;
	}
	vrRenderScalePostMutationEmergencyAttemptFrame.store(
		globals::state ?
			std::max(globals::state->frameCount, 1u) :
			1u,
		std::memory_order_release);
	vrRenderScalePostMutationEmergencyAttemptGraceDeadlineTickMs.store(
		::GetTickCount64() +
			kVRRenderScalePostMutationEmergencyPresentationGraceMilliseconds,
		std::memory_order_release);
	if (a_replaceResumeGrace) {
		const auto currentPhase =
			vrRenderScalePostMutationProgressPhase.load(
				std::memory_order_acquire);
		if (currentPhase <
			VRVendorRelatchPolicy::PostMutationProgressPhase::PresentationStabilizing) {
			vrRenderScalePostMutationProgressPhase.store(
				VRVendorRelatchPolicy::PostMutationProgressPhase::PresentationStabilizing,
				std::memory_order_release);
			vrRenderScalePostMutationLastProgressTickMs.store(
				std::max<uint64_t>(::GetTickCount64(), 1u),
				std::memory_order_release);
		}
	}
	return true;
}

bool Upscaling::ShouldDeferVRRenderScalePresentationSuccessor() const
{
	return VRVendorRelatchPolicy::ShouldDeferPresentationSuccessor(
		vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire),
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire),
		vrRenderScalePresentationFallbackAdmissionActive.load(std::memory_order_acquire),
		vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire));
}

bool Upscaling::IsVRRenderScalePostMutationAttemptConsumed(uint64_t a_candidateEpoch) const
{
	return VRVendorRelatchPolicy::IsPostMutationAttemptConsumed(
		vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire),
		a_candidateEpoch,
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(std::memory_order_acquire),
		vrRenderScalePostMutationEmergencyAttemptConsumed.load(std::memory_order_acquire),
		vrRenderScaleNativeFallbackAttemptConsumed.load(std::memory_order_acquire));
}

void Upscaling::DeferVRRenderScalePresentationRelatch(bool a_postLoadReset)
{
	const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
	deferredVRRenderScalePostLoadResetAfterPresentation |= a_postLoadReset;
	deferredVRRenderScaleRelatchAfterPresentation |= !a_postLoadReset;
	deferredVRRenderScaleRequestPending.store(true, std::memory_order_release);
}

void Upscaling::LogVRRenderScalePresentationStall(
	uint64_t a_epoch, const char* a_action, const char* a_context) const
{
	uint32_t stableEyeMask = 0;
	{
		const std::scoped_lock resumeLock(submitStageVendorResumeStableEyeMaskMutex);
		stableEyeMask = submitStageVendorResumeStableEyeMask;
	}

	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto& applied = transition.applied;
	const auto& recovery = transition.postLoadRecovery;
	const auto& left = transition.presentation.eyes[0];
	const auto& right = transition.presentation.eyes[1];
	const auto boot = perfMode.GetBootSnapshot();
	const auto* state = globals::state;
	logger::warn(
		"[VRRenderScale][PresentationRecovery] action={} context={} owner={} chain={} physical={} state={} target={} applied={}/{} boot={}/{} recovery={}/{} load={}/{} hold={} queued={}/{}/{} reset={}/{}/{} resume={}/{} viewport={}/{}/{} eyes={}:{}/{}/{}:{}:{},{}:{}/{}/{}:{}:{} deviceLost={}",
		a_action, a_context ? a_context : "watchdog", a_epoch,
		vrRenderScalePostMutationChainSerial.load(std::memory_order_acquire),
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire),
		GetVRRenderScaleTransitionStateName(transition.state), transition.targetEpoch,
		applied.transitionEpoch, applied.contractGeneration, magic_enum::enum_name(boot.method), boot.generation,
		recovery.recoveryEpoch, recovery.transitionEpoch, recovery.loadingSerial,
		g_vrLoadingTransitionSerial.load(std::memory_order_acquire), IsVRPostLoadCompositorHoldActive(),
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire),
		pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire),
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(std::memory_order_acquire),
		state && state->pendingPostLoadRuntimeReset,
		postLoadRuntimeResetPending.load(std::memory_order_acquire),
		HasPendingVRVendorRuntimeReset(*this, applied.method),
		submitStageVendorResumeFrame.load(std::memory_order_acquire),
		submitStageVendorResumeStableFrames.load(std::memory_order_acquire),
		submitStageDLSSViewportPreparationGeneration.load(std::memory_order_acquire),
		submitStageDLSSViewportPreparationPending.load(std::memory_order_acquire),
		submitStageDLSSViewportPreparationFailed.load(std::memory_order_acquire),
		left.valid, left.frame, left.compositorCycleToken, left.transitionEpoch, left.contractGeneration,
		GetVRRenderScalePresentationPathName(left.path),
		right.valid, right.frame, right.compositorCycleToken, right.transitionEpoch, right.contractGeneration,
		GetVRRenderScalePresentationPathName(right.path), IsSubmitStageDeviceLost());
	logger::warn(
		"[VRRenderScale][PresentationRecovery] blockers owner={} frame={} worldFrame={} completedFrame={} loadOpen={} loadingMenu={} engineBusy={} worldReady={} safeMode={} graceEnd={} workGate={} relatchFrame={} relatchSettle={} inProgress={} pendingSettings={} lifecycleDeferred={} exactContract={} resourcesReady={} physicalConverged={} drainEpoch={} holdEpoch={} holdLoad={} stereoFrames={} eyeMask={}",
		a_epoch, state ? state->frameCount : 0u, state ? state->lastWorldRenderFrame : 0u,
		state ? state->lastCompletedWorldRenderFrame : 0u,
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire),
		IsLoadingMenuContextActive(), state && state->IsEngineSaveLoadActivityActive(),
		HasCompletedVRWorldFrameAfterLatestLoad(state), state && state->IsSaveLoadSafeModeActive(),
		state ? state->saveLoadSafeModeEndFrame.load(std::memory_order_acquire) : 0u,
		vrVendorWorkGateState.load(std::memory_order_acquire),
		pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire),
		pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire),
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire),
		HasPendingVRUpscalingTransition(), ShouldDeferVRVendorLifecycleMutation(),
		IsVRRenderScalePhysicalVendorContractExact(transition, boot, applied.method),
		HasTruthfulStableVRVendorResources(applied, false),
		IsVRRenderScalePhysicalContractConverged(applied.method, applied.qualityMode),
		vrRenderScaleRelatchDrainEpoch.load(std::memory_order_acquire),
		vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire),
		vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire),
		submitStageVendorResumeStableFrames.load(std::memory_order_acquire),
		stableEyeMask);
}

bool Upscaling::TryResumeVRRenderScalePresentationLocked(uint64_t a_epoch)
{
	std::unique_lock loadingGateLock(g_vrLoadingMenuGateReconciliationMutex, std::defer_lock);
	std::unique_lock loadingSerialLock(g_vrLoadingTransitionSerialMutex, std::defer_lock);
	std::lock(loadingGateLock, loadingSerialLock);
	const ScopedVRLoadingSerialReadOwner loadingSerialReadOwner(loadingSerialLock);
	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto& applied = transition.applied;
	const auto boot = perfMode.GetBootSnapshot();
	auto* state = globals::state;
	if (!state || g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire) ||
		IsLoadingMenuContextActive() || state->IsEngineSaveLoadActivityActive() ||
		state->pendingPostLoadRuntimeReset ||
		!HasCompletedVRWorldFrameAfterLatestLoad(state) ||
		state->lastWorldRenderFrame != state->frameCount ||
		state->lastCompletedWorldRenderFrame != state->frameCount ||
		vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire) != a_epoch ||
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire) != 0 ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		HasPendingVRUpscalingTransition() ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		IsSubmitStageDeviceLost() ||
		applied.transitionEpoch != a_epoch ||
		!IsVRRenderScalePhysicalVendorContractExact(transition, boot, applied.method) ||
		!HasTruthfulStableVRVendorResources(applied, false) ||
		!IsVRRenderScalePhysicalContractConverged(applied.method, applied.qualityMode) ||
		HasPendingVRVendorRuntimeReset(*this, applied.method)) {
		return false;
	}
	if (state->IsSaveLoadSafeModeActive()) {
		if (state->saveLoadSafeModeEndFrame.load(std::memory_order_acquire) == 0)
			state->ExtendSaveLoadSafeMode(state->frameCount, State::kSaveLoadSafeModeGraceFrames);
		return false;
	}
	if (ShouldDeferVRVendorLifecycleMutation())
		return false;

	// Reuse the exact resources; viewport preparation retains its GPU drain and
	// both-eye proof. Removing the cover does not publish a stable controller.
	if (transition.state == VRRenderScaleTransitionState::Active)
		SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::Stabilizing, "presentation proof retry");
	ArmSubmitStageVendorResumeCooldown(std::max(state->frameCount, 1u));
	ResetVRPostLoadPresentationProtectionLocked();
	return true;
}

void Upscaling::ServiceVRRenderScalePresentationRecovery(
	uint64_t a_epoch, const char* a_context)
{
	using Stage = VRVendorRelatchPolicy::PresentationRecoveryStage;
	if (vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire) != a_epoch ||
		vrRenderScaleTerminalFailureSignaled.load(std::memory_order_acquire))
		return;
	// Device-loss cleanup owns the hold mutex itself and must run before admission.
	(void)MarkSubmitStageDeviceLostIfDeviceRemoved("presentation recovery");
	// Stereo retirement and fallback admission must not split the same owner.
	const std::scoped_lock ownerLock(perfModeRenderTargetRecreateQueueMutex, vrPostLoadCompositorHoldMutex);
	if (vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire) != a_epoch ||
		vrRenderScaleTerminalFailureSignaled.load(std::memory_order_acquire))
		return;
	const auto stage = vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire);
	if (stage == Stage::Quarantined)
		return;
	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto physicalEpoch = vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire);
	if (physicalEpoch == 0 && transition.state == VRRenderScaleTransitionState::Active &&
		transition.applied.valid && transition.applied.transitionEpoch == a_epoch &&
		transition.stable.valid && transition.stable.transitionEpoch == a_epoch &&
		transition.stable.contractGeneration == transition.applied.contractGeneration) {
		const std::scoped_lock physicalLock(vrRenderScalePhysicalMutationMutex);
		if (TryRetireVRRenderScalePostMutationSerializationLocked(a_epoch))
			return;
	}
	const auto mutation = GetVRRenderScalePhysicalMutationSnapshot();
	const uint64_t now = ::GetTickCount64();
	if (IsSubmitStageDeviceLost()) {
		vrRenderScalePresentationRecoveryStage.store(Stage::Quarantined, std::memory_order_release);
		LogVRRenderScalePresentationStall(a_epoch, "device quarantine", a_context);
		return;
	}
	if (IsKnownGameMenuContextActive()) {
		// Menu presentation intentionally withholds stereo promotion, so it cannot
		// consume a gameplay recovery deadline or its one-shot fallback quota.
		vrRenderScalePresentationRecoveryMenuEpoch = a_epoch;
		vrRenderScalePresentationRecoveryLastMenuTickMs = now;
		vrRenderScalePresentationRecoveryStartTickMs = now;
		return;
	}
	const uint64_t lastProgressTickMs = vrRenderScalePresentationRecoveryMenuEpoch == a_epoch ?
	                                        std::max(mutation.lastProgressTickMs, vrRenderScalePresentationRecoveryLastMenuTickMs) :
	                                        mutation.lastProgressTickMs;
	const bool stalled = VRVendorRelatchPolicy::HasPostMutationEmergencyRecoveryStalled({
		.progressPhase = mutation.progressPhase,
		.mutationStartTickMs = mutation.startTickMs,
		.lastProgressTickMs = lastProgressTickMs,
		.currentTickMs = now,
		.initialDelayMs = kVRRenderScalePostMutationEmergencyAttemptDelayMilliseconds,
		.progressingStallDelayMs = kVRRenderScalePostMutationStalledDeadlineMilliseconds,
	});
	if (stage == Stage::None && !stalled)
		return;
	if (stage == Stage::NativeFallback) {
		if (VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
				vrRenderScalePresentationRecoveryStartTickMs, now,
				kVRRenderScalePostMutationStalledDeadlineMilliseconds)) {
			vrRenderScalePresentationRecoveryStage.store(Stage::Quarantined, std::memory_order_release);
			LogVRRenderScalePresentationStall(a_epoch, "native recovery quarantined", a_context);
		}
		return;
	}
	const auto* state = globals::state;
	if (!state || g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire) ||
		IsLoadingMenuContextActive() || state->IsEngineSaveLoadActivityActive() ||
		!HasCompletedVRWorldFrameAfterLatestLoad(state) ||
		state->lastWorldRenderFrame != state->frameCount ||
		state->lastCompletedWorldRenderFrame != state->frameCount) {
		if (!vrRenderScaleTerminalDeadlineFailOpenLogged.exchange(true, std::memory_order_acq_rel))
			LogVRRenderScalePresentationStall(a_epoch, "waiting for destination world", a_context);
		return;
	}
	if (stage == Stage::None) {
		vrRenderScalePresentationRecoveryStartTickMs = now;
		vrRenderScalePresentationResumeAttempted = false;
		vrRenderScalePresentationRecoveryStage.store(Stage::ResumePending, std::memory_order_release);
		LogVRRenderScalePresentationStall(a_epoch, "resume pending", a_context);
	}
	if (!vrRenderScalePresentationResumeAttempted && TryResumeVRRenderScalePresentationLocked(a_epoch)) {
		// Notifications cannot rearm the one admitted presentation attempt.
		vrRenderScalePresentationResumeAttempted = true;
		vrRenderScalePresentationRecoveryStartTickMs = now;
		return;
	}
	if (IsSubmitStageDeviceLost()) {
		vrRenderScalePresentationRecoveryStage.store(Stage::Quarantined, std::memory_order_release);
		LogVRRenderScalePresentationStall(a_epoch, "device quarantine", a_context);
		return;
	}
	if (!VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
			vrRenderScalePresentationRecoveryStartTickMs, now,
			kVRRenderScalePresentationRetryMilliseconds))
		return;

	// A separate native quota preserves the consumed vendor creator's history.
	vrRenderScalePresentationRecoveryStage.store(Stage::NativeFallback, std::memory_order_release);
	vrRenderScalePresentationRecoveryStartTickMs = now;
	LogVRRenderScalePresentationStall(a_epoch, "native fallback", a_context);
	vrRenderScalePresentationFallbackAdmissionActive.store(true, std::memory_order_release);
	const SKSE::stl::scope_exit finishAdmission([&] {
		vrRenderScalePresentationFallbackAdmissionActive.store(false, std::memory_order_release);
	});
	if (!EnsureVRRenderScaleProviderNeutralNativeRecoveryLocked("presentation recovery exhausted", true)) {
		vrRenderScalePresentationRecoveryStage.store(Stage::Quarantined, std::memory_order_release);
		LogVRRenderScalePresentationStall(a_epoch, "native admission quarantined", a_context);
		return;
	}
	vrRenderScaleEmergencyRecoveryRequested.store(true, std::memory_order_release);
}

void Upscaling::ServiceVRRenderScalePostMutationWatchdog(
	const char* a_context)
{
	// Normal rendering pays one predictable atomic-zero check and takes no lock.
	if (vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) == 0) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PostMutationGuardFastSkips);
#endif
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::PostMutationGuardServices);
#endif

	const auto mutation = GetVRRenderScalePhysicalMutationSnapshot();
	if (mutation.serializationEpoch == 0)
		return;
	const uint64_t currentTickMs = ::GetTickCount64();
	const uint64_t terminalDeadlineMs =
		GetVRRenderScalePostMutationTerminalDeadlineMilliseconds(
			mutation.progressPhase);
	if (terminalDeadlineMs >
			kVRRenderScalePostMutationStalledDeadlineMilliseconds &&
		VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
			mutation.startTickMs,
			currentTickMs,
			kVRRenderScalePostMutationStalledDeadlineMilliseconds) &&
		!vrRenderScaleExtendedRecoveryDeadlineLogged.exchange(
			true,
			std::memory_order_acq_rel)) {
		logger::warn(
			"[VRRenderScale][PostLoad] Recovery remains covered beyond the stalled-path deadline because meaningful progress or an attached debugger permits the extended ceiling. chainSerial={} epoch={} phase={} lastProgressElapsedMs={} terminalDeadlineMs={} debuggerAttached={}.",
			mutation.chainSerial,
			mutation.serializationEpoch,
			GetVRRenderScalePostMutationProgressPhaseName(
				mutation.progressPhase),
			mutation.lastProgressTickMs != 0 ?
				currentTickMs - mutation.lastProgressTickMs :
				0,
			terminalDeadlineMs,
			BoolText(::IsDebuggerPresent() != FALSE));
	}
	const auto presentationGraceActive = [&]() {
		const uint32_t graceFrame =
			vrRenderScalePostMutationEmergencyAttemptFrame.load(
				std::memory_order_acquire);
		const uint64_t graceDeadline =
			vrRenderScalePostMutationEmergencyAttemptGraceDeadlineTickMs.load(
				std::memory_order_acquire);
		const uint32_t currentFrame = globals::state ?
		                                  std::max(globals::state->frameCount, 1u) :
		                                  0u;
		return graceFrame != 0 &&
		       graceDeadline != 0 &&
		       currentTickMs < graceDeadline &&
		       (currentFrame == 0 || currentFrame - graceFrame <= 1u);
	};
	if (mutation.epoch == 0 ||
		vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire) ==
			VRVendorRelatchPolicy::PresentationRecoveryStage::NativeFallback ||
		vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire) ==
			VRVendorRelatchPolicy::PresentationRecoveryStage::Quarantined) {
		ServiceVRRenderScalePresentationRecovery(mutation.serializationEpoch, a_context);
		return;
	}

	const bool emergencyRecoveryStalled =
		VRVendorRelatchPolicy::HasPostMutationEmergencyRecoveryStalled({
			.progressPhase = mutation.progressPhase,
			.mutationStartTickMs = mutation.startTickMs,
			.lastProgressTickMs = mutation.lastProgressTickMs,
			.currentTickMs = currentTickMs,
			.initialDelayMs =
				kVRRenderScalePostMutationEmergencyAttemptDelayMilliseconds,
			.progressingStallDelayMs =
				kVRRenderScalePostMutationStalledDeadlineMilliseconds,
		});
	if (!emergencyRecoveryStalled)
		return;

	bool firstEmergencyRequest = false;
	{
		// Pending-check, recovery creation/publication, and request publication are
		// one queue transaction. This prevents an older watchdog service turn from
		// overwriting the recovery epoch installed by a newer load. Once the
		// emergency creator is claimed, its published contract exclusively owns
		// stabilization until exact stereo retirement. The deadline below is
		// diagnostic only unless typed device-loss/unsafe-table evidence exists.
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		{
			const std::scoped_lock physicalLock(
				vrRenderScalePhysicalMutationMutex);
			if (vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_acquire) != mutation.serializationEpoch ||
				vrRenderScaleTerminalFailureSignaled.load(
					std::memory_order_acquire)) {
				return;
			}
		}

		bool recoveryRequestPublished = false;
		if (VRVendorRelatchPolicy::CanQueuePostMutationEmergencyRecovery(
				pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_acquire),
				vrRenderScalePostMutationEmergencyAttemptConsumed.load(
					std::memory_order_acquire),
				vrRenderScaleEmergencyRecoveryRequested.load(
					std::memory_order_acquire))) {
			if (IsOpenCompositeUpscalingBlocked()) {
				recoveryRequestPublished =
					EnsureVRRenderScaleProviderNeutralNativeRecovery(
						"bounded Open Composite post-mutation recovery",
						true);
			} else {
				const uint64_t recoveryEpoch = BeginVRRenderScalePostLoadRecovery();
				if (recoveryEpoch != 0) {
					pendingPostLoadRuntimeResetEpoch.store(
						recoveryEpoch,
						std::memory_order_release);
					const auto recoverySnapshot = perfMode.GetBootSnapshot();
					RequestPerfModeRenderTargetRecreate(
						"bounded post-mutation recovery",
						VRUpscalingTransitionOrigin::RecoveryRelatch,
						recoverySnapshot.valid && recoverySnapshot.active ?
							std::addressof(recoverySnapshot) :
							nullptr);
					recoveryRequestPublished =
						pendingPerfModeRenderTargetRecreate.load(
							std::memory_order_acquire) &&
						pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
							std::memory_order_acquire) == recoveryEpoch;
				}
			}
			if (recoveryRequestPublished) {
				const std::scoped_lock physicalLock(
					vrRenderScalePhysicalMutationMutex);
				if (vrRenderScalePostMutationSerializationEpoch.load(
						std::memory_order_acquire) == mutation.serializationEpoch &&
					!vrRenderScaleTerminalFailureSignaled.load(
						std::memory_order_acquire) &&
					!vrRenderScaleEmergencyRecoveryRequested.exchange(
						true,
						std::memory_order_acq_rel)) {
					const auto currentPhase =
						vrRenderScalePostMutationProgressPhase.load(
							std::memory_order_acquire);
					if (currentPhase <
						VRVendorRelatchPolicy::PostMutationProgressPhase::EmergencyRecoveryRequested) {
						vrRenderScalePostMutationProgressPhase.store(
							VRVendorRelatchPolicy::PostMutationProgressPhase::EmergencyRecoveryRequested,
							std::memory_order_release);
						vrRenderScalePostMutationLastProgressTickMs.store(
							std::max<uint64_t>(currentTickMs, 1u),
							std::memory_order_release);
					}
					firstEmergencyRequest = true;
				}
			}
		}
	}
	// The first request always gets one service turn, including after a debugger
	// pause. Once its creator is claimed, the original non-renewable diagnostic
	// clock prevents publication of another physical recovery request.
	if (firstEmergencyRequest)
		return;

	const auto currentMutation = GetVRRenderScalePhysicalMutationSnapshot();
	if (currentMutation.chainSerial == 0 ||
		currentMutation.chainSerial != mutation.chainSerial ||
		currentMutation.startTickMs != mutation.startTickMs ||
		!currentMutation.emergencyRecoveryRequested ||
		!VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
			mutation.startTickMs,
			currentTickMs,
			terminalDeadlineMs)) {
		return;
	}
	if (presentationGraceActive()) {
		// The end-of-frame Reset boundary services the creator's frame. Preserve
		// it and one complete following presentation turn, bounded by 500 ms, so
		// a successful stereo handoff can retire ownership before terminal action.
		return;
	}
	// Time alone is not typed evidence of device loss, discarded reachable
	// contents, or an unreconciled table. Keep the exact recovery owner alive
	// instead of deliberately crashing on a scheduler/presentation deadline.
	if (!vrRenderScaleTerminalDeadlineFailOpenLogged.exchange(
			true,
			std::memory_order_acq_rel)) {
		logger::error(
			"[VRRenderScale] Post-mutation recovery exceeded its diagnostic deadline without typed fatal evidence; continuing exact recovery. chainSerial={} epoch={} physicalEpoch={} phase={} context={}.",
			mutation.chainSerial,
			mutation.serializationEpoch,
			mutation.epoch,
			GetVRRenderScalePostMutationProgressPhaseName(mutation.progressPhase),
			a_context && *a_context ? a_context : "post-mutation watchdog");
	}
}

void Upscaling::ServiceDeferredVRRenderScaleRequestAfterPhysicalRecovery()
{
	if (!deferredVRRenderScaleRequestPending.load(
			std::memory_order_acquire)) {
		return;
	}
	const auto nativeRestoreProgress =
		GetVRLowPeakNativeRestoreProgress();
	if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
			std::memory_order_acquire) ||
		HasLiveVRRenderScaleProviderNeutralRecoveryWorker() ||
		VRVendorRelatchPolicy::ShouldDeferNativeRestoreSuccessor({
			.incomingEpoch = 0,
			.presentationGuardEpoch =
				GetVRNativeRestorePresentationGuardActiveEpoch(),
			.progress = nativeRestoreProgress,
		})) {
		return;
	}
	if (IsVRInitialLoadPresentationProtectionActive() ||
		IsVRPostLoadCompositorHoldActive()) {
		return;
	}
	const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
	if (vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire) != 0)
		return;
	const bool resetDeferred = std::exchange(deferredVRRenderScalePostLoadResetAfterPresentation, false);
	const bool relatchDeferred = std::exchange(deferredVRRenderScaleRelatchAfterPresentation, false);
	if (resetDeferred)
		RequestPostLoadRuntimeReset();
	else if (relatchDeferred)
		RequestPerfModeRenderTargetRecreate("deferred presentation successor", VRUpscalingTransitionOrigin::RecoveryRelatch);
	{
		const std::scoped_lock requestLock(pendingVRRenderScaleRequestMutex);
		if (!deferredVRRenderScaleRequestAfterPhysicalRecovery) {
			deferredVRRenderScaleRequestPending.store(false, std::memory_order_release);
			return;
		}
	}

	std::optional<VRRenderScaleDesiredProfile> deferredCandidate;
	{
		std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
		if (pendingVRRenderScaleRequest ||
			!deferredVRRenderScaleRequestAfterPhysicalRecovery) {
			return;
		}
		deferredCandidate =
			*deferredVRRenderScaleRequestAfterPhysicalRecovery;
	}
	if (ShouldDeferVRProviderRetirementSuccessor(
			*this,
			deferredCandidate->method,
			deferredCandidate->origin)) {
		return;
	}

	const bool retryRevalidated =
		deferredCandidate->startupNativeFallbackControlAction !=
			VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry ||
		CanRetryVRStartupNativeFallbackFromCSMenu(false);
	if (!retryRevalidated)
		return;

	std::optional<VRRenderScaleDesiredProfile> replay;
	{
		std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
		if (pendingVRRenderScaleRequest ||
			!deferredVRRenderScaleRequestAfterPhysicalRecovery ||
			deferredVRRenderScaleRequestAfterPhysicalRecovery->requestID !=
				deferredCandidate->requestID ||
			deferredVRRenderScaleRequestAfterPhysicalRecovery->transitionEpoch !=
				deferredCandidate->transitionEpoch) {
			return;
		}
		replay = *deferredVRRenderScaleRequestAfterPhysicalRecovery;
		replay->queuedFrame = globals::state ?
		                          std::max(globals::state->frameCount, 1u) :
		                          replay->queuedFrame;
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
		if (replay->stabilizerDoorHandoffSerial == 0 ||
			replay->stabilizerDoorHandoffSerial != currentLoadingSerial) {
			replay->stabilizerDoorHandoff = false;
			replay->stabilizerDoorHandoffSerial = 0;
		}
		pendingVRRenderScaleRequest = *replay;
		deferredVRRenderScaleRequestAfterPhysicalRecovery.reset();
		deferredVRRenderScaleRequestPending.store(
			false,
			std::memory_order_release);
		latestVRRenderScaleRequestID.store(
			replay->requestID,
			std::memory_order_release);
	}

	if (!RecordVRRenderScaleTransitionRequested(*replay)) {
		if (latestVRRenderScaleRequestID.load(
				std::memory_order_acquire) != replay->requestID) {
			return;
		}
		logger::warn(
			"[VRRenderScale] Deferred replay id={} epoch={} met an unresolved recovery admission boundary and remains suspended.",
			replay->requestID,
			replay->transitionEpoch);
		return;
	}
	InvalidateFrameScopedUpscalingState();
	logger::debug(
		"[VRRenderScale] Replayed deferred request id={} epoch={} origin={} after coherent recovery and provider retirement.",
		replay->requestID,
		replay->transitionEpoch,
		magic_enum::enum_name(replay->origin));
}

void Upscaling::SignalVRRenderScaleTerminalFailure(
	HRESULT a_result,
	HRESULT a_deviceReason,
	uint64_t a_mutationEpoch,
	const char* a_cause,
	const char* a_context,
	bool a_claimCurrentOwner,
	uint64_t a_expectedChainSerial,
	uint64_t a_expectedChainStartTickMs,
	bool a_forceTerminationOnRejectedClaim)
{
	if (a_mutationEpoch == 0 &&
		!a_claimCurrentOwner &&
		!a_forceTerminationOnRejectedClaim) {
		return;
	}

	VRRenderScalePhysicalMutationSnapshot mutation{};
	uint64_t claimedMutationEpoch = 0;
	uint64_t claimedTerminalDeadlineMs = 0;
	{
		const std::scoped_lock lock(vrRenderScalePhysicalMutationMutex);
		mutation.epoch =
			vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_acquire);
		mutation.serializationEpoch =
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire);
		mutation.chainSerial =
			vrRenderScalePostMutationChainSerial.load(
				std::memory_order_acquire);
		mutation.startTickMs =
			vrRenderScaleUnresolvedPhysicalMutationStartTickMs.load(
				std::memory_order_acquire);
		mutation.progressPhase =
			vrRenderScalePostMutationProgressPhase.load(
				std::memory_order_acquire);
		mutation.lastProgressTickMs =
			vrRenderScalePostMutationLastProgressTickMs.load(
				std::memory_order_acquire);
		claimedMutationEpoch = a_claimCurrentOwner ?
		                           mutation.serializationEpoch :
		                           a_mutationEpoch;
		const bool boundedDeadlineClaim = a_expectedChainSerial != 0;
		const uint64_t expectedChainSerial = boundedDeadlineClaim ?
		                                         a_expectedChainSerial :
		                                         mutation.chainSerial;
		const uint64_t expectedChainStartTickMs = boundedDeadlineClaim ?
		                                              a_expectedChainStartTickMs :
		                                              mutation.startTickMs;
		claimedTerminalDeadlineMs = boundedDeadlineClaim ?
		                                GetVRRenderScalePostMutationTerminalDeadlineMilliseconds(
											mutation.progressPhase) :
		                                0;
		const bool canClaimTerminalFailure =
			VRVendorRelatchPolicy::CanClaimPostMutationTerminalFailure({
				.serializationEpoch = mutation.serializationEpoch,
				.expectedSerializationEpoch = claimedMutationEpoch,
				.unresolvedPhysicalMutationEpoch = mutation.epoch,
				.chainSerial = mutation.chainSerial,
				.expectedChainSerial = expectedChainSerial,
				.chainStartTickMs = mutation.startTickMs,
				.expectedChainStartTickMs = expectedChainStartTickMs,
				.currentTickMs = ::GetTickCount64(),
				.terminalDeadlineMs = claimedTerminalDeadlineMs,
				.terminalAlreadySignaled =
					vrRenderScaleTerminalFailureSignaled.load(
						std::memory_order_acquire),
			});
		if (!canClaimTerminalFailure) {
			if (!a_forceTerminationOnRejectedClaim)
				return;
			// An unsafe DXGI resource table is process-global presentation state.
			// Even if an exact transition owner changed unexpectedly, this thread
			// must not return to Draw with discarded/decommitted identities reachable.
			claimedMutationEpoch = a_mutationEpoch != 0 ?
			                           a_mutationEpoch :
			                           mutation.serializationEpoch;
			vrRenderScaleTerminalFailureSignaled.store(
				true,
				std::memory_order_release);
		}

		if (canClaimTerminalFailure) {
			bool expected = false;
			if (!vrRenderScaleTerminalFailureSignaled.compare_exchange_strong(
					expected,
					true,
					std::memory_order_acq_rel,
					std::memory_order_acquire) &&
				!a_forceTerminationOnRejectedClaim) {
				return;
			}
		}
	}

	const uint32_t frame = globals::state ?
	                           std::max(globals::state->frameCount, 1u) :
	                           0u;
	const uint64_t transitionEpoch =
		pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire);
	const uint64_t recoveryEpoch =
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
			std::memory_order_acquire);
	const uint64_t currentTickMs = ::GetTickCount64();
	const uint64_t elapsedMs = mutation.startTickMs != 0 ?
	                               currentTickMs - mutation.startTickMs :
	                               0;
	const uint64_t progressElapsedMs =
		mutation.lastProgressTickMs != 0 ?
			currentTickMs - mutation.lastProgressTickMs :
			0;
	try {
		logger::critical(
			"[VRRenderScale][FATAL] No coherent in-process presentation or recovery route remains. Intentionally raising noncontinuable exception 0x{:08X} for crash logging. cause={} context={} chainSerial={} mutationEpoch={} physicalEpoch={} transitionEpoch={} recoveryEpoch={} frame={} elapsedMs={} progressPhase={} lastProgressElapsedMs={} terminalDeadlineMs={} debuggerAttached={} result=0x{:08X} deviceReason=0x{:08X}",
			static_cast<uint32_t>(kVRRenderScaleTerminalFailureExceptionCode),
			a_cause && *a_cause ? a_cause : "unrecoverable render-scale mutation",
			a_context && *a_context ? a_context : "render-scale work",
			mutation.chainSerial,
			claimedMutationEpoch,
			mutation.epoch,
			transitionEpoch,
			recoveryEpoch,
			frame,
			elapsedMs,
			GetVRRenderScalePostMutationProgressPhaseName(
				mutation.progressPhase),
			progressElapsedMs,
			claimedTerminalDeadlineMs,
			BoolText(::IsDebuggerPresent() != FALSE),
			static_cast<uint32_t>(a_result),
			static_cast<uint32_t>(a_deviceReason));
		if (const auto log = spdlog::default_logger())
			log->flush();
	} catch (...) {
		// Failure reporting must not turn a terminal presentation failure back into
		// an indefinite black presentation.
	}

	const ULONG_PTR exceptionArguments[]{
		static_cast<ULONG_PTR>(mutation.chainSerial),
		static_cast<ULONG_PTR>(claimedMutationEpoch),
		static_cast<ULONG_PTR>(static_cast<uint32_t>(a_result)),
		static_cast<ULONG_PTR>(static_cast<uint32_t>(a_deviceReason)),
		static_cast<ULONG_PTR>(transitionEpoch),
		static_cast<ULONG_PTR>(recoveryEpoch),
		static_cast<ULONG_PTR>(frame),
	};
	RaiseVRRenderScaleTerminalFailure(exceptionArguments);
}

[[noreturn]] void Upscaling::ForceVRRenderScaleTerminalFailure(
	HRESULT a_result,
	HRESULT a_deviceReason,
	uint64_t a_mutationEpoch,
	const char* a_cause,
	const char* a_context)
{
	SignalVRRenderScaleTerminalFailure(
		a_result,
		a_deviceReason,
		a_mutationEpoch,
		a_cause,
		a_context,
		false,
		0,
		0,
		true);
	// The forced Signal path raises a noncontinuable exception and retains a
	// TerminateProcess fallback. Preserve the noreturn contract even if an
	// unsupported host intercepts both APIs.
	std::terminate();
}

[[noreturn]] void Upscaling::TerminateVRSubmitStageDeviceLoss(HRESULT a_result, HRESULT a_deviceReason, const char* a_context)
{
	// Fatal reporting must finish before another detector can replace its evidence.
	static std::once_flag reportOnce;
	try {
		std::call_once(reportOnce, [&]() {
			submitStageDeviceLost.store(true, std::memory_order_release);
			vrRenderScaleTerminalFailureSignaled.store(true, std::memory_order_release);
			const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
			const auto& boot = perfMode.GetBootSnapshot();
			const uint64_t transitionEpoch = pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire);
			const uint64_t recoveryEpoch = pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(std::memory_order_acquire);
			const uint64_t physicalEpoch = vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire);
			const uint64_t serializationEpoch = vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire);
			bool reportFlushed = false;
			try {
				if (const auto log = spdlog::default_logger()) {
					// A terminal report must survive the user's normal logging threshold.
					if (!log->should_log(spdlog::level::critical))
						log->set_level(spdlog::level::critical);
					log->critical(
						"[Upscaling][FATAL] Primary D3D11 device lost; stopping before cleanup or compositor submission. exception=0x{:08X} context={} result=0x{:08X} deviceReason=0x{:08X} frame={} thread={} bootValid={} bootActive={} method={} quality={} renderScaleEnabled={} renderScale={:.3f} renderEye={}x{} displayEye={}x{} generation={} preparedFrame={} preparedEyeMask=0x{:X} preparedGeneration={} vendorFrame={} vendorEyeMask=0x{:X} vendorMethod={} vendorDLSSQuality={} vendorGeneration={} initialLoadProtection={} postLoadReset={} postLoadHoldState={} transitionEpoch={} recoveryEpoch={} physicalEpoch={} serializationEpoch={}",
						static_cast<uint32_t>(kVRRenderScaleTerminalFailureExceptionCode),
						a_context && *a_context ? a_context : "submit-stage work",
						static_cast<uint32_t>(a_result), static_cast<uint32_t>(a_deviceReason), frame, ::GetCurrentThreadId(),
						boot.valid, boot.active, static_cast<uint32_t>(boot.method), boot.qualityMode, boot.renderScaleEnabled, boot.renderScale,
						boot.renderEyeWidth, boot.renderEyeHeight, boot.displayEyeWidth, boot.displayEyeHeight, boot.generation,
						submitStagePreparedFrame, submitStagePreparedEyeMask, submitStagePreparedGeneration,
						submitStageVendorAdmissionFrame, submitStageVendorAdmissionEyeMask, submitStageVendorAdmissionMethod,
						submitStageVendorAdmissionDLSSQualityMode, submitStageVendorAdmissionGeneration,
						vrInitialLoadPresentationProtectionActive.load(std::memory_order_acquire),
						postLoadRuntimeResetPending.load(std::memory_order_acquire),
						vrPostLoadCompositorHoldState.load(std::memory_order_acquire),
						transitionEpoch, recoveryEpoch, physicalEpoch, serializationEpoch);
					log->flush();
					reportFlushed = true;
				}
			} catch (...) {
				reportFlushed = false;
			}
			if (!reportFlushed) {
				::OutputDebugStringA("CSX: primary D3D11 device loss; log unavailable, preserving HRESULTs in the fatal exception.\n");
			}
			const ULONG_PTR exceptionArguments[]{
				0, serializationEpoch, static_cast<ULONG_PTR>(static_cast<uint32_t>(a_result)),
				static_cast<ULONG_PTR>(static_cast<uint32_t>(a_deviceReason)), transitionEpoch, recoveryEpoch, frame,
				reinterpret_cast<ULONG_PTR>(a_context)
			};
			RaiseVRRenderScaleTerminalFailure(exceptionArguments);
		});
	} catch (...) {
		::OutputDebugStringA("CSX: device-loss reporting failed; preserving HRESULTs in the fatal exception.\n");
	}
	const ULONG_PTR exceptionArguments[]{
		0, 0, static_cast<ULONG_PTR>(static_cast<uint32_t>(a_result)),
		static_cast<ULONG_PTR>(static_cast<uint32_t>(a_deviceReason)), 0, 0, 0, reinterpret_cast<ULONG_PTR>(a_context)
	};
	RaiseVRRenderScaleTerminalFailure(exceptionArguments);
}
