#include "Features/Upscaling/VRLoadingState.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/Upscaling/VRRenderScaleProfiles.h"
#include "Features/Upscaling/VRStartupRenderTargetSize.h"
#include "Features/Upscaling/VRVendorRelatchPolicy.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <initializer_list>
#include <memory>
#include <mutex>
#include <optional>

namespace globals
{
		struct State
	{
		uint32_t frameCount = 42;
	};
	State* state = nullptr;
}
namespace logger
{
	template <class... Args>
	void debug(const char*, Args...)
	{}
	template <class... Args>
	void warn(const char*, Args...)
	{}
}
namespace magic_enum
{
	template <class T>
	const char* enum_name(T)
	{
		return "test";
	}
}
const char* BoolText(bool value) { return value ? "true" : "false"; }
using UpscalingDetail::GetVRLoadingState;
bool IsLoadingTransitionTailActive(void*) { return false; }
struct float2
{
	float x = 100, y = 100;
};

struct Upscaling
{
#include "upscaling_transition_types.h"

	enum class UpscaleMethod
	{
		kNONE,
		kTAA,
		kFSR,
		kDLSS
	};
	enum class VRUpscalingTransitionOrigin
	{
		CSMenu,
		VRAPI,
		RecoveryRelatch,
		PostLoadSync
	};
	enum class VRRenderScaleTransitionState
	{
		Preparing,
		WaitingForSafePoint
	};
	static constexpr uint32_t kQualityModeMaxIndex = 6;
	static uint32_t ClampDLSSPresetUInt(uint32_t value) { return std::min(value, 5u); }
	static uint32_t ClampQualityModeUInt(uint32_t value) { return std::min(value, kQualityModeMaxIndex); }
	static uint32_t ClampToggleUInt(uint32_t value) { return std::min(value, 1u); }
	static uint32_t ClampPositiveDimension(float value) { return static_cast<uint32_t>(std::max(value, 1.0f)); }
	struct Resources
	{
		bool valid = true;
	};
	struct Settings
	{
		uint32_t upscaleMethod = 3, upscaleMethodNoDLSS = 2;
		uint32_t qualityMode = 3, dlssPreset = 2, renderScaleMode = 1, perfMode = 1;
		bool fsr4RuntimeEnable = false;
	} settings;
	struct Profile
	{
		UpscaleMethod method = UpscaleMethod::kDLSS;
		uint32_t qualityMode = 3, dlssPreset = 2;
		bool renderScaleModePreference = true, renderScaleModeEnabled = true;
		bool perfModeEnabled = true, fsr4RuntimeEnabled = false, directMenuEdit = false;
		VRUpscalingTransitionOrigin origin = VRUpscalingTransitionOrigin::CSMenu;
		uint64_t requestID = 0, transitionEpoch = 0;
		bool valid = true, active = true;
		bool renderScaleEnabled = true, submitStageVendorAllowed = true;
		uint32_t displayEyeWidth = 100, displayEyeHeight = 100;
		uint32_t renderEyeWidth = 100, renderEyeHeight = 100;
		Resources resources;
	} queued;
	using VRRenderScaleDesiredProfile = Profile;
	using VRRenderScaleProfileSnapshot = Profile;
	struct Controller
	{
		Profile stable, applied;
		uint64_t targetEpoch = 9;
	} controller;
	struct Streamline
	{
		bool featureDLSS = true, featureCheckComplete = true;
	} streamline;
	struct PerfMode
	{
		Profile boot;
		uint32_t trueHMDEyeWidth = 100, trueHMDEyeHeight = 100;
		bool HasRestartRequiredChange() const { return false; }
		const Profile& GetBootSnapshot() const { return boot; }
		float2 GetDisplayScreenSize() const { return {}; }
		float2 GetRenderScreenSize() const { return {}; }
	} perfMode;
	VRStartupRenderTargetSize startupRenderTargetSize;
	struct FidelityFX
	{
		bool AreFSRProviderContextsCompatible(uint32_t, uint32_t, uint32_t, uint32_t, uint32_t, bool) const { return true; }
	} fidelityFX;
	std::atomic<bool> pendingPerfModeRenderTargetRecreate = false;
	std::atomic<bool> perfModeRenderTargetRecreateInProgress = false;
	std::atomic<bool> postLoadRuntimeResetPending = false;
	std::atomic<bool> pendingDLSSHistoryReset = false;
	std::atomic<uint64_t> vrRenderScaleUnresolvedPhysicalMutationEpoch = 0;
	std::atomic<uint64_t> vrRenderScalePostMutationSerializationEpoch = 0;
	std::atomic<uint64_t> latestVRRenderScaleRequestID = 7;
	std::mutex pendingVRRenderScaleRequestMutex;
	std::optional<Profile> pendingVRRenderScaleRequest;
	bool blocked = false, nrAllowed = true, startupFallback = false;
	bool mayTransition = true, pending = false;
	VRRenderScaleRequestQueueDisposition queueDisposition = VRRenderScaleRequestQueueDisposition::Published;
	unsigned queueCalls = 0, invalidations = 0, historyResets = 0, perfChanges = 0;
	unsigned relatchRequests = 0, publications = 0;
	bool deferSettings = false;
	bool preparationAccepted = true;
	bool recovery = false, forceRelatch = false, vendorReset = false, texturesReady = true;
	VRRenderScaleTransitionState transitionState = VRRenderScaleTransitionState::Preparing;

