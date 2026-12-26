#include "Deferred.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/UpscalingProviderSelectionPolicy.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Hooks.h"
#include "Menu.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/GpuMemoryBudget.h"
#include "Utils/OpenCompositeInterop.h"
#include <Psapi.h>
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <dxgi1_5.h>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <utility>

#pragma comment(lib, "Psapi.lib")

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	// An active-to-native relatch keeps the last known-good presentation latch
	// until physical native targets converge. Only the synchronous engine-create
	// thread observes this override, so concurrent OpenVR submission still sees
	// the previous active presentation contract if recreation fails.
	thread_local bool g_vrNativeRenderTargetRecreateOverrideActive = false;
	thread_local bool g_vrRelatchFrameBoundaryActive = false;
	thread_local uint64_t g_vrRelatchDrainCommitEpoch = 0;
	VRRenderScaleSystemCommitSample QueryVRRenderScaleSystemCommit() noexcept
	{
		VRRenderScaleSystemCommitSample sample{};
		MEMORYSTATUSEX memoryStatus{};
		memoryStatus.dwLength = static_cast<DWORD>(sizeof(memoryStatus));
		if (::GlobalMemoryStatusEx(&memoryStatus) && memoryStatus.ullTotalPageFile != 0) {
			sample.valid = true;
			sample.limitBytes = memoryStatus.ullTotalPageFile;
			sample.headroomBytes = std::min<uint64_t>(memoryStatus.ullAvailPageFile, sample.limitBytes);
			sample.usageBytes = sample.limitBytes - sample.headroomBytes;
			sample.ratio = static_cast<double>(sample.usageBytes) / static_cast<double>(sample.limitBytes);
		}

#ifdef DEVBENCH_BRIDGE_ENABLED
		PROCESS_MEMORY_COUNTERS_EX processMemory{};
		processMemory.cb = static_cast<DWORD>(sizeof(processMemory));
		if (::GetProcessMemoryInfo(
				::GetCurrentProcess(),
				reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&processMemory),
				processMemory.cb)) {
			sample.processPrivateUsageValid = true;
			sample.processPrivateUsageBytes = processMemory.PrivateUsage;
		}
#endif
		return sample;
	}

	uint64_t GetVRRenderScaleSystemCommitReserve(uint64_t a_commitLimitBytes) noexcept
	{
		if (a_commitLimitBytes == 0)
			return 0;

		const uint64_t scaledReserve = a_commitLimitBytes / kVRRenderScaleSystemCommitReserveScaleDenominator;
		return std::min(
			a_commitLimitBytes,
			std::clamp(
				scaledReserve,
				kVRRenderScaleSystemCommitMinimumReserveBytes,
				kVRRenderScaleSystemCommitMaximumReserveBytes));
	}

	uint64_t GetVRRenderScaleSystemCommitAdmissionLimit(uint64_t a_commitLimitBytes) noexcept
	{
		return a_commitLimitBytes - GetVRRenderScaleSystemCommitReserve(a_commitLimitBytes);
	}

	uint64_t GetVRRenderScaleDoorHandoffSystemCommitAdmissionLimit(uint64_t a_commitLimitBytes) noexcept
	{
		return a_commitLimitBytes > kVRRenderScaleSystemCommitMinimumReserveBytes ?
		           a_commitLimitBytes - kVRRenderScaleSystemCommitMinimumReserveBytes :
		           0u;
	}
}

void Upscaling::RequestPostLoadRuntimeReset()
{
	if (!globals::game::isVR)
		return;
	// Publish the recovery owner in the same latest-wins queue transaction that
	// creates it. Otherwise two load callbacks can finish Begin in one order and
	// store their epochs in the reverse order.
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);

	if (ShouldDeferVRRenderScalePresentationSuccessor()) {
		DeferVRRenderScalePresentationRelatch(true);
		return;
	}

	// Fixed-resolution vendor upscaling has no physical post-load contract to
	// reconcile. Avoid extending its safe-mode window when the active method is
	// unchanged and no vendor reset or target recreation is pending.
	if (IsVRFixedVendorPostLoadResetNoOp(*this)) {
		const uint64_t staleRecoveryEpoch =
			pendingPostLoadRuntimeResetEpoch.exchange(0, std::memory_order_acq_rel);
		postLoadRuntimeResetPending.store(false, std::memory_order_release);
		if (staleRecoveryEpoch != 0)
			CompleteVRRenderScalePostLoadRecovery(staleRecoveryEpoch, 0);
		InvalidateFrameScopedUpscalingState();
		if (ShouldEmitUpscalingDiagLogs()) {
			auto* state = globals::state;
			logger::debug(
				"[Upscaling][Diag] Skipped no-op fixed-resolution VR post-load runtime reset frame={} method={} quality={} screen={}x{}",
				state ? state->frameCount : 0u,
				magic_enum::enum_name(GetConfiguredUpscaleMethodForTransition()),
				ClampQualityModeUInt(settings.qualityMode),
				state ? ClampPositiveDimension(state->screenSize.x) : 0u,
				state ? ClampPositiveDimension(state->screenSize.y) : 0u);
		}
		return;
	}

	const uint64_t recoveryEpoch = BeginVRRenderScalePostLoadRecovery();
	pendingPostLoadRuntimeResetEpoch.store(recoveryEpoch, std::memory_order_release);
	postLoadRuntimeResetPending.store(true, std::memory_order_release);
	InvalidateFrameScopedUpscalingState();
	auto* state = globals::state;
	const bool emitDiagLogs = ShouldEmitUpscalingDiagLogs();
	if (emitDiagLogs) {
		const auto method = GetConfiguredUpscaleMethodForTransition();
		logger::debug(
			"[Upscaling][Diag] Armed VR post-load runtime reset recoveryEpoch={} frame={} method={} renderScaleMode={} perfMode={} quality={} pendingDLSS={} pendingFSR={} screen={}x{}",
			recoveryEpoch,
			state ? state->frameCount : 0u,
			magic_enum::enum_name(method),
			BoolText(IsRenderScaleModeRequested()),
			BoolText(ClampToggleUInt(settings.perfMode) != 0),
			ClampQualityModeUInt(settings.qualityMode),
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			state ? ClampPositiveDimension(state->screenSize.x) : 0u,
			state ? ClampPositiveDimension(state->screenSize.y) : 0u);
	}
}

void Upscaling::RequestPerfModeRenderTargetRecreate(
	const char* a_reason,
	VRUpscalingTransitionOrigin a_origin,
	const PerfModeState::BootSnapshot* a_recoverySnapshot,
	uint32_t a_minDelayFrames,
	bool a_providerNeutralNativeRecovery)
{
	if (!globals::game::isVR)
		return;

	if (IsOpenCompositeUpscalingBlocked() &&
		!a_providerNeutralNativeRecovery)
		return;

	const auto configuredMethod = GetConfiguredUpscaleMethodForTransition();
	const bool perfModeActive = IsVRRenderScaleModeLatched();
	const bool perfModeEligible = perfMode.IsEligible(settings, configuredMethod);
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	if (ShouldDeferVRRenderScalePresentationSuccessor()) {
		DeferVRRenderScalePresentationRelatch(false);
		return;
	}

	const uint64_t providerNeutralOwnerEpoch =
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
			std::memory_order_acquire);
	const bool liveProviderNeutralTuple =
		providerNeutralOwnerEpoch != 0 &&
		pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire) == providerNeutralOwnerEpoch &&
		(pendingPerfModeRenderTargetRecreate.load(
			 std::memory_order_acquire) ||
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire));
	if (liveProviderNeutralTuple && !a_providerNeutralNativeRecovery) {
		const auto providerController = GetVRRenderScaleTransitionSnapshot();
		if (providerController.targetEpoch == providerNeutralOwnerEpoch) {
			// The internal kNONE tuple is immutable until it reaches creator entry.
			// Same-epoch recovery notifications may adopt a newer LoadingMenu recovery
			// owner, but must not replace its empty recovery snapshot with the active
			// vendor contract.
			const uint64_t successorRecoveryEpoch =
				pendingPostLoadRuntimeResetEpoch.load(
					std::memory_order_acquire);
			if (successorRecoveryEpoch != 0) {
				const std::scoped_lock recoveryOwnerLock(
					vrPostLoadCompositorHoldMutex,
					g_vrLoadingMenuGateReconciliationMutex,
					g_vrLoadingTransitionSerialMutex,
					vrRenderScalePhysicalMutationMutex,
					vrRenderScaleTransitionControllerMutex);
				const uint64_t currentLoadingSerial =
					g_vrLoadingTransitionSerial.load(
						std::memory_order_relaxed);
				auto& recovery =
					vrRenderScaleTransitionController.postLoadRecovery;
				const uint64_t physicalEpoch =
					vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
						std::memory_order_relaxed);
				const uint64_t serializationEpoch =
					vrRenderScalePostMutationSerializationEpoch.load(
						std::memory_order_relaxed);
				const bool exactProviderChain =
					(physicalEpoch == 0 ||
						physicalEpoch == providerNeutralOwnerEpoch) &&
					(serializationEpoch == 0 ||
						serializationEpoch == providerNeutralOwnerEpoch);
				const bool canAdoptRecovery =
					exactProviderChain &&
					recovery.active &&
					recovery.recoveryEpoch == successorRecoveryEpoch &&
					recovery.loadingSerial == currentLoadingSerial &&
					(recovery.transitionEpoch == 0 ||
						recovery.transitionEpoch == providerNeutralOwnerEpoch);
				if (canAdoptRecovery) {
					if (recovery.transitionEpoch == 0) {
						recovery.transitionEpoch = providerNeutralOwnerEpoch;
						++vrRenderScaleTransitionController.revision;
					}
					pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
						successorRecoveryEpoch,
						std::memory_order_release);
					pendingVRRenderScaleRecoverySnapshot = {};
					pendingPerfModeRenderTargetRecreateForcePhysical.store(
						true,
						std::memory_order_release);
					if (vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
							std::memory_order_relaxed) ==
						providerNeutralOwnerEpoch) {
						const uint64_t fallbackLoadingSerial =
							vrRenderScalePreMutationNativeFallbackLoadingSerial.load(
								std::memory_order_relaxed);
						const uint64_t fallbackStartTickMs =
							vrRenderScalePreMutationNativeFallbackStartTickMs.load(
								std::memory_order_relaxed);
						const bool currentLoadingSerialOpen =
							g_vrLoadingTransitionSerialOpen.load(
								std::memory_order_relaxed);
						const uint64_t transferredStartTickMs =
							VRVendorRelatchPolicy::SelectPreMutationNativeFallbackStartTick({
								.fallbackLoadingSerial = fallbackLoadingSerial,
								.currentLoadingSerial = currentLoadingSerial,
								.fallbackStartTickMs = fallbackStartTickMs,
								.currentLoadingCloseTickMs =
									g_vrLoadingTransitionCloseTickMs.load(
										std::memory_order_relaxed),
								.currentLoadingSerialOpen = currentLoadingSerialOpen,
							});
						uint64_t expectedFallbackEpoch = providerNeutralOwnerEpoch;
						if (vrRenderScalePreMutationNativeFallbackTransitionEpoch
								.compare_exchange_strong(
									expectedFallbackEpoch,
									0,
									std::memory_order_acq_rel,
									std::memory_order_relaxed)) {
							// A complete newer loading generation transfers the longer
							// budget exactly to its close edge. Same-generation recovery
							// adoption changes only recovery ownership and cannot renew it.
							if (currentLoadingSerial != 0 &&
								currentLoadingSerial != fallbackLoadingSerial &&
								!currentLoadingSerialOpen &&
								transferredStartTickMs != 0) {
								vrRenderScalePreMutationNativeFallbackHoldEpoch.store(
									0,
									std::memory_order_relaxed);
								vrRenderScalePreMutationNativeFallbackLoadingSerial.store(
									currentLoadingSerial,
									std::memory_order_relaxed);
								vrRenderScalePreMutationNativeFallbackStartTickMs.store(
									transferredStartTickMs,
									std::memory_order_relaxed);
							}
							vrRenderScalePreMutationNativeFallbackRecoveryEpoch.store(
								successorRecoveryEpoch,
								std::memory_order_relaxed);
							vrRenderScalePreMutationNativeFallbackTransitionEpoch.store(
								providerNeutralOwnerEpoch,
								std::memory_order_release);
						}
					}
				}
			}
			return;
		}

		// A genuinely newer controller epoch supersedes the pre-mutation worker.
		// Retire only the old exact markers before publishing the new tuple.
		ClearVRRenderScalePreMutationNativeFallback(
			providerNeutralOwnerEpoch);
		uint64_t expectedProviderEpoch = providerNeutralOwnerEpoch;
		(void)vrRenderScaleProviderNeutralNativeRecoveryEpoch.compare_exchange_strong(
			expectedProviderEpoch,
			0,
			std::memory_order_acq_rel,
			std::memory_order_acquire);
	}
	uint64_t supersededPostLoadRecoveryEpoch = 0;
	auto completeSupersededPostLoadRecovery = ScopeExit([&]() {
		if (supersededPostLoadRecoveryEpoch != 0) {
			CompleteVRRenderScalePostLoadRecovery(
				supersededPostLoadRecoveryEpoch,
				0);
		}
	});
	// The recovery owner is part of the serialized immutable tuple. Read it only
	// after taking the queue so an older requester cannot publish a superseded
	// recovery epoch after a newer load has already installed its owner.
	const uint64_t postLoadRecoveryEpoch =
		pendingPostLoadRuntimeResetEpoch.load(std::memory_order_acquire);
	const bool postLoadRecoveryRelatch =
		IsVRRenderScaleRecoveryOrigin(a_origin) && postLoadRecoveryEpoch != 0;
	const uint64_t nativeRestoreGuardEpoch =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire);
	const auto guardControllerSnapshot =
		GetVRRenderScaleTransitionSnapshot();
	const bool nativeRestoreGuardRecoveryRelatch =
		a_origin == VRUpscalingTransitionOrigin::RecoveryRelatch &&
		nativeRestoreGuardEpoch != 0 &&
		guardControllerSnapshot.targetEpoch == nativeRestoreGuardEpoch;
	if (!VRVendorRelatchPolicy::AllowsPhysicalRelatch({
			.renderScaleActive = perfModeActive,
			.renderScaleEligible = perfModeEligible,
			.restartRequired = perfMode.HasRestartRequiredChange(),
			.postLoadRecovery = postLoadRecoveryRelatch,
			.nativeRestoreRecovery = nativeRestoreGuardRecoveryRelatch,
			.providerNeutralRecovery = a_providerNeutralNativeRecovery,
			.vendorEvaluationSelected =
				IsVendorUpscalingMethod(configuredMethod),
		})) {
		return;
	}

	const auto controllerSnapshot = GetVRRenderScaleTransitionSnapshot();
	const VRRenderScaleProfileSnapshot* pendingControllerProfile = nullptr;
	if (controllerSnapshot.requested.valid &&
		controllerSnapshot.requested.transitionEpoch ==
			controllerSnapshot.targetEpoch) {
		pendingControllerProfile = std::addressof(controllerSnapshot.requested);
	} else if (controllerSnapshot.applying.valid &&
			   controllerSnapshot.applying.transitionEpoch ==
				   controllerSnapshot.targetEpoch) {
		pendingControllerProfile = std::addressof(controllerSnapshot.applying);
	}
	const bool directMenuRequestRelatch =
		VRVendorRelatchPolicy::CanUseDirectMenuRequestPacing(
			pendingControllerProfile ?
				pendingControllerProfile->directMenuEdit :
				false,
			pendingControllerProfile ? pendingControllerProfile->requestID : 0);
	const bool requirePostLoadSettle = UsesVRRenderScalePostLoadSettle(*this, configuredMethod, a_origin);
	const auto currentOrigin = LoadVRUpscalingTransitionOrigin(pendingPerfModeRenderTargetRecreateOrigin);
	const bool wasPending =
		pendingPerfModeRenderTargetRecreate.load(
			std::memory_order_acquire);
	const bool controllerTransitionInFlight =
		controllerSnapshot.state != VRRenderScaleTransitionState::Idle &&
		controllerSnapshot.state != VRRenderScaleTransitionState::Active;
	const uint64_t existingRelatchEpoch = pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire);
	const uint64_t relatchEpoch =
		controllerTransitionInFlight && controllerSnapshot.targetEpoch != 0 ?
			controllerSnapshot.targetEpoch :
			(wasPending && existingRelatchEpoch != 0 ? existingRelatchEpoch : AllocateVRRenderScaleTransitionEpoch());
	const bool newPhysicalTuple =
		!wasPending ||
		existingRelatchEpoch == 0 ||
		relatchEpoch != existingRelatchEpoch;
	if (newPhysicalTuple) {
		pendingPerfModeRenderTargetRecreateForcePhysical.store(
			false,
			std::memory_order_release);
	}
	pendingPerfModeRenderTargetRecreateEpoch.store(relatchEpoch, std::memory_order_release);
	uint32_t relatchContractGeneration =
		pendingVRRenderScaleContractGeneration.load(
			std::memory_order_acquire);
	if (newPhysicalTuple) {
		const uint32_t generation = vrRenderScaleNextContractGeneration.fetch_add(1, std::memory_order_acq_rel);
		relatchContractGeneration = std::max(generation, 1u);
		pendingVRRenderScaleContractGeneration.store(
			relatchContractGeneration,
			std::memory_order_release);
	} else if (relatchContractGeneration == 0) {
		const uint32_t generation = vrRenderScaleNextContractGeneration.fetch_add(1, std::memory_order_acq_rel);
		relatchContractGeneration = std::max(generation, 1u);
		pendingVRRenderScaleContractGeneration.store(
			relatchContractGeneration,
			std::memory_order_release);
	}
	BindVRRenderScaleRelatchEpoch(
		relatchEpoch,
		relatchContractGeneration);
	const bool storeRelatchOrigin =
		newPhysicalTuple ||
		ShouldStoreVRUpscalingTransitionOrigin(currentOrigin, a_origin, wasPending);
	if (storeRelatchOrigin) {
		pendingPerfModeRenderTargetRecreateOrigin.store(static_cast<uint32_t>(a_origin), std::memory_order_release);
	}
	if (newPhysicalTuple ||
		ShouldStoreVRRenderScalePostLoadSettle(wasPending, currentOrigin, a_origin)) {
		pendingPerfModeRenderTargetRecreatePostLoadSettle.store(requirePostLoadSettle, std::memory_order_release);
	}
	const auto effectiveOrigin = storeRelatchOrigin ? a_origin : currentOrigin;
	const bool rc94PostLoadDoorRequest =
		IsCurrentVRFpsStabilizerDoorHandoff(*this, relatchEpoch);
	// Post-load recovery owns only its protected recovery/door transaction. Once
	// that reset has transferred, a higher-priority CSX-menu profile supersedes
	// the recovery gate instead of inheriting it indefinitely. VRAPI remains
	// eligible to carry recovery ownership because the Stabilizer uses it for
	// protected door handoffs.
	const bool csMenuSupersedesTransferredRecovery =
		effectiveOrigin == VRUpscalingTransitionOrigin::CSMenu &&
		postLoadRecoveryEpoch != 0 &&
		!postLoadRuntimeResetPending.load(std::memory_order_acquire);
	if (csMenuSupersedesTransferredRecovery) {
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
			0,
			std::memory_order_release);
		supersededPostLoadRecoveryEpoch = postLoadRecoveryEpoch;
	} else if (postLoadRecoveryEpoch != 0) {
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
			postLoadRecoveryEpoch,
			std::memory_order_release);
	} else if (storeRelatchOrigin) {
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(0, std::memory_order_release);
	}
	const uint64_t queuedRecoveryEpoch =
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
			std::memory_order_acquire);
	if (queuedRecoveryEpoch != 0) {
		const std::scoped_lock loadingOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		std::scoped_lock controllerLock(
			vrRenderScaleTransitionControllerMutex);
		auto& recovery =
			vrRenderScaleTransitionController.postLoadRecovery;
		if (VRVendorRelatchPolicy::CanBindPostLoadRecoveryTransition({
				.recoveryActive = recovery.active,
				.physicalMutationStarted = recovery.engineTargetCreateEntered,
				.recoveryEpoch = recovery.recoveryEpoch,
				.expectedRecoveryEpoch = queuedRecoveryEpoch,
				.transitionEpoch = recovery.transitionEpoch,
				.expectedTransitionEpoch = relatchEpoch,
				.loadingSerial = recovery.loadingSerial,
				.currentLoadingSerial = currentLoadingSerial,
			})) {
			if (recovery.transitionEpoch == 0) {
				recovery.transitionEpoch = relatchEpoch;
				++vrRenderScaleTransitionController.revision;
			}
		}
	}
	if (a_providerNeutralNativeRecovery) {
		pendingVRRenderScaleRecoverySnapshot = {};
		pendingPerfModeRenderTargetRecreateForcePhysical.store(
			true,
			std::memory_order_release);
	} else if (pendingControllerProfile &&
			   IsVRRenderScaleNativeRecoveryProfile(*pendingControllerProfile, relatchEpoch)) {
		// The physical tuple must retain the native recovery decision after its
		// controller owner advances or retires.
		pendingVRRenderScaleRecoverySnapshot = {};
	} else if (IsVRRenderScaleRecoveryOrigin(effectiveOrigin) ||
			   (effectiveOrigin == VRUpscalingTransitionOrigin::PostLoadSync &&
				   a_recoverySnapshot &&
				   a_recoverySnapshot->valid &&
				   a_recoverySnapshot->active)) {
		if (a_recoverySnapshot && a_recoverySnapshot->valid && a_recoverySnapshot->active) {
			pendingVRRenderScaleRecoverySnapshot = *a_recoverySnapshot;
		} else {
			const auto& activeSnapshot = perfMode.GetBootSnapshot();
			pendingVRRenderScaleRecoverySnapshot =
				activeSnapshot.valid && activeSnapshot.active ?
					activeSnapshot :
					PerfModeState::BootSnapshot{};
		}
	} else {
		pendingVRRenderScaleRecoverySnapshot = {};
	}
	const uint32_t currentFrame = globals::state ?
	                                  std::max(globals::state->frameCount, 1u) :
	                                  1u;
	const bool immutableSettingsRequest =
		pendingControllerProfile &&
		pendingControllerProfile->origin == effectiveOrigin &&
		IsExplicitSettingsVRRenderScaleTransitionOrigin(effectiveOrigin);
	const bool protectedRecoveryPacing =
		rc94PostLoadDoorRequest || requirePostLoadSettle ||
		queuedRecoveryEpoch != 0 || a_providerNeutralNativeRecovery ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire);
	const uint32_t relatchDelayFrames =
		VRVendorRelatchPolicy::SelectInitialRelatchDelayFrames({
			.newPhysicalTuple = newPhysicalTuple,
			.directMenuRequest = directMenuRequestRelatch,
			.immutableSettingsRequest = immutableSettingsRequest,
			.protectedRecovery = protectedRecoveryPacing,
			.requestID = pendingControllerProfile ? pendingControllerProfile->requestID : 0,
			.requestQueuedFrame = pendingControllerProfile ? pendingControllerProfile->queuedFrame : 0,
			.currentFrame = currentFrame,
			.coalescingFrames = kVRUpscalingTransitionApplyDelayFrames,
			.ordinaryDelayFrames = kVRUpscalingTransitionApplyDelayFrames,
			.minimumDelayFrames = a_minDelayFrames,
		});
	const uint32_t previousRelatchDelay = pendingPerfModeRenderTargetRecreateDelayFrames.load(std::memory_order_acquire);
	if (rc94PostLoadDoorRequest) {
		// A post-load runtime reset can have left an older physical request queued.
		// Start the destination contract's own RC94 physical delay now; otherwise
		// that stale timestamp permits same-frame request consumption and relatch.
		// Same-epoch duplicate requests retain any longer busy/OOM safety backoff.
		const uint32_t retainedSafetyBackoff = newPhysicalTuple ?
		                                           0u :
		                                           std::max(previousRelatchDelay, relatchDelayFrames);
		MarkVRFpsStabilizerDoorRelatchQueued(retainedSafetyBackoff);
	} else if (newPhysicalTuple || relatchDelayFrames > previousRelatchDelay) {
		if (newPhysicalTuple) {
			pendingPerfModeRenderTargetRecreateDelayFrames.store(
				0,
				std::memory_order_release);
		}
		MarkPerfModeRenderTargetRecreateQueued(relatchDelayFrames);
	}
	RequestHistoryReset();
	InvalidateFrameScopedUpscalingState();
	BeginVRRenderScaleInfoTransition(relatchEpoch, a_reason);
	SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, a_reason ? a_reason : "render-target relatch queued");
	// Publish the queue-ready flag only after the epoch, generation, origin,
	// recovery owner, and delay form one complete request under the queue lock.
	pendingPerfModeRenderTargetRecreate.store(
		true,
		std::memory_order_release);
	if (wasPending)
		return;

	const bool emitDiagLogs = ShouldEmitUpscalingDiagLogs();
	if (emitDiagLogs) {
		auto* state = globals::state;
		logger::debug(
			"[VRRenderScale][Diag] Queued render-target relatch{}{} epoch={} origin={} method={} frame={} postLoadSettle={} renderScaleMode={} perfMode={} quality={} pendingPostLoadReset={} pendingDLSS={} pendingFSR={} hmd={}x{}",
			a_reason && *a_reason ? ": " : "",
			a_reason && *a_reason ? a_reason : "",
			relatchEpoch,
			magic_enum::enum_name(a_origin),
			magic_enum::enum_name(configuredMethod),
			state ? state->frameCount : 0u,
			BoolText(pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire)),
			BoolText(IsRenderScaleModeRequested()),
			BoolText(ClampToggleUInt(settings.perfMode) != 0),
			ClampQualityModeUInt(settings.qualityMode),
			BoolText(postLoadRuntimeResetPending.load(std::memory_order_acquire)),
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			perfMode.trueHMDEyeWidth,
			perfMode.trueHMDEyeHeight);
	}
}

bool Upscaling::RequiresVRRenderScaleRelatchFrameBoundary() const
{
	const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
	return RequiresVRRenderScaleRelatchFrameBoundaryLocked();
}

bool Upscaling::RequiresVRRenderScaleRelatchFrameBoundaryLocked() const
{
	if (!globals::game::isVR || !pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(std::memory_order_acquire) != 0 ||
		pendingPerfModeRenderTargetRecreateForcePhysical.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) || IsSubmitStageDeviceLost())
		return false;
	const auto origin = LoadVRUpscalingTransitionOrigin(pendingPerfModeRenderTargetRecreateOrigin);
	const auto epoch = pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire);
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const auto matches = [&](const VRRenderScaleProfileSnapshot& a_profile) {
		return a_profile.valid && a_profile.requestID != 0 &&
		       a_profile.transitionEpoch == epoch && a_profile.origin == origin;
	};
	return epoch != 0 && controller.targetEpoch == epoch &&
	       IsExplicitSettingsVRRenderScaleTransitionOrigin(origin) &&
	       (matches(controller.requested) || matches(controller.applying));
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::RecordVRRenderScaleRelatchDrainEvent(
	VRRenderScaleRetryTelemetry::EventType a_type, const char* a_reason)
{
	VRRenderScaleRetryTelemetry::Event event{};
	event.type = a_type;
	event.reason = a_reason;
	event.generation = vrRenderScaleRelatchDrain.targetGeneration;
	event.context = vrRenderScaleRelatchDrain.context;
	event.beginFrame = vrRenderScaleRelatchDrain.beginFrame;
	event.pendingObservations = vrRenderScaleRelatchDrain.polls;
	event.ownedRelease.observed = true;
	event.ownedRelease.sourceGeneration = vrRenderScaleRelatchDrain.sourceGeneration;
	event.ownedRelease.requiredProviders = (vrRenderScaleRelatchDrain.needsFSR ? 1u : 0u) |
	                                       (vrRenderScaleRelatchDrain.needsDLSS ? 2u : 0u);
	event.ownedRelease.fsrRevision = vrRenderScaleRelatchDrain.fsrRevision;
	event.ownedRelease.dlssRevision = vrRenderScaleRelatchDrain.dlssRevision;
	event.ownedRelease.fsrTicketSerial = vrRenderScaleRelatchDrain.fsrTicket;
	event.ownedRelease.dlssTicketSerial = vrRenderScaleRelatchDrain.dlssTicket;
	event.ownedRelease.deviceIdentity = reinterpret_cast<uintptr_t>(vrRenderScaleRelatchDrain.device.get());
	event.ownedRelease.contextIdentity = reinterpret_cast<uintptr_t>(vrRenderScaleRelatchDrain.contextOwner.get());
	event.ownedRelease.queueIdentity = reinterpret_cast<uintptr_t>(vrRenderScaleRelatchDrain.runtimeQueue.get());
	fidelityFX.CaptureFSRRelatchDrainTelemetry(event);
	streamline.CaptureDLSSRelatchDrainTelemetry(event);
	RecordVRRenderScaleRetryEvent(event);
}
#endif

void Upscaling::ClearVRRenderScaleRelatchDrain()
{
	fidelityFX.CancelFSRRelatchDrain();
	streamline.CancelDLSSRelatchDrain();
	vrRenderScaleRelatchDrain = {};
	vrRenderScaleRelatchDrainEpoch.store(0, std::memory_order_release);
}

Upscaling::VRVendorResourceResetResult Upscaling::PollVRRenderScaleRelatchDrain()
{
	auto& drain = vrRenderScaleRelatchDrain;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (drain.polls != std::numeric_limits<uint32_t>::max())
		++drain.polls;
#endif
	if (drain.epoch == 0 || IsSubmitStageDeviceLost() ||
		fidelityFX.IsHostFSRStateQuarantined() || fidelityFX.IsRuntimeUpscalerFailureLatched())
		return VRVendorResourceResetResult::Failed;
	const auto fsr = drain.needsFSR ? fidelityFX.PollFSRRelatchDrain(drain.epoch) : FidelityFX::LifecycleResult::Ready;
	const auto dlss = drain.needsDLSS ? streamline.PollDLSSRelatchDrain(drain.epoch) : Streamline::DLSSResourceTeardownResult::Ready;
	const auto retainTicket = [&](bool a_required, uint64_t a_currentRevision, uint64_t a_currentTicket, uint64_t a_revision, uint64_t& a_ticket) {
		if (!a_required)
			return;
		const auto ticket = a_currentTicket;
		if (a_currentRevision != a_revision || ticket == 0 || ticket == UINT64_MAX ||
			(a_ticket != 0 && a_ticket != ticket))
			vrRenderScaleOwnedReleaseRejectedEpoch = drain.epoch;
		if (a_ticket == 0)
			a_ticket = ticket;
	};
	retainTicket(drain.needsFSR, fidelityFX.GetFSRRelatchDrainRevision(), fidelityFX.GetFSRRelatchDrainTicket(drain.epoch), drain.fsrRevision, drain.fsrTicket);
	retainTicket(drain.needsDLSS, streamline.dlssRelatchDrainProof.ProviderRevision(), streamline.dlssRelatchDrainProof.TicketSerial(drain.epoch), drain.dlssRevision, drain.dlssTicket);
	if (fsr != FidelityFX::LifecycleResult::Ready && fsr != FidelityFX::LifecycleResult::Pending) {
		HandleFSRLifecycleDeviceLoss(fsr, "owned render-scale relatch drain");
		return VRVendorResourceResetResult::Failed;
	}
	if (dlss != Streamline::DLSSResourceTeardownResult::Ready && dlss != Streamline::DLSSResourceTeardownResult::Pending) {
		(void)MarkSubmitStageDeviceLostIfDeviceRemoved("owned render-scale relatch drain");
		return VRVendorResourceResetResult::Failed;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (drain.needsFSR && !drain.fsrReadyObserved && fsr == FidelityFX::LifecycleResult::Ready)
		RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchDrainReady, "fsr_relatch_drain_ready");
	if (drain.needsDLSS && !drain.dlssReadyObserved && dlss == Streamline::DLSSResourceTeardownResult::Ready)
		RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchDrainReady, "dlss_relatch_drain_ready");
#endif
	drain.fsrReadyObserved = fsr == FidelityFX::LifecycleResult::Ready;
	drain.dlssReadyObserved = dlss == Streamline::DLSSResourceTeardownResult::Ready;
	return drain.fsrReadyObserved && drain.dlssReadyObserved ?
	           VRVendorResourceResetResult::Ready :
	           VRVendorResourceResetResult::Pending;
}

void Upscaling::ServiceVRRenderScaleRelatchAtFrameBoundary()
{
	if (!globals::game::isVR || !globals::state || g_vrRelatchFrameBoundaryActive)
		return;
	const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
	const auto epoch = pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire);
	const bool boundaryRequired = RequiresVRRenderScaleRelatchFrameBoundaryLocked();
	if (vrRenderScaleRelatchDrain.epoch != 0 &&
		(!boundaryRequired || vrRenderScaleRelatchDrain.epoch != epoch ||
			vrRenderScaleRelatchDrain.sourceGeneration != perfMode.GetBootSnapshot().generation ||
			vrRenderScaleRelatchDrain.targetGeneration != pendingVRRenderScaleContractGeneration.load(std::memory_order_acquire))) {
		vrRenderScaleOwnedReleaseRejectedEpoch = vrRenderScaleRelatchDrain.epoch;
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchDrainInvalidated, "relatch_drain_owner_changed");
#endif
		ClearVRRenderScaleRelatchDrain();
	}
	if (!boundaryRequired)
		return;
	if (vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire) ==
		VRVendorRelatchPolicy::PresentationRecoveryStage::Quarantined)
		return;

	const uint32_t frame = std::max(globals::state->frameCount, 1u);
	if (vrRenderScaleRelatchBoundaryFrame == frame)
		return;
	vrRenderScaleRelatchBoundaryFrame = frame;
	g_vrRelatchFrameBoundaryActive = true;
	const auto boundaryScope = ScopeExit([&]() {
		g_vrRelatchDrainCommitEpoch = 0;
		g_vrRelatchFrameBoundaryActive = false;
	});
	if (vrRenderScaleRelatchDrain.epoch != 0 && vrRenderScaleRelatchDrain.waitingForProviderDrain) {
		const auto ready = PollVRRenderScaleRelatchDrain();
		const bool pollBudgetExpired = ElapsedFrames(vrRenderScaleRelatchDrain.beginFrame, frame) >=
		                               kVRUpscalingTransitionApplyDelayFrames;
		if (ready == VRVendorResourceResetResult::Pending && !pollBudgetExpired)
			return;
		if (ready == VRVendorResourceResetResult::Ready) {
			if (pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire) == vrRenderScaleRelatchDrain.retryQueuedFrame &&
				pendingPerfModeRenderTargetRecreateDelayFrames.load(std::memory_order_acquire) == kVRUpscalingTransitionApplyDelayFrames)
				g_vrRelatchDrainCommitEpoch = epoch;
			vrRenderScaleRelatchDrain.waitingForProviderDrain = false;
		} else {
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchDrainInvalidated,
				pollBudgetExpired ? "relatch_drain_budget_expired" : "relatch_drain_failed_conservative_retry");
#endif
			vrRenderScaleRelatchDrainDisabledEpoch = epoch;
			ClearVRRenderScaleRelatchDrain();
			if (IsSubmitStageDeviceLost())
				return;
		}
	}
	(void)ApplyPendingPerfModeRenderTargetRecreate("native stereo frame boundary");
	if (!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire) != vrRenderScaleRelatchDrain.epoch)
		ClearVRRenderScaleRelatchDrain();
}

