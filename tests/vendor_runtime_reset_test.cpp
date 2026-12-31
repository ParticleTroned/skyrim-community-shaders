#include "Features/Upscaling/FSRHostLifecyclePolicy.h"

#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <optional>
#include <stdexcept>

namespace globals::game
{
}
namespace FSRColorContractPolicy
{
	enum class ReplacementState
	{
		None,
		Pending,
		Ready
	};
}
namespace FidelityFX
{
	enum class LifecycleResult
	{
		Ready,
		Pending,
		Failed
	};
}

// Exercise the production admission and lifecycle helpers without vendor teardown.
struct Upscaling
{
	enum class UpscaleMethod
	{
		kDLSS,
		kFSR,
		kTAA,
		kNONE
	};
	enum class VRVendorRuntimeLifecyclePhase
	{
		Ready,
		Failed
	};
	enum class VRUpscalingTransitionOrigin
	{
		Other,
		RecoveryRelatch
	};
	struct Profile
	{
		bool valid = false, active = false;
		UpscaleMethod method = UpscaleMethod::kTAA;
		uint32_t contractGeneration = 0;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::Other;
	};
	struct VRRenderScaleTransitionSnapshot
	{
		struct Lifecycle
		{
			VRVendorRuntimeLifecyclePhase phase = VRVendorRuntimeLifecyclePhase::Ready;
			uint32_t transitionEpoch = 0, requestedGeneration = 0;
		} fsrLifecycle;
		uint32_t targetEpoch = 1;
		Profile stable, requested;
	} controller;
	struct Host
	{
		bool quarantined = false, pendingTeardown = false;
		mutable unsigned quarantineReads = 0, teardownReads = 0;
		bool IsHostFSRStateQuarantined() const
		{
			++quarantineReads;
			return quarantined;
		}
		bool HasFSRResourcesPendingTeardown() const
		{
			++teardownReads;
			return quarantined || pendingTeardown;
		}
		FSRColorContractPolicy::ReplacementState replacement = FSRColorContractPolicy::ReplacementState::None;
		auto GetDevBenchFsrColorContractReplacementState() const { return replacement; }
	} fidelityFX;
	std::atomic<bool> pendingDLSSReset = false, pendingFSRReset = false;
	std::atomic<bool> pendingPerfModeRenderTargetRecreate = false, perfModeRenderTargetRecreateInProgress = false;
	std::optional<uint64_t> fsrResourceFailureRequestKey;
	uint32_t activeGeneration = 2, vrDLSSRuntimeResourceGeneration = 2, vrFSRRuntimeResourceGeneration = 2;
	uint64_t requestKey = 7;
	bool includeInactive = true, loading = false;
	mutable unsigned keyReads = 0, snapshotReads = 0, generationReads = 0;
	unsigned resetPathCalls = 0, resourceChecks = 0;
	bool runtimeReady = true, deferLifecycle = false, reuseOrdinarySave = false;
	bool pendingTransition = false, commonCurrent = true;
	std::atomic<bool> vrRenderScaleResourceTrackingSyncPending = false;
	uint32_t resourceCheckLastCompletedFrame = std::numeric_limits<uint32_t>::max();
	UpscaleMethod resourceCheckLastCompletedMethod = UpscaleMethod::kNONE;
	uint64_t resourceCheckLastCompletedGateState = 0, gateState = 1;
	bool resourceCheckStable = true;
	UpscaleMethod resourceCheckStableMethod = UpscaleMethod::kDLSS;
	uint64_t resourceCheckStableKey = 5, fixtureStableKey = 5;
	bool IsVendorRuntimeReadyForActiveContract(UpscaleMethod) const { return runtimeReady; }
	bool ShouldDeferVRVendorLifecycleMutation() const { return deferLifecycle; }
	bool ShouldReuseOrdinarySaveResources() const { return reuseOrdinarySave; }
	bool HasPendingVRUpscalingTransition() const { return pendingTransition; }
	bool IsCommonVendorResourceContractCurrent(UpscaleMethod) const { return commonCurrent; }
	uint64_t GetVRVendorEffectiveWorkGateState() const { return gateState; }
	bool CheckResources(UpscaleMethod)
	{
		++resourceChecks;
		return false;
	}
	bool EnsureResourcesCurrent(UpscaleMethod);
	uint32_t GetVRVendorEvaluationContractGeneration(UpscaleMethod) const
	{
		++generationReads;
		return activeGeneration;
	}
	VRRenderScaleTransitionSnapshot GetVRRenderScaleTransitionSnapshot() const
	{
		++snapshotReads;
		return controller;
	}
	bool HandleFSRLifecycleDeviceLoss(FidelityFX::LifecycleResult, const char*) { return false; }
	bool ApplyPendingVendorRuntimeReset(UpscaleMethod, const char*);
};

