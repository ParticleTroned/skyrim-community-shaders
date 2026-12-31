#include "Deferred.h"
#include "Features/ReverseZ.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/OpenComposite.h"
#include "Features/Upscaling/Detail/ProviderSelection.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenuTrace.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRStabilizer.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/UpscalingProviderSelectionPolicy.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Menu.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <string>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	bool IsVendorUpscalingMethod(Upscaling::UpscaleMethod a_upscaleMethod)
	{
		return a_upscaleMethod == Upscaling::UpscaleMethod::kFSR || a_upscaleMethod == Upscaling::UpscaleMethod::kDLSS;
	}

	bool IsVRVendorLifecycleRetiring(
		Upscaling::VRVendorRuntimeLifecyclePhase a_phase)
	{
		return a_phase == Upscaling::VRVendorRuntimeLifecyclePhase::Dirty ||
		       a_phase == Upscaling::VRVendorRuntimeLifecyclePhase::WaitingForDrain ||
		       a_phase == Upscaling::VRVendorRuntimeLifecyclePhase::Destroying;
	}

	bool ShouldDeferVRProviderRetirementSuccessor(
		const Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_incomingMethod,
		Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		const auto controller =
			a_upscaling.GetVRRenderScaleTransitionSnapshot();
		const bool recoveryOrigin =
			IsVRRenderScaleRecoveryOrigin(a_origin);
		const auto providerBlocks = [&](Upscaling::UpscaleMethod a_providerMethod,
										bool a_resetPending,
										const Upscaling::VRVendorRuntimeLifecycleSnapshot& a_lifecycle) {
			return VRVendorRelatchPolicy::ShouldDeferProviderRetirementSuccessor({
				.recoveryOrigin = recoveryOrigin,
				.incomingUsesProvider = a_incomingMethod == a_providerMethod,
				.stableProfileValid = controller.stable.valid,
				.stableUsesProvider =
					controller.stable.method == a_providerMethod,
				.resetPending = a_resetPending,
				.lifecycleRetiring =
					IsVRVendorLifecycleRetiring(a_lifecycle.phase),
			});
		};

		return providerBlocks(
				   Upscaling::UpscaleMethod::kFSR,
				   a_upscaling.pendingFSRReset.load(std::memory_order_acquire),
				   controller.fsrLifecycle) ||
		       providerBlocks(
				   Upscaling::UpscaleMethod::kDLSS,
				   a_upscaling.pendingDLSSReset.load(std::memory_order_acquire),
				   controller.dlssLifecycle);
	}

	float GetRuntimeMipBiasMethodOffset(Upscaling::UpscaleMethod a_upscaleMethod)
	{
		return a_upscaleMethod == Upscaling::UpscaleMethod::kDLSS ? -1.0f : 0.0f;
	}

	float ResolveMaterialMipBias(
		Upscaling::UpscaleMethod a_upscaleMethod,
		const float2& a_renderSize,
		const float2& a_outputSize)
	{
		if (!IsVendorUpscalingMethod(a_upscaleMethod) ||
			!std::isfinite(a_renderSize.x) ||
			!std::isfinite(a_renderSize.y) ||
			!std::isfinite(a_outputSize.x) ||
			!std::isfinite(a_outputSize.y) ||
			a_renderSize.x <= 0.0f ||
			a_renderSize.y <= 0.0f ||
			a_outputSize.x <= 0.0f ||
			a_outputSize.y <= 0.0f) {
			return 0.0f;
		}

		// Material mip bias is scalar. Current profiles preserve aspect ratio, so
		// use the horizontal physical render-to-output ratio and retain the
		// method-specific native offset independently from resolution ownership.
		const float scaleX = a_renderSize.x / a_outputSize.x;
		const float scaleY = a_renderSize.y / a_outputSize.y;
		if (!std::isfinite(scaleX) || !std::isfinite(scaleY) || scaleX <= 0.0f || scaleY <= 0.0f)
			return 0.0f;

		const float mipBias = std::log2f(scaleX) + GetRuntimeMipBiasMethodOffset(a_upscaleMethod);
		return std::isfinite(mipBias) ? mipBias : 0.0f;
	}

	bool IsRenderScaleQualityMode(uint32_t a_qualityMode)
	{
		return Upscaling::GetQualityModeResolutionScale(
				   std::min<uint32_t>(a_qualityMode, Upscaling::kQualityModeMaxIndex)) <
		       kDynamicResolutionUpscalingScaleThreshold;
	}

	bool IsRenderScaleMethodEligible(Upscaling::UpscaleMethod a_upscaleMethod)
	{
		return IsVendorUpscalingMethod(a_upscaleMethod);
	}

	bool IsVRRenderScaleSubmitPathEligible(Upscaling::UpscaleMethod a_upscaleMethod)
	{
		if (!IsRenderScaleMethodEligible(a_upscaleMethod))
			return false;

		return IsRenderScaleQualityMode(globals::features::upscaling.GetEffectiveUpscalingQualityMode());
	}

	bool ShouldDelayVRRenderScaleForPendingDLSS(const Upscaling& a_upscaling);

	bool IsVRRenderScaleSubmitPathEnabled()
	{
		auto& upscaling = globals::features::upscaling;
		if (upscaling.IsSubmitStageDeviceLost())
			return false;
		if (upscaling.IsVRRenderScaleModeLatched()) {
			return IsRenderScaleMethodEligible(upscaling.GetRuntimeUpscaleMethod()) &&
			       IsRenderScaleQualityMode(upscaling.GetRuntimeQualityMode());
		}

		if (ShouldDelayVRRenderScaleForPendingDLSS(upscaling))
			return false;

		const auto upscaleMethod = upscaling.GetUpscaleMethod();
		if (!upscaling.IsRenderScaleModeRequested())
			return false;

		if (!IsVRRenderScaleSubmitPathEligible(upscaleMethod))
			return false;

		return true;
	}

	bool ShouldDelayVRRenderScaleForPendingDLSS(const Upscaling& a_upscaling)
	{

		if (a_upscaling.IsOpenCompositeUpscalingBlocked())
			return false;

		const auto desiredProfile = a_upscaling.GetPendingVRRenderScaleDesiredProfile();
		if (desiredProfile.method != Upscaling::UpscaleMethod::kDLSS)
			return false;
		if (!GetProviderSelection(desiredProfile.method).awaitingDLSSCapability)
			return false;

		const bool perfModeRequested = desiredProfile.perfModeEnabled;
		if (!perfModeRequested)
			return false;

		const bool renderScaleModeRequested = desiredProfile.renderScaleModeEnabled;
		if (!renderScaleModeRequested)
			return false;

		return IsRenderScaleQualityMode(desiredProfile.qualityMode);
	}

	bool DeferVRPerfModeBootLatchForPendingDLSS(Upscaling& a_upscaling)
	{
		if (!ShouldDelayVRRenderScaleForPendingDLSS(a_upscaling))
			return false;

		a_upscaling.perfModeAllowBootLatchCreate.store(true, std::memory_order_release);
		if (!a_upscaling.delayedVRPerfModeBootLatchForDLSS.exchange(true, std::memory_order_acq_rel)) {
			logger::debug("[VRRenderScale] Delaying VR render-scale boot latch until Streamline DLSS availability is known.");
		}
		return true;
	}

	void CompleteDelayedVRPerfModeBootLatchForDLSSAvailability(Upscaling& a_upscaling, const char* a_reason)
	{
		a_upscaling.ResolvePendingVRUpscalingProviderSelection();
		if (!a_upscaling.delayedVRPerfModeBootLatchForDLSS.exchange(false, std::memory_order_acq_rel))
			return;

		logger::debug(
			"[VRRenderScale] Streamline DLSS availability resolved after deferred VR render-scale boot latch (DLSS {}).",
			Upscaling::streamline.featureDLSS ? "available" : "unavailable");
		auto origin = a_upscaling.GetPendingVRRenderScaleDesiredProfile().origin;
		if (!a_upscaling.HasPendingVRUpscalingTransition()) {
			origin = a_upscaling.IsPostLoadRelatchQueued() ?
			             Upscaling::VRUpscalingTransitionOrigin::PostLoadSync :
			             Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch;
		}
		a_upscaling.RequestPerfModeRenderTargetRecreate(a_reason, origin);
	}

	// These targets feed native-layout menu/HUD/fade work. They are protected
	// from submit-stage presentation handling because they are not final eye
	// images, but they must not be force-resized to final HMD dimensions.

	// Submit-stage should only operate on runtime-submitted eye textures.

	struct RuntimeResolutionPlanLogKey
	{
		Upscaling::UpscaleMethod method = Upscaling::UpscaleMethod::kNONE;
		Upscaling::ResolutionOwner owner = Upscaling::ResolutionOwner::Native;
		uint32_t qualityMode = 0;
		uint32_t displayWidth = 0;
		uint32_t displayHeight = 0;
		uint32_t renderWidth = 0;
		uint32_t renderHeight = 0;
		uint32_t finalWidth = 0;
		uint32_t finalHeight = 0;
		bool operator==(const RuntimeResolutionPlanLogKey&) const = default;
	};

	RuntimeResolutionPlanLogKey MakeRuntimeResolutionPlanLogKey(const Upscaling::RuntimeResolutionPlan& a_plan)
	{
		auto clampLogDimension = [](float a_dimension) {
			if (!std::isfinite(a_dimension) || a_dimension <= 0.0f)
				return 0u;
			return static_cast<uint32_t>(std::floor(a_dimension));
		};

		RuntimeResolutionPlanLogKey key{};
		key.method = a_plan.upscaleMethod;
		key.owner = a_plan.owner;
		key.qualityMode = a_plan.qualityMode;
		key.displayWidth = clampLogDimension(a_plan.trueHMDDisplaySize.x);
		key.displayHeight = clampLogDimension(a_plan.trueHMDDisplaySize.y);
		key.renderWidth = clampLogDimension(a_plan.engineRenderSize.x);
		key.renderHeight = clampLogDimension(a_plan.engineRenderSize.y);
		key.finalWidth = clampLogDimension(a_plan.finalOutputSize.x);
		key.finalHeight = clampLogDimension(a_plan.finalOutputSize.y);
		return key;
	}

	void LogRuntimeResolutionPlanIfChanged(const Upscaling::RuntimeResolutionPlan& a_plan)
	{
		static RuntimeResolutionPlanLogKey previousKey{};
		static bool previousKeyValid = false;
		if (!globals::state || !globals::state->IsDeveloperMode()) {
			previousKeyValid = false;
			return;
		}

		const RuntimeResolutionPlanLogKey key = MakeRuntimeResolutionPlanLogKey(a_plan);
		if (previousKeyValid && key == previousKey)
			return;

		logger::debug(
			"[VRRenderScale] Runtime plan: owner={} method={} quality={} display={}x{} render={}x{} final={}x{}",
			magic_enum::enum_name(key.owner),
			magic_enum::enum_name(key.method),
			key.qualityMode,
			key.displayWidth,
			key.displayHeight,
			key.renderWidth,
			key.renderHeight,
			key.finalWidth,
			key.finalHeight);

		previousKey = key;
		previousKeyValid = true;
	}

	struct VRRenderScalePresentationLogKey
	{
		Upscaling::UpscaleMethod method = Upscaling::UpscaleMethod::kNONE;
		std::string context{};
		uint32_t displayWidth = 0;
		uint32_t displayHeight = 0;
		uint32_t renderWidth = 0;
		uint32_t renderHeight = 0;
		bool operator==(const VRRenderScalePresentationLogKey&) const = default;
	};

	void LogVRRenderScalePresentationPlanIfChanged(
		Upscaling::UpscaleMethod a_method,
		const char* a_context,
		const float2& a_displaySize,
		const float2& a_renderSize)
	{
		static VRRenderScalePresentationLogKey previousKey{};
		static bool previousKeyValid = false;
		if (!globals::state || !globals::state->IsDeveloperMode()) {
			previousKeyValid = false;
			return;
		}

		auto clampLogDimension = [](float a_dimension) {
			if (!std::isfinite(a_dimension) || a_dimension <= 0.0f)
				return 0u;
			return static_cast<uint32_t>(std::floor(a_dimension));
		};

		VRRenderScalePresentationLogKey key{};
		key.method = a_method;
		key.context = a_context ? a_context : "";
		key.displayWidth = clampLogDimension(a_displaySize.x);
		key.displayHeight = clampLogDimension(a_displaySize.y);
		key.renderWidth = clampLogDimension(a_renderSize.x);
		key.renderHeight = clampLogDimension(a_renderSize.y);
		if (previousKeyValid && key == previousKey)
			return;

		logger::debug(
			"[VRRenderScale] Presentation plan: context={} method={} display={}x{} render={}x{}",
			a_context && *a_context ? a_context : "unknown",
			magic_enum::enum_name(key.method),
			key.displayWidth,
			key.displayHeight,
			key.renderWidth,
			key.renderHeight);

		previousKey = key;
		previousKeyValid = true;
	}
}