bool Upscaling::ApplyPendingPerfModeRenderTargetRecreate(const char* a_caller)
{
	if (!globals::game::isVR)
		return true;
	if (!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire)) {
		if (vrRenderScaleRelatchDrainEpoch.load(std::memory_order_acquire) != 0) {
			const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
			if (!pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire))
				ClearVRRenderScaleRelatchDrain();
		}
		return true;
	}
	if (vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire) ==
		VRVendorRelatchPolicy::PresentationRecoveryStage::Quarantined)
		return false;
	Util::GpuMemoryBudget::Reservation memoryReservation;
	const SKSE::stl::scope_exit releaseReservation([&] {
		if (memoryReservation)
			Util::GpuMemoryBudget::Get().Sample(globals::d3d::device, 0, true);
	});

	// Late adapter discovery must normalize the boot profile before mutation.
	ResolvePendingVRUpscalingProviderSelection();
	if (RequiresVRRenderScaleRelatchFrameBoundary()) {
		if (!g_vrRelatchFrameBoundaryActive) {
			globals::features::vr.InstallSubmitHook();
			return false;
		}
	}
	VRRenderScalePhysicalMutationSnapshot physicalMutationAtEntry{};
	if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0) {
		physicalMutationAtEntry =
			GetVRRenderScalePhysicalMutationSnapshot();
	}
	if (physicalMutationAtEntry.serializationEpoch == 0 ||
		physicalMutationAtEntry.epoch != 0 ||
		vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire) ==
			VRVendorRelatchPolicy::PresentationRecoveryStage::NativeFallback) {
		SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, "render-target relatch pending");
	}

	const uint64_t providerNeutralEpochBeforeOpenComposite =
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
			std::memory_order_acquire);
	bool providerNeutralWorkerBeforeOpenComposite = false;
	{
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		providerNeutralWorkerBeforeOpenComposite =
			providerNeutralEpochBeforeOpenComposite != 0 &&
			pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_relaxed) &&
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_relaxed) ==
				providerNeutralEpochBeforeOpenComposite &&
			IsVRRenderScaleRecoveryOrigin(LoadVRUpscalingTransitionOrigin(
				pendingPerfModeRenderTargetRecreateOrigin)) &&
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_relaxed) &&
			!pendingVRRenderScaleRecoverySnapshot.valid;
	}
	const bool openCompositeBlocked = IsOpenCompositeUpscalingBlocked();
	if (openCompositeBlocked &&
		!providerNeutralWorkerBeforeOpenComposite) {
		// OpenComposite may reject vendor operation, but after the native creator
		// has mutated targets it must not erase the only recovery owner. Preserve
		// the queue/cover and let the bounded mutation service retry or terminate.
		bool mandatoryPostMutationOwner = false;
		{
			const std::scoped_lock queueLock(
				perfModeRenderTargetRecreateQueueMutex);
			mandatoryPostMutationOwner =
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_acquire) != 0 ||
				vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_acquire) != 0;
			if (!mandatoryPostMutationOwner) {
				const uint64_t abandonedPostLoadRecoveryEpoch =
					pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
						std::memory_order_acquire);
				pendingPerfModeRenderTargetRecreate.store(false, std::memory_order_release);
				pendingPerfModeRenderTargetRecreateForcePhysical.store(false, std::memory_order_release);
				pendingPerfModeRenderTargetRecreateFrame.store(0, std::memory_order_release);
				pendingPerfModeRenderTargetRecreateDelayFrames.store(0, std::memory_order_release);
				pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.store(
					0,
					std::memory_order_release);
				pendingPerfModeRenderTargetRecreatePostLoadSettle.store(false, std::memory_order_release);
				pendingPerfModeRenderTargetRecreateOrigin.store(static_cast<uint32_t>(VRUpscalingTransitionOrigin::CSMenu), std::memory_order_release);
				pendingPerfModeRenderTargetRecreateEpoch.store(0, std::memory_order_release);
				pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(0, std::memory_order_release);
				pendingVRRenderScaleContractGeneration.store(0, std::memory_order_release);
				pendingVRRenderScaleRecoverySnapshot = {};
				ClearVRRenderScalePreMutationNativeFallback();
				vrRenderScaleProviderNeutralNativeRecoveryEpoch.store(
					0,
					std::memory_order_release);
				ClearAllVRLowPeakNativeRestoreProgress();
				ClearVRRenderScaleInfoTransition();
				ClearVRFSRRelatchDrainGuard();
				CompleteVRRenderScalePostLoadRecovery(
					abandonedPostLoadRecoveryEpoch,
					0);
				ResetVRRenderScaleTransitionController(
					"Open Composite blocked relatch");
				return true;
			}
		}
		if (!EnsureVRRenderScaleProviderNeutralNativeRecovery(
				"Open Composite mandatory relatch service",
				true)) {
			return false;
		}
	}

	auto* state = globals::state;
	if (!state || !globals::game::renderer || !globals::d3d::context)
		return false;
	VRUpscalingTransitionOrigin previewRelatchOrigin;
	uint64_t previewRelatchEpoch = 0;
	uint64_t previewPostLoadRecoveryEpoch = 0;
	bool previewForcePhysicalRelatch = false;
	PerfModeState::BootSnapshot previewRecoverySnapshot{};
	{
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (!pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire)) {
			return true;
		}
		previewRelatchOrigin = LoadVRUpscalingTransitionOrigin(
			pendingPerfModeRenderTargetRecreateOrigin);
		previewRelatchEpoch =
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire);
		previewPostLoadRecoveryEpoch =
			pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
				std::memory_order_acquire);
		previewForcePhysicalRelatch =
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_acquire);
		previewRecoverySnapshot = pendingVRRenderScaleRecoverySnapshot;
	}
	const bool previewStabilizerDoorHandoff =
		IsCurrentVRFpsStabilizerDoorHandoff(*this, previewRelatchEpoch);
	const uint64_t presentationDeadlineFallbackHoldEpoch =
		vrPostLoadCompositorDeadlineFallbackHoldEpoch.load(
			std::memory_order_acquire);
	// The publisher stores the serial before releasing the nonzero hold epoch.
	// Acquire that epoch first so this preview cannot pair it with a stale serial;
	// tuple consumption repeats the exact check under the ownership locks.
	const uint64_t presentationDeadlineFallbackLoadingSerial =
		vrPostLoadCompositorDeadlineFallbackLoadingSerial.load(
			std::memory_order_acquire);
	const bool presentationDeadlineFallbackOwned =
		VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
			presentationDeadlineFallbackHoldEpoch,
			vrPostLoadCompositorHoldEpoch.load(std::memory_order_acquire),
			presentationDeadlineFallbackLoadingSerial,
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire));
	// The deadline token is authoritative only while the complete physical chain
	// is still absent. A token published immediately before creator entry must not
	// retain the pre-create contract after either mutation or serialization begins.
	const bool presentationDeadlineFallbackRequested =
		presentationDeadlineFallbackOwned &&
		physicalMutationAtEntry.epoch == 0 &&
		physicalMutationAtEntry.serializationEpoch == 0;
	const uint64_t preMutationNativeFallbackTransitionEpoch =
		vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
			std::memory_order_acquire);
	const uint64_t preMutationNativeFallbackHoldEpoch =
		vrRenderScalePreMutationNativeFallbackHoldEpoch.load(
			std::memory_order_acquire);
	const uint64_t preMutationNativeFallbackLoadingSerial =
		vrRenderScalePreMutationNativeFallbackLoadingSerial.load(
			std::memory_order_acquire);
	const uint64_t preMutationNativeFallbackRecoveryEpoch =
		vrRenderScalePreMutationNativeFallbackRecoveryEpoch.load(
			std::memory_order_acquire);
	const uint64_t providerNeutralNativeRecoveryEpoch =
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
			std::memory_order_acquire);
	const bool providerNeutralNativeRecoveryRequested =
		providerNeutralNativeRecoveryEpoch == previewRelatchEpoch &&
		previewForcePhysicalRelatch &&
		IsVRRenderScaleRecoveryOrigin(previewRelatchOrigin) &&
		!previewRecoverySnapshot.valid;
	if (openCompositeBlocked &&
		!providerNeutralNativeRecoveryRequested) {
		// The tuple changed after the first blocker check. Leave it intact for one
		// service turn; the next call will process the new exact OpenComposite owner.
		return false;
	}
	const bool preMutationNativeFallbackRequested =
		presentationDeadlineFallbackRequested &&
		providerNeutralNativeRecoveryRequested &&
		preMutationNativeFallbackTransitionEpoch == previewRelatchEpoch &&
		preMutationNativeFallbackHoldEpoch ==
			presentationDeadlineFallbackHoldEpoch &&
		preMutationNativeFallbackLoadingSerial ==
			presentationDeadlineFallbackLoadingSerial &&
		preMutationNativeFallbackRecoveryEpoch ==
			previewPostLoadRecoveryEpoch;
	const bool postMutationEmergencyRecoveryRequested =
		physicalMutationAtEntry.serializationEpoch != 0 &&
		physicalMutationAtEntry.emergencyRecoveryRequested;
	if (!VRVendorRelatchPolicy::CanServiceQueuedPostMutationRecovery(
			postMutationEmergencyRecoveryRequested,
			IsVRRenderScalePostMutationAttemptConsumed(previewRelatchEpoch))) {
		// The emergency creator is deliberately one-shot. A failed creator can
		// leave its tuple queued, but servicing that tuple again would reach vendor
		// teardown before the later claim rejects it. Keep it dormant while the
		// coherent-presentation path or the immutable watchdog resolves the chain.
		return false;
	}
	const bool bypassSoftPreviewDeferrals =
		presentationDeadlineFallbackRequested ||
		postMutationEmergencyRecoveryRequested;
	const auto markPreviewRelatchQueued = [&](uint32_t a_delayFrames = 0) {
		if (previewStabilizerDoorHandoff) {
			// Preview deferrals may run after a busy, D3D, or OOM retry has
			// installed a longer safety backoff. The RC94 door helper deliberately
			// replaces stale queue timing, so carry that live backoff explicitly;
			// otherwise this preview pass would collapse it to six frames.
			const uint32_t retainedSafetyBackoff =
				pendingPerfModeRenderTargetRecreateDelayFrames.load(
					std::memory_order_acquire);
			MarkVRFpsStabilizerDoorRelatchQueued(std::max(a_delayFrames, retainedSafetyBackoff));
			return;
		}
		MarkPerfModeRenderTargetRecreateQueued(a_delayFrames);
	};

	if (!bypassSoftPreviewDeferrals &&
		DeferVRPerfModeBootLatchForPendingDLSS(*this)) {
		markPreviewRelatchQueued();
		return false;
	}

	if (!bypassSoftPreviewDeferrals &&
		ShouldDeferVRUpscalingTransitionSettings()) {
		markPreviewRelatchQueued();
		return false;
	}

	const bool preserveActiveContractForRecoveryPreview =
		!providerNeutralNativeRecoveryRequested &&
		ShouldPreserveActiveVRRenderScaleContractForRecovery(*this, previewRelatchOrigin, previewRecoverySnapshot);
	Settings previewRelatchSettings = settings;
	UpscaleMethod previewRelatchUpscaleMethod = GetConfiguredUpscaleMethodForTransition();
	if (preserveActiveContractForRecoveryPreview) {
		previewRelatchUpscaleMethod = previewRecoverySnapshot.method;
		previewRelatchSettings.qualityMode = previewRecoverySnapshot.qualityMode;
		previewRelatchSettings.renderScaleMode = previewRecoverySnapshot.renderScaleEnabled ? 1u : 0u;
		previewRelatchSettings.perfMode = previewRecoverySnapshot.perfModeEnabled ? 1u : 0u;
	} else if (providerNeutralNativeRecoveryRequested) {
		previewRelatchUpscaleMethod = UpscaleMethod::kNONE;
		previewRelatchSettings.renderScaleMode = 0;
		previewRelatchSettings.perfMode = 0;
	}
	const bool relatchActivationTarget = IsVRRenderScaleRelatchActivationTarget(
		*this,
		previewRelatchSettings,
		previewRelatchUpscaleMethod,
		previewRelatchOrigin,
		previewRecoverySnapshot);
	const bool startupActivationProtection = UsesVRRenderScaleStartupActivationProtection(
		*this,
		state,
		relatchActivationTarget);

	static bool loggedRelatchRuntimeActivationDefer = false;
	if (!presentationDeadlineFallbackRequested &&
		startupActivationProtection && !CanStartVRRenderScaleRuntime(*this)) {
		markPreviewRelatchQueued(kVRRenderScalePostLoadSettleRetryFrames);
		if (!loggedRelatchRuntimeActivationDefer) {
			logger::debug("[VRRenderScale] Render-target relatch waiting for VR runtime activation context to clear.");
			loggedRelatchRuntimeActivationDefer = true;
		}
		return false;
	}
	loggedRelatchRuntimeActivationDefer = false;

	if (ShouldWaitForPerfModeRenderTargetRecreateDelay(
			bypassSoftPreviewDeferrals ||
			(g_vrRelatchFrameBoundaryActive && g_vrRelatchDrainCommitEpoch == previewRelatchEpoch))) {
		if (bypassSoftPreviewDeferrals ||
			!TryResumeVRLowPeakNativeRestoreAfterProvenRetirement(
				previewRelatchEpoch)) {
			return false;
		}
	}
	// The bound recovery epoch remains authoritative when request coalescing
	// promotes a higher-priority origin. Run its absolute clock before generic
	// cleanup waits so a stuck fence cannot hide the terminal pre-mutation
	// fallback forever.
	if (!presentationDeadlineFallbackRequested &&
		previewPostLoadRecoveryEpoch != 0 &&
		!previewStabilizerDoorHandoff &&
		!CanAdmitVRRenderScalePostLoadRecoveryRelatch(
			previewPostLoadRecoveryEpoch,
			previewRelatchEpoch)) {
		markPreviewRelatchQueued(kVRRenderScalePostLoadSettleRetryFrames);
		return false;
	}
	const auto recoveryAfterPreviewAdmission =
		GetVRRenderScaleTransitionSnapshot().postLoadRecovery;
	const auto previewRecoveryOwnerAction =
		VRVendorRelatchPolicy::SelectPostLoadRecoveryRelatchOwnerAction({
			.recoveryActive = recoveryAfterPreviewAdmission.active,
			.physicalMutationStarted = recoveryAfterPreviewAdmission.engineTargetCreateEntered,
			.recoveryEpoch = recoveryAfterPreviewAdmission.recoveryEpoch,
			.expectedRecoveryEpoch = previewPostLoadRecoveryEpoch,
			.transitionEpoch = recoveryAfterPreviewAdmission.transitionEpoch,
			.targetTransitionEpoch = previewRelatchEpoch,
			.serializationEpoch = physicalMutationAtEntry.serializationEpoch,
			.loadingSerial = recoveryAfterPreviewAdmission.loadingSerial,
			.currentLoadingSerial = g_vrLoadingTransitionSerial.load(
				std::memory_order_acquire),
		});
	const bool previewRecoveryDeadlineExpired =
		(previewRecoveryOwnerAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::EvaluateTarget ||
			previewRecoveryOwnerAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::EvaluateTransferSource) &&
		recoveryAfterPreviewAdmission.settleDeadlineExpired;

	static bool loggedRelatchMemoryReliefCleanupDefer = false;
	if (!presentationDeadlineFallbackRequested &&
		!previewRecoveryDeadlineExpired &&
		IsVRRenderScaleMemoryReliefActive() &&
		!vrLowPeakNativeRestoreCleanupActive.load(std::memory_order_acquire) &&
		HasVRRenderScaleMemoryReliefCleanupPending()) {
		ServiceVRIntermediateTextureCleanup();
		if (HasVRRenderScaleMemoryReliefCleanupPending()) {
			if (!loggedRelatchMemoryReliefCleanupDefer) {
				logger::debug("[VRRenderScale] Render-target relatch waiting for pre-allocation intermediate cleanup.");
				loggedRelatchMemoryReliefCleanupDefer = true;
			}
			return false;
		}
	}
	loggedRelatchMemoryReliefCleanupDefer = false;

	if (!bypassSoftPreviewDeferrals &&
		IsVRRenderScaleTransitionSafetyRelevant(*this) && HasPendingVRRenderScaleTransition()) {
		return false;
	}

	static bool loggedRelatchLoadingPresentation = false;
	if (!presentationDeadlineFallbackRequested &&
		startupActivationProtection && IsVRLoadingPresentationContextActive(state)) {
		markPreviewRelatchQueued(kVRRenderScalePostLoadSettleRetryFrames);
		if (!loggedRelatchLoadingPresentation) {
			logger::debug("[VRRenderScale] Render-target relatch waiting for loading presentation context to clear.");
			loggedRelatchLoadingPresentation = true;
		}
		return false;
	}
	loggedRelatchLoadingPresentation = false;

	if (perfModeRenderTargetRecreateInProgress.exchange(true, std::memory_order_acq_rel))
		return false;

	ScopeExit guard([&]() {
		perfModeRenderTargetRecreateInProgress.store(false, std::memory_order_release);
	});
	// RC173 uses the queue mutex as the presentation/physical-commit lock. Take
	// it after the fast in-progress rejection, then retain it from stereo
	// validation through the complete physical transaction.
	const std::unique_lock relatchQueueOwnershipLock(
		perfModeRenderTargetRecreateQueueMutex);
	const bool boundaryOwnedRelatch = RequiresVRRenderScaleRelatchFrameBoundaryLocked();
	if (vrRenderScaleRelatchDrain.epoch != 0 &&
		(!boundaryOwnedRelatch || vrRenderScaleRelatchDrain.epoch !=
									  pendingPerfModeRenderTargetRecreateEpoch.load(std::memory_order_acquire)))
		ClearVRRenderScaleRelatchDrain();
	if (boundaryOwnedRelatch && !g_vrRelatchFrameBoundaryActive)
		return false;
	if (!presentationDeadlineFallbackRequested &&
		VRVendorRelatchPolicy::ShouldDeferPhysicalRelatchForStereo(
			state->frameCount,
			submitStageVendorAdmissionFrame,
			submitStageVendorAdmissionEyeMask,
			previewRelatchEpoch,
			submitStageVendorRelatchDeferredEpoch)) {
		// OpenVR submits the eyes independently. Keep the physical contract
		// immutable for one retry so the peer eye can consume this admission.
		// Consume the deferral by relatch epoch: a paused frame or omitted eye
		// must not turn this safety check into a permanent loading hang.
		submitStageVendorRelatchDeferredEpoch = previewRelatchEpoch;
		return false;
	}
	VRUpscalingTransitionOrigin relatchOrigin;
	uint64_t relatchEpoch = 0;
	uint64_t postLoadRecoveryEpoch = 0;
	PerfModeState::BootSnapshot queuedRecoverySnapshot{};
	bool forcePhysicalRelatch = false;
	uint32_t retryDelayFrames = 0;
	uint32_t relatchContractGeneration = 0;
	uint64_t admittedMutationSourceEpoch = 0;
	bool directMenuRelatch = false;
	bool preparedDirectMenuRelatch = false;
	bool immutableSettingsRelatch = false;
	{
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (!pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire)) {
			return true;
		}
		const auto queuedOrigin =
			LoadVRUpscalingTransitionOrigin(
				pendingPerfModeRenderTargetRecreateOrigin);
		const uint64_t queuedEpoch =
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire);
		const auto controllerAdmissionSnapshot =
			GetVRRenderScaleTransitionSnapshot();
		if (queuedEpoch == 0 ||
			controllerAdmissionSnapshot.targetEpoch !=
				queuedEpoch) {
			return false;
		}
		uint64_t queuedRecoveryEpoch =
			pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
				std::memory_order_acquire);
		const bool queuedForcePhysicalRelatch =
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_acquire);
		const auto& queuedRecoveryPreview =
			pendingVRRenderScaleRecoverySnapshot;
		const auto sameRecoverySnapshot = [&]() {
			return queuedRecoveryPreview.valid == previewRecoverySnapshot.valid &&
			       queuedRecoveryPreview.active == previewRecoverySnapshot.active &&
			       queuedRecoveryPreview.method == previewRecoverySnapshot.method &&
			       queuedRecoveryPreview.qualityMode == previewRecoverySnapshot.qualityMode &&
			       queuedRecoveryPreview.dlssPreset == previewRecoverySnapshot.dlssPreset &&
			       queuedRecoveryPreview.renderScale == previewRecoverySnapshot.renderScale &&
			       queuedRecoveryPreview.displayEyeWidth == previewRecoverySnapshot.displayEyeWidth &&
			       queuedRecoveryPreview.displayEyeHeight == previewRecoverySnapshot.displayEyeHeight &&
			       queuedRecoveryPreview.renderEyeWidth == previewRecoverySnapshot.renderEyeWidth &&
			       queuedRecoveryPreview.renderEyeHeight == previewRecoverySnapshot.renderEyeHeight &&
			       queuedRecoveryPreview.renderScaleEnabled == previewRecoverySnapshot.renderScaleEnabled &&
			       queuedRecoveryPreview.perfModeEnabled == previewRecoverySnapshot.perfModeEnabled &&
			       queuedRecoveryPreview.submitStageVendorAllowed == previewRecoverySnapshot.submitStageVendorAllowed &&
			       queuedRecoveryPreview.generation == previewRecoverySnapshot.generation;
		};
		const uint32_t queuedFrame =
			pendingPerfModeRenderTargetRecreateFrame.load(
				std::memory_order_acquire);
		uint32_t queuedDelay =
			pendingPerfModeRenderTargetRecreateDelayFrames.load(
				std::memory_order_acquire);
		if (queuedDelay == 0)
			queuedDelay = kVRUpscalingTransitionApplyDelayFrames;
		if (queuedOrigin != previewRelatchOrigin ||
			queuedEpoch != previewRelatchEpoch ||
			queuedRecoveryEpoch != previewPostLoadRecoveryEpoch ||
			queuedForcePhysicalRelatch != previewForcePhysicalRelatch ||
			!sameRecoverySnapshot()) {
			// Coalescing changed the ownership tuple after the preview gates.
			// Rearm one complete delay so the new tuple receives its own safety
			// and memory-admission pass before it can be consumed.
			MarkPerfModeRenderTargetRecreateQueued(queuedDelay);
			return false;
		}
		if (postMutationEmergencyRecoveryRequested) {
			const auto currentMutation =
				GetVRRenderScalePhysicalMutationSnapshot();
			if (currentMutation.serializationEpoch !=
					physicalMutationAtEntry.serializationEpoch ||
				!currentMutation.emergencyRecoveryRequested ||
				IsVRRenderScalePostMutationAttemptConsumed(queuedEpoch)) {
				// Revalidate the one-shot while queue ownership is held. The fast
				// entry check handles the normal path; this closes the interval in
				// which another service turn could claim the attempt before tuple
				// consumption and provider teardown.
				return false;
			}
		}
		const uint32_t currentFrame =
			globals::state ?
				std::max(globals::state->frameCount, 1u) :
				queuedFrame;
		if (VRVendorRelatchPolicy::ShouldDeferRelatchForRetryPacing({
				.queuedFrame = queuedFrame,
				.currentFrame = currentFrame,
				.delayFrames = queuedDelay,
				.bypassMultiFrameDelay = bypassSoftPreviewDeferrals ||
		                                 (g_vrRelatchFrameBoundaryActive && g_vrRelatchDrainCommitEpoch == queuedEpoch),
			})) {
			return false;
		}
		if (!VRVendorRelatchPolicy::CanAttemptPhysicalRelatchThisFrame(
				vrRenderScaleLastPhysicalAttemptFrame.load(
					std::memory_order_acquire),
				queuedEpoch,
				currentFrame)) {
			// ConfigureUpscaling and State::Draw can both service this queue, and
			// recovery may deliberately bypass the ordinary multi-frame delay. Keep
			// the complete tuple pending, but never let re-entrant service calls tear
			// down the same provider repeatedly while Skyrim's frame is unchanged.
			return false;
		}
		const uint64_t serializationBeforeConsume =
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire);
		if (serializationBeforeConsume != 0) {
			if (queuedRecoveryEpoch == 0) {
				queuedRecoveryEpoch = BeginVRRenderScalePostLoadRecovery();
				if (queuedRecoveryEpoch == 0)
					return false;
				pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
					queuedRecoveryEpoch,
					std::memory_order_release);
			}
			admittedMutationSourceEpoch = serializationBeforeConsume;
			if (!TransferVRRenderScalePostMutationOwner(
					serializationBeforeConsume,
					queuedEpoch,
					queuedRecoveryEpoch)) {
				// The source stereo pair or another exact owner won before tuple
				// consumption. Leave the complete request pending for re-evaluation.
				return false;
			}
		}
		bool consumedPendingTuple = false;
		if (presentationDeadlineFallbackRequested) {
			// The queue is already owned. Linearize the fallback token's hold
			// epoch, LoadingMenu generation, and tuple consumption so a close/open
			// or hold rearm cannot pass validation and then lose its ownership.
			const std::scoped_lock deadlineOwnershipLock(
				vrPostLoadCompositorHoldMutex,
				g_vrLoadingMenuGateReconciliationMutex,
				g_vrLoadingTransitionSerialMutex,
				vrRenderScalePhysicalMutationMutex,
				vrRenderScaleTransitionControllerMutex);
			const uint64_t currentLoadingSerial =
				g_vrLoadingTransitionSerial.load(
					std::memory_order_relaxed);
			if (!VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
					presentationDeadlineFallbackHoldEpoch,
					vrPostLoadCompositorHoldEpoch.load(
						std::memory_order_acquire),
					presentationDeadlineFallbackLoadingSerial,
					currentLoadingSerial) ||
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_relaxed) != 0 ||
				vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_relaxed) != 0) {
				return false;
			}
			if (preMutationNativeFallbackRequested &&
				(vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
					 std::memory_order_relaxed) != queuedEpoch ||
					vrRenderScalePreMutationNativeFallbackHoldEpoch.load(
						std::memory_order_relaxed) !=
						presentationDeadlineFallbackHoldEpoch ||
					vrRenderScalePreMutationNativeFallbackLoadingSerial.load(
						std::memory_order_relaxed) !=
						presentationDeadlineFallbackLoadingSerial ||
					vrRenderScalePreMutationNativeFallbackRecoveryEpoch.load(
						std::memory_order_relaxed) != queuedRecoveryEpoch)) {
				return false;
			}
			if (providerNeutralNativeRecoveryRequested &&
				vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
					std::memory_order_relaxed) != queuedEpoch) {
				return false;
			}

			// Linearize stale-owner repair with the exact hold/menu/physical tuple.
			// BeginVRRenderScalePostLoadRecoveryLocked shares the ordinary recovery
			// initializer without reacquiring these non-recursive ownership locks.
			auto& recovery =
				vrRenderScaleTransitionController.postLoadRecovery;
			const auto selectRecoveryOwner = [&](uint64_t a_expectedRecoveryEpoch) {
				return VRVendorRelatchPolicy::SelectPostLoadRecoveryRelatchOwnerAction({
					.recoveryActive = recovery.active,
					.physicalMutationStarted = recovery.engineTargetCreateEntered,
					.recoveryEpoch = recovery.recoveryEpoch,
					.expectedRecoveryEpoch = a_expectedRecoveryEpoch,
					.transitionEpoch = recovery.transitionEpoch,
					.targetTransitionEpoch = queuedEpoch,
					.serializationEpoch = 0,
					.loadingSerial = recovery.loadingSerial,
					.currentLoadingSerial = currentLoadingSerial,
				});
			};
			auto recoveryOwnerAction =
				selectRecoveryOwner(queuedRecoveryEpoch);
			if (recoveryOwnerAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::RejectStale) {
				const auto currentOwnerAction =
					recovery.recoveryEpoch != 0 ?
						selectRecoveryOwner(recovery.recoveryEpoch) :
						VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::RejectStale;
				if (currentOwnerAction ==
						VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::BindTarget ||
					currentOwnerAction ==
						VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::EvaluateTarget) {
					queuedRecoveryEpoch = recovery.recoveryEpoch;
				} else {
					const uint32_t recoveryStartFrame =
						globals::state ?
							std::max(globals::state->frameCount, 1u) :
							1u;
					queuedRecoveryEpoch =
						BeginVRRenderScalePostLoadRecoveryLocked(
							currentLoadingSerial,
							recoveryStartFrame);
				}
				recoveryOwnerAction =
					selectRecoveryOwner(queuedRecoveryEpoch);
			}
			if (recoveryOwnerAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::BindTarget) {
				recovery.transitionEpoch = queuedEpoch;
				recoveryOwnerAction =
					VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::EvaluateTarget;
			}
			if (queuedRecoveryEpoch == 0 ||
				recoveryOwnerAction !=
					VRVendorRelatchPolicy::PostLoadRecoveryRelatchOwnerAction::EvaluateTarget) {
				return false;
			}
			recovery.relatchAdmitted = true;
			++vrRenderScaleTransitionController.revision;
			pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
				queuedRecoveryEpoch,
				std::memory_order_release);
			pendingPostLoadRuntimeResetEpoch.store(
				queuedRecoveryEpoch,
				std::memory_order_release);
			consumedPendingTuple =
				pendingPerfModeRenderTargetRecreate.exchange(
					false,
					std::memory_order_acq_rel);
		} else {
			consumedPendingTuple =
				pendingPerfModeRenderTargetRecreate.exchange(
					false,
					std::memory_order_acq_rel);
		}
		if (!consumedPendingTuple) {
			return true;
		}
		vrRenderScaleLastPhysicalAttemptFrame.store(
			currentFrame,
			std::memory_order_release);
		relatchOrigin = LoadVRUpscalingTransitionOrigin(
			pendingPerfModeRenderTargetRecreateOrigin);
		relatchEpoch = pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire);
		const VRRenderScaleProfileSnapshot* relatchProfile = nullptr;
		if (controllerAdmissionSnapshot.requested.valid &&
			controllerAdmissionSnapshot.requested.transitionEpoch ==
				relatchEpoch) {
			relatchProfile =
				std::addressof(controllerAdmissionSnapshot.requested);
		} else if (controllerAdmissionSnapshot.applying.valid &&
				   controllerAdmissionSnapshot.applying.transitionEpoch ==
					   relatchEpoch) {
			relatchProfile =
				std::addressof(controllerAdmissionSnapshot.applying);
		}
		directMenuRelatch =
			relatchProfile &&
			VRVendorRelatchPolicy::HasDirectMenuRequestAuthority(
				relatchProfile->directMenuEdit,
				relatchProfile->requestID);
		immutableSettingsRelatch =
			relatchProfile && relatchProfile->requestID != 0 &&
			relatchProfile->origin == relatchOrigin &&
			IsExplicitSettingsVRRenderScaleTransitionOrigin(relatchOrigin);
		preparedDirectMenuRelatch =
			VRVendorRelatchPolicy::CanBypassPreparedMenuRequestDelay(
				directMenuRelatch,
				relatchProfile ? relatchProfile->requestID : 0,
				GetPreparedVRRenderScaleRequestID());
		postLoadRecoveryEpoch =
			pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(
				std::memory_order_acquire);
		queuedRecoverySnapshot = pendingVRRenderScaleRecoverySnapshot;
		forcePhysicalRelatch =
			pendingPerfModeRenderTargetRecreateForcePhysical.load(
				std::memory_order_acquire);
		retryDelayFrames = std::max(
			pendingPerfModeRenderTargetRecreateDelayFrames.load(
				std::memory_order_acquire),
			kVRUpscalingTransitionApplyDelayFrames);
		relatchContractGeneration =
			pendingVRRenderScaleContractGeneration.load(
				std::memory_order_acquire);
		if (relatchContractGeneration == 0) {
			relatchContractGeneration = std::max(
				vrRenderScaleNextContractGeneration.fetch_add(
					1,
					std::memory_order_acq_rel),
				1u);
		}
		pendingPerfModeRenderTargetRecreateFrame.store(
			0,
			std::memory_order_release);
	}
	const bool livePoisonedOfferedResource =
		HasLiveVRRenderScalePoisonedOfferedResources();
	if (livePoisonedOfferedResource) {
		// A discarded/decommitted identity must be replaced by the next physical
		// generation. Dimension or controller equality is not reuse evidence for
		// resource contents that DXGI explicitly reported unsafe.
		forcePhysicalRelatch = true;
	}
	const bool rc94PostLoadDoorRelatch =
		IsExactCurrentVRFpsStabilizerDoorHandoff(*this, relatchEpoch);
	const uint32_t lifecyclePollRetryFrames =
		preparedDirectMenuRelatch ?
			kVRRenderScaleMenuLifecyclePollRetryFrames :
			kVRUpscalingTransitionApplyDelayFrames;
	auto mutationAtAdmission =
		GetVRRenderScalePhysicalMutationSnapshot();
	if (mutationAtAdmission.epoch != 0) {
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (postLoadRecoveryEpoch == 0)
			postLoadRecoveryEpoch = BeginVRRenderScalePostLoadRecovery();
		const std::scoped_lock loadingOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		{
			std::scoped_lock controllerLock(
				vrRenderScaleTransitionControllerMutex);
			auto& recovery =
				vrRenderScaleTransitionController.postLoadRecovery;
			const bool sameTransition =
				recovery.active &&
				recovery.engineTargetCreateEntered &&
				recovery.recoveryEpoch == postLoadRecoveryEpoch &&
				recovery.transitionEpoch == relatchEpoch &&
				recovery.loadingSerial == currentLoadingSerial;
			if (!sameTransition) {
				logger::error(
					"[VRRenderScale][PostLoad] Transferred mutation owner did not match current recovery epoch={} recoveryEpoch={} sourceMutationEpoch={} currentMutationEpoch={}.",
					relatchEpoch,
					postLoadRecoveryEpoch,
					admittedMutationSourceEpoch,
					mutationAtAdmission.epoch);
			}
		}
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
			postLoadRecoveryEpoch,
			std::memory_order_release);
		uint64_t emptyRecoveryEpoch = 0;
		(void)pendingPostLoadRuntimeResetEpoch.compare_exchange_strong(
			emptyRecoveryEpoch,
			postLoadRecoveryEpoch,
			std::memory_order_acq_rel,
			std::memory_order_acquire);
	}
	if (!presentationDeadlineFallbackRequested &&
		postLoadRecoveryEpoch != 0 &&
		!rc94PostLoadDoorRelatch &&
		!CanAdmitVRRenderScalePostLoadRecoveryRelatch(
			postLoadRecoveryEpoch,
			relatchEpoch)) {
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (!pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) &&
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire) == relatchEpoch) {
			MarkPerfModeRenderTargetRecreateQueued(
				kVRRenderScalePostLoadSettleRetryFrames);
			pendingPerfModeRenderTargetRecreate.store(
				true,
				std::memory_order_release);
		}
		return false;
	}
	const bool emitDiagLogs = ShouldEmitUpscalingDiagLogs();
	const auto clearRelatchQueueStateLocked = [&]() {
		pendingPerfModeRenderTargetRecreateFrame.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateDelayFrames.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.store(
			0,
			std::memory_order_release);
		pendingPerfModeRenderTargetRecreatePostLoadSettle.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateForcePhysical.store(false, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateOrigin.store(static_cast<uint32_t>(VRUpscalingTransitionOrigin::CSMenu), std::memory_order_release);
		pendingPerfModeRenderTargetRecreateEpoch.store(0, std::memory_order_release);
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(0, std::memory_order_release);
		pendingVRRenderScaleContractGeneration.store(0, std::memory_order_release);
		pendingVRRenderScaleRecoverySnapshot = {};
	};
	auto clearRelatchDelay = [&](bool a_force = false) {
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (!a_force &&
			pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire)) {
			return false;
		}
		clearRelatchQueueStateLocked();
		return true;
	};
	const auto stopTerminalFSRRelatch = [&](const char* a_reason) {
		const auto nativeRestoreProgress =
			GetVRLowPeakNativeRestoreProgress();
		AbortVRLowPeakNativeRestoreProgress(
			nativeRestoreProgress.ownerEpoch,
			relatchEpoch);
		RecordVRVendorRuntimeLifecycle(
			UpscaleMethod::kFSR,
			VRVendorRuntimeLifecyclePhase::Failed,
			relatchContractGeneration,
			a_reason);
		clearRelatchDelay(true);
		ClearVRFSRRelatchDrainGuard();
		fsrResourceFailureRequestKey =
			BuildFSRResourceLifecycleRequestKey(*this, UpscaleMethod::kFSR);
		SetVRRenderScaleTransitionState(
			VRRenderScaleTransitionState::WaitingForSafePoint,
			a_reason);
	};
	const auto recoverTerminalVendorRelatchAfterTargetMutation = [&](
																	 UpscaleMethod a_failedMethod,
																	 const char* a_reason,
																	 const VRRenderScaleProfileSnapshot& a_physicalProfile) {
		// Once the engine targets have changed, the pre-relatch profile is no
		// longer a truthful physical fallback. Latch this immutable provider failure
		// and recover through the existing serialized native-target path instead
		// of retrying the same vendor creation every frame.
		MarkVendorRuntimeResourcesDirty(
			a_failedMethod,
			relatchContractGeneration);
		RecordVRVendorRuntimeLifecycle(
			a_failedMethod,
			VRVendorRuntimeLifecyclePhase::Failed,
			relatchContractGeneration,
			a_reason);
		clearRelatchDelay(true);
		ClearVRFSRRelatchDrainGuard();

		auto physicalProfile = a_physicalProfile;
		const auto failedController = GetVRRenderScaleTransitionSnapshot();
		const auto* failedRequest =
			failedController.applying.valid &&
					failedController.applying.transitionEpoch == relatchEpoch ?
				std::addressof(failedController.applying) :
			failedController.requested.valid &&
					failedController.requested.transitionEpoch == relatchEpoch ?
				std::addressof(failedController.requested) :
				nullptr;
		if (failedRequest) {
			physicalProfile.requestID = failedRequest->requestID;
			physicalProfile.queuedFrame = failedRequest->queuedFrame;
			physicalProfile.dlssSharpener = failedRequest->dlssSharpener;
			physicalProfile.dlssSharpness = failedRequest->dlssSharpness;
			physicalProfile.fsrSharpness = failedRequest->fsrSharpness;
			physicalProfile.directMenuEdit = failedRequest->directMenuEdit;
			physicalProfile.stabilizerDoorHandoff = failedRequest->stabilizerDoorHandoff;
			physicalProfile.stabilizerDoorHandoffSerial = failedRequest->stabilizerDoorHandoffSerial;
		}
		physicalProfile.valid = true;
		physicalProfile.transitionEpoch = relatchEpoch;
		physicalProfile.contractGeneration = relatchContractGeneration;
		physicalProfile.origin = relatchOrigin;

		// Publish physical truth before queueing recovery. The queue then retains
		// this profile as its guarded presentation owner instead of preserving the
		// pre-mutation contract which no longer exists.
		{
			std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
			vrRenderScaleTransitionController.requested = {};
			vrRenderScaleTransitionController.applying = {};
			vrRenderScaleTransitionController.applied = {};
			vrRenderScaleTransitionController.stable = physicalProfile;
			vrRenderScaleTransitionController.fidelity = {};
			vrRenderScaleTransitionController.relatchPlan = {};
			StoreVRRenderScaleTransitionStateLocked(
				VRRenderScaleTransitionState::WaitingForSafePoint);
			vrRenderScaleStableRuntimeProfileAuthoritative.store(
				true,
				std::memory_order_release);
			vrRenderScaleTransitionController.stateFrame =
				globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
			++vrRenderScaleTransitionController.revision;
		}

		const auto recoveryQueueResult = QueueVRRenderScaleRequest(
			UpscaleMethod::kTAA,
			false,
			settings.qualityMode,
			settings.dlssPreset,
			settings.fsr4RuntimeEnable,
			VRUpscalingTransitionOrigin::RecoveryRelatch);
		const uint64_t recoveryRequestID = recoveryQueueResult.requestID;

		// Build the latch after queueing so its epoch matches the recovery
		// request. Applying that request changes the method and therefore clears
		// the latch before the native resource path is evaluated.
		if (a_failedMethod == UpscaleMethod::kFSR) {
			fsrResourceFailureRequestKey =
				BuildFSRResourceLifecycleRequestKey(*this, UpscaleMethod::kFSR);
		}
		if (recoveryRequestID == 0) {
			logger::error(
				"[VRRenderScale] Terminal {} recreate failure could not queue native recovery; retaining the truthful mutated contract for guarded presentation.",
				magic_enum::enum_name(a_failedMethod));
		} else {
			logger::warn(
				"[VRRenderScale] Terminal {} recreate failure queued native recovery request {}.",
				magic_enum::enum_name(a_failedMethod),
				recoveryRequestID);
		}
	};
	const auto isRelatchEpochStillOwned = [&]() {
		if (!IsVRRenderScaleTransitionEpochCurrent(relatchEpoch))
			return false;
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		return !pendingPerfModeRenderTargetRecreate.load(
				   std::memory_order_acquire) &&
		       pendingPerfModeRenderTargetRecreateEpoch.load(
				   std::memory_order_acquire) == relatchEpoch;
	};
	const auto publishAppliedAndClearQueue = [&](bool a_requiresStabilization) {
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		if (pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire) ||
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_acquire) != relatchEpoch ||
			!IsVRRenderScaleTransitionEpochCurrent(relatchEpoch)) {
			return false;
		}
		if (!PublishVRRenderScaleTransitionApplied(
				relatchOrigin,
				a_requiresStabilization,
				relatchEpoch,
				relatchContractGeneration)) {
			return false;
		}
		clearRelatchQueueStateLocked();
		return true;
	};
	auto requeueRelatch = [&](
							  uint32_t a_minDelayFrames,
							  bool a_includeExistingRetryDelay = true,
							  VRRenderScaleRetryKind a_retryKind = VRRenderScaleRetryKind::Other,
							  uint64_t a_nativeRestoreRetirementSerial = 0
#ifdef DEVBENCH_BRIDGE_ENABLED
							  ,
							  std::source_location a_retrySource = std::source_location::current()
#endif
						  ) {
		const auto controllerSnapshot = GetVRRenderScaleTransitionSnapshot();
		if (relatchEpoch != 0 &&
			controllerSnapshot.targetEpoch != 0 &&
			controllerSnapshot.targetEpoch != relatchEpoch) {
			// A newer immutable request owns the controller. Its own queueing path
			// must retain the epoch/generation instead of being overwritten by this
			// admitted relatch's retry.
			return;
		}

		uint32_t delayFrames = a_includeExistingRetryDelay ?
		                           std::max(retryDelayFrames, a_minDelayFrames) :
		                           a_minDelayFrames;
		const auto startupBudgetMs = a_retryKind == VRRenderScaleRetryKind::Pressure &&
		                                     !a_includeExistingRetryDelay &&
		                                     vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire) == 0 ?
		                                 GetVRStartupActivationBudgetMs(relatchEpoch) :
		                                 0;
		delayFrames = VRVendorRelatchPolicy::StartupPressureRetryFrames(
			delayFrames, startupBudgetMs, kVRUpscalingTransitionApplyDelayFrames);
		{
			const std::scoped_lock queueLock(
				perfModeRenderTargetRecreateQueueMutex);
			const uint64_t queuedEpoch =
				pendingPerfModeRenderTargetRecreateEpoch.load(
					std::memory_order_acquire);
			if (pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_acquire)) {
				// Any visible pending flag was release-published after this
				// attempt's admission and therefore owns a complete newer tuple,
				// even when controller coalescing retains the same epoch.
				return;
			}
			if (queuedEpoch == 0) {
				pendingPerfModeRenderTargetRecreateEpoch.store(
					relatchEpoch,
					std::memory_order_release);
			}
			pendingPerfModeRenderTargetRecreateForcePhysical.store(
				forcePhysicalRelatch,
				std::memory_order_release);
			if (rc94PostLoadDoorRelatch && !startupBudgetMs) {
				MarkVRFpsStabilizerDoorRelatchQueued(delayFrames);
			} else {
				if (!a_includeExistingRetryDelay) {
					pendingPerfModeRenderTargetRecreateDelayFrames.store(
						0,
						std::memory_order_release);
				}
				MarkPerfModeRenderTargetRecreateQueued(delayFrames);
			}
			pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.store(
				a_nativeRestoreRetirementSerial,
				std::memory_order_release);
			// As in the initial queue path, make pending visible last so every
			// consumer observes a complete retry request and its delay.
			pendingPerfModeRenderTargetRecreate.store(
				true,
				std::memory_order_release);
		}

		RecordVRRenderScaleTransitionRetry(a_retryKind
#ifdef DEVBENCH_BRIDGE_ENABLED
			,
			"render_target_relatch_requeued", a_retrySource
#endif
			,
			relatchEpoch);
		SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, "render-target relatch retry");
	};
	SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::Preparing, "render-target relatch admitted");