uint64_t BuildFSRResourceLifecycleRequestKey(const Upscaling& upscaling, Upscaling::UpscaleMethod)
{
	++upscaling.keyReads;
	return upscaling.requestKey;
}
bool ShouldIncludeInactiveVRVendorReset(const Upscaling& upscaling, Upscaling::UpscaleMethod) { return upscaling.includeInactive; }
bool IsUpscalingLoadTransitionContextActive(const Upscaling& upscaling) { return upscaling.loading; }
bool ShouldRetainInactiveFSROwnership(const Upscaling&, Upscaling::UpscaleMethod, std::optional<bool> = std::nullopt);

uint32_t fixtureFrame = 11;
uint32_t GetFrameScopedUpscalingWorkFrame() { return fixtureFrame; }
uint64_t BuildResourceCheckStableKey(const Upscaling& upscaling, Upscaling::UpscaleMethod) { return upscaling.fixtureStableKey; }

#include "vendor_lifecycle_under_test.h"
#include "vendor_pending_reset_under_test.h"
#include "vendor_reset_under_test.h"
#include "vendor_resources_current_under_test.h"

void Require(bool value)
{
	if (!value)
		throw std::runtime_error("Vendor reset admission regression");
}

void ConfigureRetention(Upscaling& up, unsigned state)
{
	using Method = Upscaling::UpscaleMethod;
	up.fidelityFX.quarantined = state == 1;
	if (state == 2 || state == 3)
		up.fsrResourceFailureRequestKey = up.requestKey + (state == 3 ? 1 : 0);
	if (state >= 4) {
		up.controller.fsrLifecycle.phase = Upscaling::VRVendorRuntimeLifecyclePhase::Failed;
		up.controller.fsrLifecycle.transitionEpoch = state == 4 ? up.controller.targetEpoch : 0;
		if (state == 5) {
			up.controller.fsrLifecycle.requestedGeneration = 4;
			up.controller.stable = { true, false, Method::kFSR, 4 };
			up.controller.requested = { true, false, Method::kTAA, 0, Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch };
		}
	}
}

void CheckRetentionWork(const Upscaling& up, bool needed, unsigned retention)
{
	Require(up.fidelityFX.quarantineReads == (needed ? 1u : 0u));
	Require(up.keyReads == (needed && retention != 1 ? 1u : 0u));
	Require(up.snapshotReads == (needed && retention != 1 && retention != 2 ? 1u : 0u));
}

void CheckPendingResetAdmission()
{
	using Method = Upscaling::UpscaleMethod;
	for (auto method : { Method::kNONE, Method::kTAA, Method::kDLSS, Method::kFSR }) {
		for (unsigned flags = 0; flags < 16; ++flags) {
			for (unsigned retention = 0; retention < 6; ++retention) {
				Upscaling up;
				up.includeInactive = (flags & 1) != 0;
				up.runtimeReady = (flags & 2) != 0;
				up.pendingDLSSReset = (flags & 4) != 0;
				up.pendingFSRReset = (flags & 8) != 0;
				ConfigureRetention(up, retention);
				const bool retainsInactive = retention != 0 && retention != 3;
				const bool dlssBlocked = !up.runtimeReady || up.pendingDLSSReset ||
				                         (up.includeInactive && up.pendingFSRReset && !retainsInactive);
				const bool fsrBlocked = !up.runtimeReady || up.pendingFSRReset ||
				                        (up.includeInactive && up.pendingDLSSReset);
				const bool expected = method == Method::kDLSS ? dlssBlocked :
				                      method == Method::kFSR  ? fsrBlocked :
				                                                false;
				Require(HasPendingVRVendorRuntimeReset(up, method) == expected);
				const bool needsRetention = method == Method::kDLSS && up.runtimeReady &&
				                            !up.pendingDLSSReset && up.includeInactive && up.pendingFSRReset;
				CheckRetentionWork(up, needsRetention, retention);
			}
		}
	}
}

void CheckStableResourceAdmission()
{
	using Method = Upscaling::UpscaleMethod;
	for (auto method : { Method::kNONE, Method::kTAA, Method::kDLSS, Method::kFSR }) {
		for (unsigned flags = 0; flags < 8; ++flags) {
			for (unsigned retention = 0; retention < 6; ++retention) {
				Upscaling up;
				up.resourceCheckStableMethod = method;
				up.pendingFSRReset = (flags & 1) != 0;
				up.fidelityFX.pendingTeardown = (flags & 2) != 0;
				up.pendingDLSSReset = (flags & 4) != 0;
				ConfigureRetention(up, retention);
				const bool inactiveResources = method != Method::kFSR &&
				                               (up.fidelityFX.pendingTeardown || up.fidelityFX.quarantined);
				const bool retainsInactive = method != Method::kFSR && retention != 0 && retention != 3;
				const bool expected = !up.pendingDLSSReset &&
				                      (!(up.pendingFSRReset || inactiveResources) || retainsInactive);
				Require(up.EnsureResourcesCurrent(method) == expected);
				Require(up.resourceChecks == (expected ? 0u : 1u));
				const bool needsRetention = method != Method::kFSR && (up.pendingFSRReset || inactiveResources);
				CheckRetentionWork(up, needsRetention, retention);
				Require(up.fidelityFX.teardownReads == (method == Method::kFSR ? 0u : 1u));
			}
		}
	}
	// Each new frame observes current retirement and failure state without a cache.
	Upscaling up;
	Require(up.EnsureResourcesCurrent(Method::kDLSS));
	++fixtureFrame;
	up.pendingFSRReset = true;
	Require(!up.EnsureResourcesCurrent(Method::kDLSS));
	up.fsrResourceFailureRequestKey = up.requestKey;
	Require(up.EnsureResourcesCurrent(Method::kDLSS));
	++fixtureFrame;
	up.fsrResourceFailureRequestKey.reset();
	Require(!up.EnsureResourcesCurrent(Method::kDLSS));
	up.pendingFSRReset = false;
	up.fidelityFX.pendingTeardown = true;
	Require(!up.EnsureResourcesCurrent(Method::kDLSS));
	up.fidelityFX.quarantined = true;
	Require(up.EnsureResourcesCurrent(Method::kDLSS));
	++fixtureFrame;
	up.resourceCheckStableMethod = Method::kFSR;
	up.pendingFSRReset = true;
	Require(!up.EnsureResourcesCurrent(Method::kFSR));
	up.reuseOrdinarySave = true;
	Require(!up.EnsureResourcesCurrent(Method::kFSR));
}