	bool ApplyOpenCompositeUpscalingBlocker(bool) const { return blocked; }
	UpscaleMethod GetUpscaleMethod() const { return static_cast<UpscaleMethod>(settings.upscaleMethod); }
	Profile GetPendingVRRenderScaleDesiredProfile() const
	{
		if (pending)
			return queued;
		return { GetUpscaleMethod(), settings.qualityMode, settings.dlssPreset,
			settings.renderScaleMode != 0, settings.renderScaleMode != 0,
			settings.perfMode != 0, settings.fsr4RuntimeEnable };
	}
	bool IsNeuralRenderingUpscalingProfileAllowed(UpscaleMethod, uint32_t, bool) const { return nrAllowed; }
	bool IsVRStartupNativeFallbackRestartRequired() const { return startupFallback; }
	uint32_t GetEffectiveUpscalingQualityMode() const { return GetPendingVRRenderScaleDesiredProfile().qualityMode; }
	bool IsRenderScaleModeRequested() const { return settings.renderScaleMode != 0; }
	bool HasPendingVRUpscalingTransition() const { return pending; }
	void InvalidateFrameScopedUpscalingState() { ++invalidations; }
	void RequestHistoryReset() { ++historyResets; }
	void ClearPendingVRUpscalingTransition() { pending = false; }
	bool IsVRRenderScalePhysicalContractConverged(UpscaleMethod, uint32_t, bool) const { return true; }
	bool GetPerfModeRequested() const { return settings.perfMode != 0; }
	bool IsVRRenderScaleModeLatched() const { return settings.perfMode != 0; }
	Controller GetVRRenderScaleTransitionSnapshot() const { return controller; }
	bool ShouldStageVRRenderScaleTransition(bool, uint32_t) const { return false; }
	void ArmVRRenderTransitionCompositorCover(uint64_t, const char*) {}
	void SetPerfModeRequested(bool, const char*, bool, VRUpscalingTransitionOrigin) { ++perfChanges; }
	VRRenderScaleRequestQueueResult QueueVRRenderScaleRequest(UpscaleMethod method, bool renderScale,
		uint32_t quality, uint32_t preset, bool fsr4, VRUpscalingTransitionOrigin origin, uint64_t,
		VRVendorRelatchPolicy::StartupNativeFallbackControl, bool direct)
	{
		++queueCalls;
		if (queueDisposition == VRRenderScaleRequestQueueDisposition::Rejected)
			return {};
		const auto resolved = VRRenderScaleModePolicy::Resolve(
			method == UpscaleMethod::kDLSS || method == UpscaleMethod::kFSR, quality != 0, renderScale);
		queued = { method, quality, preset, resolved.preference, resolved.enabled, resolved.enabled, fsr4, direct, origin, 7, 9 };
		pending = true;
		pendingVRRenderScaleRequest = queued;
		return { queueDisposition, queued.requestID, queued.transitionEpoch };
	}
	bool HasPendingVRRenderScaleTransition() const { return pending; }
	void StoreDeferredVRRenderScaleRequestLatestWinsLocked(const Profile&) {}
	void SuspendVRRenderScaleControllerForDeferredRequest(const Profile&) {}
	void PreparePendingVRRenderScaleTransition(const Profile&) {}
	bool ShouldDeferVRUpscalingTransitionSettings() const { return deferSettings; }
	void MarkVRUpscalingTransitionQueued(VRUpscalingTransitionOrigin) {}
	bool ShouldWaitForVRUpscalingTransitionDelay() const { return false; }
	void SetVRRenderScaleTransitionState(VRRenderScaleTransitionState value, const char*) { transitionState = value; }
	std::optional<Profile> TakePendingVRRenderScaleRequest()
	{
		pending = false;
		const auto result = pendingVRRenderScaleRequest;
		pendingVRRenderScaleRequest.reset();
		return result;
	}
	bool IsLatestVRRenderScaleRequest(uint64_t request) const { return request == latestVRRenderScaleRequestID; }
	bool RecordVRRenderScaleTransitionPreparing(const Profile&) const { return preparationAccepted; }
	void RequestPerfModeRenderTargetRecreate(const char*, VRUpscalingTransitionOrigin)
	{
		++relatchRequests;
		pendingPerfModeRenderTargetRecreate = true;
	}
	void ArmVRNativeRestorePresentationGuard(uint64_t) {}
	bool PublishVRRenderScaleTransitionApplied(VRUpscalingTransitionOrigin, bool, uint64_t)
	{
		++publications;
		return true;
	}
	void CompleteVRRenderScaleInfoTransition(uint64_t, const char*, bool, UpscaleMethod, float2, float2) {}
	bool AreCommonVendorTexturesReady(UpscaleMethod) const { return texturesReady; }
	bool IsVRRenderScalePhysicalTargetProfileReusable(const void*, float2, float2) const { return true; }
	bool HasPendingVRIntermediateTextureCleanup() const { return false; }
	bool AreVRRenderScaleRenderTargetsSizedForDimensions(float2, float2) const { return true; }
	static Resources BuildVRRenderScaleResourceKey(const Profile&) { return {}; }
	struct Compatibility
	{
		bool canReuseVendorRuntime = true, canReusePresentation = true;
	};
	static Compatibility CompareVRRenderScaleResourceKeys(Resources, Resources) { return {}; }
	bool CanSkipPhysicalRelatch();
	void ApplyPendingVRUpscalingTransition();
	UpscalingTransitionApplyResult ApplyCSMenuUpscalingTransition(UpscaleMethod, bool, uint32_t, uint32_t,
		const char*, VRUpscalingTransitionOrigin, uint64_t = 0, std::optional<bool> = std::nullopt,
		VRVendorRelatchPolicy::StartupNativeFallbackControl = VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
		bool = true);
};