uint32_t Upscaling::ScaleVRRenderDimension(uint32_t a_dimension, float a_scale)
{
	if (a_dimension < 2u || !std::isfinite(a_scale))
		return a_dimension;

	const float scaled = static_cast<float>(a_dimension) * std::clamp(a_scale, 0.1f, 1.0f);
	const uint32_t bounded = std::clamp<uint32_t>(
		static_cast<uint32_t>(std::floor(scaled)),
		2u,
		a_dimension);
	return bounded & ~1u;
}

Upscaling::UpscaleMethod Upscaling::GetUpscaleMethod() const
{
	if (IsOpenCompositeUpscalingBlocked())
		return UpscaleMethod::kNONE;
	if (IsRenderDocUpscalingBlocked())
		return UpscaleMethod::kNONE;

	if (streamline.featureDLSS)
		return (UpscaleMethod)settings.upscaleMethod;
	return (UpscaleMethod)settings.upscaleMethodNoDLSS;
}

Upscaling::UpscaleMethod Upscaling::GetConfiguredUpscaleMethodForTransition() const
{
	if (IsOpenCompositeUpscalingBlocked())
		return UpscaleMethod::kNONE;
	if (IsRenderDocUpscalingBlocked())
		return UpscaleMethod::kNONE;

	const auto primaryMethod = ClampUpscaleMethod(settings.upscaleMethod, UpscaleMethod::kDLSS);
	if (primaryMethod != UpscaleMethod::kDLSS)
		return primaryMethod;

	const auto selection = GetProviderSelection(primaryMethod);
	return selection.route == UpscalingProviderSelectionPolicy::Route::Primary ?
	           primaryMethod :
	           ClampUpscaleMethod(settings.upscaleMethodNoDLSS, UpscaleMethod::kFSR);
}

Upscaling::UpscaleMethod Upscaling::GetLegacyDLSSPreferredUpscaleMethodForAPI() const
{
	if (IsOpenCompositeUpscalingBlocked())
		return UpscaleMethod::kNONE;
	if (IsRenderDocUpscalingBlocked())
		return UpscaleMethod::kNONE;

	if (streamline.featureDLSS || !streamline.featureCheckComplete)
		return UpscaleMethod::kDLSS;

	return ClampUpscaleMethod(settings.upscaleMethodNoDLSS, UpscaleMethod::kFSR);
}

std::optional<Upscaling::VRRenderScaleProfileSnapshot> Upscaling::GetStableVRRenderScaleRuntimeProfile() const
{
	if (!vrRenderScaleStableRuntimeProfileAuthoritative.load(std::memory_order_acquire))
		return std::nullopt;
	// The stable contract owns presentation while a replacement is only queued
	// or deferred. Once synchronous mutation starts, resource creation must read
	// the target settings instead of accidentally rebuilding the stable profile.
	if (perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire))
		return std::nullopt;

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	const bool stableContractAuthoritative =
		vrRenderScaleTransitionController.state == VRRenderScaleTransitionState::Requested ||
		vrRenderScaleTransitionController.state == VRRenderScaleTransitionState::WaitingForSafePoint;
	if (!stableContractAuthoritative || !vrRenderScaleTransitionController.stable.valid)
		return std::nullopt;

	return vrRenderScaleTransitionController.stable;
}

std::optional<Upscaling::VRRenderScaleProfileSnapshot> Upscaling::GetGuardedNativeStabilizationProfile() const
{
	if (vrNativeRestorePresentationGuardEpoch.load(std::memory_order_acquire) == 0 ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire))
		return std::nullopt;

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	const auto epoch = vrNativeRestorePresentationGuardEpoch.load(std::memory_order_acquire);
	const auto& controller = vrRenderScaleTransitionController;
	const auto& applied = controller.applied;
	if (epoch == 0 || perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		controller.state != VRRenderScaleTransitionState::Stabilizing ||
		controller.targetEpoch != epoch || applied.transitionEpoch != epoch ||
		!applied.valid || applied.active || applied.method != UpscaleMethod::kNONE ||
		applied.displayEyeWidth == 0 || applied.displayEyeHeight == 0 ||
		applied.renderEyeWidth != applied.displayEyeWidth ||
		applied.renderEyeHeight != applied.displayEyeHeight)
		return std::nullopt;

	return applied;
}