#ifdef DEVBENCH_BRIDGE_ENABLED
	{
		VRRenderScaleRetryTelemetry::Event event{};
		event.type = VRRenderScaleRetryTelemetry::EventType::RelatchAdmitted;
		event.reason = "render_target_relatch_admitted";
		RecordVRRenderScaleRetryEvent(event);
	}
#endif
	const auto previousBootSnapshot = perfMode.GetBootSnapshot();
	const auto previousControllerSnapshot = GetVRRenderScaleTransitionSnapshot();
	Settings relatchSettings = settings;
	UpscaleMethod relatchUpscaleMethod = GetConfiguredUpscaleMethodForTransition();
	const bool previousRenderScaleActive =
		previousBootSnapshot.valid &&
		previousBootSnapshot.active &&
		previousBootSnapshot.renderScaleEnabled &&
		previousBootSnapshot.perfModeEnabled;
	const UpscaleMethod previousRelatchMethod =
		previousBootSnapshot.valid ? previousBootSnapshot.method : relatchUpscaleMethod;
	const bool preserveActiveContractForRecovery =
		!providerNeutralNativeRecoveryRequested &&
		ShouldPreserveActiveVRRenderScaleContractForRecovery(*this, relatchOrigin, queuedRecoverySnapshot);
	const auto& relatchReferenceSnapshot =
		preserveActiveContractForRecovery ?
			queuedRecoverySnapshot :
			previousBootSnapshot;
	if (preserveActiveContractForRecovery) {
		relatchUpscaleMethod = queuedRecoverySnapshot.method;
		relatchSettings.qualityMode = queuedRecoverySnapshot.qualityMode;
		relatchSettings.renderScaleMode = queuedRecoverySnapshot.renderScaleEnabled ? 1u : 0u;
		relatchSettings.perfMode = queuedRecoverySnapshot.perfModeEnabled ? 1u : 0u;
	} else if (providerNeutralNativeRecoveryRequested) {
		// This is an internal physical successor, not a settings transition. Keep
		// the selected fidelity profile intact while recreating a native provider-
		// neutral contract; the immutable deferred profile replays after recovery.
		relatchUpscaleMethod = UpscaleMethod::kNONE;
		relatchSettings.renderScaleMode = 0;
		relatchSettings.perfMode = 0;
		forcePhysicalRelatch = true;
		queuedRecoverySnapshot = {};
	}
	const bool authoritativeRelatchActivationTarget = IsVRRenderScaleRelatchActivationTarget(
		*this,
		relatchSettings,
		relatchUpscaleMethod,
		relatchOrigin,
		queuedRecoverySnapshot);
	const bool deferBootLatchCommitUntilNativeTargetsConverge =
		!authoritativeRelatchActivationTarget &&
		previousRenderScaleActive &&
		IsVendorUpscalingMethod(previousBootSnapshot.method);
	const bool authoritativeStartupActivationProtection = UsesVRRenderScaleStartupActivationProtection(
		*this,
		state,
		authoritativeRelatchActivationTarget);
	// A superseded relatch can leave restartRequired describing the abandoned
	// settings tuple. Recompute it from this immutable target before no-op
	// admission so returning to the still-active boot contract does not force a
	// destructive target recreation. RecordTrueHMDSize keeps displaySizeChanged
	// sticky, so an actual HMD-size change cannot be hidden by this refresh.
	perfMode.UpdateRestartRequiredState(relatchSettings, relatchUpscaleMethod);
	if (!presentationDeadlineFallbackRequested &&
		authoritativeStartupActivationProtection && !CanStartVRRenderScaleRuntime(*this)) {
		requeueRelatch(kVRRenderScalePostLoadSettleRetryFrames);
		if (!loggedRelatchRuntimeActivationDefer) {
			logger::debug("[VRRenderScale] Render-target relatch waiting for VR runtime activation context to clear.");
			loggedRelatchRuntimeActivationDefer = true;
		}
		return false;
	}
	if (!presentationDeadlineFallbackRequested &&
		authoritativeStartupActivationProtection && IsVRLoadingPresentationContextActive(state)) {
		requeueRelatch(kVRRenderScalePostLoadSettleRetryFrames);
		if (!loggedRelatchLoadingPresentation) {
			logger::debug("[VRRenderScale] Render-target relatch waiting for loading presentation context to clear.");
			loggedRelatchLoadingPresentation = true;
		}
		return false;
	}
	auto hasPendingVendorReset = [&]() {
		return !IsVendorRuntimeReadyForActiveContract(relatchUpscaleMethod) ||
		       pendingDLSSReset.load(std::memory_order_acquire) ||
		       pendingFSRReset.load(std::memory_order_acquire) ||
		       (relatchUpscaleMethod != UpscaleMethod::kFSR && fidelityFX.HasFSRResourcesPendingTeardown());
	};
	const auto getAuthoritativeInactivePhysicalProfile = [&]() -> const VRRenderScaleProfileSnapshot* {
		if (previousControllerSnapshot.applied.valid && !previousControllerSnapshot.applied.active)
			return &previousControllerSnapshot.applied;
		if (previousControllerSnapshot.stable.valid && !previousControllerSnapshot.stable.active)
			return &previousControllerSnapshot.stable;
		return nullptr;
	};
	const auto getAuthoritativeActivePhysicalProfile = [&]() -> const VRRenderScaleProfileSnapshot* {
		const auto matchesBoot = [&](const VRRenderScaleProfileSnapshot& a_profile) {
			return a_profile.valid &&
			       a_profile.active &&
			       a_profile.contractGeneration == previousBootSnapshot.generation &&
			       a_profile.method == previousBootSnapshot.method &&
			       a_profile.resources.valid;
		};
		if (matchesBoot(previousControllerSnapshot.applied))
			return &previousControllerSnapshot.applied;
		if (matchesBoot(previousControllerSnapshot.stable))
			return &previousControllerSnapshot.stable;
		return nullptr;
	};
	auto shouldSkipNoOpRelatch = [&]() {
		if (preserveActiveContractForRecovery)
			return false;

		// Provider-neutral recovery and explicitly unsafe offered-resource contents
		// require a new physical identity even when dimensions already converge.
		// Presentation validation alone never requests this bypass.
		if (forcePhysicalRelatch)
			return false;

		if (!IsRenderScaleMethodEligible(relatchUpscaleMethod))
			return false;

		if (HasPendingVRUpscalingTransition() ||
			postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
			hasPendingVendorReset() ||
			perfMode.HasRestartRequiredChange() ||
			!AreCommonVendorTexturesReady(relatchUpscaleMethod)) {
			return false;
		}

		if (!authoritativeRelatchActivationTarget) {
			if ((previousBootSnapshot.valid && previousBootSnapshot.active) || IsVRRenderScaleModeLatched())
				return false;

			const auto* physicalProfile = getAuthoritativeInactivePhysicalProfile();
			if (!physicalProfile ||
				physicalProfile->method != relatchUpscaleMethod ||
				ClampQualityModeUInt(physicalProfile->qualityMode) != ClampQualityModeUInt(relatchSettings.qualityMode) ||
				(relatchUpscaleMethod == UpscaleMethod::kDLSS &&
					ClampDLSSPresetUInt(physicalProfile->dlssPreset) != ClampDLSSPresetUInt(relatchSettings.dlssPreset)) ||
				perfMode.trueHMDEyeWidth == 0 ||
				perfMode.trueHMDEyeHeight == 0 ||
				physicalProfile->displayEyeWidth != perfMode.trueHMDEyeWidth ||
				physicalProfile->displayEyeHeight != perfMode.trueHMDEyeHeight ||
				physicalProfile->renderEyeWidth != perfMode.trueHMDEyeWidth ||
				physicalProfile->renderEyeHeight != perfMode.trueHMDEyeHeight) {
				return false;
			}

			if (relatchUpscaleMethod == UpscaleMethod::kFSR &&
				!fidelityFX.AreFSRProviderContextsCompatible(
					perfMode.trueHMDEyeWidth,
					perfMode.trueHMDEyeHeight,
					perfMode.trueHMDEyeWidth,
					perfMode.trueHMDEyeHeight,
					2u,
					relatchSettings.fsr4RuntimeEnable)) {
				return false;
			}

			const float2 fullResolutionSize{
				static_cast<float>(perfMode.trueHMDEyeWidth * 2u),
				static_cast<float>(perfMode.trueHMDEyeHeight)
			};
			return IsVRRenderScalePhysicalTargetProfileReusable(
					   state,
					   fullResolutionSize,
					   fullResolutionSize) &&
			       !HasPendingVRIntermediateTextureCleanup();
		}

		const auto& boot = perfMode.GetBootSnapshot();
		if (!boot.valid || !boot.active || boot.method != relatchUpscaleMethod)
			return false;

		if (!boot.renderScaleEnabled || !boot.perfModeEnabled)
			return false;

		if (!boot.submitStageVendorAllowed)
			return false;

		if (ClampToggleUInt(relatchSettings.renderScaleMode) == 0 ||
			ClampToggleUInt(relatchSettings.perfMode) == 0 ||
			ClampQualityModeUInt(relatchSettings.qualityMode) != ClampQualityModeUInt(boot.qualityMode) ||
			(relatchUpscaleMethod == UpscaleMethod::kDLSS &&
				ClampDLSSPresetUInt(relatchSettings.dlssPreset) != ClampDLSSPresetUInt(boot.dlssPreset))) {
			return false;
		}

		const float2 targetDisplaySize = perfMode.GetDisplayScreenSize();
		const float2 targetRenderSize = perfMode.GetRenderScreenSize();
		if (targetDisplaySize.x <= 0.0f || targetDisplaySize.y <= 0.0f ||
			targetRenderSize.x <= 0.0f || targetRenderSize.y <= 0.0f) {
			return false;
		}

		if (relatchUpscaleMethod == UpscaleMethod::kFSR) {
			const auto* physicalProfile =
				getAuthoritativeActivePhysicalProfile();
			if (!physicalProfile)
				return false;

			VRRenderScaleProfileSnapshot targetProfile{};
			targetProfile.valid = true;
			targetProfile.active = true;
			targetProfile.method = relatchUpscaleMethod;
			targetProfile.qualityMode =
				ClampQualityModeUInt(relatchSettings.qualityMode);
			targetProfile.dlssPreset =
				ClampDLSSPresetUInt(relatchSettings.dlssPreset);
			targetProfile.fsr4RuntimeEnabled =
				relatchSettings.fsr4RuntimeEnable;
			targetProfile.displayEyeWidth =
				ClampPositiveDimension(targetDisplaySize.x * 0.5f);
			targetProfile.displayEyeHeight =
				ClampPositiveDimension(targetDisplaySize.y);
			targetProfile.renderEyeWidth =
				ClampPositiveDimension(targetRenderSize.x * 0.5f);
			targetProfile.renderEyeHeight =
				ClampPositiveDimension(targetRenderSize.y);
			const auto targetResources =
				BuildVRRenderScaleResourceKey(targetProfile);
			const auto compatibility = CompareVRRenderScaleResourceKeys(
				physicalProfile->resources,
				targetResources);
			if (!targetResources.valid ||
				!compatibility.canReuseVendorRuntime ||
				!compatibility.canReusePresentation) {
				return false;
			}
		}

		return AreVRRenderScaleRenderTargetsSizedForDimensions(targetRenderSize, targetDisplaySize) &&
		       IsVRRenderScalePhysicalTargetProfileReusable(
				   state,
				   targetRenderSize,
				   targetDisplaySize);
	};

	static bool loggedRelatchVendorDefer = false;
	static bool loggedRelatchD3DDefer = false;
	static UpscaleMethod lastRelatchLogMethod = UpscaleMethod::kNONE;
	const auto clearRelatchRetryLogs = [&]() {
		loggedRelatchVendorDefer = false;
		loggedRelatchD3DDefer = false;
	};
	if (lastRelatchLogMethod != relatchUpscaleMethod) {
		clearRelatchRetryLogs();
		lastRelatchLogMethod = relatchUpscaleMethod;
	}

	if (emitDiagLogs) {
		logger::debug(
			"[VRRenderScale][Diag] Applying render-target relatch{}{} origin={} recoveryLocked={} method={} frame={} pendingPostLoadReset={} postLoadSettle={} saveLoadContext={} loadingPresentation={} lastCompletedWorldFrame={} pendingDLSS={} pendingFSR={} fsrResources={} fsrTeardownPending={} currentScreen={}x{}",
			a_caller && *a_caller ? " from " : "",
			a_caller && *a_caller ? a_caller : "",
			magic_enum::enum_name(relatchOrigin),
			BoolText(preserveActiveContractForRecovery),
			magic_enum::enum_name(relatchUpscaleMethod),
			state->frameCount,
			BoolText(postLoadRuntimeResetPending.load(std::memory_order_acquire)),
			BoolText(pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire)),
			BoolText(IsSaveLoadTransitionContextActive(state)),
			BoolText(IsVRLoadingPresentationContextActive(state)),
			state->lastCompletedWorldRenderFrame,
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			BoolText(fidelityFX.HasFSRResources()),
			BoolText(fidelityFX.HasFSRResourcesPendingTeardown()),
			ClampPositiveDimension(state->screenSize.x),
			ClampPositiveDimension(state->screenSize.y));
	}

	if (!presentationDeadlineFallbackRequested && shouldSkipNoOpRelatch()) {
		const bool noOpRenderScaleActive = authoritativeRelatchActivationTarget;
		VRRenderScaleProfileSnapshot physicalProfile{};
		if (noOpRenderScaleActive) {
			if (const auto* authoritativeProfile =
					getAuthoritativeActivePhysicalProfile()) {
				physicalProfile = *authoritativeProfile;
			} else {
				physicalProfile.valid = previousBootSnapshot.valid;
				physicalProfile.active = previousBootSnapshot.active;
				physicalProfile.contractGeneration = previousBootSnapshot.generation;
				physicalProfile.method = previousBootSnapshot.method;
				physicalProfile.qualityMode = previousBootSnapshot.qualityMode;
				physicalProfile.dlssPreset = previousBootSnapshot.dlssPreset;
				physicalProfile.renderScale = previousBootSnapshot.renderScale;
				physicalProfile.renderScaleModeEnabled = previousBootSnapshot.renderScaleEnabled;
				physicalProfile.perfModeEnabled = previousBootSnapshot.perfModeEnabled;
				physicalProfile.fsr4RuntimeEnabled = settings.fsr4RuntimeEnable;
				physicalProfile.displayEyeWidth = previousBootSnapshot.displayEyeWidth;
				physicalProfile.displayEyeHeight = previousBootSnapshot.displayEyeHeight;
				physicalProfile.renderEyeWidth = previousBootSnapshot.renderEyeWidth;
				physicalProfile.renderEyeHeight = previousBootSnapshot.renderEyeHeight;
			}
		} else {
			physicalProfile = *getAuthoritativeInactivePhysicalProfile();
			physicalProfile.renderScale = 1.0f;
			physicalProfile.renderScaleModeEnabled = false;
			physicalProfile.perfModeEnabled = false;
		}
		physicalProfile.transitionEpoch = relatchEpoch;
		physicalProfile.origin = relatchOrigin;
		physicalProfile.resources = BuildVRRenderScaleResourceKey(physicalProfile);
		VRRenderScaleRelatchPlan noOpPlan{};
		noOpPlan.valid = true;
		noOpPlan.transitionEpoch = relatchEpoch;
		noOpPlan.contractGeneration = physicalProfile.contractGeneration;
		noOpPlan.origin = relatchOrigin;
		noOpPlan.previousVendorMethod =
			IsVendorUpscalingMethod(physicalProfile.method) ? physicalProfile.method : UpscaleMethod::kNONE;
		noOpPlan.current = physicalProfile.resources;
		noOpPlan.target = physicalProfile.resources;
		noOpPlan.compatibility = CompareVRRenderScaleResourceKeys(noOpPlan.current, noOpPlan.target);
		noOpPlan.reuseRenderTargets = true;
		noOpPlan.reuseStableRenderTargets = !noOpRenderScaleActive;
		noOpPlan.renderTargetDimensionsMatch = true;
		noOpPlan.stableContractEvidenceMatches = true;
		noOpPlan.stateScreenDimensionsMatch = true;
		noOpPlan.vendorDimensionsUnchanged = true;
		noOpPlan.preserveDLSSResources = relatchUpscaleMethod == UpscaleMethod::kDLSS;
		noOpPlan.preserveFSRResources =
			relatchUpscaleMethod == UpscaleMethod::kFSR &&
			fidelityFX.AreFSRProviderContextsCompatible(
				physicalProfile.renderEyeWidth,
				physicalProfile.renderEyeHeight,
				physicalProfile.displayEyeWidth,
				physicalProfile.displayEyeHeight,
				2u,
				physicalProfile.fsr4RuntimeEnabled);
		if (!RecordVRRenderScaleRelatchPlan(noOpPlan)) {
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
			return false;
		}
		if (noOpRenderScaleActive && ClampToggleUInt(settings.perfMode) == 0)
			settings.perfMode = 1;
		clearRelatchRetryLogs();
		const bool resumeNativePresentationStabilization =
			!noOpRenderScaleActive &&
			vrNativeRestorePresentationGuardEpoch.load(
				std::memory_order_acquire) == relatchEpoch;
		if (!publishAppliedAndClearQueue(
				resumeNativePresentationStabilization)) {
			InvalidateFrameScopedUpscalingState();
			requeueRelatch(
				kVRUpscalingTransitionApplyDelayFrames,
				false);
			return false;
		}
		const auto noOpMutation = GetVRRenderScalePhysicalMutationSnapshot();
		if (noOpMutation.epoch != 0) {
			(void)ClearVRRenderScalePhysicalMutation(noOpMutation.epoch);
		}
		if (!resumeNativePresentationStabilization)
			(void)TryRetireVRRenderScalePostMutationSerialization(relatchEpoch);
		ClearOwnedVRLowPeakNativeRestoreProgress(relatchEpoch);
		logger::debug(
			"[VRRenderScale] Skipped render-target relatch; authoritative physical {} contract already matches the requested profile.",
			noOpRenderScaleActive ? "active" : "inactive");
		const float2 inactiveFullResolutionSize{
			static_cast<float>(perfMode.trueHMDEyeWidth * 2u),
			static_cast<float>(perfMode.trueHMDEyeHeight)
		};
		const float2 noOpDisplaySize =
			noOpRenderScaleActive ? perfMode.GetDisplayScreenSize() : inactiveFullResolutionSize;
		const float2 noOpRenderSize =
			noOpRenderScaleActive ? perfMode.GetRenderScreenSize() : inactiveFullResolutionSize;
		if (noOpRenderScaleActive) {
			uint64_t expectedGuardEpoch = relatchEpoch;
			if (vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
					expectedGuardEpoch,
					0,
					std::memory_order_acq_rel,
					std::memory_order_acquire)) {
				ClearVRNativeRestorePresentationWatchdog();
			}
		}
		if (!resumeNativePresentationStabilization) {
			CompleteVRRenderScaleInfoTransition(
				relatchEpoch,
				"already stable",
				noOpRenderScaleActive,
				relatchUpscaleMethod,
				noOpDisplaySize,
				noOpRenderSize);
		}
		if (resumeNativePresentationStabilization &&
			(rc94PostLoadDoorRelatch || postLoadRecoveryEpoch != 0)) {
			DeferVRRenderScalePostLoadRecoveryUntilStable(
				postLoadRecoveryEpoch,
				relatchEpoch);
		} else if (rc94PostLoadDoorRelatch && !noOpRenderScaleActive) {
			CompleteVRRenderScalePostLoadRecovery(postLoadRecoveryEpoch, relatchEpoch);
		} else if (rc94PostLoadDoorRelatch) {
			DeferVRRenderScalePostLoadRecoveryUntilStable(postLoadRecoveryEpoch, relatchEpoch);
		} else if (postLoadRecoveryEpoch != 0) {
			CompleteVRRenderScalePostLoadRecovery(postLoadRecoveryEpoch, relatchEpoch);
		}
		return false;
	}

	static bool loggedExplicitRelatchSensitiveDefer = false;
	if (!presentationDeadlineFallbackRequested &&
		ShouldDeferExplicitVRRenderScaleRelatch(*this, relatchOrigin, state, relatchEpoch)) {
		requeueRelatch(kVRRenderScalePostLoadSettleRetryFrames);
		if (!loggedExplicitRelatchSensitiveDefer) {
			logger::debug(
				"[VRRenderScale] Explicit {} render-target relatch waiting for menu/load presentation and a stable world frame.",
				magic_enum::enum_name(relatchOrigin));
			loggedExplicitRelatchSensitiveDefer = true;
		}
		return false;
	}
	loggedExplicitRelatchSensitiveDefer = false;

	bool relatchRenderScaleActive = false;
	float2 relatchTargetDisplaySize{ 0.0f, 0.0f };
	float2 relatchTargetEngineSize{ 0.0f, 0.0f };
	bool bootContractChanged = false;
	bool renderTargetsRelatched = false;
	bool engineTargetCreateEntered = false;
	bool physicalMutationBoundaryEntered = false;
	bool reconciledPhysicalMutation = false;
	VRRenderScaleOwnedReleaseReceipt ownedRelease{};
	bool timedPostLoadRecoveryAttempt = false;
	bool preMutationDLSSVendorTeardownAttempt = false;
	bool creatorAdmissionAfterDLSSVendorTeardown = false;
	bool postMutationEmergencyRecoveryAttempt = false;
	uint64_t postMutationEmergencyAttemptEpoch = 0;
	VRRenderScaleProfileSnapshot targetResourceProfile{};
	auto persistPostLoadRecoveryTargetCreateEntry = ScopeExit([&]() {
		if ((!engineTargetCreateEntered &&
				!physicalMutationBoundaryEntered) ||
			postLoadRecoveryEpoch == 0) {
			return;
		}
		const std::scoped_lock queueLock(
			perfModeRenderTargetRecreateQueueMutex);
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
		if (!recovery.active ||
			recovery.recoveryEpoch != postLoadRecoveryEpoch ||
			recovery.transitionEpoch != relatchEpoch) {
			return;
		}
		// Entering the engine creator conservatively transfers failure handling to
		// the serialized recovery path. Persist that fact for every owned attempt so
		// a later deadline cannot publish the pre-create stable contract.
		if (!recovery.engineTargetCreateEntered) {
			recovery.engineTargetCreateEntered = true;
			recovery.timedAttemptInProgress = false;
			recovery.timedAttemptStartTickMs = 0;
			recovery.vendorTeardownPhase =
				VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Idle;
			recovery.vendorTeardownFallbackRequested = false;
			++vrRenderScaleTransitionController.revision;
		}
	});
	auto restorePreviousBootContract = [&]() {
		perfMode.RestoreBootLatch(relatchReferenceSnapshot);
		perfMode.UpdateRestartRequiredState(settings, relatchUpscaleMethod);
		if (relatchReferenceSnapshot.valid && relatchReferenceSnapshot.active)
			ArmSubmitStageVendorResumeCooldown(std::max(state->frameCount, 1u));
	};
	const auto promotePresentationDeadlineToNativeRecovery = [&](const char* a_reason) {
		if (!presentationDeadlineFallbackRequested ||
			providerNeutralNativeRecoveryRequested) {
			return false;
		}
		return PromoteVRRenderScalePreMutationToNativeRecovery(
			presentationDeadlineFallbackHoldEpoch,
			presentationDeadlineFallbackLoadingSerial,
			relatchEpoch,
			postLoadRecoveryEpoch,
			a_reason);
	};
	const auto finishFailedPresentationDeadlinePromotion = [&](const char* a_reason) {
		if (!presentationDeadlineFallbackRequested)
			return false;

		bool recoverableDeadlineExpired = false;
		{
			// Apply still owns the recursive queue. Revalidate the entire immutable
			// generation before choosing terminal failure: a new LoadingMenu edge,
			// physical owner, or successor request must win this race harmlessly.
			const std::scoped_lock exactOwnerLock(
				pendingVRRenderScaleRequestMutex,
				vrPostLoadCompositorHoldMutex,
				g_vrLoadingMenuGateReconciliationMutex,
				g_vrLoadingTransitionSerialMutex,
				vrRenderScalePhysicalMutationMutex,
				vrRenderScaleTransitionControllerMutex);
			const bool exactFallbackStillOwned =
				vrPostLoadCompositorDeadlineFallbackHoldEpoch.load(
					std::memory_order_relaxed) ==
					presentationDeadlineFallbackHoldEpoch &&
				vrPostLoadCompositorDeadlineFallbackLoadingSerial.load(
					std::memory_order_relaxed) ==
					presentationDeadlineFallbackLoadingSerial &&
				VRVendorRelatchPolicy::OwnsPresentationDeadlineFallback(
					presentationDeadlineFallbackHoldEpoch,
					vrPostLoadCompositorHoldEpoch.load(
						std::memory_order_relaxed),
					presentationDeadlineFallbackLoadingSerial,
					g_vrLoadingTransitionSerial.load(
						std::memory_order_relaxed));
			const bool progressOwnerAppeared =
				vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
					std::memory_order_relaxed) != 0 ||
				vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_relaxed) != 0 ||
				vrRenderScaleTransitionController.targetEpoch != relatchEpoch ||
				(pendingVRRenderScaleRequest &&
					pendingVRRenderScaleRequest->transitionEpoch != relatchEpoch) ||
				pendingPerfModeRenderTargetRecreate.load(
					std::memory_order_relaxed);
			if (progressOwnerAppeared) {
				return true;
			}
			if (!exactFallbackStillOwned)
				return false;

			uint64_t fallbackStartTickMs =
				vrPostLoadCompositorDeadlineFallbackStartTickMs.load(
					std::memory_order_relaxed);
			if (fallbackStartTickMs == 0) {
				// A missing clock must not become an infinite waiver. Initialize the
				// exact generation once while every publisher/consumer lock is held.
				fallbackStartTickMs =
					std::max<uint64_t>(::GetTickCount64(), 1u);
				vrPostLoadCompositorDeadlineFallbackStartTickMs.store(
					fallbackStartTickMs,
					std::memory_order_relaxed);
			}
			const uint64_t fallbackDeadlineMs =
				GetVRRenderScaleRecoverableFallbackDeadlineMilliseconds();
			if (VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
					fallbackStartTickMs,
					::GetTickCount64(),
					fallbackDeadlineMs)) {
				recoverableDeadlineExpired = true;
			}
		}

		// Failure to publish the provider-neutral worker is not itself proof of an
		// irreparable resource table. Keep the exact black-covered fallback pending
		// for the recoverable-state ceiling rather than converting a transient queue,
		// allocation, or debugger delay into an immediate CTD.
		if (!recoverableDeadlineExpired) {
			requeueRelatch(
				kVRUpscalingTransitionApplyDelayFrames,
				false,
				VRRenderScaleRetryKind::Other);
			return true;
		}

		// This path is still pre-mutation: a queue/admission deadline is not proof
		// of device loss or a poisoned reachable table. Release black/fader cover,
		// preserve the desired relatch, and allow the normal safe-point worker to
		// retry without converting a presentation timeout into a CTD.
		ResetVRPostLoadCompositorHold();
		requeueRelatch(
			kVRUpscalingTransitionApplyDelayFrames,
			false,
			VRRenderScaleRetryKind::Other);
		logger::error(
			"[VRRenderScale] Pre-mutation native recovery deadline expired; released presentation cover without terminating. epoch={} reason={}.",
			relatchEpoch,
			a_reason && *a_reason ? a_reason : "presentation deadline fallback");
		return true;
	};
	const auto retainStableContractAfterExpiredPostLoadRecovery = [&](const char* a_reason) {
		VRRenderScaleProfileSnapshot stableCandidate{};
		bool exactRecoveryOwner = false;
		{
			const std::scoped_lock loadingOwnerLock(
				g_vrLoadingMenuGateReconciliationMutex,
				g_vrLoadingTransitionSerialMutex);
			const uint64_t currentLoadingSerial =
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
			std::scoped_lock controllerLock(
				vrRenderScaleTransitionControllerMutex);
			const auto& controller = vrRenderScaleTransitionController;
			const auto& recovery = controller.postLoadRecovery;
			const auto* transitionOwner =
				controller.applying.valid &&
						controller.applying.transitionEpoch == relatchEpoch ?
					std::addressof(controller.applying) :
				controller.requested.valid &&
						controller.requested.transitionEpoch == relatchEpoch ?
					std::addressof(controller.requested) :
					nullptr;
			const bool exactTransitionOwner =
				controller.targetEpoch == relatchEpoch &&
				transitionOwner &&
				(!rc94PostLoadDoorRelatch ||
					transitionOwner->stabilizerDoorHandoffSerial == 0 ||
					transitionOwner->stabilizerDoorHandoffSerial == currentLoadingSerial);
			exactRecoveryOwner =
				exactTransitionOwner &&
				VRVendorRelatchPolicy::CanClaimPostLoadRecoveryStableFallback({
					.recoveryActive = recovery.active,
					.physicalMutationStarted = recovery.engineTargetCreateEntered,
					.recoveryEpoch = recovery.recoveryEpoch,
					.expectedRecoveryEpoch = postLoadRecoveryEpoch,
					.transitionEpoch = recovery.transitionEpoch,
					.expectedTransitionEpoch = relatchEpoch,
					.loadingSerial = recovery.loadingSerial,
					.currentLoadingSerial = currentLoadingSerial,
				});
			if (exactRecoveryOwner)
				stableCandidate = controller.stable;
		}
		if (!exactRecoveryOwner) {
			if (promotePresentationDeadlineToNativeRecovery(a_reason) ||
				finishFailedPresentationDeadlinePromotion(a_reason)) {
				return false;
			}
			requeueRelatch(
				kVRRenderScalePostLoadSettleRetryFrames,
				false,
				VRRenderScaleRetryKind::Other);
			logger::warn(
				"[VRRenderScale][PostLoad] Ignored stale stable-contract fallback claim. epoch={} recoveryEpoch={} reason={}.",
				relatchEpoch,
				postLoadRecoveryEpoch,
				a_reason ? a_reason : "admission rejected");
			return false;
		}

		const bool stableResourcesTruthful =
			stableCandidate.valid &&
			(!stableCandidate.active ||
				HasTruthfulStableVRVendorResources(stableCandidate));
		const auto& physicalBoot = perfMode.GetBootSnapshot();
		const bool reducedPhysicalContract =
			physicalBoot.valid &&
			physicalBoot.active &&
			physicalBoot.renderScaleEnabled &&
			physicalBoot.perfModeEnabled;
		if (reducedPhysicalContract && !stableResourcesTruthful) {
			if (promotePresentationDeadlineToNativeRecovery(a_reason) ||
				finishFailedPresentationDeadlinePromotion(a_reason)) {
				return false;
			}
			requeueRelatch(
				kVRRenderScalePostLoadSettleRetryFrames,
				false,
				VRRenderScaleRetryKind::Backend);
			logger::error(
				"[VRRenderScale][PostLoad] Refused startup fallback while reduced physical targets remain active; retrying guarded recovery. epoch={} recoveryEpoch={} reason={}.",
				relatchEpoch,
				postLoadRecoveryEpoch,
				a_reason ? a_reason : "stable resource proof failed");
			return false;
		}
		bool claimedExactRecoveryOwner = false;
		bool retainedStableContract = false;
		uint64_t retainedLoadingSerial = 0;
		VRRenderScaleProfileSnapshot retainedDesiredTarget{};
		{
			const std::scoped_lock loadingOwnerLock(
				g_vrLoadingMenuGateReconciliationMutex,
				g_vrLoadingTransitionSerialMutex);
			const uint64_t currentLoadingSerial =
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
			std::scoped_lock controllerLock(
				vrRenderScaleTransitionControllerMutex);
			auto& controller = vrRenderScaleTransitionController;
			const auto& recovery = controller.postLoadRecovery;
			const auto* transitionOwner =
				controller.applying.valid &&
						controller.applying.transitionEpoch == relatchEpoch ?
					std::addressof(controller.applying) :
				controller.requested.valid &&
						controller.requested.transitionEpoch == relatchEpoch ?
					std::addressof(controller.requested) :
					nullptr;
			const bool exactTransitionOwner =
				controller.targetEpoch == relatchEpoch &&
				transitionOwner &&
				(!rc94PostLoadDoorRelatch ||
					transitionOwner->stabilizerDoorHandoffSerial == 0 ||
					transitionOwner->stabilizerDoorHandoffSerial ==
						currentLoadingSerial);
			const bool ownerStillExact =
				exactTransitionOwner &&
				VRVendorRelatchPolicy::CanClaimPostLoadRecoveryStableFallback({
					.recoveryActive = recovery.active,
					.physicalMutationStarted = recovery.engineTargetCreateEntered,
					.recoveryEpoch = recovery.recoveryEpoch,
					.expectedRecoveryEpoch = postLoadRecoveryEpoch,
					.transitionEpoch = recovery.transitionEpoch,
					.expectedTransitionEpoch = relatchEpoch,
					.loadingSerial = recovery.loadingSerial,
					.currentLoadingSerial = currentLoadingSerial,
				});
			const bool stableCandidateStillOwned =
				controller.stable.valid == stableCandidate.valid &&
				controller.stable.active == stableCandidate.active &&
				controller.stable.transitionEpoch == stableCandidate.transitionEpoch &&
				controller.stable.contractGeneration == stableCandidate.contractGeneration &&
				controller.stable.method == stableCandidate.method;
			if (ownerStillExact && stableCandidateStillOwned) {
				claimedExactRecoveryOwner = true;
				retainedDesiredTarget = *transitionOwner;
				retainedLoadingSerial =
					recovery.loadingSerial != 0 ?
						recovery.loadingSerial :
						transitionOwner->stabilizerDoorHandoffSerial;
				controller.requested = {};
				controller.applying = {};
				controller.relatchPlan = {};
				controller.fidelity = {};
				if (stableResourcesTruthful) {
					controller.applied = controller.stable;
					controller.targetEpoch = controller.stable.transitionEpoch;
					StoreVRRenderScaleTransitionStateLocked(
						VRRenderScaleTransitionState::Active);
					retainedStableContract = true;
				} else {
					controller.applied = {};
					controller.stable = {};
					controller.targetEpoch = 0;
					StoreVRRenderScaleTransitionStateLocked(
						VRRenderScaleTransitionState::Idle);
				}
				vrRenderScaleStableRuntimeProfileAuthoritative.store(
					false,
					std::memory_order_release);
				controller.stateFrame = std::max(state->frameCount, 1u);
				++controller.revision;
			}
		}
		if (!claimedExactRecoveryOwner) {
			if (promotePresentationDeadlineToNativeRecovery(a_reason) ||
				finishFailedPresentationDeadlinePromotion(a_reason)) {
				return false;
			}
			requeueRelatch(
				kVRRenderScalePostLoadSettleRetryFrames,
				false,
				VRRenderScaleRetryKind::Other);
			logger::warn(
				"[VRRenderScale][PostLoad] Stable-contract fallback ownership changed during resource proof. epoch={} recoveryEpoch={} reason={}.",
				relatchEpoch,
				postLoadRecoveryEpoch,
				a_reason ? a_reason : "admission rejected");
			return false;
		}

		const auto fallbackRequestAction =
			VRVendorRelatchPolicy::SelectPostLoadStableFallbackRequestAction({
				.retainedStableContract = retainedStableContract,
				.desiredTargetValid = retainedDesiredTarget.valid,
				.desiredTargetActive = retainedDesiredTarget.active,
				.desiredTargetHasImmutableIdentity =
					retainedDesiredTarget.requestID != 0 &&
					retainedDesiredTarget.transitionEpoch != 0,
				.desiredTargetRecoveryOrigin =
					IsVRRenderScaleRecoveryOrigin(retainedDesiredTarget.origin),
			});
		// Stable physical retention is a fallback result, not cancellation of a
		// valid immutable fidelity target. A startup None fallback has no physical
		// contract capable of presenting that target and must not replay it.
		if (fallbackRequestAction ==
			VRVendorRelatchPolicy::PostLoadStableFallbackRequestAction::ReplayAfterStableRetention) {
			VRRenderScaleDesiredProfile replay{};
			replay.pending = true;
			replay.method = retainedDesiredTarget.method;
			replay.qualityMode = retainedDesiredTarget.qualityMode;
			replay.renderScaleModePreference = retainedDesiredTarget.renderScaleModePreference;
			replay.renderScaleModeEnabled =
				retainedDesiredTarget.renderScaleModeEnabled;
			replay.dlssPreset = retainedDesiredTarget.dlssPreset;
			replay.perfModeEnabled = retainedDesiredTarget.perfModeEnabled;
			replay.fsr4RuntimeEnabled = retainedDesiredTarget.fsr4RuntimeEnabled;
			replay.dlssSharpener = retainedDesiredTarget.dlssSharpener;
			replay.dlssSharpness = retainedDesiredTarget.dlssSharpness;
			replay.fsrSharpness = retainedDesiredTarget.fsrSharpness;
			replay.requestID = retainedDesiredTarget.requestID;
			replay.transitionEpoch = retainedDesiredTarget.transitionEpoch;
			replay.preparationOptionsGeneration =
				retainedDesiredTarget.preparationOptionsGeneration;
			replay.queuedFrame = std::max(state->frameCount, 1u);
			replay.origin = retainedDesiredTarget.origin;
			replay.directMenuEdit = retainedDesiredTarget.directMenuEdit;
			{
				std::scoped_lock requestLock(
					pendingVRRenderScaleRequestMutex);
				(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(
					replay);
			}
		}

		clearRelatchDelay(true);
		ClearOwnedVRLowPeakNativeRestoreProgress(relatchEpoch);
		ClearVRFSRRelatchDrainGuard();
		ClearVRRenderScaleInfoTransition();
		postLoadRuntimeResetPending.store(false, std::memory_order_release);

		if (!retainedStableContract) {
			// No resource-backed stable contract remains provable. Make the native
			// startup contract terminal to automatic work: neither runtime method
			// selection nor a later OpenVR sizing query may silently reactivate the
			// expired target. Settings remain intact and restart-required; a fresh
			// CS-menu request must pass the explicit native/memory recovery gate.
			perfMode.ResetBootLatch();
			vrStartupRenderScaleDirectHandoffActive.store(
				false,
				std::memory_order_release);
			vrStartupRenderScaleBootSizingRecognized.store(
				false,
				std::memory_order_release);
			VRVendorRelatchPolicy::SetStartupNativeFallbackActive(
				vrStartupRenderScaleNativeFallbackState,
				fallbackRequestAction ==
					VRVendorRelatchPolicy::PostLoadStableFallbackRequestAction::HoldStartupNativeUntilRestart);
		}
		perfMode.UpdateRestartRequiredState(
			settings,
			GetConfiguredUpscaleMethodForTransition());
		CompleteVRRenderScalePostLoadRecovery(
			postLoadRecoveryEpoch,
			relatchEpoch);
		if (retainedLoadingSerial != 0 &&
			IsVRPostLoadCompositorHoldOwnedByLoadingSerial(
				retainedLoadingSerial)) {
			// Stable retention has no destination contract left to prove. Finish
			// this exact transition's compositor/fader ownership so Skyrim can
			// complete the native fade on the unchanged physical presentation.
			ResetVRPostLoadCompositorHold();
		}
		InvalidateFrameScopedUpscalingState();
		RequestHistoryReset();
		const auto fallbackMemory =
			GetVRRenderScaleTransitionSnapshot().memory;
		logger::warn(
			"[VRRenderScale][PostLoad] Expired recovery retained {} without render-target mutation. epoch={} recoveryEpoch={} reason={}; requested settings remain restart-required. desiredMethod={} desiredActive={} quality={} memoryValid={} pressure={} usage={:.1f}% headroom={}MiB systemCommitValid={}.",
			retainedStableContract ? "the last stable physical contract" : "the startup None fallback",
			relatchEpoch,
			postLoadRecoveryEpoch,
			a_reason ? a_reason : "admission rejected",
			magic_enum::enum_name(retainedDesiredTarget.method),
			BoolText(retainedDesiredTarget.active),
			retainedDesiredTarget.qualityMode,
			BoolText(fallbackMemory.valid),
			GetVRRenderScaleMemoryPressureName(fallbackMemory.pressure),
			fallbackMemory.usageRatio * 100.0,
			fallbackMemory.headroomBytes / kVRRenderScaleMiB,
			BoolText(fallbackMemory.systemCommitValid));
		return false;
	};
	if (presentationDeadlineFallbackRequested &&
		!providerNeutralNativeRecoveryRequested) {
		return retainStableContractAfterExpiredPostLoadRecovery(
			"presentation deadline expired before physical mutation");
	}
	auto markActiveVendorRuntimeDirtyAfterRelatchFailure = [&]() {
		const auto& activeBootContract = perfMode.GetBootSnapshot();
		const auto activeMethod =
			activeBootContract.valid && activeBootContract.active ?
				activeBootContract.method :
				GetRuntimeUpscaleMethod();
		if (!IsVendorUpscalingMethod(activeMethod))
			return;

		MarkVendorRuntimeResourcesDirty(
			activeMethod,
			activeBootContract.valid ? activeBootContract.generation : 0u);
		if (activeBootContract.valid && activeBootContract.active)
			ArmSubmitStageVendorResumeCooldown(std::max(state->frameCount, 1u));
	};
	const auto isRelatchPhysicalProfilePublishable = [&]() {
		return IsVRRenderScalePhysicalTargetProfilePublishable(
			state,
			relatchTargetEngineSize,
			relatchTargetDisplaySize);
	};
	const auto deferUnpublishablePhysicalProfile = [&](const char* a_stage) {
		const auto probe = ProbeVRRenderScaleRenderTargetDimensions(
			relatchTargetEngineSize,
			relatchTargetDisplaySize);
		const auto resourcePublication =
			state->GetRenderTargetResourcePublication();
		const uint64_t completedResourcePublicationGeneration =
			state->GetCompletedRenderTargetResourcePublicationGeneration();
		markActiveVendorRuntimeDirtyAfterRelatchFailure();
		ClearSubmitStageVendorResumeStability();
		InvalidateFrameScopedUpscalingState();
		requeueRelatch(
			kVRRenderScaleRelatchBusyRetryFrames,
			false,
			VRRenderScaleRetryKind::Other);
		logger::warn(
			"[VRRenderScale] Physical target profile is not publishable {}; retrying epoch={} generation={} screen={}x{} expected={}x{} requiredMissingMask=0x{:X} dimensionMismatchMask=0x{:X} blockingMismatchMask=0x{:X} resourcePublicationGeneration={} resourcePublicationComplete={} resourcePublication={}x{} featureSetups={} deferredAcknowledged={}.",
			a_stage && *a_stage ? a_stage : "during relatch",
			relatchEpoch,
			relatchContractGeneration,
			ClampPositiveDimension(state->screenSize.x),
			ClampPositiveDimension(state->screenSize.y),
			ClampPositiveDimension(relatchTargetEngineSize.x),
			ClampPositiveDimension(relatchTargetEngineSize.y),
			probe.requiredMissingMask,
			probe.dimensionMismatchMask,
			probe.PublicationBlockingMismatchMask(),
			resourcePublication ? resourcePublication->generation : 0u,
			BoolText(
				resourcePublication &&
				resourcePublication->complete &&
				resourcePublication->generation ==
					completedResourcePublicationGeneration),
			resourcePublication ? resourcePublication->width : 0u,
			resourcePublication ? resourcePublication->height : 0u,
			resourcePublication ? resourcePublication->loadedFeatureSetupCount : 0u,
			BoolText(
				resourcePublication &&
				resourcePublication->deferredSetupAcknowledged));
		return false;
	};
	if (!IsVRRenderScaleTransitionEpochCurrent(relatchEpoch)) {
		requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
		if (emitDiagLogs) {
			logger::debug(
				"[VRRenderScale][Controller] Deferred stale relatch epoch={} currentEpoch={} before resource mutation.",
				relatchEpoch,
				GetVRRenderScaleTransitionSnapshot().targetEpoch);
		}
		return false;
	}
	SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::Applying, "render-target and vendor resources");
	SampleVRRenderScaleMemory(true, "before relatch");
	bool completedLowPeakNativeRestore = false;
	try {
		const bool pendingDLSSResetForRelatch = pendingDLSSReset.load(std::memory_order_acquire);
		const bool pendingFSRResetForRelatch = pendingFSRReset.load(std::memory_order_acquire);
		// An active physical contract is the sole previous-owner authority, including
		// an explicit non-vendor result. Only an inactive physical contract may fall
		// back to the applied, then stable, inactive contract; requested/applying are
		// prospective state and must never own vendor teardown.
		const auto* previousInactivePhysicalProfile =
			getAuthoritativeInactivePhysicalProfile();
		const auto resolvePreviousVendorMethod = [&]() {
			if (previousBootSnapshot.valid && previousBootSnapshot.active) {
				if (IsVendorUpscalingMethod(previousBootSnapshot.method))
					return previousBootSnapshot.method;
				return UpscaleMethod::kNONE;
			}

			return previousInactivePhysicalProfile &&
			               IsVendorUpscalingMethod(previousInactivePhysicalProfile->method) ?
			           previousInactivePhysicalProfile->method :
			           UpscaleMethod::kNONE;
		};
		const UpscaleMethod previousVendorMethod = resolvePreviousVendorMethod();
		const bool previousVendorWasDLSS = previousVendorMethod == UpscaleMethod::kDLSS;
		const bool previousVendorWasFSR = previousVendorMethod == UpscaleMethod::kFSR;
		const bool previousBootWasActiveDLSS =
			previousBootSnapshot.valid &&
			previousBootSnapshot.active &&
			previousVendorWasDLSS;
		const bool previousBootWasActiveVendorRenderScale =
			previousBootSnapshot.valid &&
			previousBootSnapshot.active &&
			previousBootSnapshot.renderScaleEnabled &&
			previousBootSnapshot.perfModeEnabled &&
			IsVendorUpscalingMethod(previousBootSnapshot.method);
		const uint32_t relatchQualityMode = ClampQualityModeUInt(relatchSettings.qualityMode);
		const bool relatchTargetRenderScaleActive = authoritativeRelatchActivationTarget;
		const float relatchRenderScale = relatchTargetRenderScaleActive ? GetQualityModeResolutionScale(relatchQualityMode) : 1.0f;
		const uint32_t relatchTargetRenderEyeWidth =
			relatchTargetRenderScaleActive ?
				ScaleVRRenderDimension(perfMode.trueHMDEyeWidth, relatchRenderScale) :
				perfMode.trueHMDEyeWidth;
		const uint32_t relatchTargetRenderEyeHeight =
			relatchTargetRenderScaleActive ?
				ScaleVRRenderDimension(perfMode.trueHMDEyeHeight, relatchRenderScale) :
				perfMode.trueHMDEyeHeight;
		const float2 plannedRelatchDisplaySize{
			static_cast<float>(perfMode.trueHMDEyeWidth * 2u),
			static_cast<float>(perfMode.trueHMDEyeHeight)
		};
		const float2 plannedRelatchEngineSize{
			static_cast<float>(relatchTargetRenderEyeWidth * 2u),
			static_cast<float>(relatchTargetRenderEyeHeight)
		};
		const bool plannedRelatchSizeKnown =
			perfMode.trueHMDEyeWidth != 0 &&
			perfMode.trueHMDEyeHeight != 0 &&
			relatchTargetRenderEyeWidth != 0 &&
			relatchTargetRenderEyeHeight != 0;
		if (rc94PostLoadDoorRelatch && !plannedRelatchSizeKnown) {
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
			return false;
		}
		const bool plannedRelatchTargetsStrictlyReady =
			plannedRelatchSizeKnown &&
			AreVRRenderScaleRenderTargetsSizedForDimensions(
				relatchTargetRenderScaleActive ? plannedRelatchEngineSize : plannedRelatchDisplaySize,
				plannedRelatchDisplaySize) &&
			IsVRRenderScalePhysicalTargetProfileReusable(
				state,
				relatchTargetRenderScaleActive ? plannedRelatchEngineSize : plannedRelatchDisplaySize,
				plannedRelatchDisplaySize);
		const auto plannedRelatchTargetDimensionProbe =
			plannedRelatchSizeKnown ?
				ProbeVRRenderScaleRenderTargetDimensions(
					relatchTargetRenderScaleActive ? plannedRelatchEngineSize : plannedRelatchDisplaySize,
					plannedRelatchDisplaySize) :
				VRRenderScaleRenderTargetDimensionProbe{};
		const bool plannedRelatchTargetDimensionsMatch =
			plannedRelatchSizeKnown &&
			plannedRelatchTargetDimensionProbe.MatchesReusableLayout();
		const bool relatchVendorDimensionsUnchanged =
			plannedRelatchSizeKnown &&
			previousBootSnapshot.valid &&
			previousBootSnapshot.displayEyeWidth == perfMode.trueHMDEyeWidth &&
			previousBootSnapshot.displayEyeHeight == perfMode.trueHMDEyeHeight &&
			previousBootSnapshot.renderEyeWidth == relatchTargetRenderEyeWidth &&
			previousBootSnapshot.renderEyeHeight == relatchTargetRenderEyeHeight;
		const auto controllerForPhysicalReuse = GetVRRenderScaleTransitionSnapshot();
		const bool stateScreenDimensionsMatch =
			ClampPositiveDimension(state->screenSize.x) == ClampPositiveDimension(plannedRelatchEngineSize.x) &&
			ClampPositiveDimension(state->screenSize.y) == ClampPositiveDimension(plannedRelatchEngineSize.y);
		const bool resourcePublicationMatches =
			plannedRelatchSizeKnown &&
			state->HasCompleteRenderTargetResourcePublication(
				ClampPositiveDimension(plannedRelatchEngineSize.x),
				ClampPositiveDimension(plannedRelatchEngineSize.y));
		auto getStablePhysicalContractEvidenceBlockers = [&](const VRRenderScaleTransitionSnapshot& a_controller) {
			uint64_t blockers = 0;
			auto blockIf = [&](bool a_condition, VRRenderScaleStableEvidenceBlocker a_blocker) {
				if (a_condition)
					blockers |= ToMask(a_blocker);
			};

			const auto& stableProfile = a_controller.stable;
			const auto& fidelity = a_controller.fidelity;
			const bool stableEyesMatch =
				std::all_of(
					fidelity.eyes.begin(),
					fidelity.eyes.end(),
					[&](const VRRenderScaleFidelityEyeSnapshot& a_eye) {
						return a_eye.evaluated &&
				               a_eye.valid &&
				               a_eye.generation == stableProfile.contractGeneration &&
				               a_eye.inputWidth == relatchTargetRenderEyeWidth &&
				               a_eye.inputHeight == relatchTargetRenderEyeHeight &&
				               a_eye.outputWidth == perfMode.trueHMDEyeWidth &&
				               a_eye.outputHeight == perfMode.trueHMDEyeHeight;
					});

			blockIf(!relatchVendorDimensionsUnchanged, VRRenderScaleStableEvidenceBlocker::VendorDimensionsChanged);
			blockIf(previousBootSnapshot.generation == 0, VRRenderScaleStableEvidenceBlocker::BootGenerationMissing);
			blockIf(!stableProfile.valid, VRRenderScaleStableEvidenceBlocker::StableProfileInvalid);
			blockIf(!stableProfile.active, VRRenderScaleStableEvidenceBlocker::StableProfileInactive);
			blockIf(stableProfile.contractGeneration != previousBootSnapshot.generation, VRRenderScaleStableEvidenceBlocker::ProfileGenerationMismatch);
			blockIf(stableProfile.method != previousBootSnapshot.method, VRRenderScaleStableEvidenceBlocker::ProfileMethodMismatch);
			blockIf(
				stableProfile.renderEyeWidth != relatchTargetRenderEyeWidth ||
					stableProfile.renderEyeHeight != relatchTargetRenderEyeHeight ||
					stableProfile.displayEyeWidth != perfMode.trueHMDEyeWidth ||
					stableProfile.displayEyeHeight != perfMode.trueHMDEyeHeight,
				VRRenderScaleStableEvidenceBlocker::ProfileDimensionsMismatch);
			blockIf(!fidelity.active, VRRenderScaleStableEvidenceBlocker::FidelityInactive);
			blockIf(!fidelity.bothEyesValid, VRRenderScaleStableEvidenceBlocker::BothEyesInvalid);
			blockIf(fidelity.transitionEpoch != stableProfile.transitionEpoch, VRRenderScaleStableEvidenceBlocker::FidelityEpochMismatch);
			blockIf(fidelity.contractGeneration != stableProfile.contractGeneration, VRRenderScaleStableEvidenceBlocker::FidelityGenerationMismatch);
			blockIf(fidelity.method != stableProfile.method, VRRenderScaleStableEvidenceBlocker::FidelityMethodMismatch);
			blockIf(
				fidelity.expectedInputWidth != relatchTargetRenderEyeWidth ||
					fidelity.expectedInputHeight != relatchTargetRenderEyeHeight ||
					fidelity.expectedOutputWidth != perfMode.trueHMDEyeWidth ||
					fidelity.expectedOutputHeight != perfMode.trueHMDEyeHeight,
				VRRenderScaleStableEvidenceBlocker::FidelityDimensionsMismatch);
			blockIf(
				fidelity.lastMismatchMask != static_cast<uint32_t>(VRRenderScaleFidelityMismatch::None),
				VRRenderScaleStableEvidenceBlocker::FidelityMismatchRecorded);
			blockIf(!stableEyesMatch, VRRenderScaleStableEvidenceBlocker::FidelityEyesMismatch);
			blockIf(a_controller.retirement.pendingSets != 0, VRRenderScaleStableEvidenceBlocker::RetirementPending);
			blockIf(a_controller.retirement.fencePending, VRRenderScaleStableEvidenceBlocker::RetirementFencePending);
			blockIf(a_controller.retirement.capacityBlocked, VRRenderScaleStableEvidenceBlocker::RetirementCapacityBlocked);
			blockIf(a_controller.postLoadRecovery.active, VRRenderScaleStableEvidenceBlocker::PostLoadRecoveryActive);
			blockIf(!stateScreenDimensionsMatch, VRRenderScaleStableEvidenceBlocker::StateScreenDimensionsMismatch);
			blockIf(!resourcePublicationMatches, VRRenderScaleStableEvidenceBlocker::ResourcePublicationMismatch);
			return blockers;
		};
		const uint64_t stablePhysicalContractEvidenceBlockers =
			getStablePhysicalContractEvidenceBlockers(controllerForPhysicalReuse);
		const bool stablePhysicalContractEvidenceMatches = stablePhysicalContractEvidenceBlockers == 0;
		const bool stablePhysicalContractMatches =
			plannedRelatchTargetDimensionsMatch &&
			stablePhysicalContractEvidenceMatches;
		const bool previousInactivePhysicalProfileFullResolution =
			previousInactivePhysicalProfile &&
			previousInactivePhysicalProfile->displayEyeWidth ==
				perfMode.trueHMDEyeWidth &&
			previousInactivePhysicalProfile->displayEyeHeight ==
				perfMode.trueHMDEyeHeight &&
			previousInactivePhysicalProfile->renderEyeWidth ==
				perfMode.trueHMDEyeWidth &&
			previousInactivePhysicalProfile->renderEyeHeight ==
				perfMode.trueHMDEyeHeight;
		const bool reusePublishableInactiveRenderTargetsForRelatch =
			!plannedRelatchTargetsStrictlyReady &&
			VRVendorRelatchPolicy::CanReusePublishableInactivePhysicalTargets({
				.targetInactive = !relatchTargetRenderScaleActive,
				.previousProfileValid =
					previousInactivePhysicalProfile != nullptr,
				.previousProfileInactive =
					previousInactivePhysicalProfile &&
					!previousInactivePhysicalProfile->active,
				.previousProfileFullResolution =
					previousInactivePhysicalProfileFullResolution,
				.dimensionsUnchanged =
					previousInactivePhysicalProfileFullResolution &&
					previousInactivePhysicalProfile->renderEyeWidth ==
						relatchTargetRenderEyeWidth &&
					previousInactivePhysicalProfile->renderEyeHeight ==
						relatchTargetRenderEyeHeight,
				.publishableLayout =
					plannedRelatchTargetDimensionProbe.MatchesPublishableLayout(),
				.stateScreenDimensionsMatch = stateScreenDimensionsMatch,
				.resourcePublicationMatches = resourcePublicationMatches,
				.retirementIdle =
					controllerForPhysicalReuse.retirement.pendingSets == 0 &&
					!controllerForPhysicalReuse.retirement.fencePending &&
					!controllerForPhysicalReuse.retirement.capacityBlocked,
				.postLoadRecoveryInactive =
					!controllerForPhysicalReuse.postLoadRecovery.active,
				.deviceOperational = !IsSubmitStageDeviceLost(),
			});
		const bool stableVendorContractMatchesBoot =
			controllerForPhysicalReuse.stable.valid &&
			controllerForPhysicalReuse.stable.active &&
			IsVendorUpscalingMethod(controllerForPhysicalReuse.stable.method) &&
			previousBootSnapshot.valid &&
			previousBootSnapshot.active &&
			controllerForPhysicalReuse.stable.contractGeneration ==
				previousBootSnapshot.generation &&
			controllerForPhysicalReuse.stable.method == previousBootSnapshot.method;
		const VRVendorRelatchPolicy::StableNativeRestoreAdmission
			stableNativeRestoreAdmission{
				.physicalResizeNeeded =
					plannedRelatchSizeKnown &&
					!plannedRelatchTargetsStrictlyReady,
				.previousBootActiveVendor =
					previousBootWasActiveVendorRenderScale,
				.targetRenderScaleActive =
					relatchTargetRenderScaleActive,
				.stableValid = controllerForPhysicalReuse.stable.valid,
				.stableActiveVendor =
					controllerForPhysicalReuse.stable.active &&
					IsVendorUpscalingMethod(
						controllerForPhysicalReuse.stable.method),
				.stableMatchesBootContract =
					stableVendorContractMatchesBoot,
			};
		const bool preserveStablePresentationResourcesForRelatch =
			VRVendorRelatchPolicy::PreservesStableVendorContractDuringNativeRestore(
				stableNativeRestoreAdmission);
		const bool lowPeakNativeRestoreRelatch =
			VRVendorRelatchPolicy::UsesLowPeakNativeRestore(
				stableNativeRestoreAdmission);
		const auto nativeRestoreProgressAtAdmission =
			GetVRLowPeakNativeRestoreProgress();
		const bool epochOwnedNativeRestore =
			VRVendorRelatchPolicy::UsesEpochOwnedNativeRestore({
				.lowPeakNativeRestore = lowPeakNativeRestoreRelatch,
				.previousVendorWasDLSS = previousVendorWasDLSS,
				.previousVendorWasFSR = previousVendorWasFSR,
				.targetEpoch = relatchEpoch,
				.progressOwnerEpoch = nativeRestoreProgressAtAdmission.ownerEpoch,
			});
		VRLowPeakNativeRestoreOperation nativeRestoreOperation{};
		static bool loggedLowPeakNativeRestoreCleanupDefer = false;
		bool lowPeakNativeRestoreCleanupCompleted = false;
		bool nativeRestoreCleanupObserved = false;
		const auto serviceLowPeakNativeRestoreCleanup = [&]() {
			auto progress = GetVRLowPeakNativeRestoreProgress();
			nativeRestoreCleanupObserved = nativeRestoreCleanupObserved ||
			                               (progress.ownerEpoch != 0 &&
											   progress.phase != VRVendorRelatchPolicy::NativeRestorePhase::Idle);
			if (progress.ownerEpoch != 0 &&
				progress.ownerEpoch != relatchEpoch &&
				progress.phase != VRVendorRelatchPolicy::NativeRestorePhase::Idle) {
				// A superseding request owns the current compositor contract even while
				// the previous epoch's exact teardown/retirement is drained.
				ArmVRNativeRestorePresentationGuard(relatchEpoch);
			}
			auto action = VRVendorRelatchPolicy::SelectNativeRestoreAction(
				relatchEpoch,
				progress.ownerEpoch,
				progress.phase);
			const bool pollOutstandingNativeRestoreHere =
				progress.ownerEpoch != 0 &&
				action == VRVendorRelatchPolicy::NativeRestoreAction::PollVendorTeardown;
			if (pollOutstandingNativeRestoreHere) {
				const auto outstandingOperation =
					GetVRLowPeakNativeRestoreOperation();
				if (!outstandingOperation.valid) {
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
					return true;
				}
				const uint64_t retirementSerialBefore =
					vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire);
				const auto outstandingResetResult =
					ResetVRVendorRuntimeResources(
						outstandingOperation.destroyDLSSResources,
						outstandingOperation.destroyPeripheryTAAResources,
						outstandingOperation.destroyFSRResources,
						outstandingOperation.waitForFSRIdleTeardown,
						false,
						outstandingOperation.destroySharedResources,
						outstandingOperation.preserveVRIntermediateTextures,
						false);
				const uint64_t retirementSerialAfter =
					vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire);
				if (retirementSerialAfter != retirementSerialBefore &&
					!RecordVRLowPeakNativeRestoreRetirement(
						progress.ownerEpoch,
						retirementSerialAfter)) {
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
					return true;
				}
				const auto outstandingTeardownDisposition =
					GetNativeRestoreTeardownDisposition(outstandingResetResult);
				if (outstandingTeardownDisposition ==
					VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Retry) {
					requeueRelatch(
						lifecyclePollRetryFrames,
						false,
						VRRenderScaleRetryKind::Backend);
					return true;
				}
				if (outstandingTeardownDisposition ==
					VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Abort) {
					const auto failedLifecycle =
						GetVRRenderScaleTransitionSnapshot();
					if (outstandingOperation.destroyFSRResources &&
						failedLifecycle.fsrLifecycle.phase ==
							VRVendorRuntimeLifecyclePhase::Failed &&
						failedLifecycle.fsrLifecycle.transitionEpoch ==
							relatchEpoch) {
						stopTerminalFSRRelatch(
							"outstanding native-restore FSR teardown failed");
					} else {
						AbortVRLowPeakNativeRestoreProgress(
							progress.ownerEpoch,
							relatchEpoch);
						clearRelatchDelay(true);
						ClearVRFSRRelatchDrainGuard();
						SetVRRenderScaleTransitionState(
							VRRenderScaleTransitionState::WaitingForSafePoint,
							"outstanding native-restore vendor teardown failed");
					}
					return true;
				}

				if (!CompleteVRLowPeakNativeRestoreVendorTeardown(
						progress.ownerEpoch)) {
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
					return true;
				}
				progress = GetVRLowPeakNativeRestoreProgress();
				action = VRVendorRelatchPolicy::SelectNativeRestoreAction(
					relatchEpoch,
					progress.ownerEpoch,
					progress.phase);
			}

			if (action == VRVendorRelatchPolicy::NativeRestoreAction::DrainPreviousRetirement ||
				action == VRVendorRelatchPolicy::NativeRestoreAction::DrainCurrentRetirement) {
				ServiceVRIntermediateTextureCleanup();
				if (HasPendingVRIntermediateTextureCleanup()) {
					requeueRelatch(
						kVRUpscalingTransitionApplyDelayFrames,
						false,
						VRRenderScaleRetryKind::Retirement,
						progress.retirementSerial);
					if (!loggedLowPeakNativeRestoreCleanupDefer) {
						logger::debug(
							"[VRRenderScale] Render-target relatch waiting for retired intermediates to drain before full-resolution render-scale-off restore. method={} frame={} ownerEpoch={} targetEpoch={}",
							magic_enum::enum_name(relatchUpscaleMethod),
							state->frameCount,
							progress.ownerEpoch,
							relatchEpoch);
						loggedLowPeakNativeRestoreCleanupDefer = true;
					}
					return true;
				}

				MarkVRLowPeakNativeRestoreComplete(
					progress.ownerEpoch,
					vrIntermediateRetirementCompletedSerial.load(std::memory_order_acquire));
				progress = GetVRLowPeakNativeRestoreProgress();
				if (progress.phase != VRVendorRelatchPolicy::NativeRestorePhase::Complete) {
					requeueRelatch(
						kVRUpscalingTransitionApplyDelayFrames,
						false,
						VRRenderScaleRetryKind::Retirement,
						progress.retirementSerial);
					return true;
				}
			}

			progress = GetVRLowPeakNativeRestoreProgress();
			if (progress.ownerEpoch != 0 &&
				progress.ownerEpoch != relatchEpoch &&
				progress.phase == VRVendorRelatchPolicy::NativeRestorePhase::Complete) {
				// The first cleanup service pass precedes construction of the current
				// relatch plan. Keep a completed predecessor intact until the exact
				// successor operation is available for the coverage decision below.
				if (epochOwnedNativeRestore && !nativeRestoreOperation.valid)
					return false;
				const auto completedOperation =
					GetVRLowPeakNativeRestoreOperation();
				ClearOwnedVRLowPeakNativeRestoreProgress(progress.ownerEpoch);
				progress = {};
				if (epochOwnedNativeRestore) {
					if (!BeginVRLowPeakNativeRestoreProgress(
							relatchEpoch,
							nativeRestoreOperation)) {
						requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
						return true;
					}
					if (completedOperation.Covers(nativeRestoreOperation)) {
						if (!CompleteVRLowPeakNativeRestoreVendorTeardown(
								relatchEpoch)) {
							requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
							return true;
						}
						lowPeakNativeRestoreCleanupCompleted = true;
						loggedLowPeakNativeRestoreCleanupDefer = false;
					}
					return false;
				}
			}

			progress = GetVRLowPeakNativeRestoreProgress();
			if (!epochOwnedNativeRestore) {
				if (progress.ownerEpoch != 0) {
					if (progress.phase != VRVendorRelatchPolicy::NativeRestorePhase::Complete) {
						requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
						return true;
					}
					ClearOwnedVRLowPeakNativeRestoreProgress(progress.ownerEpoch);
				}

				// Retain the legacy cleanup only as a fail-safe for an already-armed
				// transaction. New DLSS and FSR native restores are epoch-owned above.
				if (!lowPeakNativeRestoreRelatch) {
					vrLowPeakNativeRestoreCleanupActive.store(false, std::memory_order_release);
					loggedLowPeakNativeRestoreCleanupDefer = false;
					return false;
				}
				if (!vrLowPeakNativeRestoreCleanupActive.load(std::memory_order_acquire))
					return false;

				ServiceVRIntermediateTextureCleanup();
				if (HasPendingVRIntermediateTextureCleanup()) {
					requeueRelatch(
						kVRUpscalingTransitionApplyDelayFrames,
						false,
						VRRenderScaleRetryKind::Retirement);
					return true;
				}
				vrLowPeakNativeRestoreCleanupActive.store(false, std::memory_order_release);
				loggedLowPeakNativeRestoreCleanupDefer = false;
				lowPeakNativeRestoreCleanupCompleted = true;
				return false;
			}

			progress = GetVRLowPeakNativeRestoreProgress();
			action = VRVendorRelatchPolicy::SelectNativeRestoreAction(
				relatchEpoch,
				progress.ownerEpoch,
				progress.phase);
			if (action == VRVendorRelatchPolicy::NativeRestoreAction::BeginVendorTeardown) {
				// The early service pass may drain an older transaction, but the
				// immutable operation for a new owner is only known after planning.
				if (!nativeRestoreOperation.valid)
					return false;
				if (!BeginVRLowPeakNativeRestoreProgress(
						relatchEpoch,
						nativeRestoreOperation)) {
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
					return true;
				}
				return false;
			}

			if (action == VRVendorRelatchPolicy::NativeRestoreAction::RecreatePhysicalTargets) {
				loggedLowPeakNativeRestoreCleanupDefer = false;
				lowPeakNativeRestoreCleanupCompleted = true;
			}
			return false;
		};
		if (serviceLowPeakNativeRestoreCleanup())
			return false;
		VRRenderScaleRelatchSignature relatchSignature{};
		relatchSignature.valid = true;
		relatchSignature.method = relatchUpscaleMethod;
		relatchSignature.renderScaleActive = relatchTargetRenderScaleActive;
		relatchSignature.qualityMode = relatchQualityMode;
		relatchSignature.dlssPreset = relatchUpscaleMethod == UpscaleMethod::kDLSS ? ClampDLSSPresetUInt(relatchSettings.dlssPreset) : 0u;
		relatchSignature.renderEyeWidth = relatchTargetRenderEyeWidth;
		relatchSignature.renderEyeHeight = relatchTargetRenderEyeHeight;
		relatchSignature.displayEyeWidth = perfMode.trueHMDEyeWidth;
		relatchSignature.displayEyeHeight = perfMode.trueHMDEyeHeight;
		const bool memoryReliefAlreadyActive = IsVRRenderScaleMemoryReliefActive();
		MaybeArmVRRenderScaleMemoryRelief(relatchSignature, relatchOrigin, state->frameCount);
		auto controllerAtAdmission = GetVRRenderScaleTransitionSnapshot();
		auto memoryAtAdmission = controllerAtAdmission.memory;
		const bool projectedResidencyGuardOwnedByEpoch =
			controllerAtAdmission.relatchPlan.valid &&
			controllerAtAdmission.relatchPlan.transitionEpoch == relatchEpoch &&
			controllerAtAdmission.relatchPlan.projectedResidencyGuardActive;
		const bool pressureTrimCompletedForEpoch =
			!controllerAtAdmission.memoryTrim.pending &&
			controllerAtAdmission.memoryTrim.reason == VRRenderScaleMemoryTrimReason::Pressure &&
			controllerAtAdmission.memoryTrim.ownerEpoch == relatchEpoch &&
			controllerAtAdmission.memoryTrim.completedFrame != 0;
		const bool pressureTrimSucceededForEpoch =
			pressureTrimCompletedForEpoch &&
			controllerAtAdmission.memoryTrim.lastSucceeded;
		if (pressureTrimCompletedForEpoch &&
			(memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::High ||
				memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Critical)) {
			SampleVRRenderScaleMemory(true, "pressure trim admission recovery");
			controllerAtAdmission = GetVRRenderScaleTransitionSnapshot();
			memoryAtAdmission = controllerAtAdmission.memory;
		}
		const bool retainedInactiveDLSSForRelatch =
			controllerAtAdmission.relatchPlan.valid &&
			controllerAtAdmission.relatchPlan.transitionEpoch == relatchEpoch &&
			controllerAtAdmission.relatchPlan.contractGeneration ==
				relatchContractGeneration &&
			controllerAtAdmission.relatchPlan.origin == relatchOrigin &&
			controllerAtAdmission.relatchPlan.retainInactiveDLSSResources;
		const bool pressureMemoryRelief =
			memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Elevated ||
			memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::High ||
			memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Critical;
		const uint32_t lastOutOfMemoryFailureFrame =
			vrRenderScaleLastOutOfMemoryFailureFrame.load(std::memory_order_acquire);
		const bool recentOutOfMemoryFailure =
			lastOutOfMemoryFailureFrame != 0 &&
			(state->frameCount < lastOutOfMemoryFailureFrame ||
				state->frameCount - lastOutOfMemoryFailureFrame <= kVRRenderScaleRecentOutOfMemoryGuardFrames);
		if (pressureMemoryRelief &&
			!IsVRRenderScaleMemoryReliefActive()) {
			vrRenderScaleMemoryReliefEndFrame.store(state->frameCount + kVRRenderScaleMemoryReliefFrames, std::memory_order_release);
			vrRenderScaleMemoryReliefCleanEyeMask.store(0, std::memory_order_release);
			vrRenderScaleMemoryReliefLogged.store(false, std::memory_order_release);
		}
		const bool memoryReliefActiveForRelatch = IsVRRenderScaleMemoryReliefActive();
		const bool retainWarmInactiveVendorResourcesForRelatch =
			directMenuRelatch &&
			relatchTargetRenderScaleActive &&
			previousBootWasActiveVendorRenderScale &&
			plannedRelatchSizeKnown &&
			relatchVendorDimensionsUnchanged &&
			memoryAtAdmission.valid &&
			memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Normal &&
			!memoryReliefActiveForRelatch &&
			!postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
			!preserveActiveContractForRecovery &&
			!IsSubmitStageDeviceLost();
		const bool reuseStableRenderTargetsForRelatch =
			!plannedRelatchTargetsStrictlyReady &&
			retainWarmInactiveVendorResourcesForRelatch &&
			stablePhysicalContractMatches;
		const bool plannedRelatchWillResizeRenderTargets =
			plannedRelatchSizeKnown &&
			!plannedRelatchTargetsStrictlyReady &&
			!reuseStableRenderTargetsForRelatch &&
			!reusePublishableInactiveRenderTargetsForRelatch;
		const bool dlssResourcesNeedTeardownForRelatch = streamline.HasDLSSResourcesPendingTeardown();
		const bool dlssResourcesAvailableForWarmRetention =
			vrDLSSRuntimeResourceGeneration != 0 &&
			dlssResourcesNeedTeardownForRelatch;
		auto* relatchColorInput = globals::game::renderer ?
		                              globals::game::renderer->GetRuntimeData()
		                                  .renderTargets[RE::RENDER_TARGETS::kMAIN]
		                                  .texture :
		                              nullptr;
		const bool exactFullEyeDLSSProviderReady =
			plannedRelatchSizeKnown && relatchColorInput &&
			streamline.HasCompleteVRDLSSViewportResources(
				Streamline::DLSSViewportRole::FullEye,
				relatchQualityMode,
				relatchSettings.dlssPreset,
				perfMode.trueHMDEyeWidth,
				perfMode.trueHMDEyeHeight,
				REX::W32::AsReal(relatchColorInput));
		const bool inactiveDLSSAllocationContractReady =
			relatchUpscaleMethod == UpscaleMethod::kDLSS &&
			!previousBootWasActiveDLSS &&
			previousInactivePhysicalProfile &&
			previousInactivePhysicalProfile->valid &&
			!previousInactivePhysicalProfile->active &&
			previousInactivePhysicalProfile->method == UpscaleMethod::kDLSS &&
			ClampQualityModeUInt(previousInactivePhysicalProfile->qualityMode) == 0u &&
			previousInactivePhysicalProfile->renderEyeWidth == perfMode.trueHMDEyeWidth &&
			previousInactivePhysicalProfile->renderEyeHeight == perfMode.trueHMDEyeHeight &&
			previousInactivePhysicalProfile->displayEyeWidth == perfMode.trueHMDEyeWidth &&
			previousInactivePhysicalProfile->displayEyeHeight == perfMode.trueHMDEyeHeight &&
			streamline.IsDLSSRuntimeReady() &&
			streamline.IsBoundToD3DDevice(globals::d3d::device);
		const bool exactInactiveFullEyeDLSSAllocationReady =
			inactiveDLSSAllocationContractReady && relatchColorInput &&
			streamline.HasCompleteVRDLSSViewportResources(
				Streamline::DLSSViewportRole::FullEye,
				previousInactivePhysicalProfile->qualityMode,
				previousInactivePhysicalProfile->dlssPreset,
				perfMode.trueHMDEyeWidth,
				perfMode.trueHMDEyeHeight,
				REX::W32::AsReal(relatchColorInput));
		const bool exactInactiveFoveatedCenterDLSSAllocationReady = [&]() {
			const auto& cache = foveatedRectCache;
			if (!inactiveDLSSAllocationContractReady ||
				!cache.IsStereo() || !cache.Plan().IsValid() ||
				!cache.MatchesExtent(perfMode.trueHMDEyeWidth, perfMode.trueHMDEyeHeight, perfMode.trueHMDEyeWidth, perfMode.trueHMDEyeHeight)) {
				return false;
			}

			for (uint32_t eye = 0; eye < 2; ++eye) {
				if (!GetFoveatedCenterInput(eye, UpscalingTextures::CenterInput::Color) ||
					!GetFoveatedCenterInput(eye, UpscalingTextures::CenterInput::Color)->resource ||
					!foveatedCenterColorOut[eye] ||
					!foveatedCenterColorOut[eye]->resource) {
					return false;
				}

				const auto& rect = cache.Rect(eye);
				const auto& planEye = cache.Plan().eyes[eye];
				const auto& input = GetFoveatedCenterInput(eye, UpscalingTextures::CenterInput::Color)->desc;
				const auto& output = foveatedCenterColorOut[eye]->desc;
				if (!planEye.IsValid() ||
					rect.inputWidth != planEye.input.Width() ||
					rect.inputHeight != planEye.input.Height() ||
					rect.outputWidth != planEye.output.Width() ||
					rect.outputHeight != planEye.output.Height() ||
					input.Width != rect.inputWidth ||
					input.Height != rect.inputHeight ||
					output.Width != rect.outputWidth ||
					output.Height != rect.outputHeight) {
					return false;
				}
			}

			return streamline.HasCompleteVRDLSSViewportResources(
				Streamline::DLSSViewportRole::FoveatedCenter,
				previousInactivePhysicalProfile->qualityMode,
				previousInactivePhysicalProfile->dlssPreset,
				std::array<uint32_t, 2>{
					cache.Rect(0).outputWidth,
					cache.Rect(1).outputWidth },
				std::array<uint32_t, 2>{
					cache.Rect(0).outputHeight,
					cache.Rect(1).outputHeight },
				std::array<ID3D11Resource*, 2>{
					GetFoveatedCenterInput(0, UpscalingTextures::CenterInput::Color)->resource.get(),
					GetFoveatedCenterInput(1, UpscalingTextures::CenterInput::Color)->resource.get() });
		}();
		const bool targetFoveatedDLSSSlotRequired =
			relatchUpscaleMethod == UpscaleMethod::kDLSS &&
			IsFoveatedVendorDispatchEnabled(relatchUpscaleMethod);
		const bool targetDLSSSlotsAvailableWithoutRecycle =
			relatchUpscaleMethod == UpscaleMethod::kDLSS &&
			streamline.CanPrepareVRDLSSViewportWithoutRecycle(
				Streamline::DLSSViewportRole::FullEye,
				relatchQualityMode,
				relatchSettings.dlssPreset) &&
			(!targetFoveatedDLSSSlotRequired ||
				streamline.CanPrepareVRDLSSViewportWithoutRecycle(
					Streamline::DLSSViewportRole::SubmitStageFoveatedCenter,
					relatchQualityMode,
					relatchSettings.dlssPreset));
		const bool retainInactiveDLSSResourcesForActivation =
			VRVendorRelatchPolicy::CanRetainInactiveDLSSForActivation({
				.immutableSettingsRequest = immutableSettingsRelatch,
				.targetActive = relatchTargetRenderScaleActive,
				.targetIsDLSS = relatchUpscaleMethod == UpscaleMethod::kDLSS,
				.currentInactiveDLSS = previousVendorWasDLSS,
				.resetPending = pendingDLSSResetForRelatch,
				.memoryPressureNormal =
					memoryAtAdmission.valid &&
					memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Normal,
				.memoryReliefActive = memoryReliefAlreadyActive,
				.postLoadResetPending =
					postLoadRuntimeResetPending.load(std::memory_order_acquire),
				.recoveryOwned =
					postLoadRecoveryEpoch != 0 ||
					providerNeutralNativeRecoveryRequested,
				.preservingActiveContract = preserveActiveContractForRecovery,
				.deviceLost = IsSubmitStageDeviceLost(),
				.deviceMatches =
					streamline.IsBoundToD3DDevice(globals::d3d::device),
				.retainedAllocationPreviouslyAdmitted =
					retainedInactiveDLSSForRelatch &&
					inactiveDLSSAllocationContractReady,
				.exactFullEyeAllocationReady =
					exactInactiveFullEyeDLSSAllocationReady,
				.exactFoveatedCenterAllocationReady =
					exactInactiveFoveatedCenterDLSSAllocationReady,
				.targetSlotsAvailableWithoutRecycle =
					targetDLSSSlotsAvailableWithoutRecycle,
			});
		const bool reusePreparedDLSSResourcesForActivation =
			VRVendorRelatchPolicy::CanReusePreparedDLSSForActivation({
				.directMenuRelatch = directMenuRelatch,
				.targetActive = relatchTargetRenderScaleActive,
				.targetIsDLSS = relatchUpscaleMethod == UpscaleMethod::kDLSS,
				.previousWasDLSS = previousVendorWasDLSS,
				.resetPending = pendingDLSSResetForRelatch,
				.memoryPressureNormal =
					memoryAtAdmission.valid &&
					memoryAtAdmission.pressure ==
						VRRenderScaleMemoryPressure::Normal,
				.postLoadResetPending =
					postLoadRuntimeResetPending.load(
						std::memory_order_acquire),
				.preservingActiveContract = preserveActiveContractForRecovery,
				.deviceLost = IsSubmitStageDeviceLost(),
				.exactFullEyeProviderReady = exactFullEyeDLSSProviderReady,
			});
		const bool retainWarmDLSSResourcesForRelatch =
			(reusePreparedDLSSResourcesForActivation ||
				(retainWarmInactiveVendorResourcesForRelatch &&
					!pendingDLSSResetForRelatch &&
					dlssResourcesAvailableForWarmRetention &&
					(relatchUpscaleMethod != UpscaleMethod::kDLSS ||
						!previousBootWasActiveDLSS)));
		const bool preserveActiveDLSSResourcesForRelatch =
			relatchUpscaleMethod == UpscaleMethod::kDLSS &&
			previousBootWasActiveDLSS &&
			!pendingDLSSResetForRelatch &&
			!lowPeakNativeRestoreRelatch;
		const bool preserveDLSSResourcesForRelatch =
			preserveActiveDLSSResourcesForRelatch ||
			retainWarmDLSSResourcesForRelatch ||
			retainInactiveDLSSResourcesForActivation;
		const bool destroyDLSSResourcesForRelatch =
			pendingDLSSResetForRelatch ||
			(!preserveDLSSResourcesForRelatch &&
				(relatchUpscaleMethod == UpscaleMethod::kDLSS ||
					previousVendorWasDLSS ||
					dlssResourcesNeedTeardownForRelatch));
		const bool previousBootWasActiveFSR =
			previousBootSnapshot.valid &&
			previousBootSnapshot.active &&
			previousVendorWasFSR;
		const auto areFSRResourcesCompatibleForRelatch = [&]() {
			if (!perfMode.trueHMDEyeWidth ||
				!perfMode.trueHMDEyeHeight) {
				return false;
			}

			return fidelityFX.AreFSRProviderContextsCompatible(
				relatchTargetRenderEyeWidth,
				relatchTargetRenderEyeHeight,
				perfMode.trueHMDEyeWidth,
				perfMode.trueHMDEyeHeight,
				2u,
				relatchSettings.fsr4RuntimeEnable);
		};
		const bool reuseCompatibleFSRResourcesForRelatch =
			VRVendorRelatchPolicy::CanReuseCompatibleFSRResources({
				.targetIsFSR = relatchUpscaleMethod == UpscaleMethod::kFSR,
				.previousWasFSR = previousVendorWasFSR,
				.resetPending = pendingFSRResetForRelatch,
				.memoryPressureNormal =
					memoryAtAdmission.valid &&
					memoryAtAdmission.pressure ==
						VRRenderScaleMemoryPressure::Normal,
				.postLoadResetPending =
					postLoadRuntimeResetPending.load(std::memory_order_acquire),
				.preservingActiveContract = preserveActiveContractForRecovery,
				.deviceLost = IsSubmitStageDeviceLost(),
				.resourcesCompatible = areFSRResourcesCompatibleForRelatch(),
			});
		const bool preserveCompatibleFSRIntermediatesForRelatch =
			reuseCompatibleFSRResourcesForRelatch &&
			relatchTargetRenderScaleActive &&
			AreVRIntermediateTexturesCompatibleForFSR(
				perfMode.trueHMDEyeWidth,
				perfMode.trueHMDEyeHeight);
		const bool rapidFSRMemoryReliefRelatch =
			memoryReliefActiveForRelatch &&
			relatchUpscaleMethod == UpscaleMethod::kFSR;
		// All VR FSR paths use contexts sized to full per-eye display bounds. Preserve
		// a compatible context across quality relatches and let the dispatch render
		// rectangle select the active lower-resolution region.
		const bool forceFSRResourceRecreateForRelatch =
			relatchUpscaleMethod == UpscaleMethod::kFSR &&
			!reuseCompatibleFSRResourcesForRelatch &&
			relatchTargetRenderScaleActive &&
			plannedRelatchWillResizeRenderTargets &&
			!retainWarmInactiveVendorResourcesForRelatch;
		const auto canPreserveSelectedFSRResourcesForRelatch = [&]() {
			if (relatchUpscaleMethod != UpscaleMethod::kFSR ||
				(!previousBootWasActiveFSR && !reuseCompatibleFSRResourcesForRelatch) ||
				forceFSRResourceRecreateForRelatch ||
				pendingFSRResetForRelatch ||
				!areFSRResourcesCompatibleForRelatch()) {
				return false;
			}

			return true;
		};
		const bool retainWarmFSRResourcesForRelatch =
			retainWarmInactiveVendorResourcesForRelatch &&
			!forceFSRResourceRecreateForRelatch &&
			!pendingFSRResetForRelatch &&
			areFSRResourcesCompatibleForRelatch() &&
			(relatchUpscaleMethod != UpscaleMethod::kFSR || !previousBootWasActiveFSR);
		const bool preserveFSRResourcesForRelatch =
			canPreserveSelectedFSRResourcesForRelatch() ||
			retainWarmFSRResourcesForRelatch;
		// Render Scale-off FSR is still a live 1:1 vendor evaluation. Any FSR
		// target therefore needs a compatible context even when the target is
		// native-sized.
		const bool missingCompatibleFSRResourcesForTargetRelatch =
			VRVendorRelatchPolicy::NeedsFSRResourceRecreate(
				relatchUpscaleMethod == UpscaleMethod::kFSR,
				preserveFSRResourcesForRelatch);
		const bool recreateFSRResourcesDuringRelatch =
			missingCompatibleFSRResourcesForTargetRelatch;
		const bool fsrResourcesNeedTeardownForRelatch = fidelityFX.HasFSRResourcesPendingTeardown();
		const bool retainInactiveFSRResourcesForRelatch =
			ShouldRetainInactiveFSROwnership(*this, relatchUpscaleMethod);
		const bool destroyFSRResourcesForRelatch =
			!preserveFSRResourcesForRelatch &&
			!retainInactiveFSRResourcesForRelatch &&
			(pendingFSRResetForRelatch ||
				fidelityFX.HasFSRResources() ||
				fsrResourcesNeedTeardownForRelatch ||
				previousVendorWasFSR);
		// FSR contexts are large in VR. Serialize forced relatch teardown so D3D
		// render-target recreation does not race peak allocation pressure.
		const bool forceSynchronousFSRTeardownForRelatch =
			relatchUpscaleMethod == UpscaleMethod::kFSR &&
			!preserveFSRResourcesForRelatch &&
			fsrResourcesNeedTeardownForRelatch;

		targetResourceProfile = {};
		targetResourceProfile.valid = plannedRelatchSizeKnown;
		targetResourceProfile.active = relatchTargetRenderScaleActive;
		targetResourceProfile.transitionEpoch = relatchEpoch;
		targetResourceProfile.contractGeneration = relatchContractGeneration;
		targetResourceProfile.method = relatchUpscaleMethod;
		targetResourceProfile.qualityMode = relatchQualityMode;
		targetResourceProfile.dlssPreset = ClampDLSSPresetUInt(relatchSettings.dlssPreset);
		targetResourceProfile.renderScale = relatchRenderScale;
		targetResourceProfile.renderScaleModeEnabled = relatchTargetRenderScaleActive;
		targetResourceProfile.perfModeEnabled = relatchTargetRenderScaleActive;
		targetResourceProfile.fsr4RuntimeEnabled = relatchSettings.fsr4RuntimeEnable;
		targetResourceProfile.displayEyeWidth = perfMode.trueHMDEyeWidth;
		targetResourceProfile.displayEyeHeight = perfMode.trueHMDEyeHeight;
		targetResourceProfile.renderEyeWidth = relatchTargetRenderEyeWidth;
		targetResourceProfile.renderEyeHeight = relatchTargetRenderEyeHeight;
		targetResourceProfile.origin = relatchOrigin;
		targetResourceProfile.resources = BuildVRRenderScaleResourceKey(targetResourceProfile);

		const auto controllerSnapshotForPlan = GetVRRenderScaleTransitionSnapshot();
		const auto currentResourceKey = controllerSnapshotForPlan.applied.resources.valid ?
		                                    controllerSnapshotForPlan.applied.resources :
		                                    controllerSnapshotForPlan.stable.resources;
		VRRenderScaleRelatchPlan relatchPlan{};
		relatchPlan.valid = true;
		relatchPlan.transitionEpoch = relatchEpoch;
		relatchPlan.contractGeneration = relatchContractGeneration;
		relatchPlan.origin = relatchOrigin;
		relatchPlan.previousVendorMethod = previousVendorMethod;
		relatchPlan.current = currentResourceKey;
		relatchPlan.target = targetResourceProfile.resources;
		relatchPlan.compatibility = CompareVRRenderScaleResourceKeys(relatchPlan.current, relatchPlan.target);
		relatchPlan.reuseRenderTargets =
			!forcePhysicalRelatch &&
			plannedRelatchSizeKnown &&
			(plannedRelatchTargetsStrictlyReady ||
				reuseStableRenderTargetsForRelatch ||
				reusePublishableInactiveRenderTargetsForRelatch);
		relatchPlan.reuseStableRenderTargets =
			!forcePhysicalRelatch &&
			reuseStableRenderTargetsForRelatch;
		relatchPlan.reusePublishableInactiveRenderTargets =
			!forcePhysicalRelatch &&
			reusePublishableInactiveRenderTargetsForRelatch;
		relatchPlan.renderTargetDimensionsMatch = plannedRelatchTargetDimensionsMatch;
		relatchPlan.stableContractEvidenceMatches = stablePhysicalContractEvidenceMatches;
		relatchPlan.stateScreenDimensionsMatch = stateScreenDimensionsMatch;
		relatchPlan.renderTargetMissingMask = plannedRelatchTargetDimensionProbe.missingMask;
		relatchPlan.renderTargetRequiredMissingMask = plannedRelatchTargetDimensionProbe.requiredMissingMask;
		relatchPlan.renderTargetDimensionMismatchMask = plannedRelatchTargetDimensionProbe.dimensionMismatchMask;
		relatchPlan.stableContractEvidenceBlockers = stablePhysicalContractEvidenceBlockers;
		relatchPlan.stateScreenWidth = ClampPositiveDimension(state->screenSize.x);
		relatchPlan.stateScreenHeight = ClampPositiveDimension(state->screenSize.y);
		relatchPlan.vendorDimensionsUnchanged = relatchVendorDimensionsUnchanged;
		relatchPlan.reuseSharedSubmitResources =
			retainWarmInactiveVendorResourcesForRelatch &&
			relatchPlan.reuseRenderTargets &&
			relatchPlan.compatibility.canReusePresentation &&
			!destroyDLSSResourcesForRelatch &&
			!destroyFSRResourcesForRelatch;
		relatchPlan.preserveDLSSResources = preserveDLSSResourcesForRelatch;
		relatchPlan.preserveFSRResources = preserveFSRResourcesForRelatch;
		relatchPlan.reuseCompatibleFSRResources = reuseCompatibleFSRResourcesForRelatch;
		relatchPlan.preserveCompatibleFSRIntermediates = preserveCompatibleFSRIntermediatesForRelatch;
		relatchPlan.retainInactiveDLSSResources = retainInactiveDLSSResourcesForActivation;
		relatchPlan.retainWarmDLSSResources = retainWarmDLSSResourcesForRelatch;
		relatchPlan.retainWarmFSRResources = retainWarmFSRResourcesForRelatch;
		relatchPlan.reuseWarmTargetRuntime =
			(relatchUpscaleMethod == UpscaleMethod::kDLSS && retainWarmDLSSResourcesForRelatch) ||
			(relatchUpscaleMethod == UpscaleMethod::kFSR && retainWarmFSRResourcesForRelatch);
		relatchPlan.destroyDLSSResources = destroyDLSSResourcesForRelatch;
		relatchPlan.destroyFSRResources = destroyFSRResourcesForRelatch;
		relatchPlan.recreateFSRResources = recreateFSRResourcesDuringRelatch;
		relatchPlan.waitForFSRDrain = forceSynchronousFSRTeardownForRelatch;
		relatchPlan.lowPeakNativeRestore = lowPeakNativeRestoreRelatch;
		relatchPlan.preserveStablePresentationResources =
			preserveStablePresentationResourcesForRelatch;
		nativeRestoreOperation = {
			.valid = true,
			.destroyDLSSResources = relatchPlan.destroyDLSSResources,
			.destroyPeripheryTAAResources =
				!relatchPlan.reuseSharedSubmitResources,
			.destroyFSRResources = relatchPlan.destroyFSRResources,
			.waitForFSRIdleTeardown = relatchPlan.waitForFSRDrain,
			.destroySharedResources =
				!relatchPlan.reuseSharedSubmitResources,
			.preserveVRIntermediateTextures =
				relatchPlan.preserveCompatibleFSRIntermediates,
		};
		auto addRelatchAction = [&](VRRenderScaleRelatchAction a_action) {
			relatchPlan.actionMask |= static_cast<uint32_t>(a_action);
		};
		if (!relatchPlan.reuseRenderTargets)
			addRelatchAction(VRRenderScaleRelatchAction::RecreateRenderTargets);
		if (relatchPlan.destroyDLSSResources)
			addRelatchAction(VRRenderScaleRelatchAction::ResetDLSS);
		if (relatchPlan.destroyFSRResources)
			addRelatchAction(VRRenderScaleRelatchAction::ResetFSR);
		if (relatchPlan.recreateFSRResources)
			addRelatchAction(VRRenderScaleRelatchAction::RecreateFSR);
		if (!relatchPlan.compatibility.canReusePresentation)
			addRelatchAction(VRRenderScaleRelatchAction::RefreshPresentation);
		if ((relatchPlan.compatibility.changeMask & static_cast<uint32_t>(VRRenderScaleResourceChange::Options)) != 0)
			addRelatchAction(VRRenderScaleRelatchAction::UpdateOptions);
		if (memoryReliefActiveForRelatch || lowPeakNativeRestoreRelatch)
			addRelatchAction(VRRenderScaleRelatchAction::RetireTransientResources);
		relatchPlan.memoryPressure = memoryAtAdmission.pressure;
		relatchPlan.estimatedCurrentBytes = EstimateVRRenderScaleResourceBytes(relatchPlan.current);
		relatchPlan.estimatedTargetBytes = EstimateVRRenderScaleResourceBytes(relatchPlan.target);
		const bool commonTargetVendorResourcesReady =
			AreCommonVendorTexturesReady(relatchUpscaleMethod);
		const bool targetUsesVendorEvaluation =
			VRVendorRelatchPolicy::UsesVendorEvaluation(
				IsVendorUpscalingMethod(relatchUpscaleMethod));
		const bool targetVendorRuntimeReady =
			!targetUsesVendorEvaluation ||
			(IsVendorRuntimeReadyForActiveContract(relatchUpscaleMethod) &&
				(relatchUpscaleMethod != UpscaleMethod::kDLSS ||
					exactFullEyeDLSSProviderReady));
		const bool targetVendorRuntimeReset =
			(relatchUpscaleMethod == UpscaleMethod::kDLSS &&
				relatchPlan.destroyDLSSResources) ||
			(relatchUpscaleMethod == UpscaleMethod::kFSR &&
				(relatchPlan.destroyFSRResources ||
					relatchPlan.recreateFSRResources));
		const auto relatchAllocation =
			VRVendorRelatchPolicy::EvaluateRelatchAllocation({
				.currentBytes = relatchPlan.estimatedCurrentBytes,
				.targetBytes = relatchPlan.estimatedTargetBytes,
				.reuseRenderTargets = relatchPlan.reuseRenderTargets,
				.targetUsesVendorResources = targetUsesVendorEvaluation,
				.reuseSharedVendorResources =
					relatchPlan.reuseSharedSubmitResources,
				.canReuseVendorRuntime =
					relatchPlan.compatibility.canReuseVendorRuntime,
				.reuseWarmTargetRuntime = relatchPlan.reuseWarmTargetRuntime,
				.targetVendorRuntimeReady = targetVendorRuntimeReady,
				.recreateTargetVendorResources = targetVendorRuntimeReset,
				.commonTargetVendorResourcesReady =
					commonTargetVendorResourcesReady,
			});
		relatchPlan.estimatedAdditionalBytes = relatchAllocation.additionalBytes;
		const bool memoryReducingTransition =
			relatchPlan.estimatedTargetBytes < relatchPlan.estimatedCurrentBytes;
		const bool allocationGrowth =
			relatchPlan.estimatedAdditionalBytes != 0 &&
			!memoryReducingTransition;
		const bool residencyOverlapAllocation =
			relatchPlan.estimatedAdditionalBytes != 0 &&
			(relatchAllocation.requiresFullTargetAllocation ||
				plannedRelatchWillResizeRenderTargets);
		const auto saturatingAdd = [](uint64_t a_lhs, uint64_t a_rhs) {
			return a_rhs > std::numeric_limits<uint64_t>::max() - a_lhs ?
			           std::numeric_limits<uint64_t>::max() :
			           a_lhs + a_rhs;
		};
		const auto saturatingScale = [](uint64_t a_value, uint64_t a_numerator, uint64_t a_denominator) {
			if (a_numerator == 0)
				return uint64_t{ 0 };
			if (a_denominator == 0 ||
				a_value > std::numeric_limits<uint64_t>::max() / a_numerator) {
				return std::numeric_limits<uint64_t>::max();
			}
			return (a_value * a_numerator) / a_denominator;
		};
		relatchPlan.projectedAdditionalBytes = saturatingScale(
			relatchPlan.estimatedAdditionalBytes,
			kVRRenderScaleProjectedResidencyNumerator,
			kVRRenderScaleProjectedResidencyDenominator);
		memoryReservation = Util::GpuMemoryBudget::Get().Reserve(Util::GpuMemoryBudget::Owner::RenderScale,
			globals::d3d::device, relatchPlan.projectedAdditionalBytes);
		relatchPlan.projectedUsageBytes =
			memoryAtAdmission.valid ?
				saturatingAdd(saturatingAdd(memoryAtAdmission.currentUsageBytes,
								  Util::GpuMemoryBudget::Get().PendingBytes(Util::GpuMemoryBudget::Owner::RenderScale)),
					relatchPlan.projectedAdditionalBytes) :
				0u;
		if (memoryAtAdmission.valid && memoryAtAdmission.budgetBytes != 0) {
			const uint64_t ratioLimit =
				memoryAtAdmission.budgetBytes - memoryAtAdmission.budgetBytes / 4u;
			const uint64_t headroomLimit =
				memoryAtAdmission.budgetBytes > kVRRenderScaleElevatedHeadroomBytes ?
					memoryAtAdmission.budgetBytes - kVRRenderScaleElevatedHeadroomBytes :
					0u;
			relatchPlan.admissionUsageLimitBytes = std::min(ratioLimit, headroomLimit);
			const uint64_t postTrimRatioLimit =
				memoryAtAdmission.budgetBytes - memoryAtAdmission.budgetBytes / 8u;
			const uint64_t postTrimHeadroomLimit =
				memoryAtAdmission.budgetBytes > kVRRenderScaleHighHeadroomBytes ?
					memoryAtAdmission.budgetBytes - kVRRenderScaleHighHeadroomBytes :
					0u;
			relatchPlan.postTrimAdmissionUsageLimitBytes =
				std::min(postTrimRatioLimit, postTrimHeadroomLimit);
		}
		const uint64_t projectedSystemCommitNumerator =
			!relatchTargetRenderScaleActive && residencyOverlapAllocation ?
				kVRRenderScaleProjectedNativeRestoreSystemCommitNumerator :
				kVRRenderScaleProjectedSystemCommitNumerator;
		relatchPlan.projectedSystemCommitAdditionalBytes = saturatingScale(
			relatchPlan.estimatedAdditionalBytes,
			projectedSystemCommitNumerator,
			1u);
		relatchPlan.projectedSystemCommitBytes =
			memoryAtAdmission.systemCommitValid ?
				saturatingAdd(
					memoryAtAdmission.systemCommitBytes,
					relatchPlan.projectedSystemCommitAdditionalBytes) :
				0u;
		relatchPlan.doorHandoffHardReserveOnly =
			rc94PostLoadDoorRelatch && relatchTargetRenderScaleActive;
		if (memoryAtAdmission.systemCommitValid && memoryAtAdmission.systemCommitLimitBytes != 0) {
			relatchPlan.systemCommitLimitBytes = memoryAtAdmission.systemCommitLimitBytes;
			if (relatchPlan.doorHandoffHardReserveOnly) {
				relatchPlan.systemCommitAdmissionPolicy =
					VRRenderScaleSystemCommitAdmissionPolicy::DoorHandoffFixedReserve;
				relatchPlan.systemCommitAdmissionLimitBytes =
					GetVRRenderScaleDoorHandoffSystemCommitAdmissionLimit(memoryAtAdmission.systemCommitLimitBytes);
			} else {
				relatchPlan.systemCommitAdmissionPolicy =
					VRRenderScaleSystemCommitAdmissionPolicy::BoundedReserve;
				relatchPlan.systemCommitAdmissionLimitBytes =
					GetVRRenderScaleSystemCommitAdmissionLimit(memoryAtAdmission.systemCommitLimitBytes);
			}
			relatchPlan.systemCommitReserveBytes =
				relatchPlan.systemCommitLimitBytes - relatchPlan.systemCommitAdmissionLimitBytes;
		}
		relatchPlan.projectedResidencyGuardActive =
			!rc94PostLoadDoorRelatch &&
			residencyOverlapAllocation &&
			memoryAtAdmission.valid &&
			memoryAtAdmission.budgetBytes != 0 &&
			(memoryReliefActiveForRelatch ||
				pressureMemoryRelief ||
				projectedResidencyGuardOwnedByEpoch);
		const bool projectedResidencyRequiresRelief =
			relatchPlan.projectedResidencyGuardActive &&
			(relatchPlan.admissionUsageLimitBytes == 0 ||
				relatchPlan.projectedUsageBytes >= relatchPlan.admissionUsageLimitBytes);
		const bool projectedSystemCommitSafe =
			memoryAtAdmission.systemCommitValid &&
			relatchPlan.systemCommitAdmissionLimitBytes != 0 &&
			relatchPlan.projectedSystemCommitBytes < relatchPlan.systemCommitAdmissionLimitBytes;
		relatchPlan.projectedResidencyPostTrimRelaxed =
			projectedResidencyRequiresRelief &&
			pressureTrimSucceededForEpoch &&
			projectedSystemCommitSafe &&
			relatchPlan.postTrimAdmissionUsageLimitBytes != 0 &&
			relatchPlan.projectedUsageBytes < relatchPlan.postTrimAdmissionUsageLimitBytes;
		relatchPlan.projectedResidencyDeferred =
			projectedResidencyRequiresRelief &&
			!relatchPlan.projectedResidencyPostTrimRelaxed;
		relatchPlan.systemCommitGuardActive =
			VRVendorRelatchPolicy::UsesSystemCommitProjectionGuard({
				.residencyOverlapAllocation = residencyOverlapAllocation,
				.systemCommitValid = memoryAtAdmission.systemCommitValid,
				.systemCommitLimitKnown =
					memoryAtAdmission.systemCommitLimitBytes != 0,
			});
		relatchPlan.systemCommitDeferred =
			relatchPlan.systemCommitGuardActive &&
			(relatchPlan.systemCommitAdmissionLimitBytes == 0 ||
				relatchPlan.projectedSystemCommitBytes >= relatchPlan.systemCommitAdmissionLimitBytes);
		relatchPlan.pressureCleanupRequired =
			!rc94PostLoadDoorRelatch &&
			(pressureMemoryRelief ||
				relatchPlan.projectedResidencyDeferred ||
				relatchPlan.systemCommitDeferred) &&
			relatchPlan.actionMask != 0 &&
			!pressureTrimCompletedForEpoch;
		if (relatchPlan.pressureCleanupRequired)
			ServiceVRIntermediateTextureCleanup(true);
		const bool insufficientHeadroom =
			residencyOverlapAllocation &&
			memoryAtAdmission.valid &&
			relatchPlan.estimatedAdditionalBytes > memoryAtAdmission.headroomBytes;
		const bool severePressureRetirementWait =
			residencyOverlapAllocation &&
			(memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::High ||
				memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Critical) &&
			HasPendingVRIntermediateTextureCleanup();
		const bool criticalGrowthDeferred =
			allocationGrowth &&
			memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Critical;
		// Door transitions retain the last truthful physical contract until every
		// allocation guard passes. Native restore uses the conservative 8x commit
		// projection and dynamic 8-16 GiB reserve just like the bounded recovery
		// path; only a restore with no stable contract may use serialized low-peak
		// teardown and its startup-None fallback.
		const bool doorHandoffHardSafetyDeferred =
			rc94PostLoadDoorRelatch &&
			(!memoryAtAdmission.valid ||
				!memoryAtAdmission.systemCommitValid ||
				IsSubmitStageDeviceLost() ||
				insufficientHeadroom ||
				relatchPlan.systemCommitDeferred ||
				recentOutOfMemoryFailure ||
				memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::High ||
				memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Critical ||
				criticalGrowthDeferred);
		if (rc94PostLoadDoorRelatch) {
			relatchPlan.pressureDeferred = doorHandoffHardSafetyDeferred;
		} else {
			relatchPlan.pressureDeferred =
				insufficientHeadroom ||
				severePressureRetirementWait ||
				criticalGrowthDeferred ||
				relatchPlan.projectedResidencyDeferred ||
				relatchPlan.systemCommitDeferred;
		}
		if (rc94PostLoadDoorRelatch &&
			relatchPlan.pressureDeferred &&
			postLoadRecoveryEpoch == 0) {
			// Ordinary Stabilizer doors do not have a save-load recovery owner.
			// Create one for this exact rejected transition before terminally
			// retaining its resource-proven stable contract.
			postLoadRecoveryEpoch = BeginVRRenderScalePostLoadRecovery();
			{
				const std::scoped_lock loadingOwnerLock(
					g_vrLoadingMenuGateReconciliationMutex,
					g_vrLoadingTransitionSerialMutex);
				const uint64_t currentLoadingSerial =
					g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
				std::scoped_lock controllerLock(
					vrRenderScaleTransitionControllerMutex);
				auto& recovery =
					vrRenderScaleTransitionController.postLoadRecovery;
				if (recovery.active &&
					recovery.recoveryEpoch == postLoadRecoveryEpoch &&
					recovery.loadingSerial == currentLoadingSerial) {
					recovery.transitionEpoch = relatchEpoch;
					++vrRenderScaleTransitionController.revision;
				}
			}
			pendingPerfModeRenderTargetRecreateRecoveryEpoch.store(
				postLoadRecoveryEpoch,
				std::memory_order_release);
		}
		const auto recoveryBeforeDoorFallback =
			GetVRRenderScaleTransitionSnapshot().postLoadRecovery;
		const bool doorPhysicalMutationStarted =
			engineTargetCreateEntered ||
			(postLoadRecoveryEpoch != 0 &&
				recoveryBeforeDoorFallback.active &&
				recoveryBeforeDoorFallback.recoveryEpoch == postLoadRecoveryEpoch &&
				recoveryBeforeDoorFallback.transitionEpoch == relatchEpoch &&
				recoveryBeforeDoorFallback.engineTargetCreateEntered);
		if (VRVendorRelatchPolicy::ShouldRetainStableDoorContract(
				rc94PostLoadDoorRelatch,
				doorHandoffHardSafetyDeferred,
				doorPhysicalMutationStarted)) {
			if (!RecordVRRenderScaleRelatchPlan(relatchPlan)) {
				requeueRelatch(
					kVRUpscalingTransitionApplyDelayFrames,
					false);
				return false;
			}
			return retainStableContractAfterExpiredPostLoadRecovery(
				"door handoff resource admission rejected before mutation");
		}
		VRRenderScalePostLoadRecoverySnapshot postLoadRecoveryAtAdmission{};
		bool postLoadRecoveryOwned = false;
		bool postLoadLoadingSerialOwned = false;
		{
			const std::scoped_lock loadingOwnerLock(
				g_vrLoadingMenuGateReconciliationMutex,
				g_vrLoadingTransitionSerialMutex);
			const uint64_t currentLoadingSerial =
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
			std::scoped_lock controllerLock(
				vrRenderScaleTransitionControllerMutex);
			auto& recovery =
				vrRenderScaleTransitionController.postLoadRecovery;
			postLoadRecoveryAtAdmission = recovery;
			postLoadRecoveryOwned =
				postLoadRecoveryEpoch != 0 &&
				recovery.active &&
				recovery.recoveryEpoch == postLoadRecoveryEpoch &&
				(recovery.transitionEpoch == relatchEpoch ||
					(rc94PostLoadDoorRelatch &&
						recovery.transitionEpoch == 0));
			postLoadLoadingSerialOwned =
				recovery.loadingSerial == currentLoadingSerial;
			if (rc94PostLoadDoorRelatch &&
				postLoadRecoveryOwned &&
				postLoadLoadingSerialOwned) {
				const uint32_t currentFrame = std::max(state->frameCount, 1u);
				if (recovery.transitionEpoch == 0)
					recovery.transitionEpoch = relatchEpoch;
				// Door handoffs intentionally skip post-load cleanup. Start their
				// non-destructive deadline only when the complete planner first
				// rejects the target for pressure, and retain it across requeues.
				if (recovery.admissionWaitStartFrame == 0 &&
					relatchPlan.pressureDeferred) {
					recovery.admissionWaitStartFrame = currentFrame;
				}
				if (recovery.admissionWaitStartFrame != 0 &&
					currentFrame - recovery.admissionWaitStartFrame >=
						kVRRenderScalePostLoadMemorySettleTimeoutFrames) {
					recovery.settleDeadlineExpired = true;
					recovery.settleTimeoutUsed = true;
				}
				postLoadRecoveryAtAdmission = recovery;
				++vrRenderScaleTransitionController.revision;
			}
			postLoadRecoveryOwned =
				postLoadRecoveryAtAdmission.active &&
				postLoadRecoveryAtAdmission.recoveryEpoch == postLoadRecoveryEpoch &&
				postLoadRecoveryAtAdmission.transitionEpoch == relatchEpoch;
			postLoadLoadingSerialOwned =
				postLoadRecoveryAtAdmission.loadingSerial == currentLoadingSerial;
		}
		const bool postLoadRetirementReady =
			CanAdmitVRIntermediateRetirement(relatchEpoch) &&
			CanAdmitVREngineTargetRetirement(relatchEpoch);
		const bool exactPostLoadRecoveryOwned =
			postLoadRecoveryOwned &&
			IsVRRenderScaleTransitionEpochCurrent(relatchEpoch);
		const bool postLoadCleanupAndTrimComplete =
			rc94PostLoadDoorRelatch ||
			(postLoadRecoveryAtAdmission.cleanupDrained &&
				postLoadRecoveryAtAdmission.trimCompleted);
		const uint64_t timedAttemptCurrentTickMs = ::GetTickCount64();
		const bool timedAttemptBudgetExpired =
			postLoadRecoveryAtAdmission.timedAttemptStartTickMs != 0 &&
			VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
				postLoadRecoveryAtAdmission.timedAttemptStartTickMs,
				timedAttemptCurrentTickMs,
				GetVRRenderScaleRecoverableFallbackDeadlineMilliseconds());
		const bool deviceHealthyAtAdmission = !IsSubmitStageDeviceLost();
		const auto deadlineAction =
			VRVendorRelatchPolicy::SelectPostLoadRecoveryDeadlineAction({
				.deadlineExpired =
					postLoadRecoveryOwned &&
					postLoadRecoveryAtAdmission.settleDeadlineExpired,
				.attemptConsumed = postLoadRecoveryAtAdmission.timedAttemptConsumed,
				.attemptInProgress = postLoadRecoveryAtAdmission.timedAttemptInProgress,
				.attemptBudgetExpired = timedAttemptBudgetExpired,
				.physicalMutationStarted =
					postLoadRecoveryAtAdmission.engineTargetCreateEntered,
				.recoveryOwned = exactPostLoadRecoveryOwned,
				.loadingSerialOwned = postLoadLoadingSerialOwned,
				.cleanupAndTrimComplete = postLoadCleanupAndTrimComplete,
				.retirementReady = postLoadRetirementReady,
				.memorySampleFresh =
					memoryAtAdmission.valid &&
					memoryAtAdmission.sampleFrame == state->frameCount &&
					memoryAtAdmission.systemCommitValid,
				.pressureAcceptable =
					memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Normal ||
					memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Elevated,
				.gpuHeadroomSufficient =
					!insufficientHeadroom &&
					!relatchPlan.projectedResidencyDeferred,
				.projectedSystemCommitSafe = projectedSystemCommitSafe,
				.deviceHealthy = deviceHealthyAtAdmission,
				.noRecentOutOfMemory = !recentOutOfMemoryFailure,
			});
		const bool stableDLSSContractExisted =
			stableVendorContractMatchesBoot &&
			previousBootWasActiveDLSS &&
			controllerForPhysicalReuse.stable.method == UpscaleMethod::kDLSS;
		const bool stableVendorResourcesTruthful =
			stableDLSSContractExisted &&
			HasTruthfulStableVRVendorResources(
				controllerForPhysicalReuse.stable);
		const auto vendorTeardownAction =
			VRVendorRelatchPolicy::SelectPostLoadVendorTeardownAction({
				.phase = postLoadRecoveryAtAdmission.vendorTeardownPhase,
				.deadlineExpired =
					postLoadRecoveryOwned &&
					postLoadRecoveryAtAdmission.settleDeadlineExpired,
				.attemptConsumed =
					postLoadRecoveryAtAdmission.timedAttemptConsumed,
				.physicalMutationStarted =
					postLoadRecoveryAtAdmission.engineTargetCreateEntered,
				.recoveryOwned = exactPostLoadRecoveryOwned,
				.loadingSerialOwned = postLoadLoadingSerialOwned,
				.recoveryRelatch =
					!rc94PostLoadDoorRelatch &&
					relatchOrigin == VRUpscalingTransitionOrigin::RecoveryRelatch,
				.reducedDLSSContract =
					relatchTargetRenderScaleActive &&
					relatchUpscaleMethod == UpscaleMethod::kDLSS &&
					previousBootWasActiveDLSS,
				.stableDLSSContractExisted = stableDLSSContractExisted,
				.stableVendorResourcesTruthful =
					stableVendorResourcesTruthful,
				.destroysDLSSResources =
					relatchPlan.destroyDLSSResources,
				.destroysOtherVendorResources =
					relatchPlan.destroyFSRResources,
				.preservesStablePresentationResources =
					relatchPlan.preserveStablePresentationResources,
				.cleanupAndTrimComplete = postLoadCleanupAndTrimComplete,
				.retirementReady = postLoadRetirementReady,
				.memorySampleFresh =
					memoryAtAdmission.valid &&
					memoryAtAdmission.sampleFrame == state->frameCount &&
					memoryAtAdmission.systemCommitValid,
				.highGPUPressure =
					memoryAtAdmission.pressure ==
					VRRenderScaleMemoryPressure::High,
				.pressureAcceptable =
					memoryAtAdmission.pressure ==
						VRRenderScaleMemoryPressure::Normal ||
					memoryAtAdmission.pressure ==
						VRRenderScaleMemoryPressure::Elevated,
				.gpuHeadroomSufficient =
					!insufficientHeadroom &&
					!relatchPlan.projectedResidencyDeferred,
				.projectedSystemCommitSafe = projectedSystemCommitSafe,
				.deviceHealthy = deviceHealthyAtAdmission,
				.noRecentOutOfMemory = !recentOutOfMemoryFailure,
				.retryBudgetExpired = timedAttemptBudgetExpired,
			});
		const auto postMutation =
			GetVRRenderScalePhysicalMutationSnapshot();
		const auto fallbackClaimedAttemptToNative = [&](const char* a_reason) {
			if (PromoteVRRenderScalePreMutationToNativeRecovery(
					0,
					0,
					relatchEpoch,
					postLoadRecoveryEpoch,
					a_reason)) {
				return;
			}

			bool firstFallbackRequest = false;
			{
				const std::scoped_lock loadingOwnerLock(
					g_vrLoadingMenuGateReconciliationMutex,
					g_vrLoadingTransitionSerialMutex);
				const uint64_t currentLoadingSerial =
					g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
				std::scoped_lock controllerLock(
					vrRenderScaleTransitionControllerMutex);
				auto& recovery =
					vrRenderScaleTransitionController.postLoadRecovery;
				if (recovery.active &&
					recovery.recoveryEpoch == postLoadRecoveryEpoch &&
					recovery.transitionEpoch == relatchEpoch &&
					recovery.loadingSerial == currentLoadingSerial &&
					!recovery.engineTargetCreateEntered &&
					!recovery.vendorTeardownFallbackRequested) {
					recovery.vendorTeardownFallbackRequested = true;
					firstFallbackRequest = true;
					++vrRenderScaleTransitionController.revision;
				}
			}
			// A queue race is recoverable. Release transition cover so the existing
			// reduced target can use its ordinary guarded presentation fallback, then
			// retry native promotion at a deliberately slow cadence.
			ResetVRPostLoadCompositorHold();
			requeueRelatch(
				kVRRenderScaleProjectedPressureRetryFrames,
				false,
				VRRenderScaleRetryKind::Backend);
			if (firstFallbackRequest) {
				logger::error(
					"[VRRenderScale][PostLoad] Claimed pre-mutation recovery could not continue; released presentation cover and scheduled provider-neutral native fallback. epoch={} recoveryEpoch={} reason={}.",
					relatchEpoch,
					postLoadRecoveryEpoch,
					a_reason && *a_reason ? a_reason : "retry budget expired");
			}
		};
		relatchPlan.emergencySystemCommitGuardActive =
			postMutation.serializationEpoch != 0;
		VRRenderScaleSystemCommitSample emergencySystemCommit{
			.valid = memoryAtAdmission.systemCommitValid,
			.usageBytes = memoryAtAdmission.systemCommitBytes,
			.limitBytes = memoryAtAdmission.systemCommitLimitBytes,
		};
		if (relatchPlan.emergencySystemCommitGuardActive) {
			// Emergency admission is allowed to be less conservative, not stale.
			// Query the system commit contract at the exact recovery evaluation rather
			// than trusting a controller sample retained across retry frames.
			emergencySystemCommit = QueryVRRenderScaleSystemCommit();
		}
		relatchPlan.emergencySystemCommitProjectionMultiplier =
			VRVendorRelatchPolicy::GetPostMutationEmergencyProjectionMultiplier(
				relatchTargetRenderScaleActive);
		relatchPlan.emergencySystemCommitMinimumProjectionBytes =
			VRVendorRelatchPolicy::kPostMutationEmergencyMinimumProjectionBytes;
		relatchPlan.emergencySystemCommitReserveBytes =
			VRVendorRelatchPolicy::kPostMutationEmergencyCommitReserveBytes;
		const auto emergencyMemoryEvaluation =
			VRVendorRelatchPolicy::EvaluatePostMutationEmergencyMemory({
				.systemCommitValid = emergencySystemCommit.valid,
				.currentCommitBytes = emergencySystemCommit.usageBytes,
				.commitLimitBytes = emergencySystemCommit.limitBytes,
				.estimatedAdditionalBytes =
					relatchPlan.estimatedAdditionalBytes,
				.projectionMultiplier =
					relatchPlan.emergencySystemCommitProjectionMultiplier,
				.minimumProjectedAdditionalBytes =
					relatchPlan.emergencySystemCommitMinimumProjectionBytes,
				.reserveBytes =
					relatchPlan.emergencySystemCommitReserveBytes,
			});
		relatchPlan.emergencyProjectedSystemCommitAdditionalBytes =
			emergencyMemoryEvaluation.projectedAdditionalBytes;
		relatchPlan.emergencySystemCommitProjectionValid =
			emergencyMemoryEvaluation.projectionValid;
		relatchPlan.emergencyProjectedSystemCommitBytes =
			emergencyMemoryEvaluation.projectedCommitBytes;
		relatchPlan.emergencySystemCommitAdmissionLimitBytes =
			emergencyMemoryEvaluation.admissionLimitBytes;
		relatchPlan.emergencySystemCommitSafe =
			emergencyMemoryEvaluation.safe;
		const bool postMutationHardGatesReady =
			exactPostLoadRecoveryOwned &&
			postLoadLoadingSerialOwned &&
			postLoadCleanupAndTrimComplete &&
			postLoadRetirementReady &&
			!IsSubmitStageDeviceLost() &&
			targetResourceProfile.valid &&
			targetResourceProfile.resources.valid &&
			targetResourceProfile.renderEyeWidth != 0 &&
			targetResourceProfile.renderEyeHeight != 0 &&
			targetResourceProfile.displayEyeWidth != 0 &&
			targetResourceProfile.displayEyeHeight != 0;
		if (postMutation.serializationEpoch != 0 &&
			postMutationHardGatesReady &&
			relatchPlan.emergencySystemCommitSafe) {
			(void)RecordVRRenderScalePostMutationProgress(
				postMutation.serializationEpoch,
				VRVendorRelatchPolicy::PostMutationProgressPhase::RecoveryResourcesReady);
		}
		const auto postMutationAction =
			VRVendorRelatchPolicy::SelectPostMutationRecoveryAction({
				.mutationEpoch = postMutation.serializationEpoch,
				.mutationStartTickMs = postMutation.startTickMs,
				.currentTickMs = ::GetTickCount64(),
				.emergencyAttemptDelayMs =
					kVRRenderScalePostMutationEmergencyAttemptDelayMilliseconds,
				.attemptConsumed = IsVRRenderScalePostMutationAttemptConsumed(relatchEpoch),
				.recoveryOwned = exactPostLoadRecoveryOwned,
				.loadingSerialOwned = postLoadLoadingSerialOwned,
				.cleanupAndTrimComplete = postLoadCleanupAndTrimComplete,
				.retirementReady = postLoadRetirementReady,
				.deviceHealthy = !IsSubmitStageDeviceLost(),
				.targetValid =
					targetResourceProfile.valid &&
					targetResourceProfile.resources.valid &&
					targetResourceProfile.renderEyeWidth != 0 &&
					targetResourceProfile.renderEyeHeight != 0 &&
					targetResourceProfile.displayEyeWidth != 0 &&
					targetResourceProfile.displayEyeHeight != 0,
				.emergencyMemorySafe =
					relatchPlan.emergencySystemCommitSafe,
			});
		const bool emergencyAttemptDelayElapsed =
			VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(
				postMutation.startTickMs,
				::GetTickCount64(),
				kVRRenderScalePostMutationEmergencyAttemptDelayMilliseconds);
		if (postMutation.serializationEpoch != 0 &&
			!IsVRRenderScalePostMutationAttemptConsumed(relatchEpoch) &&
			emergencyAttemptDelayElapsed &&
			postMutationHardGatesReady &&
			!relatchPlan.emergencySystemCommitSafe &&
			!vrRenderScaleEmergencyCommitRejectionLogged.exchange(
				true,
				std::memory_order_acq_rel)) {
			logger::warn(
				"[VRRenderScale][PostLoad] Emergency creator remains blocked by commit admission. epoch={} sampleValid={} projectionValid={} currentCommit={} MiB estimatedAdditional={} MiB multiplier={} minimumProjection={} MiB projectedAdditional={} MiB projectedCommit={} MiB admissionLimit={} MiB reserve={} MiB.",
				postMutation.serializationEpoch,
				BoolText(emergencySystemCommit.valid),
				BoolText(emergencyMemoryEvaluation.projectionValid),
				emergencySystemCommit.usageBytes / kVRRenderScaleMiB,
				relatchPlan.estimatedAdditionalBytes / kVRRenderScaleMiB,
				relatchPlan.emergencySystemCommitProjectionMultiplier,
				relatchPlan.emergencySystemCommitMinimumProjectionBytes /
					kVRRenderScaleMiB,
				relatchPlan.emergencyProjectedSystemCommitAdditionalBytes /
					kVRRenderScaleMiB,
				relatchPlan.emergencyProjectedSystemCommitBytes /
					kVRRenderScaleMiB,
				relatchPlan.emergencySystemCommitAdmissionLimitBytes /
					kVRRenderScaleMiB,
				relatchPlan.emergencySystemCommitReserveBytes /
					kVRRenderScaleMiB);
		}
		if (vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::AbortForDeviceLoss &&
			postMutation.serializationEpoch == 0) {
			(void)MarkSubmitStageDeviceLostIfDeviceRemoved(
				"post-load vendor teardown admission");
			clearRelatchDelay(true);
			clearRelatchRetryLogs();
			ResetVRRenderScaleTransitionController(
				"post-load vendor teardown device lost");
			return false;
		}
		if (vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::FallbackToNative &&
			postMutation.serializationEpoch == 0) {
			fallbackClaimedAttemptToNative(
				"vendor teardown or creator admission retry budget expired");
			return false;
		}
		if (vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::BeginTeardown &&
			postMutation.serializationEpoch == 0) {
			bool claimed = false;
			{
				const std::scoped_lock loadingOwnerLock(
					g_vrLoadingMenuGateReconciliationMutex,
					g_vrLoadingTransitionSerialMutex);
				const uint64_t currentLoadingSerial =
					g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
				std::scoped_lock controllerLock(
					vrRenderScaleTransitionControllerMutex);
				auto& recovery =
					vrRenderScaleTransitionController.postLoadRecovery;
				if (recovery.active &&
					recovery.recoveryEpoch == postLoadRecoveryEpoch &&
					recovery.transitionEpoch == relatchEpoch &&
					recovery.loadingSerial == currentLoadingSerial &&
					recovery.settleDeadlineExpired &&
					!recovery.timedAttemptConsumed &&
					recovery.vendorTeardownPhase ==
						VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Idle) {
					recovery.timedAttemptConsumed = true;
					recovery.timedAttemptInProgress = true;
					recovery.timedAttemptStartTickMs =
						std::max<uint64_t>(timedAttemptCurrentTickMs, 1u);
					recovery.vendorTeardownPhase =
						VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Draining;
					claimed = true;
					++vrRenderScaleTransitionController.revision;
				}
			}
			if (!claimed) {
				requeueRelatch(
					kVRRenderScalePostLoadSettleRetryFrames,
					false,
					VRRenderScaleRetryKind::Other);
				return false;
			}
			preMutationDLSSVendorTeardownAttempt = true;
			relatchPlan.pressureCleanupRequired = false;
			relatchPlan.pressureDeferred = false;
			logger::warn(
				"[VRRenderScale][PostLoad] High GPU pressure blocked the exact reduced-DLSS recovery; beginning vendor teardown-only phase before creator admission. epoch={} recoveryEpoch={} usage={} MiB headroom={} MiB estimatedAdditional={} MiB.",
				relatchEpoch,
				postLoadRecoveryEpoch,
				memoryAtAdmission.currentUsageBytes / kVRRenderScaleMiB,
				memoryAtAdmission.headroomBytes / kVRRenderScaleMiB,
				relatchPlan.estimatedAdditionalBytes / kVRRenderScaleMiB);
		}
		if (vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::ContinueTeardown &&
			postMutation.serializationEpoch == 0) {
			preMutationDLSSVendorTeardownAttempt = true;
			relatchPlan.pressureCleanupRequired = false;
			relatchPlan.pressureDeferred = false;
		}
		if (vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::WaitForCreatorAdmission &&
			postMutation.serializationEpoch == 0) {
			if (!RecordVRRenderScaleRelatchPlan(relatchPlan)) {
				requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
				return false;
			}
			requeueRelatch(
				kVRRenderScalePostLoadSettleRetryFrames,
				false,
				VRRenderScaleRetryKind::Pressure);
			return false;
		}
		if (vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::AdmitCreator &&
			postMutation.serializationEpoch == 0) {
			creatorAdmissionAfterDLSSVendorTeardown = true;
		}
		if (deadlineAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryDeadlineAction::FallbackClaimedAttempt &&
			vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::Inactive &&
			postMutation.serializationEpoch == 0) {
			return retainStableContractAfterExpiredPostLoadRecovery(
				"claimed recovery retry budget expired before mutation");
		}
		if (deadlineAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryDeadlineAction::RetainStableContract &&
			vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::Inactive &&
			postMutation.serializationEpoch == 0) {
			return retainStableContractAfterExpiredPostLoadRecovery(
				"deadline admission failed conservative safety checks");
		}
		if (deadlineAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryDeadlineAction::WaitForClaimedAttempt &&
			vendorTeardownAction ==
				VRVendorRelatchPolicy::PostLoadVendorTeardownAction::Inactive &&
			postMutation.serializationEpoch == 0) {
			// The one logical attempt remains owned, but fresh safety gates may
			// temporarily close while its vendor drain is pending. Waiting must not
			// demote the attempt to an untruthful reduced-target stable fallback.
			requeueRelatch(
				kVRRenderScalePostLoadSettleRetryFrames,
				false,
				VRRenderScaleRetryKind::Pressure);
			return false;
		}
		if (deadlineAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryDeadlineAction::AttemptOnce &&
			postMutation.serializationEpoch == 0) {
			bool claimed = false;
			{
				const std::scoped_lock loadingOwnerLock(
					g_vrLoadingMenuGateReconciliationMutex,
					g_vrLoadingTransitionSerialMutex);
				const uint64_t currentLoadingSerial =
					g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
				std::scoped_lock controllerLock(
					vrRenderScaleTransitionControllerMutex);
				auto& recovery = vrRenderScaleTransitionController.postLoadRecovery;
				if (recovery.active &&
					recovery.recoveryEpoch == postLoadRecoveryEpoch &&
					recovery.transitionEpoch == relatchEpoch &&
					recovery.loadingSerial == currentLoadingSerial &&
					recovery.settleDeadlineExpired &&
					!recovery.timedAttemptConsumed) {
					recovery.timedAttemptConsumed = true;
					recovery.timedAttemptInProgress = true;
					recovery.timedAttemptStartTickMs =
						std::max<uint64_t>(timedAttemptCurrentTickMs, 1u);
					claimed = true;
					++vrRenderScaleTransitionController.revision;
				}
			}
			if (!claimed) {
				return retainStableContractAfterExpiredPostLoadRecovery(
					"deadline attempt ownership changed");
			}
			timedPostLoadRecoveryAttempt = true;
			// The deadline waives only settling cadence (and the cleanup phase which
			// door handoffs deliberately never enter). The normal planner's 4x/8x
			// commit projection, dynamic 8-16 GiB reserve, GPU headroom, pressure,
			// retirement, device-loss, and recent-OOM checks remain unchanged.
			relatchPlan.pressureCleanupRequired = false;
			relatchPlan.pressureDeferred = false;
			logger::warn(
				"[VRRenderScale][PostLoad] Performing the single deadline admission evaluation epoch={} recoveryEpoch={} estimatedAdditional={} MiB projectedSystemAdditional={} MiB projectedSystemCommit={} MiB systemAdmissionLimit={} MiB.",
				relatchEpoch,
				postLoadRecoveryEpoch,
				relatchPlan.estimatedAdditionalBytes / kVRRenderScaleMiB,
				relatchPlan.projectedSystemCommitAdditionalBytes / kVRRenderScaleMiB,
				relatchPlan.projectedSystemCommitBytes / kVRRenderScaleMiB,
				relatchPlan.systemCommitAdmissionLimitBytes / kVRRenderScaleMiB);
		}
		if (deadlineAction ==
				VRVendorRelatchPolicy::PostLoadRecoveryDeadlineAction::ContinueClaimedAttempt &&
			postMutation.serializationEpoch == 0) {
			timedPostLoadRecoveryAttempt = true;
			// Continue the already-claimed logical attempt. This relaxes only the
			// expired settling cadence; the policy above revalidated every ownership,
			// retirement, device, GPU, and system-memory gate for this frame.
			relatchPlan.pressureCleanupRequired = false;
			relatchPlan.pressureDeferred = false;
		}
		if (postMutationAction ==
			VRVendorRelatchPolicy::PostMutationRecoveryAction::AttemptOnce) {
			postMutationEmergencyRecoveryAttempt = true;
			postMutationEmergencyAttemptEpoch =
				postMutation.serializationEpoch;
			// This is the sole last-resort relaxation. Normal predictive GPU
			// admission, pressure class, and recent-OOM backoff are waived, while
			// the target-specific 4x/8x commit projection, 4 GiB projection floor,
			// and final 2 GiB system reserve remain mandatory alongside ownership,
			// cleanup, retirement, target validity, device health, and coherent
			// stereo release.
			relatchPlan.pressureCleanupRequired = false;
			relatchPlan.pressureDeferred = false;
		}
		if (!RecordVRRenderScaleRelatchPlan(relatchPlan)) {
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
			return false;
		}
		if (relatchPlan.pressureCleanupRequired &&
			plannedRelatchWillResizeRenderTargets &&
			residencyOverlapAllocation &&
			!pressureTrimCompletedForEpoch) {
			const auto trim = GetVRRenderScaleTransitionSnapshot().memoryTrim;
			const bool matchingTrimPending =
				trim.pending &&
				trim.reason == VRRenderScaleMemoryTrimReason::Pressure &&
				trim.ownerEpoch == relatchEpoch;
			if (!matchingTrimPending)
				ArmVRRenderScaleMemoryTrim(relatchEpoch, VRRenderScaleMemoryTrimReason::Pressure);
			if (HasPendingVRRenderScaleMemoryTrim())
				ServiceVRRenderScaleMemoryTrim("pressure admission");
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false, VRRenderScaleRetryKind::Pressure);
			return false;
		}
		if (relatchPlan.pressureDeferred) {
			const auto& currentMetrics = controllerAtAdmission.metrics.current;
			const bool firstPressureDeferral =
				!currentMetrics.valid ||
				currentMetrics.transitionEpoch != relatchEpoch ||
				currentMetrics.pressureDeferrals == 0;
			if (firstPressureDeferral) {
				logger::warn(
					"[VRRenderScale][Memory] Deferred epoch={} pressure={} estimatedAdditional={} MiB projectedAdditional={} MiB projectedUsage={} MiB admissionLimit={} MiB postTrimAdmissionLimit={} MiB postTrimRelaxed={} headroom={} MiB projectedSystemAdditional={} MiB projectedSystemCommit={} MiB systemAdmissionLimit={} MiB systemHeadroom={} MiB pendingRetirement={} criticalGrowth={} projectedResidency={} doorHardReserveOnly={} systemCommit={}",
					relatchEpoch,
					GetVRRenderScaleMemoryPressureName(memoryAtAdmission.pressure),
					relatchPlan.estimatedAdditionalBytes / kVRRenderScaleMiB,
					relatchPlan.projectedAdditionalBytes / kVRRenderScaleMiB,
					relatchPlan.projectedUsageBytes / kVRRenderScaleMiB,
					relatchPlan.admissionUsageLimitBytes / kVRRenderScaleMiB,
					relatchPlan.postTrimAdmissionUsageLimitBytes / kVRRenderScaleMiB,
					BoolText(relatchPlan.projectedResidencyPostTrimRelaxed),
					memoryAtAdmission.headroomBytes / kVRRenderScaleMiB,
					relatchPlan.projectedSystemCommitAdditionalBytes / kVRRenderScaleMiB,
					relatchPlan.projectedSystemCommitBytes / kVRRenderScaleMiB,
					relatchPlan.systemCommitAdmissionLimitBytes / kVRRenderScaleMiB,
					memoryAtAdmission.systemCommitHeadroomBytes / kVRRenderScaleMiB,
					BoolText(severePressureRetirementWait),
					BoolText(criticalGrowthDeferred),
					BoolText(relatchPlan.projectedResidencyDeferred),
					BoolText(relatchPlan.doorHandoffHardReserveOnly),
					BoolText(relatchPlan.systemCommitDeferred));
			}
			const bool projectedPressureDeferred =
				relatchPlan.projectedResidencyDeferred || relatchPlan.systemCommitDeferred;
			uint32_t pressureRetryFrames = kVRUpscalingTransitionApplyDelayFrames;
			if (!rc94PostLoadDoorRelatch && projectedPressureDeferred) {
				pressureRetryFrames =
					controllerAtAdmission.metrics.current.pressureDeferrals >=
							kVRRenderScaleProjectedPressureFastRetryLimit ?
						kVRRenderScaleProjectedPressureBackoffFrames :
						kVRRenderScaleProjectedPressureRetryFrames;
			}
			requeueRelatch(
				pressureRetryFrames,
				false,
				VRRenderScaleRetryKind::Pressure);
			return false;
		}
		if (!postLoadRetirementReady) {
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false, VRRenderScaleRetryKind::Retirement);
			return false;
		}
		if (!IsVRRenderScaleTransitionEpochCurrent(relatchEpoch)) {
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
			return false;
		}
		const auto canRetryReadinessWithoutSettleGuard = [&](bool a_pendingBeforeRelease) {
			const auto currentController = GetVRRenderScaleTransitionSnapshot();
			const auto& metrics = currentController.metrics.current;
			const auto mutation = GetVRRenderScalePhysicalMutationSnapshot();
			return VRVendorRelatchPolicy::CanRetryReadinessWithoutSettleGuard({
				.promotion = {
					.immutableSettingsTransition = immutableSettingsRelatch,
					.exactAttemptMetrics = metrics.valid && relatchEpoch != 0 &&
			                               metrics.transitionEpoch == relatchEpoch &&
			                               currentController.targetEpoch == relatchEpoch,
					.retries = metrics.retries,
					.readinessDeferrals = metrics.readinessDeferrals,
					.failures = metrics.failures,
					.recoveryOwned = postLoadRecoveryEpoch != 0 || epochOwnedNativeRestore,
					.providerNeutralRecovery = providerNeutralNativeRecoveryRequested,
					.emergencyRecovery = postMutationEmergencyRecoveryAttempt,
					.presentationDeadlineFallback = presentationDeadlineFallbackRequested,
				},
				.pendingBeforeRelease = a_pendingBeforeRelease && !IsSubmitStageDeviceLost(),
				.physicalMutationStarted = mutation.epoch != 0 || mutation.serializationEpoch != 0 || creatorAdmissionAfterDLSSVendorTeardown || lowPeakNativeRestoreCleanupCompleted || nativeRestoreCleanupObserved || memoryReliefActiveForRelatch,
				.providerQuarantined = fidelityFX.IsHostFSRStateQuarantined() || fidelityFX.IsRuntimeUpscalerFailureLatched(),
			});
		};
		const auto drainMutation = GetVRRenderScalePhysicalMutationSnapshot();
		const bool canPrepareOwnedDrain = g_vrRelatchFrameBoundaryActive && immutableSettingsRelatch &&
		                                  !canRetryReadinessWithoutSettleGuard(true) &&
		                                  postLoadRecoveryEpoch == 0 && !epochOwnedNativeRestore && !lowPeakNativeRestoreRelatch &&
		                                  !creatorAdmissionAfterDLSSVendorTeardown && !nativeRestoreCleanupObserved &&
		                                  !postMutationEmergencyRecoveryAttempt && !providerNeutralNativeRecoveryRequested &&
		                                  !presentationDeadlineFallbackRequested && drainMutation.epoch == 0 && drainMutation.serializationEpoch == 0 &&
		                                  !IsSubmitStageDeviceLost() && !fidelityFX.IsHostFSRStateQuarantined() &&
		                                  !fidelityFX.IsRuntimeUpscalerFailureLatched() && vrRenderScaleRelatchDrainDisabledEpoch != relatchEpoch;
		if (canPrepareOwnedDrain && !preserveStablePresentationResourcesForRelatch) {
			const bool needsFSR = fsrResourcesNeedTeardownForRelatch &&
			                      ((relatchUpscaleMethod == UpscaleMethod::kFSR && !relatchPlan.reuseRenderTargets) ||
									  relatchPlan.destroyFSRResources || pendingFSRReset.load(std::memory_order_acquire));
			const bool needsDLSS = relatchPlan.destroyDLSSResources;
			if (vrRenderScaleRelatchDrain.epoch != relatchEpoch ||
				vrRenderScaleRelatchDrain.needsFSR != needsFSR || vrRenderScaleRelatchDrain.needsDLSS != needsDLSS) {
				if (vrRenderScaleRelatchDrain.epoch == relatchEpoch)
					vrRenderScaleOwnedReleaseRejectedEpoch = relatchEpoch;
				ClearVRRenderScaleRelatchDrain();
				if (needsFSR || needsDLSS) {
					const auto drainController = GetVRRenderScaleTransitionSnapshot();
					vrRenderScaleRelatchDrain = {
						.epoch = relatchEpoch,
						.requestID = drainController.metrics.current.requestID,
						.sourceGeneration = previousBootSnapshot.generation,
						.targetGeneration = relatchContractGeneration,
						.fsrRevision = fidelityFX.GetFSRRelatchDrainRevision(),
						.dlssRevision = streamline.dlssRelatchDrainProof.ProviderRevision(),
						.runtimeQueue = dx12SwapChain.commandQueue,
						.runtimeFence = fidelityFX.GetFSRRelatchRuntimeFence(),
						.beforeWait = GetOwnedReleaseRetryHistory(drainController.metrics.current),
						.retirementSerialAtBegin = vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire),
						.retirementFailureSerialAtBegin = vrRenderScaleCleanupFailureSerial.load(std::memory_order_acquire),
						.priorCleanupDebt = drainController.retirement.pendingSets != 0 ||
						                    drainController.retirement.fencePending || drainController.retirement.capacityBlocked ||
						                    drainController.engineTargetRetirement.pending || drainController.memoryTrim.pending,
						.needsFSR = needsFSR,
						.needsDLSS = needsDLSS,
						.beginFrame = std::max(state->frameCount, 1u),
					};
					vrRenderScaleRelatchDrain.device.copy_from(globals::d3d::device);
					vrRenderScaleRelatchDrain.contextOwner.copy_from(globals::d3d::context);
					vrRenderScaleRelatchDrainEpoch.store(relatchEpoch, std::memory_order_release);
#ifdef DEVBENCH_BRIDGE_ENABLED
					vrRenderScaleRelatchDrain.context = CaptureVRRenderScaleRetryContext();
					RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchDrainBegin, "provider_relatch_drain_begin");
#endif
				}
			}
			if (vrRenderScaleRelatchDrain.epoch != 0) {
				const auto readiness = PollVRRenderScaleRelatchDrain();
				if (readiness == VRVendorResourceResetResult::Pending) {
#ifdef DEVBENCH_BRIDGE_ENABLED
					RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchDrainPending, "provider_relatch_drain_pending");
#endif
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false, VRRenderScaleRetryKind::Backend);
					if (vrRenderScaleRelatchDrain.afterOwnedWait.valid)
						vrRenderScaleOwnedReleaseRejectedEpoch = relatchEpoch;
					vrRenderScaleRelatchDrain.afterOwnedWait = GetOwnedReleaseRetryHistory(GetVRRenderScaleTransitionSnapshot().metrics.current);
					vrRenderScaleRelatchDrain.waitingForProviderDrain = true;
					vrRenderScaleRelatchDrain.retryQueuedFrame = pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire);
					return false;
				}
				if (readiness != VRVendorResourceResetResult::Ready) {
					vrRenderScaleRelatchDrainDisabledEpoch = relatchEpoch;
					ClearVRRenderScaleRelatchDrain();
					if (IsSubmitStageDeviceLost())
						return false;
				}
			}
		}
		const uint64_t relatchDrainEpoch = vrRenderScaleRelatchDrain.epoch == relatchEpoch ? relatchEpoch : 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (relatchDrainEpoch != 0)
			RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchCommitBegin, "provider_drain_ready_native_stereo_boundary");