bool IsRenderScaleMethodEligible(Upscaling::UpscaleMethod method)
{
	return method == Upscaling::UpscaleMethod::kDLSS || method == Upscaling::UpscaleMethod::kFSR;
}
bool IsVendorUpscalingMethod(Upscaling::UpscaleMethod method) { return IsRenderScaleMethodEligible(method); }
bool IsRenderScaleQualityMode(uint32_t quality) { return quality != 0; }
bool IsVRRenderScaleTransitionSafetyRelevant(const Upscaling& up, Upscaling::UpscaleMethod)
{
	return up.IsVRRenderScaleModeLatched();
}
bool HasCurrentVRRenderScaleControllerTarget(Upscaling::Controller, Upscaling::UpscaleMethod, bool, uint32_t, uint32_t, bool)
{
	return true;
}
bool ShouldAcceptVRUpscalingTransitionRequest(const Upscaling& up, Upscaling::VRUpscalingTransitionOrigin)
{
	return up.mayTransition;
}
bool IsVRRenderScaleRecoveryOrigin(Upscaling::VRUpscalingTransitionOrigin origin)
{
	return origin == Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch;
}
bool ShouldEmitUpscalingDiagLogs() { return false; }

#include "upscaling_pending_transition_under_test.h"
#include "upscaling_transition_under_test.h"

bool Upscaling::CanSkipPhysicalRelatch()
{
	const bool preserveActiveContractForRecovery = recovery;
	const bool forcePhysicalRelatch = forceRelatch;
	const auto relatchUpscaleMethod = GetUpscaleMethod();
	const auto& relatchSettings = settings;
	const bool authoritativeRelatchActivationTarget = settings.perfMode != 0;
	const auto& previousBootSnapshot = perfMode.boot;
	const auto* state = globals::state;
	const auto hasPendingVendorReset = [&] { return vendorReset; };
	const auto getAuthoritativeInactivePhysicalProfile = [&] { return &controller.applied; };
	const auto getAuthoritativeActivePhysicalProfile = [&] { return &controller.applied; };
#include "upscaling_relatch_noop_under_test.h"
	return shouldSkipNoOpRelatch();
}

void Require(bool condition, const char* message)
{
	if (!condition) {
		std::fprintf(stderr, "%s\n", message);
		std::exit(1);
	}
}