std::optional<Upscaling::VRRenderScaleRuntimeOptionsSnapshot> Upscaling::GetVRRenderScaleRuntimeOptions() const
{
	if (!vrRenderScaleStableRuntimeProfileAuthoritative.load(
			std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(
			std::memory_order_acquire)) {
		return std::nullopt;
	}

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	const bool stableContractAuthoritative =
		vrRenderScaleTransitionController.state ==
			VRRenderScaleTransitionState::Requested ||
		vrRenderScaleTransitionController.state ==
			VRRenderScaleTransitionState::WaitingForSafePoint;
	const auto& stable = vrRenderScaleTransitionController.stable;
	if (!stableContractAuthoritative || !stable.valid)
		return std::nullopt;
	const auto captureOptions = [](const VRRenderScaleProfileSnapshot& a_profile) {
		return VRRenderScaleRuntimeOptionsSnapshot{
			.method = a_profile.method,
			.qualityMode = a_profile.qualityMode,
			.dlssPreset = a_profile.dlssPreset,
			.fsr4RuntimeEnabled = a_profile.fsr4RuntimeEnabled,
		};
	};
	if (stable.active) {
		return captureOptions(stable);
	}

	const VRRenderScaleProfileSnapshot* target = nullptr;
	if (vrRenderScaleTransitionController.requested.valid &&
		vrRenderScaleTransitionController.requested.transitionEpoch ==
			vrRenderScaleTransitionController.targetEpoch) {
		target = std::addressof(vrRenderScaleTransitionController.requested);
	} else if (vrRenderScaleTransitionController.applying.valid &&
			   vrRenderScaleTransitionController.applying.transitionEpoch ==
				   vrRenderScaleTransitionController.targetEpoch) {
		target = std::addressof(vrRenderScaleTransitionController.applying);
	}
	if (!target)
		return captureOptions(stable);
	if (VRVendorRelatchPolicy::CanQueuedMenuProfileOwnRuntimeOptions({
			.stableValid = stable.valid,
			.stableActive = stable.active,
			.targetValid = target->valid,
			.targetActive = target->active,
			.sameMethod = target->method == stable.method,
			.directMenuRequest =
				VRVendorRelatchPolicy::HasDirectMenuRequestAuthority(
					target->directMenuEdit,
					target->requestID),
			.exactRequestPrepared =
				target->requestID != 0 &&
				target->requestID ==
					GetPreparedVRRenderScaleRequestID(),
		})) {
		return captureOptions(*target);
	}

	return captureOptions(stable);
}

Upscaling::UpscaleMethod Upscaling::GetRuntimeUpscaleMethod() const
{
	const auto requestedMethod = GetUpscaleMethod();
	if (IsOpenCompositeUpscalingBlocked())
		return requestedMethod;
	if (IsRenderDocUpscalingBlocked())
		return requestedMethod;
	if (IsVRStartupMainMenuRenderStateActive())
		return UpscaleMethod::kNONE;
	if (IsVRStartupNativeFallbackRestartRequired()) {
		return UpscaleMethod::kNONE;
	}

	// Boot sizing alone does not prove that Skyrim's scene targets have adopted
	// the reduced dimensions. Keep the transient full-resolution source out of
	// the vendor path until the planned physical handoff reaches creator entry.
	// The in-progress exception lets that transaction build the target runtime.
	if (vrStartupRenderScaleDirectHandoffActive.load(std::memory_order_acquire) &&
		!perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) {
		return UpscaleMethod::kNONE;
	}
	const auto& boot = perfMode.GetBootSnapshot();
	if (IsVRRenderScaleModeLatched() && IsVendorUpscalingMethod(boot.method))
		return boot.method;

	if (const auto stableProfile = GetStableVRRenderScaleRuntimeProfile()) {
		return stableProfile->method;
	}

	return requestedMethod;
}

// Called every frame, but only does something before a save is loaded.
//
// FSR can only be kept over a load if the transition controller is Active when the
// load begins. After a fresh start it is still Idle, because nothing has told it about
// the settings yet. So this asks CSX to apply the settings that are already in use:
// the picture does not change, but the controller becomes Active in time.
void Upscaling::ServiceVRPreLoadRenderScaleReadiness()
{
	// Cheap reasons to stop first: enough attempts made, or the controller is
	// no longer Idle, which means the work is done or already under way.
	if (vrPreLoadReadinessRequests >= VRVendorRelatchPolicy::kPreLoadReadinessMaxRequests ||
		vrRenderScaleTransitionState.load(std::memory_order_acquire) != VRRenderScaleTransitionState::Idle) {
		return;
	}

	// "Outside the world" means no save or new game is running. That is true in the main
	// menu, and also on the startup screens before it, such as the VR calibration prompt,
	// from which a save can be loaded too. There the menu check alone would say no, so
	// "nothing was ever loaded, and no load is being finished" counts as well.
	const bool outsideWorld = IsMainMenuContextActive() ||
	                          (!HasVRGameLoadStarted() &&
								  !IsVRPostLoadCompositorHoldActive());
	// In the world or during a load it is too late to prepare that load, and a request
	// could disturb the game while the player is in it. Stop here, before the more
	// expensive questions below are asked every frame.
	if (!outsideWorld)
		return;

	const auto method = GetConfiguredUpscaleMethodForTransition();
	if (!VRVendorRelatchPolicy::ShouldRequestPreLoadReadiness({
			.outsideWorld = outsideWorld,
			.fsrConfigured = method == UpscaleMethod::kFSR,
			.renderScaleActive = IsPerfModeActive(),
			.controllerIdle = true,
			.applyAllowed = GetVRUpscalingApplyBlockReasonsForAPI() == 0,
			.stabilizerSyncActive = IsVRFpsStabilizerSyncActive(),
			.requestsMade = vrPreLoadReadinessRequests,
		})) {
		return;
	}

	// Wait a moment before the first attempt so startup can settle, and leave a pause
	// between attempts. The time of the next attempt is kept in vrPreLoadReadinessNextTickMs.
	const uint64_t now = ::GetTickCount64();
	if (vrPreLoadReadinessNextTickMs == 0)
		vrPreLoadReadinessNextTickMs = now + VRVendorRelatchPolicy::kPreLoadReadinessSettleMs;
	if (now < vrPreLoadReadinessNextTickMs)
		return;
	vrPreLoadReadinessNextTickMs = now + VRVendorRelatchPolicy::kPreLoadReadinessRetryMs;
	++vrPreLoadReadinessRequests;

	// Nothing changes here: the configured profile is published through the
	// external-request path, which accepts a target the controller has not owned yet.
	const uint32_t qualityMode = GetEffectiveUpscalingQualityMode();
	const auto result = ApplyCSMenuUpscalingTransition(
		method, GetVRRenderScaleModePreference(), qualityMode, GetEffectiveDLSSPreset(),
		"pre-load readiness", VRUpscalingTransitionOrigin::VRAPI);
	logger::info(
		"[VRRenderScale] Pre-load readiness request {} for quality {}: {}.",
		vrPreLoadReadinessRequests, qualityMode, magic_enum::enum_name(result.disposition));
}

uint32_t Upscaling::GetRuntimeQualityMode() const
{
	if (IsOpenCompositeUpscalingBlocked())
		return ClampQualityModeUInt(settings.qualityMode);
	if (IsRenderDocUpscalingBlocked())
		return ClampQualityModeUInt(settings.qualityMode);

	const auto& boot = perfMode.GetBootSnapshot();
	if (IsVRRenderScaleModeLatched())
		return ClampQualityModeUInt(boot.qualityMode);
	if (const auto runtimeProfile = GetVRRenderScaleRuntimeOptions())
		return ClampQualityModeUInt(runtimeProfile->qualityMode);

	return ClampQualityModeUInt(settings.qualityMode);
}

uint32_t Upscaling::GetRuntimeDLSSPreset() const
{
	const auto& boot = perfMode.GetBootSnapshot();
	if (IsVRRenderScaleModeLatched() && boot.method == UpscaleMethod::kDLSS)
		return ClampDLSSPresetUInt(boot.dlssPreset);
	if (const auto runtimeProfile = GetVRRenderScaleRuntimeOptions();
		runtimeProfile && runtimeProfile->method == UpscaleMethod::kDLSS) {
		return ClampDLSSPresetUInt(runtimeProfile->dlssPreset);
	}

	return ClampDLSSPresetUInt(settings.dlssPreset);
}

bool Upscaling::GetRuntimeFSR4Enabled() const
{
	if (const auto runtimeProfile = GetVRRenderScaleRuntimeOptions())
		return runtimeProfile->fsr4RuntimeEnabled;

	return settings.fsr4RuntimeEnable;
}

const char* Upscaling::GetPresetConflictReason() const
{
	if (IsOpenCompositeUpscalingBlocked())
		return "Upscaling is unavailable with the current OpenComposite runtime.";
	return IsRenderDocUpscalingBlocked() ? GetRenderDocUpscalingBlockReason() : nullptr;
}

const Upscaling::RuntimeResolutionPlan& Upscaling::GetRuntimeResolutionPlan() const
{
	return runtimeResolutionPlan;
}

uint32_t Upscaling::GetRuntimeResolutionWorkFrame() const
{
	return GetFrameScopedUpscalingWorkFrame();
}

float Upscaling::ResolveRuntimeMipBias(bool a_temporal)
{
	if (!loaded)
		return 0.0f;

	Util::OCUExternalUpscalerState externalState{};
	if (Util::TryReadOCUExternalUpscalerState(externalState) &&
		IsOpenCompositeExternalUpscalerActive(externalState)) {
		TraceOCUExternalMipBiasState(externalState);
		return externalState.mipBias;
	}

	if (!a_temporal)
		return 0.0f;

	auto* state = globals::state;
	if (!state || !globals::game::graphicsState)
		return 0.0f;

	EnsureRuntimeResolutionStateCurrent();
	if (runtimeResolutionPlan.owner == ResolutionOwner::VRRenderScaleMode) {
		return ResolveMaterialMipBias(
			runtimeResolutionPlan.upscaleMethod,
			runtimeResolutionPlan.engineRenderSize,
			runtimeResolutionPlan.finalOutputSize);
	}

	return ResolveMaterialMipBias(
		runtimeResolutionPlan.upscaleMethod,
		Util::ConvertToDynamic(state->screenSize, true),
		state->screenSize);
}

void Upscaling::RefreshRuntimeResolutionState()
{
	RefreshRuntimeResolutionState(GetGuardedNativeStabilizationProfile());
}

VRVendorRelatchPolicy::NativeResolutionPlanKey Upscaling::GetNativeResolutionPlanKey(
	const std::optional<VRRenderScaleProfileSnapshot>& a_guardedNative) noexcept
{
	if (!a_guardedNative)
		return {};
	return {
		a_guardedNative->transitionEpoch,
		a_guardedNative->contractGeneration,
		a_guardedNative->displayEyeWidth,
		a_guardedNative->displayEyeHeight,
	};
}

void Upscaling::RefreshRuntimeResolutionState(
	const std::optional<VRRenderScaleProfileSnapshot>& a_guardedNative)
{
	const auto requestedUpscaleMethod = GetConfiguredUpscaleMethodForTransition();
	perfMode.UpdateRestartRequiredState(settings, requestedUpscaleMethod);
	RefreshRuntimeResolutionPlan(a_guardedNative);
	runtimeResolutionStateLastRefreshFrame = GetFrameScopedUpscalingWorkFrame();
}

void Upscaling::EnsureRuntimeResolutionStateCurrent()
{
	const uint32_t currentFrame = GetFrameScopedUpscalingWorkFrame();
	const auto guardedNative = GetGuardedNativeStabilizationProfile();
	if (VRVendorRelatchPolicy::CanReuseRuntimeResolutionPlan(
			runtimeResolutionStateLastRefreshFrame, currentFrame,
			runtimeResolutionPlan.nativeStabilization, GetNativeResolutionPlanKey(guardedNative))) {
		return;
	}

	RefreshRuntimeResolutionState(guardedNative);
}

void Upscaling::RefreshRuntimeResolutionPlan(
	const std::optional<VRRenderScaleProfileSnapshot>& guardedNative)
{
	RuntimeResolutionPlan plan{};
	plan.nativeStabilization = GetNativeResolutionPlanKey(guardedNative);
	plan.upscaleMethod = guardedNative ? guardedNative->method : GetRuntimeUpscaleMethod();
	plan.qualityMode = GetRuntimeQualityMode();
	plan.vendorMethod = IsVendorUpscalingMethod(plan.upscaleMethod);
	plan.knownMenuContextActive = IsKnownGameMenuContextActive();
	plan.menuContextActive = IsKnownGameMenuContextActive();
	plan.loadingMenuActive = IsLoadingMenuContextActive();
	plan.perfModeRestartRequired = perfMode.HasRestartRequiredChange();

	auto* state = globals::state;
	const float2 screenSize = state ? state->screenSize : float2{ 0.0f, 0.0f };
	plan.trueHMDDisplaySize = screenSize;
	plan.engineRenderSize = state ? Util::ConvertToDynamic(screenSize) : screenSize;
	plan.finalOutputSize = screenSize;

	// In VR vendor paths, the engine dynamic-resolution ratios are temporarily forced to 1:1
	// during full-resolution presentation phases. The runtime plan should keep using the
	// intended upscaling ratio so history/resource sizing does not oscillate every frame.
	auto resolveVendorDynamicRenderSize = [&](const float2& a_displaySize) {
		if (a_displaySize.x <= 0.0f || a_displaySize.y <= 0.0f)
			return a_displaySize;

		auto resolveScale = [](float a_scale) {
			return std::isfinite(a_scale) && a_scale > 0.0f ? std::clamp(a_scale, 0.0f, 1.0f) : 1.0f;
		};
		auto scaleDimension = [](float a_dimension, float a_scale) {
			const float scaled = a_dimension * a_scale;
			return std::isfinite(scaled) && scaled > 0.0f ? std::max(1.0f, std::floor(scaled + 0.5f)) : 1.0f;
		};

		// The plan owns this frame's resource and render dimensions. Derive both
		// from the requested quality instead of the previous frame's applied scale.
		const float qualityScale = resolveScale(
			GetQualityModeResolutionScale(plan.qualityMode));
		const float scaleX = qualityScale;
		const float scaleY = qualityScale;
		return float2{
			scaleDimension(a_displaySize.x, scaleX),
			scaleDimension(a_displaySize.y, scaleY)
		};
	};

	if (guardedNative) {
		// Keep the newly applied native targets until the guard accepts stereo.
		// The saved FSR preference and its restart state belong to the later replay.
		const float2 nativeSize{
			static_cast<float>(guardedNative->displayEyeWidth * 2u),
			static_cast<float>(guardedNative->displayEyeHeight)
		};
		plan.trueHMDDisplaySize = nativeSize;
		plan.engineRenderSize = nativeSize;
		plan.finalOutputSize = nativeSize;
		plan.perfModeRestartRequired = false;
	} else if (IsVRRenderScaleModeLatched()) {
		const float2 displaySize = perfMode.GetDisplayScreenSize();
		const float2 renderSize = perfMode.GetRenderScreenSize();
		if (displaySize.x > 0.0f && displaySize.y > 0.0f)
			plan.trueHMDDisplaySize = displaySize;
		if (renderSize.x > 0.0f && renderSize.y > 0.0f)
			plan.engineRenderSize = renderSize;
		plan.finalOutputSize = plan.trueHMDDisplaySize;
		plan.owner = ResolutionOwner::VRRenderScaleMode;
		plan.outputTarget = UpscalingOutputTarget::SubmitStageIntermediate;
	} else if (plan.vendorMethod &&
			   GetQualityModeResolutionScale(plan.qualityMode) <
				   kDynamicResolutionUpscalingScaleThreshold) {
		plan.engineRenderSize = resolveVendorDynamicRenderSize(plan.trueHMDDisplaySize);
		plan.owner = ResolutionOwner::VendorDynamicResolution;
		const bool dlssUsesSharpenerOutput =
			plan.upscaleMethod == UpscaleMethod::kDLSS &&
			ShouldApplyDLSSSharpening();
		plan.outputTarget = dlssUsesSharpenerOutput ?
		                        UpscalingOutputTarget::Sharpener :
		                        UpscalingOutputTarget::Main;
	}

	plan.foveatedActive = IsFoveatedVendorDispatchEnabled(plan.upscaleMethod);
	plan.peripheryTAAActive = IsPeripheryTAAEnabled(plan.upscaleMethod);
	if (plan.foveatedActive) {
		const bool usePeripheryTAAProfile = plan.peripheryTAAActive;
		const bool usePeripheryTAAPath = IsPeripheryTAAPathActive(plan.upscaleMethod);
		const auto profile = GetFoveatedMaskProfileParams(settings, usePeripheryTAAProfile);
		const float centerFeather = GetNormalFoveatedBlendFeather(
			settings, usePeripheryTAAPath);
		auto centerOffsets = GetResolvedFoveatedMaskCenterOffsets(usePeripheryTAAProfile);

		const uint32_t eyeDivisor = 2u;
		const uint32_t inputWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(plan.engineRenderSize.x) / eyeDivisor);
		const uint32_t inputHeight = ClampPositiveDimension(plan.engineRenderSize.y);
		const uint32_t outputWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(plan.finalOutputSize.x) / eyeDivisor);
		const uint32_t outputHeight = ClampPositiveDimension(plan.finalOutputSize.y);
		const float peripheryTAAOuterScale = plan.peripheryTAAActive ?
		                                         ClampPeripheryTAAOuterScaleForCenter(
													 settings.periphery_taa_outer_scale,
													 profile.centerScale) :
		                                         0.0f;
		plan.foveatedRegion = FoveatedRegionPlan::Build(
			inputWidthPerEye,
			inputHeight,
			outputWidthPerEye,
			outputHeight,
			profile.centerScale,
			centerFeather,
			profile.centerHorizontalScale,
			centerOffsets,
			0u,
			peripheryTAAOuterScale);
	}

	runtimeResolutionPlan = plan;
	LogRuntimeResolutionPlanIfChanged(runtimeResolutionPlan);
}