#endif
		if (VRVendorRelatchPolicy::ShouldApplyGenericMemoryReliefCleanup(
				memoryReliefActiveForRelatch,
				epochOwnedNativeRestore,
				lowPeakNativeRestoreRelatch,
				previousVendorWasFSR) &&
			(relatchDrainEpoch == 0 || !vrRenderScaleRelatchDrain.sharedCleanupCompleted)) {
			// FSR's native/AA restore owns one exact shared-resource retirement.
			// Running generic rapid-switch cleanup first fills the single-set
			// retirement capacity, so presentation fallback can recreate and retire
			// the same intermediates forever without consuming completion.
			const bool cleanupCompleted = ApplyVRRenderScaleMemoryReliefTransitionCleanup(
				"render-target relatch",
				relatchPlan.preserveCompatibleFSRIntermediates);
			if (relatchDrainEpoch != 0) {
				if (!cleanupCompleted) {
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false, VRRenderScaleRetryKind::Retirement);
					return false;
				}
				vrRenderScaleRelatchDrain.sharedCleanupCompleted = cleanupCompleted;
#ifdef DEVBENCH_BRIDGE_ENABLED
				RecordVRRenderScaleRelatchDrainEvent(VRRenderScaleRetryTelemetry::EventType::RelatchSharedCleanup, "owned_relatch_shared_cleanup");
#endif
			}
		}
		if (emitDiagLogs) {
			const auto relatchDiagDisplaySize =
				perfMode.trueHMDEyeWidth && perfMode.trueHMDEyeHeight ?
					float2{
						static_cast<float>(perfMode.trueHMDEyeWidth * 2u),
						static_cast<float>(perfMode.trueHMDEyeHeight)
					} :
					perfMode.GetDisplayScreenSize();
			const auto relatchDiagRenderSize =
				relatchTargetRenderScaleActive ?
					float2{
						static_cast<float>(relatchTargetRenderEyeWidth * 2u),
						static_cast<float>(relatchTargetRenderEyeHeight)
					} :
					relatchDiagDisplaySize;
			logger::debug(
				"[VRRenderScale][Diag] Relatch resource plan method={} origin={} recoveryLocked={} lowPeakFullResolutionRestore={} targetsStrictlyReady={} dimensionsMatch={} stableEvidence={} stableTargetReuse={} inactivePublishableReuse={} sharedReuse={} vendorDimensionsUnchanged={} retainWarmAllowed={} preserveDLSS={} retainWarmDLSS={} destroyDLSS={} forceFSRRecreate={} compatibleFSRReuse={} preserveFSRIntermediates={} missingFSRForTarget={} preserveFSR={} retainWarmFSR={} reuseWarmTarget={} syncFSRTeardown={} pendingDLSS={} pendingFSR={} targetActive={} targetRender={}x{} targetDisplay={}x{} hmd={}x{} quality={} renderScaleMode={} perfMode={}",
				magic_enum::enum_name(relatchUpscaleMethod),
				magic_enum::enum_name(relatchOrigin),
				BoolText(preserveActiveContractForRecovery),
				BoolText(lowPeakNativeRestoreRelatch),
				BoolText(plannedRelatchTargetsStrictlyReady),
				BoolText(plannedRelatchTargetDimensionsMatch),
				BoolText(stablePhysicalContractEvidenceMatches),
				BoolText(reuseStableRenderTargetsForRelatch),
				BoolText(reusePublishableInactiveRenderTargetsForRelatch),
				BoolText(relatchPlan.reuseSharedSubmitResources),
				BoolText(relatchVendorDimensionsUnchanged),
				BoolText(retainWarmInactiveVendorResourcesForRelatch),
				BoolText(preserveDLSSResourcesForRelatch),
				BoolText(retainWarmDLSSResourcesForRelatch),
				BoolText(destroyDLSSResourcesForRelatch),
				BoolText(forceFSRResourceRecreateForRelatch),
				BoolText(reuseCompatibleFSRResourcesForRelatch),
				BoolText(preserveCompatibleFSRIntermediatesForRelatch),
				BoolText(missingCompatibleFSRResourcesForTargetRelatch),
				BoolText(preserveFSRResourcesForRelatch),
				BoolText(retainWarmFSRResourcesForRelatch),
				BoolText(relatchPlan.reuseWarmTargetRuntime),
				BoolText(forceSynchronousFSRTeardownForRelatch),
				BoolText(pendingDLSSResetForRelatch),
				BoolText(pendingFSRResetForRelatch),
				BoolText(relatchTargetRenderScaleActive),
				ClampPositiveDimension(relatchDiagRenderSize.x),
				ClampPositiveDimension(relatchDiagRenderSize.y),
				ClampPositiveDimension(relatchDiagDisplaySize.x),
				ClampPositiveDimension(relatchDiagDisplaySize.y),
				perfMode.trueHMDEyeWidth,
				perfMode.trueHMDEyeHeight,
				relatchQualityMode,
				BoolText(ClampToggleUInt(relatchSettings.renderScaleMode) != 0),
				BoolText(ClampToggleUInt(relatchSettings.perfMode) != 0));
		}
		const auto hasSupersedingRapidFSRTransition = [&]() {
			return rapidFSRMemoryReliefRelatch &&
			       HasPendingVRRenderScaleTransition();
		};
		static bool loggedRapidFSRRelatchCoalesce = false;
		const auto deferSupersededRapidFSRRelatch = [&](const char* a_reason, bool a_resourcesRetired) {
			if (a_resourcesRetired)
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, relatchContractGeneration);
			InvalidateFrameScopedUpscalingState();
			ClearSubmitStageVendorResumeStability();
			requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
			if (!loggedRapidFSRRelatchCoalesce) {
				logger::debug(
					"[VRRenderScale] Deferred rapid FSR relatch because a newer render-scale target superseded the in-flight target{}{}.",
					a_reason && *a_reason ? " during " : "",
					a_reason && *a_reason ? a_reason : "");
				loggedRapidFSRRelatchCoalesce = true;
			}
			return false;
		};
		const auto markLowPeakNativeRestoreVendorDirty = [&]() {
			if (!lowPeakNativeRestoreRelatch)
				return;

			switch (previousVendorMethod) {
			case UpscaleMethod::kDLSS:
				if (destroyDLSSResourcesForRelatch)
					MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, relatchContractGeneration);
				break;
			case UpscaleMethod::kFSR:
				if (!preserveFSRResourcesForRelatch)
					MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, relatchContractGeneration);
				break;
			default:
				break;
			}
		};
		bool fsrTeardownReadyForRelatch = false;
		// Physical target replacement must follow the last FSR frame even when
		// compatible provider resources survive the transition.
		const bool drainFSRResourcesBeforeRelatch =
			!lowPeakNativeRestoreCleanupCompleted &&
			relatchUpscaleMethod == UpscaleMethod::kFSR &&
			!relatchPlan.reuseRenderTargets &&
			fsrResourcesNeedTeardownForRelatch;
		if (drainFSRResourcesBeforeRelatch) {
			const uint32_t previousDrainGeneration = vrFSRRelatchDrainGeneration.load(std::memory_order_acquire);
			if (previousDrainGeneration != relatchContractGeneration) {
				vrFSRRelatchDrainGeneration.store(relatchContractGeneration, std::memory_order_release);
				vrFSRRelatchDrainLogged.store(false, std::memory_order_release);
			}

			const auto fsrDrainResult = fidelityFX.PollFSRResourceTeardownReady("VR render-target relatch FSR drain",
				vrRenderScaleRelatchDrain.needsFSR ? relatchDrainEpoch : 0);
			if (fsrDrainResult != FidelityFX::LifecycleResult::Ready) {
				if (HandleFSRLifecycleDeviceLoss(
						fsrDrainResult,
						"VR render-target relatch FSR drain")) {
					return false;
				}
				if (fsrDrainResult == FidelityFX::LifecycleResult::Pending &&
					!preserveFSRResourcesForRelatch) {
					MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, relatchContractGeneration);
				}
				if (fsrDrainResult == FidelityFX::LifecycleResult::Pending) {
					RecordVRVendorRuntimeLifecycle(
						UpscaleMethod::kFSR,
						VRVendorRuntimeLifecyclePhase::WaitingForDrain,
						relatchContractGeneration,
						"render-target relatch FSR drain");
					const bool readinessRetry = canRetryReadinessWithoutSettleGuard(true);
					requeueRelatch(
						readinessRetry ? VRVendorRelatchPolicy::kReadinessPollRetryFrames : lifecyclePollRetryFrames,
						false,
						readinessRetry ? VRRenderScaleRetryKind::PreMutationReadiness : VRRenderScaleRetryKind::Backend);
				} else {
					// A terminal drain failure is not made transient by retrying the
					// same immutable transition. Leave the previous stable profile
					// authoritative and require a new request to attempt another relatch.
					stopTerminalFSRRelatch("render-target relatch FSR drain");
				}
				if (!vrFSRRelatchDrainLogged.exchange(true, std::memory_order_acq_rel)) {
					logger::warn(
						"[VRRenderScale] Render-target relatch {} FSR resource drain before D3D target recreation. generation={} frame={}",
						fsrDrainResult == FidelityFX::LifecycleResult::Pending ? "waiting for" : "failed to prove",
						relatchContractGeneration,
						state->frameCount);
				}
				return false;
			}

			fsrTeardownReadyForRelatch = true;
			ClearVRFSRRelatchDrainGuard();
		} else if (relatchUpscaleMethod != UpscaleMethod::kFSR ||
				   relatchPlan.reuseRenderTargets ||
				   !fidelityFX.HasFSRResourcesPendingTeardown()) {
			ClearVRFSRRelatchDrainGuard();
		}
		if (hasSupersedingRapidFSRTransition())
			return deferSupersededRapidFSRRelatch("FSR drain", false);
		if (serviceLowPeakNativeRestoreCleanup())
			return false;
		const uint64_t retirementSerialBeforeVendorReset =
			vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire);
		bool readinessDeferredBeforeRelease = false;
		const bool ownedDrainConsumable = canPrepareOwnedDrain && !preserveStablePresentationResourcesForRelatch &&
		                                  IsVRRenderScaleOwnedDrainConsumable();
		if (relatchDrainEpoch != 0) {
			ownedRelease.drain = vrRenderScaleRelatchDrain;
			ownedRelease.sharedCleanupSatisfied = !VRVendorRelatchPolicy::ShouldApplyGenericMemoryReliefCleanup(
													  memoryReliefActiveForRelatch, epochOwnedNativeRestore, lowPeakNativeRestoreRelatch, previousVendorWasFSR) ||
			                                      vrRenderScaleRelatchDrain.sharedCleanupCompleted;
			ownedRelease.memoryAdmissionSatisfied = memoryAtAdmission.valid &&
			                                        memoryAtAdmission.pressure == VRRenderScaleMemoryPressure::Normal;
			ownedRelease.engine.observed = true;
			ownedRelease.engine.pendingAtBegin = ownedRelease.drain.priorCleanupDebt;
		}
		const auto vendorResetResult =
			(creatorAdmissionAfterDLSSVendorTeardown ||
				lowPeakNativeRestoreCleanupCompleted ||
				preserveStablePresentationResourcesForRelatch) ?
				VRVendorResourceResetResult::Ready :
				ResetVRVendorRuntimeResources(
					relatchPlan.destroyDLSSResources,
					!relatchPlan.reuseSharedSubmitResources,
					relatchPlan.destroyFSRResources,
					relatchPlan.waitForFSRDrain,
					fsrTeardownReadyForRelatch,
					!relatchPlan.reuseSharedSubmitResources,
					relatchPlan.preserveCompatibleFSRIntermediates,
					!epochOwnedNativeRestore,
					&readinessDeferredBeforeRelease,
					relatchDrainEpoch);
		if (epochOwnedNativeRestore) {
			const uint64_t retirementSerialAfterVendorReset =
				vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire);
			if (retirementSerialAfterVendorReset !=
					retirementSerialBeforeVendorReset &&
				!RecordVRLowPeakNativeRestoreRetirement(
					relatchEpoch,
					retirementSerialAfterVendorReset)) {
				requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
				return false;
			}
		}
		if (vendorResetResult != VRVendorResourceResetResult::Ready) {
			if (IsSubmitStageDeviceLost() || MarkSubmitStageDeviceLostIfDeviceRemoved("render-target relatch vendor resource teardown")) {
				clearRelatchDelay(true);
				clearRelatchRetryLogs();
				ResetVRRenderScaleTransitionController("vendor resource teardown device lost");
				return false;
			}

			const auto teardownDisposition =
				GetNativeRestoreTeardownDisposition(vendorResetResult);
			const auto failedVendorSnapshot = GetVRRenderScaleTransitionSnapshot();
			const bool terminalVendorFailure =
				vendorResetResult == VRVendorResourceResetResult::Failed ||
				vendorResetResult == VRVendorResourceResetResult::FailedAfterMutation;
			const bool terminalInactiveFSRFailure =
				terminalVendorFailure &&
				relatchUpscaleMethod != UpscaleMethod::kFSR &&
				relatchPlan.destroyFSRResources &&
				failedVendorSnapshot.fsrLifecycle.phase == VRVendorRuntimeLifecyclePhase::Failed &&
				failedVendorSnapshot.fsrLifecycle.transitionEpoch == relatchEpoch;
			const bool terminalFSRFailure =
				terminalVendorFailure &&
				relatchPlan.destroyFSRResources &&
				failedVendorSnapshot.fsrLifecycle.phase ==
					VRVendorRuntimeLifecyclePhase::Failed &&
				failedVendorSnapshot.fsrLifecycle.transitionEpoch ==
					relatchEpoch;
			if (preMutationDLSSVendorTeardownAttempt && terminalVendorFailure) {
				fallbackClaimedAttemptToNative(
					vendorResetResult == VRVendorResourceResetResult::FailedAfterMutation ?
						"DLSS teardown failed after mutation" :
						"DLSS teardown failed before mutation");
				return false;
			}
			if (teardownDisposition ==
				VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Retry) {
				const bool readinessRetry = canRetryReadinessWithoutSettleGuard(readinessDeferredBeforeRelease);
				requeueRelatch(
					readinessRetry ? VRVendorRelatchPolicy::kReadinessPollRetryFrames : lifecyclePollRetryFrames,
					false,
					readinessRetry ? VRRenderScaleRetryKind::PreMutationReadiness : VRRenderScaleRetryKind::Backend);
			} else if (terminalInactiveFSRFailure) {
				// The failed FSR allocation remains owned, but a terminal teardown
				// result cannot become safe through another identical frame retry.
				// Retain the truthful failed physical profile and wait for a new
				// explicit request or controller/device reset.
				clearRelatchDelay(true);
				ClearVRFSRRelatchDrainGuard();
				fsrResourceFailureRequestKey =
					BuildFSRResourceLifecycleRequestKey(*this, UpscaleMethod::kFSR);
				const auto failedNativeRestore =
					GetVRLowPeakNativeRestoreProgress();
				AbortVRLowPeakNativeRestoreProgress(
					failedNativeRestore.ownerEpoch,
					relatchEpoch);
				SetVRRenderScaleTransitionState(
					VRRenderScaleTransitionState::WaitingForSafePoint,
					relatchOrigin == VRUpscalingTransitionOrigin::RecoveryRelatch ?
						"native recovery FSR teardown failed" :
						"inactive-target FSR teardown failed");
			} else if (terminalFSRFailure) {
				stopTerminalFSRRelatch("render-target relatch vendor resource teardown");
			} else {
				const auto failedNativeRestore =
					GetVRLowPeakNativeRestoreProgress();
				AbortVRLowPeakNativeRestoreProgress(
					failedNativeRestore.ownerEpoch,
					relatchEpoch);
				clearRelatchDelay(true);
				ClearVRFSRRelatchDrainGuard();
				SetVRRenderScaleTransitionState(
					VRRenderScaleTransitionState::WaitingForSafePoint,
					"render-target relatch DLSS teardown failed");
			}
			if (relatchUpscaleMethod == UpscaleMethod::kDLSS && destroyDLSSResourcesForRelatch)
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, relatchContractGeneration);
			if (vendorResetResult == VRVendorResourceResetResult::Pending &&
				relatchUpscaleMethod == UpscaleMethod::kFSR &&
				!preserveFSRResourcesForRelatch) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, relatchContractGeneration);
			}
			if (!loggedRelatchVendorDefer) {
				if (vendorResetResult == VRVendorResourceResetResult::Pending)
					logger::warn("[VRRenderScale] Render-target relatch deferred because vendor resources are still in use.");
				else
					logger::warn("[VRRenderScale] Render-target relatch stopped after terminal vendor resource teardown failure.");
				loggedRelatchVendorDefer = true;
			}
			return false;
		}
		if (ownedDrainConsumable) {
			ownedRelease.consumed = true;
			// Successful reset consumes the old tickets; the new provider needs its own evidence.
			fidelityFX.CancelFSRRelatchDrain();
			streamline.CancelDLSSRelatchDrain();
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleOwnedReleaseEvent(VRRenderScaleRetryTelemetry::EventType::OwnedReleaseConsumed, ownedRelease, false, "old_provider_tickets_consumed_by_successful_reset");
#endif
		}
		if (preMutationDLSSVendorTeardownAttempt) {
			bool released = false;
			{
				const std::scoped_lock loadingOwnerLock(
					g_vrLoadingMenuGateReconciliationMutex,
					g_vrLoadingTransitionSerialMutex);
				const uint64_t currentLoadingSerial =
					g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
				std::scoped_lock controllerLock(
					vrRenderScaleTransitionControllerMutex);
				auto& recovery =
					vrRenderScaleTransitionController.postLoadRecovery;
				if (recovery.active &&
					recovery.recoveryEpoch == postLoadRecoveryEpoch &&
					recovery.transitionEpoch == relatchEpoch &&
					recovery.loadingSerial == currentLoadingSerial &&
					recovery.timedAttemptConsumed &&
					recovery.timedAttemptInProgress &&
					recovery.vendorTeardownPhase ==
						VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Draining) {
					recovery.vendorTeardownPhase =
						VRVendorRelatchPolicy::PostLoadVendorTeardownPhase::Released;
					released = true;
					++vrRenderScaleTransitionController.revision;
				}
			}
			if (!released) {
				requeueRelatch(
					kVRUpscalingTransitionApplyDelayFrames,
					false,
					VRRenderScaleRetryKind::Other);
				return false;
			}
			logger::warn(
				"[VRRenderScale][PostLoad] Exact-owner DLSS vendor teardown completed; creator allocation remains gated by fresh GPU and system-memory admission. epoch={} recoveryEpoch={}.",
				relatchEpoch,
				postLoadRecoveryEpoch);
			requeueRelatch(
				kVRRenderScalePostLoadSettleRetryFrames,
				false,
				VRRenderScaleRetryKind::Pressure);
			return false;
		}
		if ((lowPeakNativeRestoreRelatch || epochOwnedNativeRestore) &&
			!lowPeakNativeRestoreCleanupCompleted) {
			if (lowPeakNativeRestoreRelatch)
				markLowPeakNativeRestoreVendorDirty();
			if (epochOwnedNativeRestore) {
				if (!CompleteVRLowPeakNativeRestoreVendorTeardown(
						relatchEpoch)) {
					requeueRelatch(kVRUpscalingTransitionApplyDelayFrames, false);
					return false;
				}
			} else {
				vrLowPeakNativeRestoreCleanupActive.store(true, std::memory_order_release);
			}
			if (serviceLowPeakNativeRestoreCleanup())
				return false;
		}
		if (hasSupersedingRapidFSRTransition())
			return deferSupersededRapidFSRRelatch("vendor resource reset", relatchPlan.destroyFSRResources);
		loggedRapidFSRRelatchCoalesce = false;

		if (deferBootLatchCommitUntilNativeTargetsConverge) {
			// Keep the previous reduced presentation contract authoritative while
			// native targets are being recreated. If the engine creator fails or
			// partially mutates its generation, current reduced submissions still
			// take the guarded vendor/stretch path instead of being mislabeled as
			// native. The scoped recreate override below exposes full dimensions
			// to OpenVR and render-target property hooks without dropping this
			// logical latch prematurely.
			relatchRenderScaleActive = false;
			relatchTargetDisplaySize = {
				static_cast<float>(perfMode.trueHMDEyeWidth * 2u),
				static_cast<float>(perfMode.trueHMDEyeHeight)
			};
			relatchTargetEngineSize = relatchTargetDisplaySize;
		} else {
			perfMode.ResetBootLatch();
			perfModeAllowBootLatchCreate.store(true, std::memory_order_release);
			perfMode.EnsureBootLatch(relatchSettings, relatchUpscaleMethod, true, relatchContractGeneration);
			bootContractChanged = true;

			relatchRenderScaleActive = perfMode.IsActive(relatchSettings, relatchUpscaleMethod);
			relatchTargetDisplaySize = perfMode.GetDisplayScreenSize();
			relatchTargetEngineSize = relatchRenderScaleActive ?
			                              perfMode.GetRenderScreenSize() :
			                              relatchTargetDisplaySize;
		}
		const bool relaxedRenderTargetsAlreadySized =
			ClampPositiveDimension(state->screenSize.x) ==
				ClampPositiveDimension(relatchTargetEngineSize.x) &&
			ClampPositiveDimension(state->screenSize.y) ==
				ClampPositiveDimension(relatchTargetEngineSize.y) &&
			(relatchPlan.reusePublishableInactiveRenderTargets ?
					IsVRRenderScalePhysicalTargetProfilePublishable(
						state,
						relatchTargetEngineSize,
						relatchTargetDisplaySize) :
					(DoVRRenderScaleRenderTargetDimensionsMatch(
						 relatchTargetEngineSize,
						 relatchTargetDisplaySize) &&
						IsVRRenderScalePhysicalTargetProfileReusable(
							state,
							relatchTargetEngineSize,
							relatchTargetDisplaySize)));
		const bool renderTargetsAlreadySized =
			relatchPlan.reuseRenderTargets &&
			((relatchPlan.reuseStableRenderTargets ||
				 relatchPlan.reusePublishableInactiveRenderTargets) ?
					relaxedRenderTargetsAlreadySized :
					(AreVRRenderScaleRenderTargetsSizedForDimensions(
						 relatchTargetEngineSize,
						 relatchTargetDisplaySize) &&
						IsVRRenderScalePhysicalTargetProfileReusable(
							state,
							relatchTargetEngineSize,
							relatchTargetDisplaySize)));
		if (relatchPlan.reuseSharedSubmitResources && !renderTargetsAlreadySized) {
			restorePreviousBootContract();
			requeueRelatch(kVRRenderScaleRelatchBusyRetryFrames);
			logger::warn("[VRRenderScale] Stable physical-layout reuse changed before commit; retrying without mutating shared resources.");
			return false;
		}
		const auto rejectEmergencyCreatorBeforePhysicalMutation = [&]() {
			if (bootContractChanged &&
				!renderTargetsRelatched &&
				!physicalMutationBoundaryEntered) {
				restorePreviousBootContract();
			}
			// Vendor teardown precedes the emergency claim. A rejected claim must
			// therefore invalidate the restored/active runtime before retrying;
			// otherwise a logical boot contract could outlive destroyed resources.
			markActiveVendorRuntimeDirtyAfterRelatchFailure();
			ClearSubmitStageVendorResumeStability();
			InvalidateFrameScopedUpscalingState();
			requeueRelatch(
				kVRUpscalingTransitionApplyDelayFrames,
				false);
		};
		if (postMutationEmergencyRecoveryAttempt) {
			if (MarkSubmitStageDeviceLostIfDeviceRemoved(
					"post-mutation emergency creator admission")) {
				return false;
			}
			// Global commit can change between plan construction and the one-shot
			// creator claim. Recheck immediately adjacent to the claim and before
			// either target or vendor allocation path. An unsafe sample requeues
			// without consuming the attempt; the immutable watchdog still bounds it.
			const auto claimSystemCommit =
				QueryVRRenderScaleSystemCommit();
			const auto claimMemoryEvaluation =
				VRVendorRelatchPolicy::EvaluatePostMutationEmergencyMemory({
					.systemCommitValid = claimSystemCommit.valid,
					.currentCommitBytes = claimSystemCommit.usageBytes,
					.commitLimitBytes = claimSystemCommit.limitBytes,
					.estimatedAdditionalBytes =
						relatchPlan.estimatedAdditionalBytes,
					.projectionMultiplier =
						relatchPlan.emergencySystemCommitProjectionMultiplier,
					.minimumProjectedAdditionalBytes =
						relatchPlan.emergencySystemCommitMinimumProjectionBytes,
					.reserveBytes =
						relatchPlan.emergencySystemCommitReserveBytes,
				});
			if (!claimMemoryEvaluation.safe) {
				if (!vrRenderScaleEmergencyClaimCommitRejectionLogged.exchange(
						true,
						std::memory_order_acq_rel)) {
					logger::warn(
						"[VRRenderScale][PostLoad] Emergency creator claim-time commit recheck rejected the immutable plan without consuming its one-shot. epoch={} sampleValid={} projectionValid={} currentCommit={} MiB estimatedAdditional={} MiB multiplier={} minimumProjection={} MiB projectedAdditional={} MiB projectedCommit={} MiB admissionLimit={} MiB reserve={} MiB.",
						postMutationEmergencyAttemptEpoch,
						BoolText(claimSystemCommit.valid),
						BoolText(claimMemoryEvaluation.projectionValid),
						claimSystemCommit.usageBytes / kVRRenderScaleMiB,
						relatchPlan.estimatedAdditionalBytes / kVRRenderScaleMiB,
						relatchPlan.emergencySystemCommitProjectionMultiplier,
						relatchPlan.emergencySystemCommitMinimumProjectionBytes /
							kVRRenderScaleMiB,
						claimMemoryEvaluation.projectedAdditionalBytes /
							kVRRenderScaleMiB,
						claimMemoryEvaluation.projectedCommitBytes /
							kVRRenderScaleMiB,
						claimMemoryEvaluation.admissionLimitBytes /
							kVRRenderScaleMiB,
						relatchPlan.emergencySystemCommitReserveBytes /
							kVRRenderScaleMiB);
				}
				rejectEmergencyCreatorBeforePhysicalMutation();
				return false;
			}
			if (!TryClaimVRRenderScalePostMutationEmergencyAttempt(
					postMutationEmergencyAttemptEpoch,
					postLoadRecoveryEpoch)) {
				rejectEmergencyCreatorBeforePhysicalMutation();
				return false;
			}
			logger::warn(
				"[VRRenderScale][PostLoad] Entering the single post-mutation emergency creator attempt epoch={} recoveryEpoch={} mutationEpoch={} claimCurrentCommit={} MiB estimatedAdditional={} MiB multiplier={} minimumProjection={} MiB projectedAdditional={} MiB projectedCommit={} MiB admissionLimit={} MiB reserve={} MiB.",
				relatchEpoch,
				postLoadRecoveryEpoch,
				postMutationEmergencyAttemptEpoch,
				claimSystemCommit.usageBytes / kVRRenderScaleMiB,
				relatchPlan.estimatedAdditionalBytes / kVRRenderScaleMiB,
				relatchPlan.emergencySystemCommitProjectionMultiplier,
				relatchPlan.emergencySystemCommitMinimumProjectionBytes /
					kVRRenderScaleMiB,
				claimMemoryEvaluation.projectedAdditionalBytes /
					kVRRenderScaleMiB,
				claimMemoryEvaluation.projectedCommitBytes /
					kVRRenderScaleMiB,
				claimMemoryEvaluation.admissionLimitBytes /
					kVRRenderScaleMiB,
				relatchPlan.emergencySystemCommitReserveBytes /
					kVRRenderScaleMiB);
		}
		if (renderTargetsAlreadySized) {
			state->screenSize = relatchTargetEngineSize;
			renderTargetsRelatched = true;
			reconciledPhysicalMutation = true;
			logger::debug(
				"[VRRenderScale] Skipped D3D render-target recreate; existing render targets already match {}x{} -> {}x{}.",
				ClampPositiveDimension(relatchTargetEngineSize.x),
				ClampPositiveDimension(relatchTargetEngineSize.y),
				ClampPositiveDimension(relatchTargetDisplaySize.x),
				ClampPositiveDimension(relatchTargetDisplaySize.y));
		} else {
			const bool postLoadRelatch =
				relatchOrigin == VRUpscalingTransitionOrigin::PostLoadSync ||
				IsVRRenderScaleRecoveryOrigin(relatchOrigin) ||
				postLoadRecoveryEpoch != 0;
			auto trimReason = VRRenderScaleMemoryTrimReason::None;
			if (!rc94PostLoadDoorRelatch) {
				trimReason =
					postLoadRelatch                                         ? VRRenderScaleMemoryTrimReason::PostLoad :
					lowPeakNativeRestoreRelatch                             ? VRRenderScaleMemoryTrimReason::NativeRestore :
					(pressureMemoryRelief || pressureTrimCompletedForEpoch) ? VRRenderScaleMemoryTrimReason::Pressure :
					memoryReliefActiveForRelatch                            ? VRRenderScaleMemoryTrimReason::RapidRelatch :
																			  VRRenderScaleMemoryTrimReason::None;
			}
			const bool releasedDeferredTargetsForRelief =
				(memoryReliefActiveForRelatch || lowPeakNativeRestoreRelatch) &&
				globals::deferred;
			bool engineTargetsRecreated = false;
			const uint64_t resourcePublicationGenerationBeforeRecreate =
				state->GetCompletedRenderTargetResourcePublicationGeneration();
			VREngineTargetGenerationSnapshot engineTargetSnapshot{};
			VREngineTargetGenerationDelta engineTargetDelta{};
			VREngineTargetRecreateCheckpointContext engineTargetCheckpoint{
				.upscaling = this,
				.snapshot = std::addressof(engineTargetSnapshot),
				.delta = std::addressof(engineTargetDelta),
				.transitionEpoch = relatchEpoch,
				.recoveryEpoch = postLoadRecoveryEpoch,
				.trimReason = trimReason,
				.releaseDeferredTargetsForRelief =
					releasedDeferredTargetsForRelief
			};
			bool commonTargetOfferRecorded = false;
			auto recordCommonTargetOffer = [&]() {
				if (commonTargetOfferRecorded)
					return;
				commonTargetOfferRecorded = true;
				RecordVRRenderScaleCommonTargetResidencyDrain(
					relatchEpoch,
					trimReason,
					engineTargetCheckpoint.offer);
			};
			auto queueEngineTargetRetirement = [&]() {
				if (!engineTargetCheckpoint.reconciled)
					return;
				if (ownedRelease.consumed) {
					ownedRelease.engine.recreated = true;
					ownedRelease.engine.reconciled = engineTargetCheckpoint.generationComplete &&
					                                 engineTargetCheckpoint.recoverySetupCompleted && !engineTargetCheckpoint.poisonTrackingFailed &&
					                                 engineTargetCheckpoint.reclaim.unsafeMask == 0;
					ownedRelease.engine.supported = engineTargetDelta.supported;
					ownedRelease.engine.issuedReferenceCount = static_cast<uint32_t>(std::min<size_t>(engineTargetDelta.resources.size(), UINT32_MAX));
					ownedRelease.engine.capturedPointerCount = engineTargetDelta.capturedPointerCount;
					ownedRelease.engine.provenPointerCount = engineTargetDelta.provenPointerCount;
					ownedRelease.engine.replacedPointerCount = engineTargetDelta.replacedPointerCount;
					ownedRelease.engine.retainedUnprovenPointerCount = engineTargetDelta.retainedUnprovenPointerCount;
					ownedRelease.engine.restoredPointerCount = engineTargetDelta.restoredPointerCount;
					ownedRelease.engine.poisonReferenceCount = engineTargetDelta.poisonReferenceCount;
				}

				QueueVREngineTargetRetirement(
					relatchEpoch,
					engineTargetDelta.supported,
					engineTargetDelta.capturedPointerCount,
					engineTargetDelta.aliasedPointerCount,
					engineTargetDelta.provenPointerCount,
					engineTargetDelta.retainedUnprovenPointerCount,
					engineTargetDelta.replacedPointerCount,
					engineTargetDelta.poisonReferenceCount,
					engineTargetDelta.restoredPointerCount,
					std::move(engineTargetDelta.resources));
			};
			auto terminateUnsafeReclaim = [&]() {
				const bool reclaimCallFailed =
					engineTargetCheckpoint.reclaim.requestedCount != 0 &&
					FAILED(engineTargetCheckpoint.reclaim.result);
				const bool unsafeContents =
					engineTargetCheckpoint.reclaim.unsafeMask != 0;
				if (!reclaimCallFailed &&
					!engineTargetCheckpoint.poisonTrackingFailed &&
					!unsafeContents) {
					return;
				}
				const HRESULT terminalResult = reclaimCallFailed ?
				                                   engineTargetCheckpoint.reclaim.result :
				                               engineTargetCheckpoint.poisonTrackingFailed ?
				                                   E_OUTOFMEMORY :
				                               engineTargetCheckpoint.reclaim.notCommittedCount != 0 ?
				                                   E_OUTOFMEMORY :
				                                   E_FAIL;
				const char* terminalCause = reclaimCallFailed ?
				                                "DXGI offered-resource reclaim failed" :
				                            engineTargetCheckpoint.poisonTrackingFailed ?
				                                "DXGI discarded-resource poison tracking failed" :
				                            engineTargetCheckpoint.reclaim.notCommittedCount != 0 ?
				                                "DXGI offered resource was not committed after recreation" :
				                                "DXGI offered resource was discarded after recreation";
				ForceVRRenderScaleTerminalFailure(
					terminalResult,
					S_OK,
					relatchEpoch,
					terminalCause,
					"VR render-target recreation checkpoint");
			};
			try {
				bool previousNativeRecreateOverride = false;
				if (deferBootLatchCommitUntilNativeTargetsConverge) {
					previousNativeRecreateOverride =
						g_vrNativeRenderTargetRecreateOverrideActive;
					g_vrNativeRenderTargetRecreateOverrideActive = true;
				}
				auto restoreNativeRecreateOverride = ScopeExit([&]() {
					if (deferBootLatchCommitUntilNativeTargetsConverge) {
						g_vrNativeRenderTargetRecreateOverrideActive =
							previousNativeRecreateOverride;
					}
				});
				engineTargetCheckpoint.recoverySetupCompleted =
					Hooks::RecreateRenderTargetsForVRRenderScale(
						CaptureVREngineTargetGenerationPreparation,
						MarkVREngineTargetGenerationMutationEntered,
						ReconcileVREngineTargetGenerationCheckpoint,
						std::addressof(engineTargetCheckpoint),
						std::addressof(engineTargetCreateEntered));
				engineTargetCheckpoint.ReleaseLoadingBoundaryOwnership();
				physicalMutationBoundaryEntered =
					physicalMutationBoundaryEntered ||
					engineTargetCheckpoint.physicalBoundaryEntered;
				if (engineTargetCheckpoint.physicalBoundaryEntered &&
					engineTargetCheckpoint.reached) {
					(void)RecordVRRenderScalePostMutationProgress(
						relatchEpoch,
						VRVendorRelatchPolicy::PostMutationProgressPhase::TableChanged);
				}
				engineTargetsRecreated =
					engineTargetCheckpoint.recoverySetupCompleted &&
					engineTargetCheckpoint.generationComplete &&
					state->GetCompletedRenderTargetResourcePublicationGeneration() >
						resourcePublicationGenerationBeforeRecreate;
			} catch (...) {
				engineTargetCheckpoint.ReleaseLoadingBoundaryOwnership();
				physicalMutationBoundaryEntered =
					physicalMutationBoundaryEntered ||
					engineTargetCheckpoint.physicalBoundaryEntered;
				if (engineTargetCheckpoint.physicalBoundaryEntered &&
					engineTargetCheckpoint.reached) {
					(void)RecordVRRenderScalePostMutationProgress(
						relatchEpoch,
						VRVendorRelatchPolicy::PostMutationProgressPhase::TableChanged);
				}
				// The Hook invokes the checkpoint under the unique target-table lock
				// on both success and exception. Resolve every unsafe reclaim before
				// logging, telemetry, or retirement bookkeeping can throw and route
				// this transaction into the generic retry handler.
				terminateUnsafeReclaim();
				if (physicalMutationBoundaryEntered) {
					logger::error(
						"[VRRenderScale] Native render-target creator threw after entry; preserving exact recovery ownership instead of inferring terminal table corruption. epoch={} reconciled={} replacedPointers={}.",
						relatchEpoch,
						BoolText(engineTargetCheckpoint.reconciled),
						engineTargetDelta.replacedPointerCount);
				}
				recordCommonTargetOffer();
				// The original recreation runs before CSX reinitialization and can
				// therefore have partially replaced slots before an exception.
				// Unless the post-create checkpoint reconciled completely, none
				// of those mutations has sufficiently precise provenance.
				if (!engineTargetCheckpoint.reconciled)
					InvalidateVREngineTargetOwnershipProvenance();
				queueEngineTargetRetirement();
				throw;
			}
			// DISCARDED/NOT_COMMITTED contents cannot be repaired by CSX setup,
			// and State::Draw has no render-suppression contract while a second
			// native generation is attempted. Terminate synchronously rather than
			// expose an unsafe table or turn this into a retry loop.
			terminateUnsafeReclaim();
			recordCommonTargetOffer();
			queueEngineTargetRetirement();
			if (engineTargetsRecreated) {
				reconciledPhysicalMutation = true;
				(void)RecordVRRenderScalePostMutationProgress(
					relatchEpoch,
					VRVendorRelatchPolicy::PostMutationProgressPhase::EngineTargetsReconciled);
			}
			if (!engineTargetsRecreated) {
				if (bootContractChanged &&
					!renderTargetsRelatched &&
					!physicalMutationBoundaryEntered) {
					restorePreviousBootContract();
				} else if (physicalMutationBoundaryEntered) {
					markActiveVendorRuntimeDirtyAfterRelatchFailure();
					ClearSubmitStageVendorResumeStability();
					InvalidateFrameScopedUpscalingState();
				}
				if (timedPostLoadRecoveryAttempt &&
					!physicalMutationBoundaryEntered) {
					return retainStableContractAfterExpiredPostLoadRecovery(
						"deadline attempt could not recreate render targets before mutation");
				}
				requeueRelatch(kVRRenderScaleRelatchBusyRetryFrames);
				if (!loggedRelatchD3DDefer) {
					logger::warn("[VRRenderScale] Render-target relatch could not run; will retry.");
					loggedRelatchD3DDefer = true;
				}
				return false;
			}
			renderTargetsRelatched = true;
			if (trimReason != VRRenderScaleMemoryTrimReason::None) {
				ArmVRRenderScaleMemoryTrim(relatchEpoch, trimReason);
			}
		}
		if (!isRelatchPhysicalProfilePublishable())
			return deferUnpublishablePhysicalProfile("after render-target recreation");
		if (!isRelatchEpochStillOwned()) {
			markActiveVendorRuntimeDirtyAfterRelatchFailure();
			ClearSubmitStageVendorResumeStability();
			InvalidateFrameScopedUpscalingState();
			return false;
		}
		if (deferBootLatchCommitUntilNativeTargetsConverge) {
			// The full native generation and this epoch are now both proven. Only
			// at this point may presentation stop treating reduced input as owned
			// by the previous active contract.
			ArmVRNativeRestorePresentationGuard(relatchEpoch);
			perfMode.ResetBootLatch();
			perfModeAllowBootLatchCreate.store(true, std::memory_order_release);
			perfMode.EnsureBootLatch(
				relatchSettings,
				relatchUpscaleMethod,
				true,
				relatchContractGeneration);
			bootContractChanged = true;
			if (perfMode.IsActive(relatchSettings, relatchUpscaleMethod)) {
				// Physical targets are already native. Keep the logical latch
				// inactive and the presentation guard armed until the retried
				// target gets its own complete physical handoff.
				perfMode.ResetBootLatch();
				perfModeAllowBootLatchCreate.store(
					true,
					std::memory_order_release);
				requeueRelatch(
					kVRRenderScaleRelatchBusyRetryFrames,
					false,
					VRRenderScaleRetryKind::Other);
				logger::warn(
					"[VRRenderScale] Native target generation converged but the target settings no longer resolve inactive; retrying without publishing the stale native contract.");
				return false;
			}
		}

		if (relatchPlan.reuseSharedSubmitResources || relatchPlan.preserveCompatibleFSRIntermediates)
			vrIntermediateTextureGeneration = relatchContractGeneration;
		if (relatchPlan.recreateFSRResources)
			RefreshRuntimeResolutionState();
		// Render Scale-off Native AA/DLAA is still a live 1:1 vendor
		// evaluation. Preserve RC173's provider contract for both physical target
		// layouts; only submit-stage ownership depends on Render Scale activity.
		const bool warmTargetRuntimeReadyForRebind =
			targetUsesVendorEvaluation &&
			relatchPlan.reuseWarmTargetRuntime &&
			relatchPlan.reuseSharedSubmitResources &&
			AreCommonVendorTexturesReady(relatchUpscaleMethod);
		VRVendorResourceResetResult vendorRecreateResult = VRVendorResourceResetResult::Ready;
		if (warmTargetRuntimeReadyForRebind) {
			if (relatchUpscaleMethod == UpscaleMethod::kFSR && !areFSRResourcesCompatibleForRelatch())
				vendorRecreateResult = VRVendorResourceResetResult::Failed;
			else
				MarkVendorRuntimeResourcesReady(relatchUpscaleMethod, relatchContractGeneration);
		} else if (targetUsesVendorEvaluation) {
			vendorRecreateResult = RecreateVendorRuntimeResources(
				relatchUpscaleMethod,
				relatchUpscaleMethod != UpscaleMethod::kFSR || relatchPlan.recreateFSRResources);
		}
		const bool targetRequiresFSRCompatibility =
			VRVendorRelatchPolicy::RequiresFSRCompatibility(
				relatchUpscaleMethod == UpscaleMethod::kFSR);
		if (targetRequiresFSRCompatibility &&
			vendorRecreateResult == VRVendorResourceResetResult::Ready &&
			!areFSRResourcesCompatibleForRelatch()) {
			vendorRecreateResult = VRVendorResourceResetResult::Failed;
		}
		if (targetUsesVendorEvaluation &&
			vendorRecreateResult != VRVendorResourceResetResult::Ready) {
			if (vendorRecreateResult == VRVendorResourceResetResult::Pending)
				MarkVendorRuntimeResourcesDirty(relatchUpscaleMethod, relatchContractGeneration);
			InvalidateFrameScopedUpscalingState();
			ClearSubmitStageVendorResumeStability();
			if (vendorRecreateResult == VRVendorResourceResetResult::Pending) {
				requeueRelatch(lifecyclePollRetryFrames, false, VRRenderScaleRetryKind::Backend);
			} else {
				recoverTerminalVendorRelatchAfterTargetMutation(
					relatchUpscaleMethod,
					"render-target relatch vendor recreate",
					targetResourceProfile);
			}
			return false;
		}
		const bool fsrResourcesRecreatedDuringRelatch =
			relatchPlan.recreateFSRResources &&
			vendorRecreateResult == VRVendorResourceResetResult::Ready &&
			areFSRResourcesCompatibleForRelatch();
		const bool fsrRelatchNeedsDeferredReset =
			VRVendorRelatchPolicy::NeedsDeferredFSRReset(
				relatchUpscaleMethod == UpscaleMethod::kFSR,
				relatchPlan.preserveFSRResources,
				fsrResourcesRecreatedDuringRelatch);
		if (relatchPlan.recreateFSRResources && !fsrResourcesRecreatedDuringRelatch) {
			logger::warn("[VRRenderScale] Render-target relatch could not recreate FSR resources immediately; scheduling deferred rebuild.");
			if (missingCompatibleFSRResourcesForTargetRelatch) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, relatchContractGeneration);
				InvalidateFrameScopedUpscalingState();
				ClearSubmitStageVendorResumeStability();
				requeueRelatch(kVRRenderScaleRelatchBusyRetryFrames);
				return false;
			}
		}
		if (relatchUpscaleMethod == UpscaleMethod::kFSR && emitDiagLogs) {
			logger::debug(
				"[VRRenderScale][Diag] FSR relatch recreate result forceRecreate={} compatibleReuse={} preservedIntermediates={} immediateRecreate={} recreated={} deferredReset={} targetRender={}x{} targetDisplay={}x{}",
				BoolText(forceFSRResourceRecreateForRelatch),
				BoolText(relatchPlan.reuseCompatibleFSRResources),
				BoolText(relatchPlan.preserveCompatibleFSRIntermediates),
				BoolText(relatchPlan.recreateFSRResources),
				BoolText(fsrResourcesRecreatedDuringRelatch),
				BoolText(fsrRelatchNeedsDeferredReset),
				ClampPositiveDimension(relatchTargetEngineSize.x),
				ClampPositiveDimension(relatchTargetEngineSize.y),
				ClampPositiveDimension(relatchTargetDisplaySize.x),
				ClampPositiveDimension(relatchTargetDisplaySize.y));
		}

		if (relatchUpscaleMethod == UpscaleMethod::kDLSS) {
			pendingDLSSHistoryReset.store(true, std::memory_order_release);
			MarkVendorRuntimeResourcesReady(UpscaleMethod::kDLSS, relatchContractGeneration);
			ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
			vrDLSSSettingsRelatched.store(true, std::memory_order_release);
		} else if (relatchUpscaleMethod == UpscaleMethod::kFSR) {
			if (fsrRelatchNeedsDeferredReset)
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, relatchContractGeneration);
			else {
#ifdef DEVBENCH_BRIDGE_ENABLED
				VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
					relatchEpoch,
					VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
						ProviderActivation,
					static_cast<uint32_t>(UpscaleMethod::kFSR));