int main()
{
	CheckPendingResetAdmission();
	CheckStableResourceAdmission();
	using Method = Upscaling::UpscaleMethod;
	for (bool quarantine : { false, true }) {
		for (auto active : { 0u, 2u }) {
			for (auto runtime : { 0u, 2u }) {
				Upscaling up;
				up.fidelityFX.quarantined = quarantine;
				up.activeGeneration = active;
				up.vrDLSSRuntimeResourceGeneration = runtime;
				Require(up.ApplyPendingVendorRuntimeReset(Method::kDLSS, ""));
				Require(up.keyReads == 0 && up.snapshotReads == 0 && up.generationReads == 1);
			}
		}
	}
	for (unsigned trigger = 0; trigger < 3; ++trigger) {
		Upscaling up;
		up.activeGeneration = trigger == 0 ? 3 : 2;
		up.pendingDLSSReset = trigger == 1;
		up.pendingFSRReset = trigger == 2;
		Require(!up.ApplyPendingVendorRuntimeReset(Method::kDLSS, ""));
		Require(up.resetPathCalls == 1 && up.keyReads == 1 && up.snapshotReads == 1);
	}
	for (bool matches : { false, true }) {
		Upscaling up;
		up.fsrResourceFailureRequestKey = matches ? up.requestKey : up.requestKey + 1;
		up.pendingFSRReset = true;
		Require(up.ApplyPendingVendorRuntimeReset(Method::kDLSS, "") == matches);
		Require(up.fsrResourceFailureRequestKey.has_value() == matches);
		Require(up.keyReads == 1 && up.snapshotReads == (matches ? 0u : 1u));
	}
	for (bool quarantine : { false, true }) {
		Upscaling up;
		up.fidelityFX.quarantined = quarantine;
		up.pendingFSRReset = true;
		Require(up.ApplyPendingVendorRuntimeReset(Method::kDLSS, "") == quarantine);
		Require(up.keyReads == 1 && up.snapshotReads == 1);
	}
	for (bool nativeRecovery : { false, true }) {
		Upscaling up;
		up.controller.fsrLifecycle.phase = Upscaling::VRVendorRuntimeLifecyclePhase::Failed;
		up.controller.fsrLifecycle.transitionEpoch = nativeRecovery ? 0 : up.controller.targetEpoch;
		up.controller.fsrLifecycle.requestedGeneration = 4;
		up.controller.stable = { true, false, Method::kFSR, 4 };
		up.controller.requested = { true, false, Method::kTAA, 0, Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch };
		Require(!up.ApplyPendingVendorRuntimeReset(Method::kFSR, ""));
		Require(up.resetPathCalls == 0 && up.keyReads == 1 && up.snapshotReads == 1);
	}
	{
		Upscaling up;
		up.fsrResourceFailureRequestKey = up.requestKey;
		Require(!up.ApplyPendingVendorRuntimeReset(Method::kFSR, ""));
		Require(up.resetPathCalls == 0 && up.keyReads == 1 && up.snapshotReads == 0);
	}
	{
		Upscaling up;
		up.includeInactive = false;
		up.pendingFSRReset = true;
		Require(up.ApplyPendingVendorRuntimeReset(Method::kDLSS, ""));
		Require(up.resetPathCalls == 0 && up.keyReads == 1 && up.snapshotReads == 1);
	}
	for (unsigned defer = 0; defer < 3; ++defer) {
		Upscaling up;
		up.pendingDLSSReset = true;
		up.loading = defer == 0;
		up.pendingPerfModeRenderTargetRecreate = defer == 1;
		up.perfModeRenderTargetRecreateInProgress = defer == 2;
		Require(up.ApplyPendingVendorRuntimeReset(Method::kDLSS, "") && up.resetPathCalls == 0);
		Require(up.keyReads == 1u);
	}
	std::cout << "FSR retention admission: 576 state combinations and live rechecks passed\n";
}