bool Upscaling::IsRenderScaleModeRequested() const
{

	if (!IsRenderScaleMethodEligible(GetConfiguredUpscaleMethodForTransition()))
		return false;

	return GetVRRenderScaleModeRequested();
}

bool Upscaling::GetVRRenderScaleModePreference() const
{
	return GetPendingVRRenderScaleDesiredProfile().renderScaleModePreference;
}

bool Upscaling::GetVRRenderScalePreferenceForSelection(UpscaleMethod a_targetMethod) const
{
	return VRRenderScaleModePolicy::ResolveSelectionPreference(
		IsRenderScaleMethodEligible(a_targetMethod),
		settings.renderScaleLinkedToUpscaling,
		GetVRRenderScaleModePreference());
}

bool Upscaling::GetVRRenderScaleModeRequested() const
{
	// The master shader switch cannot strand VR on a reduced physical target.
	// While it is off (or waiting to turn off), preserve the configured setting
	// but make native resolution the runtime request.
	if (globals::shaderCache && !globals::shaderCache->IsEnableRequested())
		return false;

	if (IsOpenCompositeUpscalingBlocked())
		return false;
	if (IsVRStartupMainMenuRenderStateActive())
		return false;
	if (IsVRStartupNativeFallbackRestartRequired()) {
		return false;
	}

	return GetPendingVRRenderScaleDesiredProfile().renderScaleModeEnabled;
}

bool Upscaling::CanUseVRRenderScaleMode() const
{

	if (IsOpenCompositeUpscalingBlocked())
		return false;
	if (IsRenderDocUpscalingBlocked())
		return false;

	if (!IsRenderScaleMethodEligible(GetConfiguredUpscaleMethodForTransition()))
		return false;

	return IsRenderScaleQualityMode(GetEffectiveUpscalingQualityMode());
}

bool Upscaling::IsVRRenderScaleModeLatched() const
{
	if (g_vrNativeRenderTargetRecreateOverrideActive)
		return false;

	if (IsOpenCompositeUpscalingBlocked())
		return false;
	if (IsRenderDocUpscalingBlocked())
		return false;
	if (IsSubmitStageDeviceLost())
		return false;

	const auto& boot = perfMode.GetBootSnapshot();
	return boot.valid &&
	       boot.active &&
	       boot.renderScaleEnabled &&
	       boot.perfModeEnabled &&
	       boot.renderEyeWidth != 0 &&
	       boot.renderEyeHeight != 0 &&
	       IsRenderScaleMethodEligible(boot.method) &&
	       IsRenderScaleQualityMode(boot.qualityMode);
}

bool Upscaling::IsVRRenderScaleModeActive() const
{
	return IsPerfModeActive();
}

Upscaling::VRRenderScaleStatus Upscaling::GetVRRenderScaleModeStatus() const
{

	const bool renderScaleToggleRequested = GetVRRenderScaleModePreference();
	const bool active = IsVRRenderScaleModeLatched();
	const bool runtimeBlocked =
		IsOpenCompositeUpscalingBlocked() ||
		IsRenderDocUpscalingBlocked() ||
		IsSubmitStageDeviceLost();
	const auto controllerState =
		vrRenderScaleTransitionState.load(std::memory_order_acquire);
	const bool controllerTransitionPending =
		controllerState != VRRenderScaleTransitionState::Idle &&
		controllerState != VRRenderScaleTransitionState::Active;
	const bool relatchPending =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		HasPendingVRRenderScaleTransition() ||
		controllerTransitionPending;
	if (!renderScaleToggleRequested && !active && !relatchPending && !perfMode.HasRestartRequiredChange())
		return VRRenderScaleStatus::Disabled;

	if (runtimeBlocked)
		return VRRenderScaleStatus::RuntimeBlocked;

	if (relatchPending)
		return VRRenderScaleStatus::PendingRelatch;

	if (perfMode.HasRestartRequiredChange())
		return VRRenderScaleStatus::RestartRequired;

	if (active) {
		const auto& boot = perfMode.GetBootSnapshot();
		if (IsVRRenderScalePhysicalContractConverged(boot.method, boot.qualityMode))
			return VRRenderScaleStatus::Active;

		return VRRenderScaleStatus::PendingRelatch;
	}

	if (!IsRenderScaleMethodEligible(GetConfiguredUpscaleMethodForTransition()))
		return VRRenderScaleStatus::IneligibleMethod;

	if (!IsRenderScaleQualityMode(GetEffectiveUpscalingQualityMode()))
		return VRRenderScaleStatus::NativeQuality;

	return VRRenderScaleStatus::PendingRelatch;
}

const char* Upscaling::GetVRRenderScaleModeStatusName(VRRenderScaleStatus a_status)
{
	switch (a_status) {
	case VRRenderScaleStatus::Disabled:
		return "Disabled";
	case VRRenderScaleStatus::IneligibleMethod:
		return "Ineligible method";
	case VRRenderScaleStatus::NativeQuality:
		return "Native quality";
	case VRRenderScaleStatus::RuntimeBlocked:
		return "Runtime blocked";
	case VRRenderScaleStatus::PendingRelatch:
		return "Pending relatch";
	case VRRenderScaleStatus::Active:
		return "Active";
	case VRRenderScaleStatus::RestartRequired:
		return "Restart required";
	default:
		return "Unknown";
	}
}

bool Upscaling::IsVRStartupNativeFallbackSavedIntentActive() const
{
	if (!IsVRStartupNativeFallbackRestartRequired()) {
		return false;
	}

	return perfMode.IsEligible(
		settings,
		GetConfiguredUpscaleMethodForTransition());
}