#endif
				MarkVendorRuntimeResourcesReady(UpscaleMethod::kFSR, relatchContractGeneration);
			}
			ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
			pendingDLSSHistoryReset.store(false, std::memory_order_release);
			vrDLSSSettingsRelatched.store(false, std::memory_order_release);
			if (relatchPlan.preserveFSRResources || fsrResourcesRecreatedDuringRelatch)
				RequestHistoryReset();
		} else {
			ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
			pendingDLSSHistoryReset.store(false, std::memory_order_release);
			ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
			vrDLSSSettingsRelatched.store(false, std::memory_order_release);
		}
		if (!relatchPlan.recreateFSRResources)
			RefreshRuntimeResolutionState();
		RecordVRRenderScaleRelatch(
			relatchSignature,
			previousRenderScaleActive,
			previousRelatchMethod,
			relatchOrigin,
			state->frameCount);
		completedLowPeakNativeRestore = lowPeakNativeRestoreRelatch;
	} catch (const std::exception& e) {
		if (bootContractChanged &&
			!renderTargetsRelatched &&
			!physicalMutationBoundaryEntered) {
			restorePreviousBootContract();
		}
		if (bootContractChanged || physicalMutationBoundaryEntered)
			markActiveVendorRuntimeDirtyAfterRelatchFailure();
		if (physicalMutationBoundaryEntered) {
			ClearSubmitStageVendorResumeStability();
			InvalidateFrameScopedUpscalingState();
		}
		const bool outOfMemory = IsOutOfMemoryException(e);
		const bool deviceLost = MarkSubmitStageDeviceLostIfNeeded(e, "render-target relatch");
		if (reconciledPhysicalMutation &&
			!deviceLost &&
			IsVendorUpscalingMethod(relatchUpscaleMethod) &&
			targetResourceProfile.valid) {
			RecordVRRenderScaleTransitionFailure(
				outOfMemory ? VRRenderScaleFailureKind::OutOfMemory : VRRenderScaleFailureKind::Unknown);
			recoverTerminalVendorRelatchAfterTargetMutation(
				relatchUpscaleMethod,
				"render-target relatch provider exception after target mutation",
				targetResourceProfile);
			logger::error(
				"[VRRenderScale] {} relatch failed after reconciled target mutation; queued provider-neutral native recovery: {}",
				magic_enum::enum_name(relatchUpscaleMethod),
				e.what());
			return false;
		}
		if (timedPostLoadRecoveryAttempt &&
			!physicalMutationBoundaryEntered &&
			!deviceLost) {
			RecordVRRenderScaleTransitionFailure(
				outOfMemory ? VRRenderScaleFailureKind::OutOfMemory : VRRenderScaleFailureKind::Unknown);
			logger::error(
				"[VRRenderScale][PostLoad] Deadline attempt failed before render-target mutation: {}",
				e.what());
			return retainStableContractAfterExpiredPostLoadRecovery(
				"deadline attempt threw before mutation");
		}
		if (!deviceLost) {
			RecordVRRenderScaleTransitionFailure(
				outOfMemory ? VRRenderScaleFailureKind::OutOfMemory : VRRenderScaleFailureKind::Unknown);
			const uint32_t retryFrames = outOfMemory ?
			                                 kVRRenderScaleRelatchD3DFailureRetryFrames :
			                                 kVRRenderScaleRelatchBusyRetryFrames;
			requeueRelatch(retryFrames);
		} else {
			ClearAllVRLowPeakNativeRestoreProgress();
			clearRelatchDelay(true);
			clearRelatchRetryLogs();
			ResetVRRenderScaleTransitionController("render-target relatch device lost");
		}
		logger::error("[VRRenderScale] Render-target relatch failed: {}", e.what());
		return false;
	} catch (...) {
		if (bootContractChanged &&
			!renderTargetsRelatched &&
			!physicalMutationBoundaryEntered) {
			restorePreviousBootContract();
		}
		if (bootContractChanged || physicalMutationBoundaryEntered)
			markActiveVendorRuntimeDirtyAfterRelatchFailure();
		if (physicalMutationBoundaryEntered) {
			ClearSubmitStageVendorResumeStability();
			InvalidateFrameScopedUpscalingState();
		}
		const bool deviceLost =
			MarkSubmitStageDeviceLostIfDeviceRemoved("render-target relatch");
		if (reconciledPhysicalMutation &&
			!deviceLost &&
			IsVendorUpscalingMethod(relatchUpscaleMethod) &&
			targetResourceProfile.valid) {
			RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind::Unknown);
			recoverTerminalVendorRelatchAfterTargetMutation(
				relatchUpscaleMethod,
				"render-target relatch unknown provider exception after target mutation",
				targetResourceProfile);
			logger::error(
				"[VRRenderScale] {} relatch failed with an unknown exception after reconciled target mutation; queued provider-neutral native recovery.",
				magic_enum::enum_name(relatchUpscaleMethod));
			return false;
		}
		if (timedPostLoadRecoveryAttempt &&
			!physicalMutationBoundaryEntered &&
			!deviceLost) {
			RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind::Unknown);
			logger::error(
				"[VRRenderScale][PostLoad] Deadline attempt failed with an unknown exception before render-target mutation.");
			return retainStableContractAfterExpiredPostLoadRecovery(
				"deadline attempt threw before mutation");
		}
		if (!deviceLost) {
			RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind::Unknown);
			requeueRelatch(kVRRenderScaleRelatchBusyRetryFrames);
		} else {
			ClearAllVRLowPeakNativeRestoreProgress();
			clearRelatchDelay(true);
			clearRelatchRetryLogs();
			ResetVRRenderScaleTransitionController("render-target relatch device removed");
		}
		logger::error("[VRRenderScale] Render-target relatch failed with an unknown exception");
		return false;
	}

	if (!isRelatchPhysicalProfilePublishable())
		return deferUnpublishablePhysicalProfile("before contract publication");

	vrRenderScaleResourceTrackingSyncPending.store(true, std::memory_order_release);
	ClearVRFSRRelatchDrainGuard();
	ClearSubmitStageBoundsFallbackWatchdog();
	ClearSubmitStageFoveatedVendorRetryBackoff();
	const bool ownsNativePresentationGuard =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire) == relatchEpoch;
	const auto presentationStabilization =
		VRVendorRelatchPolicy::SelectPresentationStabilization({
			.renderScaleActive = relatchRenderScaleActive,
			.vendorMethod =
				IsVendorUpscalingMethod(relatchUpscaleMethod),
			.nativeTargetConvergenceDeferred =
				deferBootLatchCommitUntilNativeTargetsConverge,
			.nativeGuardOwned = ownsNativePresentationGuard,
		});
	const bool requiresVendorSubmitStageStabilization =
		presentationStabilization.vendorSubmitStage;
	const bool requiresNativePresentationStabilization =
		presentationStabilization.nativePresentation;
	const bool requiresSubmitStageStabilization =
		presentationStabilization.RequiresProof();
	if (requiresNativePresentationStabilization &&
		!ownsNativePresentationGuard) {
		ArmVRNativeRestorePresentationGuard(relatchEpoch);
	}
	if (!publishAppliedAndClearQueue(requiresSubmitStageStabilization)) {
		markActiveVendorRuntimeDirtyAfterRelatchFailure();
		ClearSubmitStageVendorResumeStability();
		InvalidateFrameScopedUpscalingState();
		requeueRelatch(
			kVRUpscalingTransitionApplyDelayFrames,
			false);
		return false;
	}
	if (vrStartupRenderScaleDirectHandoffActive.load(std::memory_order_acquire)) {
		const auto startupDesiredProfile = GetPendingVRRenderScaleDesiredProfile();
		const bool startupRenderScaleContractConverged =
			relatchRenderScaleActive &&
			IsVRRenderScaleDesiredProfilePhysicallyConverged(startupDesiredProfile);
		if (startupRenderScaleContractConverged &&
			vrStartupRenderScaleDirectHandoffActive.exchange(
				false,
				std::memory_order_acq_rel)) {
			vrStartupRenderScaleBootSizingRecognized.store(
				false,
				std::memory_order_release);
			logger::debug(
				"[Upscaling] Published the initial physical Render Scale contract; released startup vendor suppression while the compositor hold continues through coherent stereo presentation.");
		}
	}
	const auto mutationAtPublication =
		GetVRRenderScalePhysicalMutationSnapshot();
	if (mutationAtPublication.epoch != 0) {
		(void)RecordVRRenderScalePostMutationProgress(
			mutationAtPublication.serializationEpoch,
			VRVendorRelatchPolicy::PostMutationProgressPhase::ContractPublished);
		// The unresolved physical marker clears at coherent contract publication.
		// Its serialization owner and compositor hold continue through exact stereo
		// presentation or the bounded terminal chain; a later creator publishes a
		// fresh physical marker without renewing that chain's clock.
		(void)ClearVRRenderScalePhysicalMutation(
			mutationAtPublication.epoch);
	}
	if (requiresSubmitStageStabilization) {
		(void)RecordVRRenderScalePostMutationProgress(
			relatchEpoch,
			VRVendorRelatchPolicy::PostMutationProgressPhase::PresentationStabilizing);
	}
	if (postMutationEmergencyRecoveryAttempt) {
		(void)TryArmVRRenderScalePostMutationPresentationGrace(
			relatchEpoch,
			true);
	}
	if (!requiresSubmitStageStabilization)
		(void)TryRetireVRRenderScalePostMutationSerialization(relatchEpoch);
	ClearOwnedVRLowPeakNativeRestoreProgress(relatchEpoch);
	if (requiresVendorSubmitStageStabilization) {
		VRRenderScaleTransitionMetrics attemptMetrics{};
		{
			const std::scoped_lock controllerLock(
				vrRenderScaleTransitionControllerMutex);
			attemptMetrics =
				vrRenderScaleTransitionController.metrics.current;
		}
		ownedRelease.method = relatchUpscaleMethod;
		ownedRelease.qualityMode = relatchSettings.qualityMode;
		ownedRelease.targetPrepared = true;
		ownedRelease.targetFSRRevision = fidelityFX.GetFSRRelatchDrainRevision();
		ownedRelease.targetDLSSRevision = streamline.dlssRelatchDrainProof.ProviderRevision();
		ownedRelease.targetRuntimeFence = fidelityFX.GetFSRRelatchRuntimeFence();
		ownedRelease.targetRuntimeQueue = dx12SwapChain.commandQueue;
		ownedRelease.inputWidth = targetResourceProfile.renderEyeWidth;
		ownedRelease.inputHeight = targetResourceProfile.renderEyeHeight;
		ownedRelease.outputWidth = perfMode.trueHMDEyeWidth;
		ownedRelease.outputHeight = perfMode.trueHMDEyeHeight;
		ownedRelease.fsr4RuntimeEnable = relatchSettings.fsr4RuntimeEnable;
		ownedRelease.publishedHistory = GetOwnedReleaseRetryHistory(attemptMetrics);
		ownedRelease.ownedRetirementSerial = vrIntermediateRetirementLastIssuedSerial.load(std::memory_order_acquire);
		if (retiredVRIntermediateTextures.size() > ownedRelease.intermediates.size()) {
			ownedRelease.consumed = false;
		} else {
			for (const auto& retired : retiredVRIntermediateTextures)
				ownedRelease.intermediates[ownedRelease.intermediateCount++] = { retired.transitionEpoch, retired.contractGeneration, retired.retirementSerial };
		}
		const bool ownedProofDrivenRelease = immutableSettingsRelatch && postLoadRecoveryEpoch == 0 &&
		                                     !providerNeutralNativeRecoveryRequested && !postMutationEmergencyRecoveryAttempt &&
		                                     !presentationDeadlineFallbackRequested && CanUseVRRenderScaleOwnedRelease(ownedRelease);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (ownedRelease.drain.epoch != 0) {
			RecordVRRenderScaleOwnedReleaseEvent(VRRenderScaleRetryTelemetry::EventType::OwnedTargetPublished, ownedRelease, false, "exact_target_physically_published");
			RecordVRRenderScaleOwnedReleaseEvent(VRRenderScaleRetryTelemetry::EventType::OwnedReleaseEligibility, ownedRelease, ownedProofDrivenRelease,
				ownedProofDrivenRelease ? "owned_completion_preserves_stereo_proof_release" : "owned_completion_insufficient_conservative_guard");
		}
#endif
		const bool proofDrivenSettingsRelease = ownedProofDrivenRelease ||
		                                        VRVendorRelatchPolicy::CanUseProofDrivenPromotion({
													.immutableSettingsTransition = immutableSettingsRelatch,
													.exactAttemptMetrics =
														attemptMetrics.valid &&
														attemptMetrics.transitionEpoch == relatchEpoch,
													.retries = attemptMetrics.retries,
													.readinessDeferrals = attemptMetrics.readinessDeferrals,
													.failures = attemptMetrics.failures,
													.recoveryOwned = postLoadRecoveryEpoch != 0,
													.providerNeutralRecovery =
														providerNeutralNativeRecoveryRequested,
													.emergencyRecovery = postMutationEmergencyRecoveryAttempt,
													.presentationDeadlineFallback =
														presentationDeadlineFallbackRequested,
												});
		ArmSubmitStageVendorResumeCooldown(
			std::max(state->frameCount, 1u),
			proofDrivenSettingsRelease,
			ownedProofDrivenRelease ? &ownedRelease : nullptr);
		uint64_t expectedGuardEpoch = relatchEpoch;
		if (vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
				expectedGuardEpoch,
				0,
				std::memory_order_acq_rel,
				std::memory_order_acquire)) {
			ClearVRNativeRestorePresentationWatchdog();
		}
	} else {
		ClearSubmitStageVendorResumeCooldown();
		if (!requiresNativePresentationStabilization) {
			CompleteVRRenderScaleInfoTransition(
				relatchEpoch,
				"render-target relatch",
				relatchRenderScaleActive,
				relatchUpscaleMethod,
				relatchTargetDisplaySize,
				relatchTargetEngineSize);
		}
	}
	if (requiresSubmitStageStabilization &&
		(rc94PostLoadDoorRelatch || postLoadRecoveryEpoch != 0)) {
		DeferVRRenderScalePostLoadRecoveryUntilStable(
			postLoadRecoveryEpoch,
			relatchEpoch);
	} else if (rc94PostLoadDoorRelatch && completedLowPeakNativeRestore) {
		CompleteVRRenderScalePostLoadRecovery(postLoadRecoveryEpoch, relatchEpoch);
	} else if (rc94PostLoadDoorRelatch) {
		DeferVRRenderScalePostLoadRecoveryUntilStable(postLoadRecoveryEpoch, relatchEpoch);
	} else if (postLoadRecoveryEpoch != 0) {
		CompleteVRRenderScalePostLoadRecovery(postLoadRecoveryEpoch, relatchEpoch);
	}
	clearRelatchRetryLogs();
	if (emitDiagLogs) {
		logger::debug(
			"[VRRenderScale][Diag] Applied render-target relatch method={} active={} render={}x{} display={}x{} pendingDLSS={} pendingFSR={} fsrResources={}",
			magic_enum::enum_name(relatchUpscaleMethod),
			BoolText(relatchRenderScaleActive),
			ClampPositiveDimension(relatchTargetEngineSize.x),
			ClampPositiveDimension(relatchTargetEngineSize.y),
			ClampPositiveDimension(relatchTargetDisplaySize.x),
			ClampPositiveDimension(relatchTargetDisplaySize.y),
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			BoolText(fidelityFX.HasFSRResources()));
	}
	return true;
}

void Upscaling::MarkVRFpsStabilizerDoorRelatchQueued(uint32_t minimumDelay)
{
	const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
	// Replace stale queue timing without shortening the caller's safety backoff.
	pendingPerfModeRenderTargetRecreateDelayFrames.store(0, std::memory_order_release);
	MarkPerfModeRenderTargetRecreateQueued(std::max(kVRUpscalingTransitionApplyDelayFrames, minimumDelay));
}