int main()
{
	using Method = Upscaling::UpscaleMethod;
	using Origin = Upscaling::VRUpscalingTransitionOrigin;
	using Disposition = Upscaling::UpscalingTransitionApplyDisposition;
	using Rejection = Upscaling::UpscalingTransitionApplyRejection;
	using Queue = Upscaling::VRRenderScaleRequestQueueDisposition;
	unsigned cases = 0;
	{

		for (uint32_t quality = 0; quality <= Upscaling::kQualityModeMaxIndex; ++quality) {
			for (bool renderScale : { false, true }) {
				if (quality == 0 && renderScale)
					continue;
				for (uint32_t before = 0; before <= 5; ++before) {
					for (uint32_t after = 0; after <= 5; ++after) {
						Upscaling up;
						up.settings.qualityMode = quality;
						up.settings.dlssPreset = before;
						up.settings.renderScaleMode = up.settings.perfMode = renderScale;
						up.perfMode.boot.dlssPreset = before;
						up.perfMode.boot.qualityMode = quality;
						up.perfMode.boot.active = renderScale;
						up.controller.stable = up.perfMode.boot;
						const auto result = up.ApplyCSMenuUpscalingTransition(Method::kDLSS, renderScale,
							quality, after, "profile selection", Origin::CSMenu);
						if (before == after) {
							Require(result.disposition == Disposition::NoChange && up.queueCalls == 0,
								"Reselecting the current profile must not rebuild its provider");
						} else {
							Require(result.disposition == Disposition::Queued && up.queueCalls == 1,
								"VR profile-only edits must reach the provider transition queue");
							Require(up.queued.dlssPreset == after && up.queued.qualityMode == quality &&
										up.queued.renderScaleModeEnabled == renderScale && up.queued.directMenuEdit &&
										result.requestID == up.queued.requestID && result.transitionEpoch == up.queued.transitionEpoch,
								"The queued profile must retain selection, dimensions, and request ownership");
							Require(up.settings.dlssPreset == before && up.perfChanges == 0,
								"VR settings must remain owned by the transition until it applies");
							const auto repeat = up.ApplyCSMenuUpscalingTransition(Method::kDLSS, renderScale,
								quality, after, "repeated selection", Origin::CSMenu);
							Require(repeat.disposition == Disposition::Coalesced && up.queueCalls == 1,
								"Repeating a pending profile must coalesce into the same request");
							up.deferSettings = true;
							up.ApplyPendingVRUpscalingTransition();
							Require(up.pending && up.settings.dlssPreset == before && up.relatchRequests == 0,
								"Protected presentation must retain the old provider until a safe point");
							up.deferSettings = false;
							up.ApplyPendingVRUpscalingTransition();
							Require(!up.pending && up.settings.dlssPreset == after && up.relatchRequests == 1 &&
										up.pendingPerfModeRenderTargetRecreate && up.publications == 0 &&
										up.transitionState == Upscaling::VRRenderScaleTransitionState::WaitingForSafePoint,
								"Applying a different preset must refresh its physical provider before publishing success");
							up.controller.applied.dlssPreset = before;
							up.controller.applied.qualityMode = quality;
							Require(!up.CanSkipPhysicalRelatch(),
								"Matching dimensions must not skip a physical DLSS preset change");
							up.perfMode.boot.dlssPreset = after;
							up.controller.applied.dlssPreset = after;
							Require(up.CanSkipPhysicalRelatch(),
								"An already matching DLSS provider must retain no-op reuse");
						}
						++cases;
					}
				}
			}
		}
	}

	for (auto disposition : { Queue::Rejected, Queue::Deferred, Queue::Coalesced }) {
		Upscaling up;
		up.queueDisposition = disposition;
		const auto result = up.ApplyCSMenuUpscalingTransition(Method::kDLSS, true, 3, 4, "profile selection", Origin::CSMenu);
		const auto expected = disposition == Queue::Rejected ? Disposition::Rejected :
		                      disposition == Queue::Deferred ? Disposition::Deferred :
		                                                       Disposition::Coalesced;
		Require(result.disposition == expected && up.settings.dlssPreset == 2 && up.historyResets == 0,
			"Queue refusal or deferral must not pretend the profile was applied");
		++cases;
	}
	{
		Upscaling up;
		up.mayTransition = false;
		const auto result = up.ApplyCSMenuUpscalingTransition(Method::kDLSS, true, 3, 4, "profile selection", Origin::CSMenu);
		Require(result.disposition == Disposition::Rejected && result.rejection == Rejection::TransitionOwnership &&
					up.queueCalls == 0 && up.settings.dlssPreset == 2,
			"A profile edit must respect another transition owner's admission guard");
		++cases;
	}
	for (uint32_t finalPreset : { 1u, 2u }) {
		Upscaling up;
		for (uint32_t preset : { 4u, 3u, finalPreset }) {
			const auto result = up.ApplyCSMenuUpscalingTransition(Method::kDLSS, true, 3, preset, "rapid selection", Origin::CSMenu);
			Require(result.disposition == Disposition::Queued && up.settings.dlssPreset == 2,
				"Rapid selections must remain pending until the apply boundary");
		}
		up.ApplyPendingVRUpscalingTransition();
		Require(up.settings.dlssPreset == finalPreset && up.relatchRequests == (finalPreset == 2 ? 0u : 1u),
			"Only the last pending selection may apply; cancellation must avoid a provider rebuild");
		++cases;
	}
	for (auto origin : { Origin::CSMenu, Origin::VRAPI, Origin::PostLoadSync, Origin::RecoveryRelatch }) {
		Upscaling up;
		const auto result = up.ApplyCSMenuUpscalingTransition(Method::kDLSS, true, 3, 5, "programmatic selection", origin,
			0, std::nullopt, VRVendorRelatchPolicy::StartupNativeFallbackControl::None, false);
		Require(result.disposition == Disposition::Queued && !up.queued.directMenuEdit && up.queued.origin == origin,
			"Programmatic preset changes must retain their admission origin and pacing");
		up.ApplyPendingVRUpscalingTransition();
		Require(up.relatchRequests == 1 && up.publications == 0,
			"Every admitted preset origin must wait for physical provider application");
		++cases;
	}
	for (auto method : { Method::kNONE, Method::kTAA, Method::kFSR, Method::kDLSS }) {
		Upscaling up;
		up.settings.upscaleMethod = static_cast<uint32_t>(method);
		up.settings.renderScaleMode = up.settings.perfMode = 0;
		up.startupRenderTargetSize.Decide(true, 100, 100, 50, 50);
		const auto result = up.ApplyCSMenuUpscalingTransition(method, false, 3, 2, "native startup restore", Origin::CSMenu);
		Require(result.disposition == Disposition::Queued, "Reduced startup targets must stage a native restore");
		up.ApplyPendingVRUpscalingTransition();
		Require(up.relatchRequests == 1 && up.publications == 0 && !up.CanSkipPhysicalRelatch(),
			"A native request before latching must rebuild the reduced targets once before publication");
		++cases;
	}
	for (bool staleRequest : { false, true }) {
		Upscaling up;
		up.ApplyCSMenuUpscalingTransition(Method::kDLSS, true, 3, 4, "stale selection", Origin::CSMenu);
		if (staleRequest)
			++up.latestVRRenderScaleRequestID;
		else
			up.preparationAccepted = false;
		up.ApplyPendingVRUpscalingTransition();
		Require(up.settings.dlssPreset == 2 && up.relatchRequests == 0 && up.publications == 0,
			"A superseded request or lost controller ownership must not change the provider");
		++cases;
	}
	for (auto method : { Method::kNONE, Method::kTAA, Method::kFSR }) {
		Upscaling up;
		up.settings.upscaleMethod = static_cast<uint32_t>(method);
		up.settings.renderScaleMode = up.settings.perfMode = 0;
		const auto result = up.ApplyCSMenuUpscalingTransition(method, false, 3, 4, "inactive DLSS preference", Origin::CSMenu);
		Require(result.disposition == Disposition::AppliedSynchronously && up.queueCalls == 0 && up.relatchRequests == 0,
			"Saving an inactive DLSS preference must not rebuild another rendering method");
		++cases;
	}
	for (bool active : { false, true }) {
		Upscaling up;
		up.settings.renderScaleMode = up.settings.perfMode = active;
		up.perfMode.boot.active = active;
		Require(up.CanSkipPhysicalRelatch(), "Matching physical profiles must allow no-op reuse");
		for (bool* guard : { &up.recovery, &up.forceRelatch, &up.vendorReset }) {
			*guard = true;
			Require(!up.CanSkipPhysicalRelatch(), "Recovery and provider reset must bypass no-op reuse");
			*guard = false;
		}
		up.texturesReady = false;
		Require(!up.CanSkipPhysicalRelatch(), "Missing provider textures must bypass no-op reuse");
		++cases;
	}
	std::printf("%u upscaling transition cases passed\n", cases);
}