bool Upscaling::CanRetryVRStartupNativeFallbackFromCSMenu(
	bool a_forceMemorySample)
{
	if (!IsVRStartupNativeFallbackRestartRequired()) {
		return false;
	}

	auto* state = globals::state;
	if (!state)
		return false;
	if (a_forceMemorySample &&
		!SampleVRRenderScaleMemory(
			true,
			"explicit startup native fallback retry")) {
		return false;
	}

	EnsureRuntimeResolutionStateCurrent();
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	return CanRetryVRStartupNativeFallbackFromSnapshot(
		controller,
		controller.state == VRRenderScaleTransitionState::Idle && !HasPendingVRUpscalingTransition());
}

bool Upscaling::CanRetryVRStartupNativeFallbackFromSnapshot(
	const VRRenderScaleTransitionSnapshot& a_controller,
	bool a_transitionReady) const
{
	if (!IsVRStartupNativeFallbackRestartRequired()) {
		return false;
	}

	auto* state = globals::state;
	if (!state)
		return false;

	const auto& plan = GetRuntimeResolutionPlan();
	const auto& boot = perfMode.GetBootSnapshot();
	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	const bool memorySampleFresh =
		a_controller.memory.valid &&
		a_controller.memory.systemCommitValid &&
		a_controller.memory.sampleFrame != 0 &&
		currentFrame >= a_controller.memory.sampleFrame &&
		currentFrame - a_controller.memory.sampleFrame <=
			kVRStartupNativeFallbackRetryMemorySampleMaxAgeFrames;
	const bool memoryPressureRecovered =
		a_controller.memory.pressure == VRRenderScaleMemoryPressure::Normal ||
		a_controller.memory.pressure == VRRenderScaleMemoryPressure::Elevated;
	const uint32_t lastOutOfMemoryFrame =
		vrRenderScaleLastOutOfMemoryFailureFrame.load(
			std::memory_order_acquire);
	const bool noRecentOutOfMemory =
		lastOutOfMemoryFrame == 0 ||
		(currentFrame >= lastOutOfMemoryFrame &&
			currentFrame - lastOutOfMemoryFrame >
				kVRRenderScaleRecentOutOfMemoryGuardFrames);
	const uint32_t expectedWidth = ClampPositiveDimension(state->screenSize.x);
	const uint32_t expectedHeight = ClampPositiveDimension(state->screenSize.y);
	const bool exactNativeRuntimePlan =
		GetRuntimeUpscaleMethod() == UpscaleMethod::kNONE &&
		plan.upscaleMethod == UpscaleMethod::kNONE &&
		plan.owner == ResolutionOwner::Native &&
		!plan.vendorMethod &&
		!plan.loadingMenuActive &&
		ClampPositiveDimension(plan.engineRenderSize.x) == expectedWidth &&
		ClampPositiveDimension(plan.engineRenderSize.y) == expectedHeight &&
		ClampPositiveDimension(plan.finalOutputSize.x) == expectedWidth &&
		ClampPositiveDimension(plan.finalOutputSize.y) == expectedHeight;
	const bool transitionReady =
		a_transitionReady &&
		!a_controller.postLoadRecovery.active &&
		!pendingPerfModeRenderTargetRecreate.load(
			std::memory_order_acquire) &&
		!perfModeRenderTargetRecreateInProgress.load(
			std::memory_order_acquire) &&
		!postLoadRuntimeResetPending.load(std::memory_order_acquire);
	const bool physicalRecoveryResolved =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) == 0 &&
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) == 0 &&
		!vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
			std::memory_order_acquire) &&
		!HasLiveVRRenderScaleProviderNeutralRecoveryWorker();

	return VRVendorRelatchPolicy::CanAdmitStartupNativeFallbackExplicitRetry({
		.fallbackActive = true,
		.explicitCSMenuRequest = true,
		.savedTargetActive = IsVRStartupNativeFallbackSavedIntentActive(),
		.startupPresentationReleased =
			!IsVRStartupMainMenuRenderStateActive() &&
			!vrStartupRenderScaleDirectHandoffActive.load(
				std::memory_order_acquire) &&
			!vrStartupRenderScaleBootSizingRecognized.load(
				std::memory_order_acquire),
		.completedWorldFrame =
			HasCompletedVRWorldFrameAfterLatestLoad(state),
		.exactNativeRuntimePlan = exactNativeRuntimePlan,
		.bootLatchAbsent = !boot.valid,
		.transitionIdle = transitionReady,
		.physicalRecoveryResolved = physicalRecoveryResolved,
		.memorySampleFresh = memorySampleFresh,
		.memoryPressureRecovered = memoryPressureRecovered,
		.deviceHealthy = !IsSubmitStageDeviceLost(),
		.noRecentOutOfMemory = noRecentOutOfMemory,
		.shaderPipelineEnabled =
			globals::shaderCache &&
			globals::shaderCache->IsEnableRequested(),
	});
}

bool Upscaling::IsPerfModeActive() const
{
	if (g_vrNativeRenderTargetRecreateOverrideActive)
		return false;
	if (IsOpenCompositeUpscalingBlocked())
		return false;
	if (IsRenderDocUpscalingBlocked())
		return false;

	if (!CanActivateVRRenderScaleRuntime(*this))
		return false;

	return perfMode.IsActive(settings, GetUpscaleMethod());
}

bool Upscaling::GetPerfModeRequested() const
{
	const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	if (desiredProfile.HasPendingSettings())
		return desiredProfile.perfModeEnabled && desiredProfile.renderScaleModeEnabled;

	return GetVRRenderScaleModeRequested() && ClampToggleUInt(settings.perfMode) != 0;
}

void Upscaling::SetPerfModeRequested(bool a_enabled, const char* a_reason, bool a_allowDefer, VRUpscalingTransitionOrigin a_origin)
{
	if (ApplyOpenCompositeUpscalingBlocker(true))
		return;

	const auto configuredMethod = GetConfiguredUpscaleMethodForTransition();
	if (a_allowDefer &&
		IsRenderScaleMethodEligible(configuredMethod)) {
		const uint32_t effectiveQualityMode = GetEffectiveUpscalingQualityMode();
		const uint32_t qualityMode = a_enabled && !IsRenderScaleQualityMode(effectiveQualityMode) ? kDefaultRenderScaleQualityMode : effectiveQualityMode;
		SetVRUpscalingTransitionProfile(a_enabled, qualityMode, GetEffectiveDLSSPreset(), a_reason, a_origin);
		return;
	}

	bool renderScaleSettingsChanged = false;
	if (a_enabled) {
		if (!IsRenderScaleMethodEligible(configuredMethod)) {
			a_enabled = false;
			if (settings.renderScaleMode != 0) {
				settings.renderScaleMode = 0;
				renderScaleSettingsChanged = true;
			}
		}
	}

	if (a_enabled) {
		if (settings.renderScaleMode != 1) {
			settings.renderScaleMode = 1;
			renderScaleSettingsChanged = true;
		}
		const UpscaleMethod requestedMethod = configuredMethod;
		const uint32_t requestedQualityMode = requestedMethod == UpscaleMethod::kDLSS ?
		                                          GetEffectiveUpscalingQualityMode() :
		                                          settings.qualityMode;
		if (!IsRenderScaleQualityMode(requestedQualityMode)) {
			settings.qualityMode = kDefaultRenderScaleQualityMode;
			renderScaleSettingsChanged = true;
		}
	}

	const uint32_t requested = a_enabled ? 1u : 0u;
	const bool activeMatchesRequest =
		IsVRRenderScaleModeLatched() == a_enabled &&
		(!a_enabled || IsVRRenderScalePhysicalContractConverged(configuredMethod, settings.qualityMode));
	if (ClampToggleUInt(settings.perfMode) == requested && activeMatchesRequest && !perfMode.HasRestartRequiredChange()) {
		if (renderScaleSettingsChanged) {
			InvalidateFrameScopedUpscalingState();
			RequestHistoryReset();
			RequestPerfModeRenderTargetRecreate(a_reason, a_origin);
		}
		return;
	}

	settings.perfMode = requested;
	InvalidateFrameScopedUpscalingState();
	RequestHistoryReset();
	RequestPerfModeRenderTargetRecreate(a_reason, a_origin);
}

Upscaling::UpscalingTransitionApplyResult Upscaling::ApplyCSMenuUpscalingTransition(UpscaleMethod a_targetMethod, bool a_renderScaleModeEnabled, uint32_t a_qualityMode, uint32_t a_dlssPreset, const char* a_reason, VRUpscalingTransitionOrigin a_origin, uint64_t a_bufferedStabilizerDoorHandoffSerial, std::optional<bool> a_targetFSR4RuntimeEnable, VRVendorRelatchPolicy::StartupNativeFallbackControl a_startupFallbackControl, bool a_directMenuEdit)
{
	if (ApplyOpenCompositeUpscalingBlocker(true))
		return {
			.disposition = UpscalingTransitionApplyDisposition::Rejected,
			.rejection = UpscalingTransitionApplyRejection::OpenComposite,
		};

	const bool directMenuEdit =
		a_directMenuEdit &&
		a_origin == VRUpscalingTransitionOrigin::CSMenu;
	const bool allowPendingDLSSSelection =
		a_targetMethod == UpscaleMethod::kDLSS &&
		!streamline.featureCheckComplete;
	const bool allowDLSSSelection = streamline.featureDLSS || allowPendingDLSSSelection;
	const int maxMethodValue = allowDLSSSelection ?
	                               static_cast<int>(UpscaleMethod::kDLSS) :
	                               static_cast<int>(UpscaleMethod::kFSR);
	const int targetMethodValue = std::clamp(static_cast<int>(a_targetMethod), static_cast<int>(UpscaleMethod::kNONE), maxMethodValue);
	const UpscaleMethod targetMethod = static_cast<UpscaleMethod>(targetMethodValue);
	const auto previousMethod = GetUpscaleMethod();
	const uint32_t qualityMode = std::min(a_qualityMode, kQualityModeMaxIndex);
	const uint32_t dlssPreset = ClampDLSSPresetUInt(a_dlssPreset);
	const auto currentDesiredProfile = GetPendingVRRenderScaleDesiredProfile();
	const bool targetFSR4RuntimeEnable =
		a_targetFSR4RuntimeEnable.value_or(
			currentDesiredProfile.fsr4RuntimeEnabled);
	const bool renderScaleQuality = IsRenderScaleQualityMode(qualityMode);
	const bool previousRenderScaleRelevant =
		IsVRRenderScaleTransitionSafetyRelevant(*this, previousMethod);
	const bool targetMethodRenderScaleEligible = IsRenderScaleMethodEligible(targetMethod);
	const auto targetRenderScale = VRRenderScaleModePolicy::Resolve(
		targetMethodRenderScaleEligible, renderScaleQuality, a_renderScaleModeEnabled);
	const bool targetRenderScalePreference = targetRenderScale.preference;
	const bool targetRenderScaleMode = targetRenderScale.enabled;
	const bool renderScalePreferenceTargetChanged = currentDesiredProfile.renderScaleModePreference != targetRenderScalePreference;
	// Recovery must be able to restore native targets while NR remains inactive.
	if (a_origin != VRUpscalingTransitionOrigin::RecoveryRelatch &&
		!IsNeuralRenderingUpscalingProfileAllowed(targetMethod, qualityMode, targetRenderScaleMode)) {
		return {
			.disposition = UpscalingTransitionApplyDisposition::Rejected,
			.rejection = UpscalingTransitionApplyRejection::NeuralRenderScaleRequired,
		};
	}
	const bool startupNativeFallbackActive =
		IsVRStartupNativeFallbackRestartRequired();
	const bool startupFallbackControlRequested =
		a_startupFallbackControl !=
		VRVendorRelatchPolicy::StartupNativeFallbackControl::None;
	if (startupNativeFallbackActive && !startupFallbackControlRequested) {
		logger::debug(
			"[VRRenderScale] Ignored non-explicit transition while the terminal startup native fallback is active. origin={} method={} renderScaleMode={} reason={}.",
			magic_enum::enum_name(a_origin),
			magic_enum::enum_name(targetMethod),
			BoolText(targetRenderScaleMode),
			a_reason ? a_reason : "unspecified");
		return {
			.disposition = UpscalingTransitionApplyDisposition::Rejected,
			.rejection =
				UpscalingTransitionApplyRejection::StartupNativeFallback,
		};
	}
	const bool methodChanged = previousMethod != targetMethod;
	const bool vendorEvaluationRelatchRequired =
		VRVendorRelatchPolicy::NeedsVendorEvaluationRelatch({
			.methodChanged = methodChanged,
			.previousMethodUsesVendor =
				IsVendorUpscalingMethod(previousMethod),
			.targetMethodUsesVendor =
				IsVendorUpscalingMethod(targetMethod),
			.targetMethodIsDLSS = targetMethod == UpscaleMethod::kDLSS,
			.targetMethodIsFSR = targetMethod == UpscaleMethod::kFSR,
			.targetRenderScaleActive = targetRenderScaleMode,
			.fsrRuntimeSelectionChanged =
				targetMethod == UpscaleMethod::kFSR &&
				currentDesiredProfile.fsr4RuntimeEnabled !=
					targetFSR4RuntimeEnable,
		});
	const bool methodRelatchRequired =
		methodChanged &&
		(previousRenderScaleRelevant || targetRenderScaleMode ||
			vendorEvaluationRelatchRequired);
	const bool qualityTargetChanged = GetEffectiveUpscalingQualityMode() != qualityMode;
	const bool renderScaleTargetChanged = IsRenderScaleModeRequested() != targetRenderScaleMode;
	const bool hasPendingRequest = HasPendingVRUpscalingTransition();
	const bool dlssPresetTargetChanged =
		currentDesiredProfile.dlssPreset != dlssPreset;
	const bool dlssPresetChanged =
		targetMethod == UpscaleMethod::kDLSS &&
		dlssPresetTargetChanged;
	const bool fsr4RuntimeTargetChanged =
		currentDesiredProfile.fsr4RuntimeEnabled !=
		targetFSR4RuntimeEnable;
	const bool fsr4RuntimeSelectionChanged =
		targetMethod == UpscaleMethod::kFSR &&
		fsr4RuntimeTargetChanged;
	const bool fsr4RuntimeRelatchRequired =
		fsr4RuntimeSelectionChanged &&
		(targetMethod == UpscaleMethod::kFSR ||
			targetRenderScaleMode ||
			(currentDesiredProfile.method == UpscaleMethod::kFSR &&
				currentDesiredProfile.renderScaleModeEnabled) ||
			IsVRRenderScaleModeLatched());
	const bool bufferedStabilizerDoorHandoff =
		a_origin == VRUpscalingTransitionOrigin::VRAPI &&
		a_bufferedStabilizerDoorHandoffSerial != 0;
	const bool duplicatePendingTarget =
		hasPendingRequest &&
		!bufferedStabilizerDoorHandoff &&
		currentDesiredProfile.origin == a_origin &&
		currentDesiredProfile.method == targetMethod &&
		currentDesiredProfile.qualityMode == qualityMode &&
		currentDesiredProfile.renderScaleModePreference == targetRenderScalePreference &&
		currentDesiredProfile.renderScaleModeEnabled == targetRenderScaleMode &&
		currentDesiredProfile.perfModeEnabled == targetRenderScaleMode &&
		currentDesiredProfile.dlssPreset == dlssPreset &&
		currentDesiredProfile.fsr4RuntimeEnabled == targetFSR4RuntimeEnable &&
		currentDesiredProfile.directMenuEdit == directMenuEdit;
	if (duplicatePendingTarget) {
		return {
			.disposition = UpscalingTransitionApplyDisposition::Coalesced,
			.requestID = currentDesiredProfile.requestID,
			.transitionEpoch = currentDesiredProfile.transitionEpoch,
		};
	}

	const bool bufferedProfileChanged =
		methodChanged ||
		qualityTargetChanged ||
		renderScalePreferenceTargetChanged ||
		renderScaleTargetChanged ||
		dlssPresetChanged ||
		fsr4RuntimeSelectionChanged;

	const bool physicalRelatchInFlight =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire);
	const bool physicalContractRecoveryRequired =
		targetRenderScaleMode &&
		!physicalRelatchInFlight &&
		!IsVRRenderScalePhysicalContractConverged(
			targetMethod,
			qualityMode,
			targetFSR4RuntimeEnable);
	const bool bufferedPhysicalContractMismatch =
		bufferedStabilizerDoorHandoff &&
		(GetPerfModeRequested() != targetRenderScaleMode ||
			IsVRRenderScaleModeLatched() != targetRenderScaleMode ||
			perfMode.HasRestartRequiredChange() ||
			(targetRenderScaleMode &&
				!IsVRRenderScalePhysicalContractConverged(
					targetMethod,
					qualityMode,
					targetFSR4RuntimeEnable)));
	const auto controllerSnapshot = GetVRRenderScaleTransitionSnapshot();
	const bool controllerHasTarget = HasCurrentVRRenderScaleControllerTarget(
		controllerSnapshot,
		targetMethod,
		targetRenderScaleMode,
		qualityMode,
		dlssPreset,
		targetFSR4RuntimeEnable);
	const bool apiControllerPublicationRequired =
		a_origin == VRUpscalingTransitionOrigin::VRAPI &&
		!controllerHasTarget;
	const bool postLoadControllerPublicationRequired =
		a_origin == VRUpscalingTransitionOrigin::PostLoadSync &&
		VRVendorRelatchPolicy::ShouldPublishStabilizerDestinationProfile(
			true,
			controllerHasTarget);
	const bool controllerPublicationRequired =
		apiControllerPublicationRequired ||
		postLoadControllerPublicationRequired;

	const bool stageVRUpscalingChange =
		(startupNativeFallbackActive && startupFallbackControlRequested) ||
		(bufferedStabilizerDoorHandoff &&
			(bufferedProfileChanged || bufferedPhysicalContractMismatch)) ||
		hasPendingRequest ||
		physicalContractRecoveryRequired ||
		fsr4RuntimeRelatchRequired ||
		dlssPresetChanged ||
		controllerPublicationRequired ||
		((targetMethodRenderScaleEligible && ShouldStageVRRenderScaleTransition(targetRenderScaleMode, qualityMode)) ||
			methodRelatchRequired);
	if (stageVRUpscalingChange && !ShouldAcceptVRUpscalingTransitionRequest(*this, a_origin)) {
		return {
			.disposition = UpscalingTransitionApplyDisposition::Rejected,
			.rejection = UpscalingTransitionApplyRejection::TransitionOwnership,
		};
	}

	if (stageVRUpscalingChange) {
		const auto queueResult = QueueVRRenderScaleRequest(
			targetMethod,
			targetRenderScalePreference,
			qualityMode,
			dlssPreset,
			targetFSR4RuntimeEnable,
			a_origin,
			bufferedStabilizerDoorHandoff ?
				a_bufferedStabilizerDoorHandoffSerial :
				0,
			a_startupFallbackControl,
			directMenuEdit);
		if (!queueResult.Accepted()) {
			return {
				.disposition = UpscalingTransitionApplyDisposition::Rejected,
				.rejection = UpscalingTransitionApplyRejection::QueueRejected,
			};
		}
		if (!queueResult.Published()) {
			return {
				.disposition = queueResult.disposition == VRRenderScaleRequestQueueDisposition::Coalesced ?
				                   UpscalingTransitionApplyDisposition::Coalesced :
				                   UpscalingTransitionApplyDisposition::Deferred,
				.requestID = queueResult.requestID,
				.transitionEpoch = queueResult.transitionEpoch,
			};
		}

		uint64_t transitionCoverLoadingSerial =
			bufferedStabilizerDoorHandoff ?
				a_bufferedStabilizerDoorHandoffSerial :
				0;
		if (transitionCoverLoadingSerial == 0 &&
			a_origin != VRUpscalingTransitionOrigin::CSMenu &&
			(GetVRLoadingState().IsOpen() ||
				IsLoadingTransitionTailActive(globals::state))) {
			transitionCoverLoadingSerial =
				GetVRLoadingState().Serial();
		}
		if (transitionCoverLoadingSerial != 0) {
			ArmVRRenderTransitionCompositorCover(
				transitionCoverLoadingSerial,
				a_reason);
		}

		uint32_t* currentUpscaleMode = (streamline.featureDLSS || targetMethod == UpscaleMethod::kDLSS) ? &settings.upscaleMethod : &settings.upscaleMethodNoDLSS;
		*currentUpscaleMode = static_cast<uint32_t>(targetMethod);
		if (methodChanged)
			InvalidateFrameScopedUpscalingState();
		RequestHistoryReset();
		return {
			.disposition = UpscalingTransitionApplyDisposition::Queued,
			.requestID = queueResult.requestID,
			.transitionEpoch = queueResult.transitionEpoch,
		};
	}

	uint32_t* currentUpscaleMode = (streamline.featureDLSS || targetMethod == UpscaleMethod::kDLSS) ? &settings.upscaleMethod : &settings.upscaleMethodNoDLSS;
	*currentUpscaleMode = static_cast<uint32_t>(targetMethod);
	if (methodChanged)
		InvalidateFrameScopedUpscalingState();

	bool qualityChanged = false;
	bool presetChanged = false;
	bool fsr4RuntimeSettingChanged = false;

	const uint32_t requestedRenderScaleMode = targetRenderScalePreference ? 1u : 0u;
	const bool renderScaleModeChanged = settings.renderScaleMode != requestedRenderScaleMode;
	settings.renderScaleMode = requestedRenderScaleMode;

	const bool qualitySettingChanged = settings.qualityMode != qualityMode;
	if (qualitySettingChanged) {
		settings.qualityMode = qualityMode;
		qualityChanged = true;
		presetChanged = true;
	}
	const bool dlssSettingChanged = settings.dlssPreset != dlssPreset;
	if (dlssSettingChanged) {
		settings.dlssPreset = dlssPreset;
		presetChanged = targetMethod == UpscaleMethod::kDLSS;
	}
	const bool fsr4RuntimeValueChanged =
		settings.fsr4RuntimeEnable != targetFSR4RuntimeEnable;
	if (fsr4RuntimeValueChanged) {
		settings.fsr4RuntimeEnable = targetFSR4RuntimeEnable;
		fsr4RuntimeSettingChanged = targetMethod == UpscaleMethod::kFSR;
	}

	if (presetChanged || renderScaleModeChanged || fsr4RuntimeSettingChanged) {
		InvalidateFrameScopedUpscalingState();
		RequestHistoryReset();
	}

	const uint32_t requestedPerfMode = targetRenderScaleMode ? 1u : 0u;

	if (renderScaleModeChanged ||
		renderScaleTargetChanged ||
		qualityChanged ||
		ClampToggleUInt(settings.perfMode) != requestedPerfMode ||
		IsVRRenderScaleModeLatched() != targetRenderScaleMode ||
		physicalContractRecoveryRequired) {
		SetPerfModeRequested(targetRenderScaleMode, a_reason, false, a_origin);
	}

	return {
		.disposition = methodChanged || qualitySettingChanged ||
		                       renderScaleModeChanged || dlssSettingChanged ||
		                       fsr4RuntimeValueChanged ?
		                   UpscalingTransitionApplyDisposition::AppliedSynchronously :
		                   UpscalingTransitionApplyDisposition::NoChange,
	};
}

void Upscaling::SetVRUpscalingTransitionProfile(bool a_renderScaleModeEnabled, uint32_t a_qualityMode, uint32_t a_dlssPreset, const char* a_reason, VRUpscalingTransitionOrigin a_origin)
{
	ApplyCSMenuUpscalingTransition(GetConfiguredUpscaleMethodForTransition(), a_renderScaleModeEnabled, a_qualityMode, a_dlssPreset, a_reason, a_origin);
}

bool Upscaling::IsPerfModePresentationActive() const
{
	return IsPerfModeActive() && perfMode.HasKnownHMDSize();
}

bool Upscaling::IsPresentationUpscalingActive() const
{
	return IsSubmitStageUpscalingActive();
}

void Upscaling::RecordTrueHMDRenderTargetSize(uint32_t a_eyeWidth, uint32_t a_eyeHeight)
{
	perfMode.RecordTrueHMDSize(a_eyeWidth, a_eyeHeight);
}

bool Upscaling::ConsumePerfModeBootLatchCreate()
{
	return perfModeAllowBootLatchCreate.exchange(false, std::memory_order_acq_rel);
}

bool Upscaling::DecideStartupRenderTargetSize(uint32_t a_eyeWidth, uint32_t a_eyeHeight)
{
	// Only the first question counts: after it the targets exist, and changing the
	// answer would no longer describe them.
	if (startupRenderTargetSize.IsDecided())
		return false;

	// The same size Render Scale itself would pick for the saved quality level.
	const float renderScale = GetQualityModeResolutionScale(settings.qualityMode);
	const uint32_t width = ScaleVRRenderDimension(a_eyeWidth, renderScale);
	const uint32_t height = ScaleVRRenderDimension(a_eyeHeight, renderScale);
	// Every condition has to hold; otherwise Skyrim starts with full-size targets as before.
	const bool admitted = VRStartupRenderTargetSize::IsAdmitted({
		.loaded = loaded,
		.isVR = REL::Module::IsVR(),
		.requested = settings.renderScaleStartupTargets,
		.shadersRequested = !globals::shaderCache || globals::shaderCache->IsEnableRequested(),
		.renderScaleEligible = perfMode.IsEligible(settings, GetConfiguredUpscaleMethodForTransition()),
		.upscalingBlocked = IsOpenCompositeUpscalingBlocked() || IsRenderDocUpscalingBlocked(),
		.establishedContract = perfMode.GetBootSnapshot().valid,
	});
	if (!startupRenderTargetSize.Decide(admitted, a_eyeWidth, a_eyeHeight, width, height))
		return false;

	logger::info(
		"[VRRenderScale] Startup render targets use {}x{} per eye instead of {}x{} (quality {}).",
		width, height, a_eyeWidth, a_eyeHeight, settings.qualityMode);
	return true;
}

bool Upscaling::TryGetPerfModeOpenVRRenderTargetSize(uint32_t& a_width, uint32_t& a_height, bool a_allowCreate)
{
	if (IsOpenCompositeUpscalingBlocked())
		return false;
	if (IsRenderDocUpscalingBlocked())
		return false;
	if (g_vrNativeRenderTargetRecreateOverrideActive)
		return false;
	if (IsVRStartupNativeFallbackRestartRequired()) {
		return false;
	}

	if (!CanActivateVRRenderScaleRuntime(*this)) {
		if (a_allowCreate)
			perfModeAllowBootLatchCreate.store(true, std::memory_order_release);
		return false;
	}

	if (IsVRRenderScaleModeLatched()) {
		const auto& boot = perfMode.GetBootSnapshot();
		if (boot.renderEyeWidth != 0 && boot.renderEyeHeight != 0) {
			a_width = boot.renderEyeWidth;
			a_height = boot.renderEyeHeight;
			return true;
		}
	}

	if (a_allowCreate && !CanStartVRRenderScaleRuntime(*this)) {
		perfModeAllowBootLatchCreate.store(true, std::memory_order_release);
		return false;
	}

	if (ShouldBlockVRRenderScaleBootLatchForPendingWork(*this)) {
		if (a_allowCreate)
			perfModeAllowBootLatchCreate.store(true, std::memory_order_release);
		return false;
	}

	if (a_allowCreate && DeferVRPerfModeBootLatchForPendingDLSS(*this))
		return false;

	uint32_t contractGeneration = 0;
	if (a_allowCreate && !perfMode.GetBootSnapshot().valid) {
		contractGeneration = std::max(
			vrRenderScaleNextContractGeneration.fetch_add(1, std::memory_order_acq_rel),
			1u);
	}

	return perfMode.TryGetOpenVRRenderTargetSize(
		settings,
		GetConfiguredUpscaleMethodForTransition(),
		a_width,
		a_height,
		a_allowCreate,
		contractGeneration);
}

bool Upscaling::AdjustVRRenderScaleRenderTargetProperties(RE::RENDER_TARGETS::RENDER_TARGET a_target, RE::BSGraphics::RenderTargetProperties* a_properties) const
{
	if (!a_properties)
		return false;
	if (g_vrNativeRenderTargetRecreateOverrideActive)
		return false;

	auto setSize = [a_properties](float2 a_size) {
		const uint32_t width = ClampPositiveDimension(a_size.x);
		const uint32_t height = ClampPositiveDimension(a_size.y);
		if (a_properties->width == width && a_properties->height == height)
			return false;

		a_properties->width = width;
		a_properties->height = height;
		return true;
	};

	if (IsVRRenderScaleModeLatched()) {
		const auto displaySize = perfMode.GetDisplayScreenSize();
		const auto renderSize = perfMode.GetRenderScreenSize();
		if (displaySize.x <= 0.0f || displaySize.y <= 0.0f || renderSize.x <= 0.0f || renderSize.y <= 0.0f)
			return false;

		if (IsVRRenderScaleDisplaySizedTarget(a_target))
			return setSize(displaySize);

		switch (a_target) {
		case RE::RENDER_TARGETS::kUNDERWATER_MASK:
			// The submit-stage underwater repair refreshes the lock-independent
			// stereo mask region, which is per-eye width by full internal height.
			return setSize({ renderSize.x * 0.5f, renderSize.y });
		default:
			if (IsVRRenderScaleEngineSizedTarget(a_target))
				return setSize(renderSize);
			return false;
		}
	}

	return false;
}

bool Upscaling::IsVRRenderScalePhysicalContractConverged(
	UpscaleMethod a_upscaleMethod,
	uint32_t a_qualityMode,
	std::optional<bool> a_fsr4RuntimeEnable) const
{
	if (!IsRenderScaleMethodEligible(a_upscaleMethod) ||
		!IsRenderScaleQualityMode(a_qualityMode) ||
		!IsVRRenderScaleModeLatched()) {
		return false;
	}

	const auto& boot = perfMode.GetBootSnapshot();
	if (!boot.valid ||
		!boot.active ||
		!boot.renderScaleEnabled ||
		!boot.perfModeEnabled ||
		boot.generation == 0 ||
		boot.method != a_upscaleMethod ||
		ClampQualityModeUInt(boot.qualityMode) != ClampQualityModeUInt(a_qualityMode)) {
		return false;
	}

	if (a_upscaleMethod == UpscaleMethod::kFSR) {
		const auto controller = GetVRRenderScaleTransitionSnapshot();
		const auto matchesPhysicalBoot = [&](const VRRenderScaleProfileSnapshot& a_profile) {
			return a_profile.valid &&
			       a_profile.active &&
			       a_profile.contractGeneration == boot.generation &&
			       a_profile.method == boot.method &&
			       a_profile.resources.valid;
		};
		const VRRenderScaleProfileSnapshot* physicalProfile = nullptr;
		if (matchesPhysicalBoot(controller.applied))
			physicalProfile = &controller.applied;
		else if (matchesPhysicalBoot(controller.stable))
			physicalProfile = &controller.stable;
		if (!physicalProfile)
			return false;

		VRRenderScaleProfileSnapshot targetProfile{};
		targetProfile.valid = true;
		targetProfile.active = true;
		targetProfile.method = a_upscaleMethod;
		targetProfile.qualityMode = ClampQualityModeUInt(a_qualityMode);
		targetProfile.dlssPreset = ClampDLSSPresetUInt(settings.dlssPreset);
		targetProfile.fsr4RuntimeEnabled =
			a_fsr4RuntimeEnable.value_or(settings.fsr4RuntimeEnable);
		targetProfile.displayEyeWidth = boot.displayEyeWidth;
		targetProfile.displayEyeHeight = boot.displayEyeHeight;
		targetProfile.renderEyeWidth = boot.renderEyeWidth;
		targetProfile.renderEyeHeight = boot.renderEyeHeight;
		const auto targetResources =
			BuildVRRenderScaleResourceKey(targetProfile);
		if (!targetResources.valid ||
			physicalProfile->resources.backend != targetResources.backend) {
			return false;
		}
	}

	const float2 displaySize{
		static_cast<float>(boot.displayEyeWidth) * 2.0f,
		static_cast<float>(boot.displayEyeHeight)
	};
	const float2 engineSize{
		static_cast<float>(boot.renderEyeWidth) * 2.0f,
		static_cast<float>(boot.renderEyeHeight)
	};

	return IsVendorRuntimeReadyForActiveContract(a_upscaleMethod) &&
	       AreCommonVendorTexturesReady(a_upscaleMethod) &&
	       IsVRRenderScalePhysicalTargetProfilePublishable(
			   globals::state,
			   engineSize,
			   displaySize);
}

bool Upscaling::IsVRRenderScaleDesiredProfilePhysicallyConverged(
	const VRRenderScaleDesiredProfile& a_desiredProfile) const
{
	if (!IsVRRenderScalePhysicalContractConverged(
			a_desiredProfile.method,
			a_desiredProfile.qualityMode,
			a_desiredProfile.fsr4RuntimeEnabled)) {
		return false;
	}

	const auto& boot = perfMode.GetBootSnapshot();
	return a_desiredProfile.method != UpscaleMethod::kDLSS ||
	       boot.dlssPreset == ClampDLSSPresetUInt(a_desiredProfile.dlssPreset);
}

Upscaling::VRRenderScaleResourceKey Upscaling::BuildVRRenderScaleResourceKey(const VRRenderScaleProfileSnapshot& a_profile) const
{
	VRRenderScaleResourceKey key{};
	key.reversedDepth = globals::features::reverseZ.IsActive();
	key.additionalDepthBytesPerPixel = globals::features::reverseZ.GetAdditionalDepthBytesPerPixel();
	key.valid =
		a_profile.valid &&
		a_profile.displayEyeWidth != 0 &&
		a_profile.displayEyeHeight != 0 &&
		a_profile.renderEyeWidth != 0 &&
		a_profile.renderEyeHeight != 0;
	key.active = a_profile.active;
	key.method = a_profile.method;
	key.qualityMode = std::min(a_profile.qualityMode, kQualityModeMaxIndex);
	key.dlssPreset = ClampDLSSPresetUInt(a_profile.dlssPreset);
	key.displayEyeWidth = a_profile.displayEyeWidth;
	key.displayEyeHeight = a_profile.displayEyeHeight;
	key.renderEyeWidth = a_profile.renderEyeWidth;
	key.renderEyeHeight = a_profile.renderEyeHeight;
	key.contextCount = 2u;
	// Resource planning can hold the request lock and precede physical latching.
	// Derive layout from this profile without querying live request/execution state.
	key.foveatedVendorDispatch = a_profile.active && ResolveFoveatedVendorDispatch(
														 settings, a_profile.method, neuralRenderingFeatureAvailable && IsNeuralRenderingEnabled(settings));
	key.peripheryTAA = key.foveatedVendorDispatch && !IsNeuralRenderingEnabled(settings) && settings.periphery_taa_enable;

	if (!a_profile.active) {
		key.backend = VRRenderScaleBackendKind::None;
	} else if (a_profile.method == UpscaleMethod::kDLSS) {
		key.backend = VRRenderScaleBackendKind::DLSS;
	} else if (a_profile.method == UpscaleMethod::kFSR) {
		const bool runtimeFSR =
			!fidelityFX.IsRuntimeUpscalerFailureLatched() &&
			fidelityFX.ShouldUseRuntimeUpscalerForFSR(a_profile.fsr4RuntimeEnabled);
		const bool runtimeFSR4 =
			runtimeFSR &&
			a_profile.fsr4RuntimeEnabled &&
			!fidelityFX.IsRuntimeFsr4FailureLatched() &&
			fidelityFX.IsRuntimeFsr4Available();
		key.backend = runtimeFSR4 ?
		                  VRRenderScaleBackendKind::FSR4Runtime :
		                  (runtimeFSR ? VRRenderScaleBackendKind::FSRRuntime : VRRenderScaleBackendKind::FSRHost);
	}
	return key;
}

Upscaling::VRRenderScaleResourceCompatibility Upscaling::CompareVRRenderScaleResourceKeys(
	const VRRenderScaleResourceKey& a_current,
	const VRRenderScaleResourceKey& a_target)
{
	VRRenderScaleResourceCompatibility compatibility{};
	auto recordChange = [&](VRRenderScaleResourceChange a_change) {
		compatibility.changeMask |= static_cast<uint32_t>(a_change);
	};

	if (!a_current.valid || !a_target.valid) {
		recordChange(VRRenderScaleResourceChange::RenderTargets);
		recordChange(VRRenderScaleResourceChange::VendorRuntime);
		recordChange(VRRenderScaleResourceChange::Presentation);
		recordChange(VRRenderScaleResourceChange::Options);
		return compatibility;
	}

	compatibility.canReuseRenderTargets =
		a_current.reversedDepth == a_target.reversedDepth &&
		a_current.active == a_target.active &&
		a_current.displayEyeWidth == a_target.displayEyeWidth &&
		a_current.displayEyeHeight == a_target.displayEyeHeight &&
		a_current.renderEyeWidth == a_target.renderEyeWidth &&
		a_current.renderEyeHeight == a_target.renderEyeHeight;
	if (!compatibility.canReuseRenderTargets)
		recordChange(VRRenderScaleResourceChange::RenderTargets);

	compatibility.canReuseVendorRuntime =
		a_current.active &&
		a_target.active &&
		a_current.method == a_target.method &&
		a_current.backend == a_target.backend &&
		a_current.contextCount == a_target.contextCount &&
		a_current.displayEyeWidth == a_target.displayEyeWidth &&
		a_current.displayEyeHeight == a_target.displayEyeHeight &&
		a_current.renderEyeWidth == a_target.renderEyeWidth &&
		a_current.renderEyeHeight == a_target.renderEyeHeight;
	if (a_current.active != a_target.active ||
		a_current.method != a_target.method ||
		a_current.backend != a_target.backend ||
		a_current.contextCount != a_target.contextCount ||
		a_current.displayEyeWidth != a_target.displayEyeWidth ||
		a_current.displayEyeHeight != a_target.displayEyeHeight ||
		a_current.renderEyeWidth != a_target.renderEyeWidth ||
		a_current.renderEyeHeight != a_target.renderEyeHeight) {
		recordChange(VRRenderScaleResourceChange::VendorRuntime);
	}

	compatibility.canReusePresentation =
		compatibility.canReuseRenderTargets &&
		a_current.foveatedVendorDispatch == a_target.foveatedVendorDispatch &&
		a_current.peripheryTAA == a_target.peripheryTAA;
	if (!compatibility.canReusePresentation)
		recordChange(VRRenderScaleResourceChange::Presentation);

	const bool dlssOptionsRelevant =
		a_current.method == UpscaleMethod::kDLSS ||
		a_target.method == UpscaleMethod::kDLSS;
	if (a_current.qualityMode != a_target.qualityMode ||
		(dlssOptionsRelevant && a_current.dlssPreset != a_target.dlssPreset)) {
		recordChange(VRRenderScaleResourceChange::Options);
	}

	compatibility.exact =
		compatibility.changeMask == static_cast<uint32_t>(VRRenderScaleResourceChange::None);
	return compatibility;
}

uint64_t Upscaling::EstimateVRRenderScaleResourceBytes(const VRRenderScaleResourceKey& a_key)
{
	if (!a_key.valid)
		return 0;

	const uint64_t contextCount = std::max(a_key.contextCount, 1u);
	const uint64_t inputPixels =
		static_cast<uint64_t>(a_key.renderEyeWidth) * a_key.renderEyeHeight * contextCount;
	const uint64_t outputPixels =
		static_cast<uint64_t>(a_key.displayEyeWidth) * a_key.displayEyeHeight * contextCount;
	uint64_t estimatedBytes = inputPixels * 24u + outputPixels * 8u;
	estimatedBytes += static_cast<uint64_t>(inputPixels * a_key.additionalDepthBytesPerPixel);
	if (!a_key.active)
		return estimatedBytes;

	switch (a_key.backend) {
	case VRRenderScaleBackendKind::DLSS:
		estimatedBytes += outputPixels * 8u + contextCount * 96u * kVRRenderScaleMiB;
		break;
	case VRRenderScaleBackendKind::FSRHost:
		// VR FSR submit inputs are held at maximum display bounds so their D3D
		// identities can survive render-scale quality relatches.
		estimatedBytes += outputPixels * 16u + outputPixels * 8u + contextCount * 64u * kVRRenderScaleMiB;
		break;
	case VRRenderScaleBackendKind::FSRRuntime:
	case VRRenderScaleBackendKind::FSR4Runtime:
		estimatedBytes += outputPixels * 24u + outputPixels * 16u + contextCount * 96u * kVRRenderScaleMiB;
		break;
	default:
		break;
	}

	if (a_key.foveatedVendorDispatch) {
		estimatedBytes += outputPixels * 8u;
		if (a_key.method == UpscaleMethod::kFSR)
			estimatedBytes += outputPixels * 16u;
	}
	if (a_key.peripheryTAA)
		estimatedBytes += inputPixels * 16u;
	return estimatedBytes;
}
