#include "Deferred.h"
#include "Features/ScreenSpaceGI.h"
#include "Features/ScreenSpaceShadows.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/ProviderSelection.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRPreparation.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/UpscalingProviderSelectionPolicy.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Menu.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/GpuMemoryBudget.h"
#include "Utils/OpenCompositeInterop.h"
#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	bool IsExplicitVRUpscalingTransitionOrigin(Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		return a_origin != Upscaling::VRUpscalingTransitionOrigin::PostLoadSync;
	}

	bool IsVRRenderScaleRecoveryOrigin(Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		// Recovery relatches may rebuild the currently active render-scale contract,
		// but they must not promote a different contract by themselves.
		return a_origin == Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch;
	}

	uint8_t GetVRUpscalingTransitionOriginPriority(Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		switch (a_origin) {
		case Upscaling::VRUpscalingTransitionOrigin::CSMenu:
		case Upscaling::VRUpscalingTransitionOrigin::VRAPI:
			return 3u;
		case Upscaling::VRUpscalingTransitionOrigin::PostLoadSync:
			return 2u;
		case Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch:
			return 1u;
		default:
			return 0u;
		}
	}

	bool IsVRRenderScaleDesiredProfileActive(
		const Upscaling::VRRenderScaleDesiredProfile& a_desiredProfile,
		Upscaling::UpscaleMethod a_upscaleMethod)
	{
		if (!globals::game::isVR)
			return false;

		const auto desiredMethod =
			a_desiredProfile.HasPendingSettings() ?
				a_desiredProfile.method :
				a_upscaleMethod;
		if (!IsRenderScaleMethodEligible(desiredMethod))
			return false;

		return a_desiredProfile.renderScaleModeEnabled &&
		       a_desiredProfile.perfModeEnabled &&
		       IsRenderScaleQualityMode(a_desiredProfile.qualityMode);
	}

	bool IsVRRenderScaleDesiredProfileActive(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		return IsVRRenderScaleDesiredProfileActive(
			a_upscaling.GetPendingVRRenderScaleDesiredProfile(),
			a_upscaleMethod);
	}

	bool IsPendingVRRenderScaleActivationTarget(const Upscaling& a_upscaling)
	{
		return IsVRRenderScaleDesiredProfileActive(
			a_upscaling,
			a_upscaling.GetConfiguredUpscaleMethodForTransition());
	}

	bool IsVRStartupRenderScaleBootSizingContractExact(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleDesiredProfile& a_desiredProfile)
	{
		if (!IsVRRenderScaleDesiredProfileActive(
				a_desiredProfile,
				a_desiredProfile.method)) {
			return false;
		}

		const uint32_t desiredQualityMode = std::min<uint32_t>(
			a_desiredProfile.qualityMode,
			Upscaling::kQualityModeMaxIndex);
		const auto& boot = a_upscaling.perfMode.GetBootSnapshot();
		if (!boot.valid ||
			!boot.active ||
			!boot.renderScaleEnabled ||
			!boot.perfModeEnabled ||
			boot.generation == 0 ||
			boot.method != a_desiredProfile.method ||
			std::min<uint32_t>(boot.qualityMode, Upscaling::kQualityModeMaxIndex) !=
				desiredQualityMode ||
			(boot.method == Upscaling::UpscaleMethod::kDLSS &&
				Upscaling::ClampDLSSPresetUInt(boot.dlssPreset) !=
					Upscaling::ClampDLSSPresetUInt(a_desiredProfile.dlssPreset))) {
			return false;
		}

		const uint32_t displayEyeWidth = a_upscaling.perfMode.trueHMDEyeWidth;
		const uint32_t displayEyeHeight = a_upscaling.perfMode.trueHMDEyeHeight;
		if (displayEyeWidth == 0 || displayEyeHeight == 0)
			return false;

		const float renderScale = Upscaling::GetQualityModeResolutionScale(
			desiredQualityMode);
		return std::isfinite(renderScale) &&
		       renderScale > 0.0f &&
		       boot.displayEyeWidth == displayEyeWidth &&
		       boot.displayEyeHeight == displayEyeHeight &&
		       boot.renderEyeWidth ==
		           Upscaling::ScaleVRRenderDimension(displayEyeWidth, renderScale) &&
		       boot.renderEyeHeight ==
		           Upscaling::ScaleVRRenderDimension(displayEyeHeight, renderScale);
	}

	bool UsesVRRenderScalePostLoadSettle(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod, Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		if (IsExplicitVRUpscalingTransitionOrigin(a_origin))
			return false;

		// Post-load settle exists only for render-scale activation. Turning
		// render scale off, or changing non-render-scale state, must not be
		// delayed here.
		return IsVRRenderScaleDesiredProfileActive(a_upscaling, a_upscaleMethod);
	}

	Upscaling::VRUpscalingTransitionOrigin LoadVRUpscalingTransitionOrigin(const std::atomic<uint32_t>& a_origin)
	{
		const auto origin = static_cast<Upscaling::VRUpscalingTransitionOrigin>(a_origin.load(std::memory_order_acquire));
		switch (origin) {
		case Upscaling::VRUpscalingTransitionOrigin::CSMenu:
		case Upscaling::VRUpscalingTransitionOrigin::VRAPI:
		case Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch:
		case Upscaling::VRUpscalingTransitionOrigin::PostLoadSync:
			return origin;
		default:
			return Upscaling::VRUpscalingTransitionOrigin::CSMenu;
		}
	}

	bool ShouldStoreVRUpscalingTransitionOrigin(
		Upscaling::VRUpscalingTransitionOrigin a_current,
		Upscaling::VRUpscalingTransitionOrigin a_next,
		bool a_transitionAlreadyQueued)
	{
		if (!a_transitionAlreadyQueued)
			return true;

		return GetVRUpscalingTransitionOriginPriority(a_next) >=
		       GetVRUpscalingTransitionOriginPriority(a_current);
	}

	bool IsBufferedVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleDesiredProfile& a_profile)
	{
		return a_profile.HasPendingSettings() &&
		       a_profile.origin == Upscaling::VRUpscalingTransitionOrigin::VRAPI &&
		       a_profile.stabilizerDoorHandoff &&
		       a_profile.stabilizerDoorHandoffSerial != 0;
	}

	bool HasSameVRRenderScaleRequestTarget(
		const Upscaling::VRRenderScaleDesiredProfile& a_left,
		const Upscaling::VRRenderScaleDesiredProfile& a_right)
	{
		return a_left.method == a_right.method &&
		       a_left.qualityMode == a_right.qualityMode &&
		       a_left.renderScaleModePreference == a_right.renderScaleModePreference &&
		       a_left.renderScaleModeEnabled == a_right.renderScaleModeEnabled &&
		       a_left.dlssPreset == a_right.dlssPreset &&
		       a_left.perfModeEnabled == a_right.perfModeEnabled &&
		       a_left.fsr4RuntimeEnabled == a_right.fsr4RuntimeEnabled &&
		       a_left.dlssSharpener == a_right.dlssSharpener &&
		       a_left.dlssSharpness == a_right.dlssSharpness &&
		       a_left.fsrSharpness == a_right.fsrSharpness &&
		       a_left.startupNativeFallbackControlAction == a_right.startupNativeFallbackControlAction;
	}

	bool HasSameVRRenderScaleResourceKey(
		const Upscaling::VRRenderScaleResourceKey& a_left,
		const Upscaling::VRRenderScaleResourceKey& a_right)
	{
		return a_left.valid == a_right.valid &&
		       a_left.active == a_right.active &&
		       a_left.method == a_right.method &&
		       a_left.backend == a_right.backend &&
		       a_left.qualityMode == a_right.qualityMode &&
		       a_left.dlssPreset == a_right.dlssPreset &&
		       a_left.displayEyeWidth == a_right.displayEyeWidth &&
		       a_left.displayEyeHeight == a_right.displayEyeHeight &&
		       a_left.renderEyeWidth == a_right.renderEyeWidth &&
		       a_left.renderEyeHeight == a_right.renderEyeHeight &&
		       a_left.contextCount == a_right.contextCount &&
		       a_left.foveatedVendorDispatch == a_right.foveatedVendorDispatch &&
		       a_left.peripheryTAA == a_right.peripheryTAA;
	}

	bool HasSameVRRenderScaleProfileContract(
		const Upscaling::VRRenderScaleProfileSnapshot& a_left,
		const Upscaling::VRRenderScaleProfileSnapshot& a_right)
	{
		return a_left.valid == a_right.valid &&
		       a_left.active == a_right.active &&
		       a_left.requestID == a_right.requestID &&
		       a_left.transitionEpoch == a_right.transitionEpoch &&
		       a_left.contractGeneration == a_right.contractGeneration &&
		       a_left.method == a_right.method &&
		       a_left.qualityMode == a_right.qualityMode &&
		       a_left.dlssPreset == a_right.dlssPreset &&
		       a_left.dlssSharpener == a_right.dlssSharpener &&
		       a_left.dlssSharpness == a_right.dlssSharpness &&
		       a_left.fsrSharpness == a_right.fsrSharpness &&
		       a_left.renderScale == a_right.renderScale &&
		       a_left.renderScaleModePreference == a_right.renderScaleModePreference &&
		       a_left.renderScaleModeEnabled == a_right.renderScaleModeEnabled &&
		       a_left.perfModeEnabled == a_right.perfModeEnabled &&
		       a_left.fsr4RuntimeEnabled == a_right.fsr4RuntimeEnabled &&
		       a_left.displayEyeWidth == a_right.displayEyeWidth &&
		       a_left.displayEyeHeight == a_right.displayEyeHeight &&
		       a_left.renderEyeWidth == a_right.renderEyeWidth &&
		       a_left.renderEyeHeight == a_right.renderEyeHeight &&
		       a_left.queuedFrame == a_right.queuedFrame &&
		       a_left.origin == a_right.origin &&
		       a_left.stabilizerDoorHandoff == a_right.stabilizerDoorHandoff &&
		       a_left.stabilizerDoorHandoffSerial ==
		           a_right.stabilizerDoorHandoffSerial &&
		       HasSameVRRenderScaleResourceKey(
				   a_left.resources,
				   a_right.resources);
	}

	bool HasMatchingVRStableResourceKey(const Upscaling::VRRenderScaleProfileSnapshot& stable)
	{
		using Method = Upscaling::UpscaleMethod;
		using Backend = Upscaling::VRRenderScaleBackendKind;
		const auto& resources = stable.resources;
		const bool backendMatches = (stable.method == Method::kDLSS && resources.backend == Backend::DLSS) ||
		                            (stable.method == Method::kFSR && (resources.backend == Backend::FSRHost ||
																		  resources.backend == Backend::FSRRuntime || resources.backend == Backend::FSR4Runtime));
		return resources.valid && resources.active && resources.method == stable.method && backendMatches &&
		       resources.qualityMode == std::min(stable.qualityMode, Upscaling::kQualityModeMaxIndex) &&
		       resources.dlssPreset == Upscaling::ClampDLSSPresetUInt(stable.dlssPreset) &&
		       resources.renderEyeWidth == stable.renderEyeWidth && resources.renderEyeHeight == stable.renderEyeHeight &&
		       resources.displayEyeWidth == stable.displayEyeWidth && resources.displayEyeHeight == stable.displayEyeHeight &&
		       resources.contextCount == 2u;
	}

	bool HasExactVRRenderScaleStableStereoPresentation(
		const Upscaling::VRRenderScaleProfileSnapshot& a_stable,
		const Upscaling::VRRenderScalePresentationSnapshot& a_presentation,
		uintptr_t a_deviceIdentity,
		uint64_t a_resourceRevision)
	{
		const auto& proof = a_presentation.lastVendorStereoProof;
		if (!a_stable.valid ||
			!a_stable.active ||
			a_stable.transitionEpoch == 0 ||
			a_stable.contractGeneration == 0 ||
			a_stable.renderEyeWidth == 0 ||
			a_stable.renderEyeHeight == 0 ||
			a_stable.displayEyeWidth == 0 ||
			a_stable.displayEyeHeight == 0 ||
			a_deviceIdentity == 0 || a_resourceRevision == 0 ||
			(a_stable.method != Upscaling::UpscaleMethod::kDLSS &&
				a_stable.method != Upscaling::UpscaleMethod::kFSR) ||
			!proof.valid) {
			return false;
		}

		// Generation identity and the packet's strong resource ownership are the
		// durability proof. An age gate would recreate fixed-frame menu gaps.
		return proof.transitionEpoch == a_stable.transitionEpoch &&
		       proof.contractGeneration == a_stable.contractGeneration &&
		       proof.deviceIdentity == a_deviceIdentity &&
		       proof.resourceRevision == a_resourceRevision &&
		       proof.method == a_stable.method &&
		       proof.inputWidth == a_stable.renderEyeWidth &&
		       proof.inputHeight == a_stable.renderEyeHeight &&
		       proof.outputWidth == a_stable.displayEyeWidth &&
		       proof.outputHeight == a_stable.displayEyeHeight;
	}

	bool IsBufferedVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile)
	{
		return a_profile.valid &&
		       a_profile.origin == Upscaling::VRUpscalingTransitionOrigin::VRAPI &&
		       a_profile.stabilizerDoorHandoff &&
		       a_profile.stabilizerDoorHandoffSerial != 0;
	}

	bool IsCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		uint64_t a_currentLoadingSerial)
	{
		return IsBufferedVRFpsStabilizerDoorHandoff(a_profile) &&
		       a_profile.stabilizerDoorHandoffSerial == a_currentLoadingSerial;
	}

	bool IsCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile)
	{
		return IsCurrentVRFpsStabilizerDoorHandoff(
			a_profile,
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire));
	}

	bool ShouldAcceptVRUpscalingTransitionRequest(
		const Upscaling& a_upscaling,
		Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		const auto currentRequest = a_upscaling.GetPendingVRRenderScaleDesiredProfile();
		if (!currentRequest.HasPendingSettings())
			return true;

		if (a_upscaling.CanCorrectVRStabilizerTarget(currentRequest, a_origin))
			return true;

		return GetVRUpscalingTransitionOriginPriority(a_origin) >=
		       GetVRUpscalingTransitionOriginPriority(currentRequest.origin);
	}

	bool IsVRRenderScaleNativeRecoveryProfile(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		uint64_t a_transitionEpoch)
	{
		return a_profile.valid && a_profile.requestID != 0 &&
		       a_profile.transitionEpoch != 0 &&
		       a_profile.transitionEpoch == a_transitionEpoch &&
		       IsVRRenderScaleRecoveryOrigin(a_profile.origin) &&
		       (a_profile.method == Upscaling::UpscaleMethod::kTAA ||
				   a_profile.method == Upscaling::UpscaleMethod::kNONE) &&
		       !a_profile.renderScaleModeEnabled && !a_profile.perfModeEnabled;
	}

	bool ShouldPreserveActiveVRRenderScaleContractForRecovery(
		const Upscaling& a_upscaling,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		const Upscaling::PerfModeState::BootSnapshot& a_snapshot)
	{
		const bool recoveryRelatch =
			IsVRRenderScaleRecoveryOrigin(a_origin) ||
			a_origin == Upscaling::VRUpscalingTransitionOrigin::PostLoadSync;
		return recoveryRelatch &&
		       a_snapshot.valid &&
		       a_snapshot.active &&
		       !a_upscaling.HasPendingVRUpscalingTransition();
	}

	bool IsVRRenderScaleRelatchActivationTarget(
		const Upscaling& a_upscaling,
		const Upscaling::Settings& a_settings,
		Upscaling::UpscaleMethod a_upscaleMethod,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		const Upscaling::PerfModeState::BootSnapshot& a_recoverySnapshot)
	{
		if (ShouldPreserveActiveVRRenderScaleContractForRecovery(a_upscaling, a_origin, a_recoverySnapshot))
			return true;

		return a_upscaling.perfMode.IsEligible(a_settings, a_upscaleMethod);
	}

	bool ShouldStoreVRRenderScalePostLoadSettle(
		bool a_recreateAlreadyQueued,
		Upscaling::VRUpscalingTransitionOrigin a_currentOrigin,
		Upscaling::VRUpscalingTransitionOrigin a_nextOrigin)
	{
		return ShouldStoreVRUpscalingTransitionOrigin(
			a_currentOrigin,
			a_nextOrigin,
			a_recreateAlreadyQueued);
	}
}

bool Upscaling::CanCorrectVRStabilizerTarget(
	const VRRenderScaleDesiredProfile& a_request, VRUpscalingTransitionOrigin a_origin) const
{
	if (a_origin != VRUpscalingTransitionOrigin::PostLoadSync || !a_request.transitionEpoch)
		return false;
	if (IsBufferedVRFpsStabilizerDoorHandoff(a_request))
		return true;

	// A persisted default shares the menu origin. A real user edit always keeps its priority.
	return a_request.origin == VRUpscalingTransitionOrigin::CSMenu && !a_request.directMenuEdit &&
	       pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 &&
	       GetVRStartupActivationBudgetMs(a_request.transitionEpoch) != 0;
}

Upscaling::VRRenderScaleDesiredProfile Upscaling::GetPendingVRRenderScaleDesiredProfile() const
{
	{
		std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
		if (pendingVRRenderScaleRequest)
			return *pendingVRRenderScaleRequest;
	}

	VRRenderScaleDesiredProfile profile{};
	profile.method = GetConfiguredUpscaleMethodForTransition();
	profile.qualityMode = ClampQualityModeUInt(settings.qualityMode);
	const auto renderScale = VRRenderScaleModePolicy::Resolve(
		IsRenderScaleMethodEligible(profile.method),
		IsRenderScaleQualityMode(profile.qualityMode),
		ClampToggleUInt(settings.renderScaleMode) != 0);
	profile.renderScaleModePreference = renderScale.preference;
	profile.renderScaleModeEnabled = renderScale.enabled;
	profile.dlssPreset = ClampDLSSPresetUInt(settings.dlssPreset);
	profile.perfModeEnabled = ClampToggleUInt(settings.perfMode) != 0;
	profile.fsr4RuntimeEnabled = settings.fsr4RuntimeEnable;
	profile.dlssSharpener = std::min(settings.dlssSharpener, kDLSSSharpenerModeMaxIndex);
	profile.dlssSharpness = settings.sharpnessDLSS;
	profile.fsrSharpness = settings.sharpnessFSR;
	return profile;
}

bool Upscaling::ResolvePendingVRUpscalingProviderSelection()
{
	const auto primaryMethod =
		ClampUpscaleMethod(settings.upscaleMethod, UpscaleMethod::kDLSS);
	const auto selection = GetProviderSelection(primaryMethod);
	if (selection.awaitingDLSSCapability ||
		selection.route != UpscalingProviderSelectionPolicy::Route::Fallback) {
		return false;
	}

	const auto fallbackMethod =
		ClampUpscaleMethod(settings.upscaleMethodNoDLSS, UpscaleMethod::kFSR);
	if (fallbackMethod == UpscaleMethod::kDLSS)
		return false;

	std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
	std::scoped_lock requestLock(pendingVRRenderScaleRequestMutex);
	std::scoped_lock controllerLock(vrRenderScaleTransitionControllerMutex);
	const auto state = vrRenderScaleTransitionController.state;
	if (state == VRRenderScaleTransitionState::Preparing ||
		state == VRRenderScaleTransitionState::Applying ||
		state == VRRenderScaleTransitionState::Stabilizing) {
		logger::debug(
			"[VRRenderScale] Provider selection resolved after physical application began; retaining the active controller target.");
		return false;
	}

	const auto normalizeDesired = [&](VRRenderScaleDesiredProfile& a_profile) {
		if (!UpscalingProviderSelectionPolicy::ShouldNormalizePortableBootProfile(
				selection,
				a_profile.requestID,
				a_profile.method == UpscaleMethod::kDLSS)) {
			return false;
		}

		a_profile.method = fallbackMethod;
		a_profile.renderScaleModePreference = a_profile.renderScaleModePreference &&
		                                      IsRenderScaleMethodEligible(fallbackMethod);
		const bool renderScaleEligible =
			IsRenderScaleMethodEligible(fallbackMethod) &&
			IsRenderScaleQualityMode(a_profile.qualityMode);
		a_profile.renderScaleModeEnabled =
			a_profile.renderScaleModeEnabled && renderScaleEligible;
		a_profile.perfModeEnabled =
			a_profile.perfModeEnabled && a_profile.renderScaleModeEnabled;
		return true;
	};
	const auto normalizeSnapshot = [&](VRRenderScaleProfileSnapshot& a_profile) {
		if (!a_profile.valid ||
			!UpscalingProviderSelectionPolicy::ShouldNormalizePortableBootProfile(
				selection,
				a_profile.requestID,
				a_profile.method == UpscaleMethod::kDLSS)) {
			return false;
		}

		a_profile.method = fallbackMethod;
		a_profile.renderScaleModePreference = a_profile.renderScaleModePreference &&
		                                      IsRenderScaleMethodEligible(fallbackMethod);
		const bool renderScaleEligible =
			IsRenderScaleMethodEligible(fallbackMethod) &&
			IsRenderScaleQualityMode(a_profile.qualityMode);
		a_profile.renderScaleModeEnabled =
			a_profile.renderScaleModeEnabled && renderScaleEligible;
		a_profile.perfModeEnabled =
			a_profile.perfModeEnabled && a_profile.renderScaleModeEnabled;
		a_profile.active =
			a_profile.renderScaleModeEnabled && a_profile.perfModeEnabled;
		a_profile.renderScale =
			a_profile.active ?
				GetQualityModeResolutionScale(a_profile.qualityMode) :
				1.0f;
		a_profile.renderEyeWidth =
			a_profile.active && a_profile.displayEyeWidth != 0 ?
				ScaleVRRenderDimension(
					a_profile.displayEyeWidth,
					a_profile.renderScale) :
				a_profile.displayEyeWidth;
		a_profile.renderEyeHeight =
			a_profile.active && a_profile.displayEyeHeight != 0 ?
				ScaleVRRenderDimension(
					a_profile.displayEyeHeight,
					a_profile.renderScale) :
				a_profile.displayEyeHeight;
		a_profile.resources = BuildVRRenderScaleResourceKey(a_profile);
		return true;
	};

	bool changed = false;
	if (pendingVRRenderScaleRequest)
		changed |= normalizeDesired(*pendingVRRenderScaleRequest);
	if (deferredVRRenderScaleRequestAfterPhysicalRecovery)
		changed |= normalizeDesired(*deferredVRRenderScaleRequestAfterPhysicalRecovery);
	changed |= normalizeSnapshot(vrRenderScaleTransitionController.requested);

	if (!changed)
		return false;

	auto& metrics = vrRenderScaleTransitionController.metrics.current;
	if (metrics.valid &&
		metrics.transitionEpoch ==
			vrRenderScaleTransitionController.requested.transitionEpoch) {
		metrics.method = vrRenderScaleTransitionController.requested.method;
		metrics.resources = vrRenderScaleTransitionController.requested.resources;
	}
	++vrRenderScaleTransitionController.revision;
	logger::debug(
		"[VRRenderScale] Resolved the portable DLSS preference to {} before physical application.",
		magic_enum::enum_name(fallbackMethod));
	return true;
}

bool Upscaling::StoreDeferredVRRenderScaleRequestLatestWinsLocked(
	const VRRenderScaleDesiredProfile& a_request)
{
	if (deferredVRRenderScaleRequestAfterPhysicalRecovery &&
		deferredVRRenderScaleRequestAfterPhysicalRecovery->requestID >
			a_request.requestID) {
		return false;
	}

	deferredVRRenderScaleRequestAfterPhysicalRecovery = a_request;
	deferredVRRenderScaleRequestPending.store(
		true,
		std::memory_order_release);
	return true;
}

void Upscaling::SuspendVRRenderScaleControllerForDeferredRequest(
	const VRRenderScaleDesiredProfile& a_request)
{
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	const uint64_t physicalMutationEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire);
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire);
	const uint64_t mandatoryOwnerEpoch =
		physicalMutationEpoch != 0 ?
			physicalMutationEpoch :
			serializationEpoch;
	if (mandatoryOwnerEpoch == 0)
		return;

	const uint64_t queuedPhysicalEpoch =
		pendingPerfModeRenderTargetRecreateEpoch.load(
			std::memory_order_acquire);
	std::scoped_lock controllerLock(vrRenderScaleTransitionControllerMutex);
	auto& controller = vrRenderScaleTransitionController;
	if (controller.targetEpoch != a_request.transitionEpoch ||
		!controller.requested.valid ||
		controller.requested.requestID != a_request.requestID ||
		controller.requested.transitionEpoch != a_request.transitionEpoch ||
		controller.applying.valid) {
		return;
	}

	controller.requested = {};
	controller.relatchPlan = {};
	controller.targetEpoch = queuedPhysicalEpoch != 0 ?
	                             queuedPhysicalEpoch :
	                             mandatoryOwnerEpoch;
	StoreVRRenderScaleTransitionStateLocked(
		physicalMutationEpoch == 0 && controller.applied.valid &&
				controller.applied.transitionEpoch == mandatoryOwnerEpoch ?
			VRRenderScaleTransitionState::Stabilizing :
			VRRenderScaleTransitionState::WaitingForSafePoint);
	++controller.revision;
}

Upscaling::VRRenderScaleRequestQueueResult Upscaling::QueueVRRenderScaleRequest(
	UpscaleMethod a_method,
	bool a_renderScaleModeEnabled,
	uint32_t a_qualityMode,
	uint32_t a_dlssPreset,
	bool a_fsr4RuntimeEnabled,
	VRUpscalingTransitionOrigin a_origin,
	uint64_t a_bufferedStabilizerDoorHandoffSerial,
	VRVendorRelatchPolicy::StartupNativeFallbackControl a_startupFallbackControl,
	bool a_directMenuEdit)
{
	const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);

	const uint32_t qualityMode = std::min(a_qualityMode, kQualityModeMaxIndex);
	const auto renderScale = VRRenderScaleModePolicy::Resolve(
		IsRenderScaleMethodEligible(a_method),
		IsRenderScaleQualityMode(qualityMode), a_renderScaleModeEnabled);
	const bool renderScaleModeEnabled = renderScale.enabled;
	const bool startupNativeFallbackActive =
		IsVRStartupNativeFallbackRestartRequired();
	const bool directMenuEdit =
		a_directMenuEdit &&
		a_origin == VRUpscalingTransitionOrigin::CSMenu;
	const bool explicitStartupFallbackRetryAdmitted =
		renderScaleModeEnabled &&
		startupNativeFallbackActive &&
		a_startupFallbackControl ==
			VRVendorRelatchPolicy::StartupNativeFallbackControl::RetrySavedProfile &&
		directMenuEdit &&
		CanRetryVRStartupNativeFallbackFromCSMenu(true);
	const auto startupFallbackControlAction =
		VRVendorRelatchPolicy::SelectStartupNativeFallbackControlAction({
			.fallbackActive = startupNativeFallbackActive,
			.targetActive = renderScaleModeEnabled,
			.csMenuOrigin =
				a_origin == VRUpscalingTransitionOrigin::CSMenu,
			.directMenuEdit = directMenuEdit,
			.retryAdmitted = explicitStartupFallbackRetryAdmitted,
			.control = a_startupFallbackControl,
		});
	if (startupFallbackControlAction ==
		VRVendorRelatchPolicy::StartupNativeFallbackControlAction::Reject) {
		return {};
	}
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	const bool bufferedAPIDoorHandoff =
		a_origin == VRUpscalingTransitionOrigin::VRAPI &&
		a_bufferedStabilizerDoorHandoffSerial != 0;
	if (bufferedAPIDoorHandoff &&
		!ConsumeVRFpsStabilizerAPITransitionProfileAdmission(
			a_bufferedStabilizerDoorHandoffSerial)) {
		return {};
	}

	VRRenderScaleDesiredProfile request{};
	request.pending = true;
	request.method = a_method;
	request.qualityMode = qualityMode;
	request.renderScaleModePreference = renderScale.preference;
	request.renderScaleModeEnabled = renderScaleModeEnabled;
	request.dlssPreset = ClampDLSSPresetUInt(a_dlssPreset);
	request.perfModeEnabled = renderScaleModeEnabled;
	request.fsr4RuntimeEnabled = a_fsr4RuntimeEnabled;
	request.dlssSharpener = std::min(settings.dlssSharpener, kDLSSSharpenerModeMaxIndex);
	request.dlssSharpness = settings.sharpnessDLSS;
	request.fsrSharpness = settings.sharpnessFSR;
	request.queuedFrame = frame;
	request.origin = a_origin;
	request.directMenuEdit = directMenuEdit;
	request.startupNativeFallbackControlAction =
		startupFallbackControlAction;
	request.stabilizerDoorHandoff = bufferedAPIDoorHandoff;
	request.stabilizerDoorHandoffSerial =
		bufferedAPIDoorHandoff ? a_bufferedStabilizerDoorHandoffSerial : 0;
	request.preparationOptionsGeneration =
		AllocateVRRenderScalePreparationOptionsGeneration();

	VRRenderScaleRequestQueueResult result{};
	bool deferredUntilPhysicalRecovery = false;
	const auto nativeRestoreProgress =
		GetVRLowPeakNativeRestoreProgress();
	const bool unresolvedNativeRestore =
		VRVendorRelatchPolicy::ShouldDeferNativeRestoreSuccessor({
			.recoveryOrigin = IsVRRenderScaleRecoveryOrigin(a_origin),
			.incomingEpoch = 0,
			.presentationGuardEpoch =
				GetVRNativeRestorePresentationGuardActiveEpoch(),
			.progress = nativeRestoreProgress,
		});
	const bool unresolvedProviderRetirement =
		ShouldDeferVRProviderRetirementSuccessor(
			*this,
			a_method,
			a_origin);
	{
		std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
		const bool unresolvedPhysicalRecovery =
			vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				std::memory_order_acquire) != 0 ||
			vrRenderScalePostMutationSerializationEpoch.load(
				std::memory_order_acquire) != 0 ||
			vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
				std::memory_order_acquire) ||
			HasLiveVRRenderScaleProviderNeutralRecoveryWorker() ||
			unresolvedNativeRestore ||
			unresolvedProviderRetirement;
		if ((unresolvedPhysicalRecovery &&
				!IsVRRenderScaleRecoveryOrigin(a_origin)) ||
			ShouldDeferVRRenderScalePresentationSuccessor()) {
			request.requestID = nextVRRenderScaleRequestID.fetch_add(
				1,
				std::memory_order_acq_rel);
			if (request.requestID == 0) {
				request.requestID = nextVRRenderScaleRequestID.fetch_add(
					1,
					std::memory_order_acq_rel);
			}
			request.transitionEpoch = AllocateVRRenderScaleTransitionEpoch();
			(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(request);
			result = {
				.disposition = VRRenderScaleRequestQueueDisposition::Deferred,
				.requestID = request.requestID,
				.transitionEpoch = request.transitionEpoch,
			};
			deferredUntilPhysicalRecovery = true;
		} else if (pendingVRRenderScaleRequest &&
				   VRVendorRelatchPolicy::CanCoalesceBufferedDoorRequest({
					   .existingRequestValid =
						   pendingVRRenderScaleRequest->requestID != 0 &&
						   pendingVRRenderScaleRequest->transitionEpoch != 0,
					   .incomingRequestValid = request.pending,
					   .existingBufferedDoorHandoff =
						   IsBufferedVRFpsStabilizerDoorHandoff(
							   *pendingVRRenderScaleRequest),
					   .incomingBufferedDoorHandoff = bufferedAPIDoorHandoff,
					   .sameOrigin = pendingVRRenderScaleRequest->origin == request.origin,
					   .sameCompleteTarget = HasSameVRRenderScaleRequestTarget(
						   *pendingVRRenderScaleRequest,
						   request),
					   .existingLoadingSerial =
						   pendingVRRenderScaleRequest->stabilizerDoorHandoffSerial,
					   .incomingLoadingSerial = request.stabilizerDoorHandoffSerial,
				   })) {
			result = {
				.disposition = VRRenderScaleRequestQueueDisposition::Coalesced,
				.requestID = pendingVRRenderScaleRequest->requestID,
				.transitionEpoch = pendingVRRenderScaleRequest->transitionEpoch,
			};
		} else {
			if (pendingVRRenderScaleRequest &&
				!CanCorrectVRStabilizerTarget(*pendingVRRenderScaleRequest, a_origin) &&
				!ShouldStoreVRUpscalingTransitionOrigin(pendingVRRenderScaleRequest->origin, a_origin, true)) {
				return {};
			}

			request.requestID = nextVRRenderScaleRequestID.fetch_add(1, std::memory_order_acq_rel);
			if (request.requestID == 0)
				request.requestID = nextVRRenderScaleRequestID.fetch_add(1, std::memory_order_acq_rel);
			request.transitionEpoch = AllocateVRRenderScaleTransitionEpoch();
			if (!IsVRRenderScaleRecoveryOrigin(a_origin)) {
				// A newly accepted ordinary request is the latest user/API intent and
				// permanently supersedes any older request held across physical
				// recovery. Mandatory recovery requests deliberately leave that slot
				// intact so it can replay after coherent publication.
				deferredVRRenderScaleRequestAfterPhysicalRecovery.reset();
				deferredVRRenderScaleRequestPending.store(
					false,
					std::memory_order_release);
			}
			pendingVRRenderScaleRequest = request;
			latestVRRenderScaleRequestID.store(request.requestID, std::memory_order_release);
			result = {
				.disposition = VRRenderScaleRequestQueueDisposition::Published,
				.requestID = request.requestID,
				.transitionEpoch = request.transitionEpoch,
			};
		}
	}
	if (deferredUntilPhysicalRecovery) {
		logger::warn(
			"[VRRenderScale] Deferred request id={} epoch={} origin={} until the unresolved recovery or provider-retirement boundary completes.",
			request.requestID,
			request.transitionEpoch,
			magic_enum::enum_name(request.origin));
		return result;
	}

	if (result.disposition == VRRenderScaleRequestQueueDisposition::Coalesced) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCoalescedDuplicate();
#endif
		if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[VRRenderScale][Diag] Coalesced duplicate buffered request id={} epoch={} loadingSerial={} method={} renderScaleMode={} quality={} dlssPreset={} fsr4={}",
				result.requestID,
				result.transitionEpoch,
				request.stabilizerDoorHandoffSerial,
				magic_enum::enum_name(request.method),
				BoolText(request.renderScaleModeEnabled),
				request.qualityMode,
				request.dlssPreset,
				BoolText(request.fsr4RuntimeEnabled));
		}
		return result;
	}

	if (!RecordVRRenderScaleTransitionRequested(request)) {
		if (latestVRRenderScaleRequestID.load(
				std::memory_order_acquire) != request.requestID) {
			result.disposition =
				VRRenderScaleRequestQueueDisposition::Rejected;
			return result;
		}
		result.disposition = VRRenderScaleRequestQueueDisposition::Deferred;
		logger::warn(
			"[VRRenderScale] Deferred request id={} epoch={} origin={} after recovery admission changed during controller publication.",
			request.requestID,
			request.transitionEpoch,
			magic_enum::enum_name(request.origin));
		return result;
	}
	InvalidateFrameScopedUpscalingState();
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Diag] Queued immutable request id={} epoch={} origin={} method={} frame={} renderScalePreference={} renderScaleMode={} perfMode={} quality={} dlssPreset={} fsr4={}",
			request.requestID,
			request.transitionEpoch,
			magic_enum::enum_name(request.origin),
			magic_enum::enum_name(request.method),
			request.queuedFrame,
			BoolText(request.renderScaleModePreference),
			BoolText(request.renderScaleModeEnabled),
			BoolText(request.perfModeEnabled),
			request.qualityMode,
			request.dlssPreset,
			BoolText(request.fsr4RuntimeEnabled));
	}
	return result;
}

std::optional<Upscaling::VRRenderScaleDesiredProfile> Upscaling::TakePendingVRRenderScaleRequest()
{
	std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
	if (!pendingVRRenderScaleRequest)
		return std::nullopt;

	auto request = pendingVRRenderScaleRequest;
	pendingVRRenderScaleRequest.reset();
	return request;
}

bool Upscaling::IsLatestVRRenderScaleRequest(uint64_t a_requestID) const
{
	return a_requestID != 0 &&
	       latestVRRenderScaleRequestID.load(std::memory_order_acquire) == a_requestID;
}

Upscaling::VRRenderScaleTransitionSnapshot Upscaling::GetVRRenderScaleTransitionSnapshot() const
{
	VRRenderScaleTransitionSnapshot snapshot{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
#ifdef DEVBENCH_BRIDGE_ENABLED
		const uint64_t presentationQpc = QueryVRRenderScalePresentationQpc();
#endif
		snapshot = vrRenderScaleTransitionController;
#ifdef DEVBENCH_BRIDGE_ENABLED
		PublishVRRenderScalePresentationStretchTelemetry(
			snapshot.presentation,
			VRPresentationStretchTelemetryPolicy::Inspect(
				vrRenderScalePresentationStretchLifetimeTelemetry,
				presentationQpc),
			GetVRRenderScalePresentationQpcFrequency());
#endif
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto* desired = snapshot.requested.valid ?
	                          std::addressof(snapshot.requested) :
	                      snapshot.applying.valid ?
	                          std::addressof(snapshot.applying) :
	                          nullptr;
	if (desired) {
		snapshot.desiredOwner = {
			.transitionEpoch = desired->transitionEpoch,
			.contractGeneration = desired->contractGeneration,
			.loadingSerial = desired->stabilizerDoorHandoffSerial,
		};
	}
	if (snapshot.applied.valid) {
		snapshot.physicalOwner = {
			.transitionEpoch = snapshot.applied.transitionEpoch,
			.contractGeneration = snapshot.applied.contractGeneration,
			.loadingSerial =
				snapshot.postLoadRecovery.transitionEpoch ==
						snapshot.applied.transitionEpoch ?
					snapshot.postLoadRecovery.loadingSerial :
					snapshot.applied.stabilizerDoorHandoffSerial,
		};
	}

	const uint64_t physicalEpoch =
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire);
	const uint64_t serializationEpoch =
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire);
	const auto progress = vrRenderScalePostMutationProgressPhase.load(
		std::memory_order_acquire);
	if (serializationEpoch == 0) {
		snapshot.physicalPhase =
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_acquire) ||
					snapshot.state == VRRenderScaleTransitionState::Preparing ||
					snapshot.state == VRRenderScaleTransitionState::Applying ?
				VRRenderScalePhysicalPhase::Prepared :
				VRRenderScalePhysicalPhase::None;
	} else if (physicalEpoch == 0 ||
			   progress >= VRVendorRelatchPolicy::PostMutationProgressPhase::ContractPublished) {
		snapshot.physicalPhase = VRRenderScalePhysicalPhase::ContractPublished;
	} else if (progress >=
			   VRVendorRelatchPolicy::PostMutationProgressPhase::EngineTargetsReconciled) {
		snapshot.physicalPhase = VRRenderScalePhysicalPhase::Reconciled;
	} else if (progress >=
			   VRVendorRelatchPolicy::PostMutationProgressPhase::TableChanged) {
		snapshot.physicalPhase = VRRenderScalePhysicalPhase::TableChanged;
	} else {
		snapshot.physicalPhase = VRRenderScalePhysicalPhase::CreatorEntered;
	}

	if (snapshot.applied.valid &&
		(snapshot.state == VRRenderScaleTransitionState::Stabilizing ||
			snapshot.state == VRRenderScaleTransitionState::Active)) {
		snapshot.presentationOwner = snapshot.physicalOwner;
	}
	const bool quarantined =
		vrPostLoadCompositorQuarantineDeadlineTickMs.load(
			std::memory_order_acquire) != 0;
	const bool covered =
		vrInitialLoadPresentationProtectionActive.load(
			std::memory_order_acquire) ||
		IsVRPostLoadCompositorHoldActive();
	const bool repairActive =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire) != 0;
	const auto& left = snapshot.presentation.eyes[0];
	const auto& right = snapshot.presentation.eyes[1];
	const bool exactStereoProven =
		snapshot.applied.valid &&
		left.valid && right.valid &&
		left.path == right.path &&
		left.method == snapshot.applied.method &&
		right.method == snapshot.applied.method &&
		left.compositorCycleToken != 0 &&
		left.compositorCycleToken == right.compositorCycleToken &&
		left.transitionEpoch == snapshot.applied.transitionEpoch &&
		right.transitionEpoch == snapshot.applied.transitionEpoch &&
		left.contractGeneration == snapshot.applied.contractGeneration &&
		right.contractGeneration == snapshot.applied.contractGeneration &&
		left.outputWidth == right.outputWidth &&
		left.outputHeight == right.outputHeight;
	if (quarantined) {
		snapshot.presentationPhase =
			VRRenderScalePresentationPhase::QuarantinedFailOpen;
	} else if (covered) {
		snapshot.presentationPhase = VRRenderScalePresentationPhase::Covered;
	} else if (repairActive) {
		snapshot.presentationPhase = VRRenderScalePresentationPhase::Repairing;
	} else if (snapshot.state == VRRenderScaleTransitionState::Stabilizing) {
		snapshot.presentationPhase =
			VRRenderScalePresentationPhase::AwaitingStereo;
	} else if (exactStereoProven) {
		snapshot.presentationPhase =
			VRRenderScalePresentationPhase::StereoProven;
	} else if (snapshot.state == VRRenderScaleTransitionState::Active) {
		snapshot.presentationPhase = VRRenderScalePresentationPhase::Released;
	}
#endif
	return snapshot;
}

bool Upscaling::RecordVRRenderScaleTransitionRequested(
	const VRRenderScaleDesiredProfile& a_request)
{
	if (a_request.startupNativeFallbackControlAction ==
		VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry) {
		EnsureRuntimeResolutionStateCurrent();
	}
	const auto profile = BuildVRRenderScaleRequestProfile(*this, a_request);
	const uint64_t rawGuardEpochBeforeAdmission =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire);
	const uint64_t activeGuardEpochBeforeAdmission =
		GetVRNativeRestorePresentationGuardActiveEpoch();
	const auto nativeRestoreProgressBeforeAdmission =
		GetVRLowPeakNativeRestoreProgress();
	const bool unresolvedProviderRetirementBeforeAdmission =
		ShouldDeferVRProviderRetirementSuccessor(
			*this,
			a_request.method,
			a_request.origin);
	std::unique_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	std::unique_lock requestLock(
		pendingVRRenderScaleRequestMutex);
	if (!pendingVRRenderScaleRequest ||
		pendingVRRenderScaleRequest->requestID != a_request.requestID ||
		pendingVRRenderScaleRequest->transitionEpoch !=
			a_request.transitionEpoch ||
		latestVRRenderScaleRequestID.load(
			std::memory_order_acquire) != a_request.requestID) {
		// A newer latest-wins request published before this controller write.
		// Dropping the stale recorder preserves the newer pending/controller order.
		return false;
	}
	uint64_t guardEpoch =
		vrNativeRestorePresentationGuardEpoch.load(
			std::memory_order_acquire);
	if (activeGuardEpochBeforeAdmission == 0 &&
		rawGuardEpochBeforeAdmission != 0 &&
		guardEpoch == rawGuardEpochBeforeAdmission &&
		!VRVendorRelatchPolicy::HasNativeRestoreTransaction(
			nativeRestoreProgressBeforeAdmission) &&
		vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
			guardEpoch,
			0,
			std::memory_order_acq_rel,
			std::memory_order_acquire)) {
		ClearVRNativeRestorePresentationWatchdog();
		guardEpoch = 0;
	}
	const bool unresolvedNativeRestore =
		VRVendorRelatchPolicy::ShouldDeferNativeRestoreSuccessor({
			.recoveryOrigin =
				IsVRRenderScaleRecoveryOrigin(a_request.origin),
			.incomingEpoch = profile.transitionEpoch,
			.presentationGuardEpoch =
				activeGuardEpochBeforeAdmission != 0 ?
					activeGuardEpochBeforeAdmission :
					guardEpoch,
			.progress = nativeRestoreProgressBeforeAdmission,
		});
	if (ShouldDeferVRRenderScalePresentationSuccessor() ||
		(!IsVRRenderScaleRecoveryOrigin(a_request.origin) &&
			(vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
				 std::memory_order_acquire) != 0 ||
				vrRenderScalePostMutationSerializationEpoch.load(
					std::memory_order_acquire) != 0 ||
				vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
					std::memory_order_acquire) ||
				HasLiveVRRenderScaleProviderNeutralRecoveryWorker() ||
				unresolvedNativeRestore ||
				unresolvedProviderRetirementBeforeAdmission))) {
		if (pendingVRRenderScaleRequest &&
			pendingVRRenderScaleRequest->requestID == a_request.requestID &&
			pendingVRRenderScaleRequest->transitionEpoch ==
				a_request.transitionEpoch) {
			pendingVRRenderScaleRequest.reset();
		}
		(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(a_request);
		return false;
	}
	if (guardEpoch != 0 && guardEpoch != profile.transitionEpoch) {
		if (IsVRRenderScaleRecoveryOrigin(a_request.origin) &&
			VRVendorRelatchPolicy::HasNativeRestoreTransaction(
				nativeRestoreProgressBeforeAdmission)) {
			// Queue serialization prevents OpenVR from observing this exchange until
			// the controller target below owns the same successor epoch.
			ArmVRNativeRestorePresentationGuard(profile.transitionEpoch);
		} else if (vrNativeRestorePresentationGuardEpoch.compare_exchange_strong(
					   guardEpoch,
					   0,
					   std::memory_order_acq_rel,
					   std::memory_order_acquire)) {
			ClearVRNativeRestorePresentationWatchdog();
		}
	}
	const auto currentProfile = BuildCurrentVRRenderScaleProfile(*this);
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : a_request.queuedFrame;
	VRRenderScaleTransitionState previousState;
	uint64_t revision;
	bool startupFallbackResolved = false;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		if (a_request.startupNativeFallbackControlAction ==
				VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry &&
			!CanRetryVRStartupNativeFallbackFromSnapshot(
				vrRenderScaleTransitionController,
				vrRenderScaleTransitionController.state == VRRenderScaleTransitionState::Idle)) {
			// Retry admission can expire after the outer check; retain its identity
			// and intent until recovery is coherent under publication ownership.
			pendingVRRenderScaleRequest.reset();
			(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(a_request);
			return false;
		}
		previousState = vrRenderScaleTransitionController.state;
		if (!vrRenderScaleTransitionController.stable.valid) {
			vrRenderScaleTransitionController.stable =
				vrRenderScaleTransitionController.applied.valid ?
					vrRenderScaleTransitionController.applied :
					currentProfile;
		}
		vrRenderScaleTransitionController.requested = profile;
		vrRenderScaleTransitionController.targetEpoch = profile.transitionEpoch;
		vrRenderScaleTransitionController.relatchPlan = {};
		StoreVRRenderScaleTransitionStateLocked(VRRenderScaleTransitionState::Requested);
		vrRenderScaleStableRuntimeProfileAuthoritative.store(true, std::memory_order_release);
		vrRenderScaleTransitionController.transitionStartEpoch =
			profile.transitionEpoch;
		vrRenderScaleTransitionController.transitionStartFrame = frame;
		vrRenderScaleTransitionController.stateFrame = frame;
		if (vrRenderScaleTransitionController.metrics.current.valid)
			ArchiveVRRenderScaleTransitionMetricsLocked(false, true, frame);
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		metrics = {};
		metrics.valid = true;
		metrics.transitionEpoch = profile.transitionEpoch;
		metrics.requestID = profile.requestID;
		metrics.contractGeneration = profile.contractGeneration;
		metrics.origin = profile.origin;
		metrics.method = profile.method;
		metrics.resources = profile.resources;
		metrics.requestedFrame = frame;
		metrics.peakPressure = vrRenderScaleTransitionController.memory.pressure;
		metrics.peakUsageBytes = vrRenderScaleTransitionController.memory.currentUsageBytes;
		metrics.peakSystemCommitBytes = vrRenderScaleTransitionController.memory.systemCommitBytes;
#ifdef DEVBENCH_BRIDGE_ENABLED
		metrics.peakProcessPrivateUsageBytes = vrRenderScaleTransitionController.memory.processPrivateUsageBytes;
#endif
		metrics.peakRetiredSets = vrRenderScaleTransitionController.retirement.pendingSets;
		startupFallbackResolved =
			TryResolveVRStartupNativeFallbackLocked(a_request);
		revision = ++vrRenderScaleTransitionController.revision;
	}
	// The exact-owner transaction ends with coherent controller publication.
	// Diagnostics recursively snapshot the pending request and vendor gate, so
	// they must run after both non-recursive ownership locks have been released.
	requestLock.unlock();
	queueLock.unlock();
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Controller] revision={} {} -> Requested request={} epoch={} method={} quality={} active={} frame={}",
			revision,
			GetVRRenderScaleTransitionStateName(previousState),
			profile.requestID,
			profile.transitionEpoch,
			magic_enum::enum_name(profile.method),
			profile.qualityMode,
			BoolText(profile.active),
			frame);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::Request);
	RecordVRRenderScalePreparationRequestQueued(a_request);
#endif
	if (startupFallbackResolved) {
		logger::debug(
			"[VRRenderScale] Accepted explicit CS-menu {} from the coherent startup native fallback. request={} epoch={}.",
			a_request.startupNativeFallbackControlAction ==
					VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry ?
				"retry after memory recovery" :
				"Render Scale disable",
			a_request.requestID,
			a_request.transitionEpoch);
	}
	return true;
}

bool Upscaling::TryResolveVRStartupNativeFallbackLocked(
	const VRRenderScaleDesiredProfile& a_request)
{
	if (a_request.startupNativeFallbackControlAction !=
			VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry &&
		a_request.startupNativeFallbackControlAction !=
			VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveDisabled) {
		return false;
	}
	const auto& controller = vrRenderScaleTransitionController;
	const bool exactPublishedRequest =
		controller.state == VRRenderScaleTransitionState::Requested &&
		controller.requested.valid &&
		controller.requested.requestID == a_request.requestID &&
		controller.requested.transitionEpoch == a_request.transitionEpoch &&
		latestVRRenderScaleRequestID.load(std::memory_order_acquire) ==
			a_request.requestID;
	const bool retryRevalidated =
		a_request.startupNativeFallbackControlAction !=
			VRVendorRelatchPolicy::StartupNativeFallbackControlAction::ResolveRetry ||
		CanRetryVRStartupNativeFallbackFromSnapshot(
			controller,
			exactPublishedRequest);
	VRVendorRelatchPolicy::StartupNativeFallbackAuthorityState authority{
		.publication = {
			.action = a_request.startupNativeFallbackControlAction,
			.requestID = a_request.requestID,
			.transitionEpoch = a_request.transitionEpoch,
			.authoritativeRequestValid = controller.requested.valid,
			.authoritativeStateRequested =
				controller.state == VRRenderScaleTransitionState::Requested,
			.authoritativeRequestID = controller.requested.requestID,
			.authoritativeTransitionEpoch =
				controller.requested.transitionEpoch,
			.latestRequestID = latestVRRenderScaleRequestID.load(
				std::memory_order_acquire),
			.retryRevalidated = retryRevalidated,
		},
		.fallbackActive = IsVRStartupNativeFallbackRestartRequired(),
	};
	if (!VRVendorRelatchPolicy::TryResolveStartupNativeFallback(authority)) {
		return false;
	}

	// Queue, request, and controller ownership bind the request proof. The atomic
	// authority word additionally orders device-loss invalidation with the clear.
	return VRVendorRelatchPolicy::TryResolveStartupNativeFallbackAtomic(
		vrStartupRenderScaleNativeFallbackState);
}

uint64_t Upscaling::AllocateVRRenderScaleTransitionEpoch()
{
	uint64_t epoch = nextVRRenderScaleTransitionEpoch.fetch_add(1, std::memory_order_acq_rel);
	if (epoch == 0)
		epoch = nextVRRenderScaleTransitionEpoch.fetch_add(1, std::memory_order_acq_rel);
	return epoch;
}

uint64_t Upscaling::AllocateVRRenderScalePreparationOptionsGeneration()
{
	uint64_t generation =
		nextVRRenderScalePreparationOptionsGeneration.fetch_add(
			1,
			std::memory_order_acq_rel);
	if (generation == 0) {
		generation = nextVRRenderScalePreparationOptionsGeneration.fetch_add(
			1,
			std::memory_order_acq_rel);
	}
	return generation;
}

void Upscaling::BindVRRenderScaleRelatchEpoch(
	uint64_t a_epoch,
	uint32_t a_contractGeneration)
{
	if (a_epoch == 0)
		return;

	const uint32_t frame =
		globals::state ?
			std::max(globals::state->frameCount, 1u) :
			0u;
	auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	desiredProfile.transitionEpoch = a_epoch;
	desiredProfile.queuedFrame = frame;
	const auto boundProfile =
		BuildVRRenderScaleRequestProfile(*this, desiredProfile);
	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	const bool settled =
		vrRenderScaleTransitionController.state == VRRenderScaleTransitionState::Idle ||
		vrRenderScaleTransitionController.state == VRRenderScaleTransitionState::Active;
	if (settled || vrRenderScaleTransitionController.targetEpoch == 0) {
		if (vrRenderScaleTransitionController.metrics.current.valid &&
			vrRenderScaleTransitionController.metrics.current.transitionEpoch != a_epoch) {
			ArchiveVRRenderScaleTransitionMetricsLocked(false, true, frame);
		}
		vrRenderScaleTransitionController.targetEpoch = a_epoch;
		if (!vrRenderScaleTransitionController.requested.valid ||
			vrRenderScaleTransitionController.requested.transitionEpoch !=
				a_epoch) {
			vrRenderScaleTransitionController.requested = boundProfile;
		}
		vrRenderScaleTransitionController.relatchPlan = {};
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (!metrics.valid) {
			metrics.valid = true;
			metrics.transitionEpoch = a_epoch;
			metrics.requestedFrame = frame;
			metrics.peakPressure = vrRenderScaleTransitionController.memory.pressure;
			metrics.peakUsageBytes = vrRenderScaleTransitionController.memory.currentUsageBytes;
			metrics.peakSystemCommitBytes = vrRenderScaleTransitionController.memory.systemCommitBytes;
#ifdef DEVBENCH_BRIDGE_ENABLED
			metrics.peakProcessPrivateUsageBytes = vrRenderScaleTransitionController.memory.processPrivateUsageBytes;
#endif
			metrics.peakRetiredSets = vrRenderScaleTransitionController.retirement.pendingSets;
		}
	}
	if (vrRenderScaleTransitionController.targetEpoch != a_epoch)
		return;

	const auto bindGeneration = [&](VRRenderScaleProfileSnapshot& a_profile) {
		if (!a_profile.valid ||
			a_profile.transitionEpoch != a_epoch) {
			return;
		}
		a_profile.contractGeneration = a_contractGeneration;
		a_profile.resources = BuildVRRenderScaleResourceKey(a_profile);
	};
	bindGeneration(vrRenderScaleTransitionController.requested);
	bindGeneration(vrRenderScaleTransitionController.applying);
	++vrRenderScaleTransitionController.revision;
}

bool Upscaling::IsVRRenderScaleTransitionEpochCurrent(uint64_t a_epoch) const
{
	if (a_epoch == 0)
		return true;

	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	return vrRenderScaleTransitionController.targetEpoch == a_epoch;
}

bool Upscaling::RecordVRRenderScaleRelatchPlan(const VRRenderScaleRelatchPlan& a_plan)
{
	if (!a_plan.valid || a_plan.transitionEpoch == 0)
		return false;

	uint64_t revision;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		if (vrRenderScaleTransitionController.targetEpoch != a_plan.transitionEpoch)
			return false;

		vrRenderScaleTransitionController.relatchPlan = a_plan;
		const auto bindGeneration = [&](VRRenderScaleProfileSnapshot& a_profile) {
			if (!a_profile.valid ||
				a_profile.transitionEpoch != a_plan.transitionEpoch) {
				return;
			}
			a_profile.contractGeneration = a_plan.contractGeneration;
			a_profile.resources = BuildVRRenderScaleResourceKey(a_profile);
		};
		bindGeneration(vrRenderScaleTransitionController.requested);
		bindGeneration(vrRenderScaleTransitionController.applying);
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid && metrics.transitionEpoch == a_plan.transitionEpoch) {
			metrics.contractGeneration = a_plan.contractGeneration;
			metrics.origin = a_plan.origin;
			metrics.method = a_plan.target.method;
			metrics.resources = a_plan.target;
			if (static_cast<uint32_t>(a_plan.memoryPressure) > static_cast<uint32_t>(metrics.peakPressure))
				metrics.peakPressure = a_plan.memoryPressure;
		}
		revision = ++vrRenderScaleTransitionController.revision;
	}
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Plan] revision={} epoch={} generation={} actions=0x{:X} changes=0x{:X} previousVendor={} backend={} -> {} reuseTargets={} reuseStableTargets={} reuseInactivePublishableTargets={} dimensionsMatch={} stableEvidence={} vendorDimensionsUnchanged={} reuseShared={} preserveDLSS={} preserveFSR={} compatibleFSRReuse={} preserveFSRIntermediates={} retainInactiveDLSS={} retainWarmDLSS={} retainWarmFSR={} reuseWarmTarget={} recreateFSR={} waitFSRDrain={} lowPeakRestore={} pressure={} current={} MiB target={} MiB additional={} MiB projectedAdditional={} MiB projectedUsage={} MiB admissionLimit={} MiB postTrimAdmissionLimit={} MiB projectedSystemAdditional={} MiB projectedSystemCommit={} MiB systemAdmissionLimit={} MiB cleanup={} projectedGuard={} postTrimRelaxed={} projectedDeferred={} systemGuard={} doorHardReserveOnly={} systemDeferred={} deferred={} emergencyCommitGuard={} emergencyMultiplier={} emergencyMinimumProjection={} MiB emergencyProjectionValid={} emergencyProjectedAdditional={} MiB emergencyProjectedCommit={} MiB emergencyAdmissionLimit={} MiB emergencyReserve={} MiB emergencySafe={}",
			revision,
			a_plan.transitionEpoch,
			a_plan.contractGeneration,
			a_plan.actionMask,
			a_plan.compatibility.changeMask,
			magic_enum::enum_name(a_plan.previousVendorMethod),
			magic_enum::enum_name(a_plan.current.backend),
			magic_enum::enum_name(a_plan.target.backend),
			BoolText(a_plan.reuseRenderTargets),
			BoolText(a_plan.reuseStableRenderTargets),
			BoolText(a_plan.reusePublishableInactiveRenderTargets),
			BoolText(a_plan.renderTargetDimensionsMatch),
			BoolText(a_plan.stableContractEvidenceMatches),
			BoolText(a_plan.vendorDimensionsUnchanged),
			BoolText(a_plan.reuseSharedSubmitResources),
			BoolText(a_plan.preserveDLSSResources),
			BoolText(a_plan.preserveFSRResources),
			BoolText(a_plan.reuseCompatibleFSRResources),
			BoolText(a_plan.preserveCompatibleFSRIntermediates),
			BoolText(a_plan.retainInactiveDLSSResources),
			BoolText(a_plan.retainWarmDLSSResources),
			BoolText(a_plan.retainWarmFSRResources),
			BoolText(a_plan.reuseWarmTargetRuntime),
			BoolText(a_plan.recreateFSRResources),
			BoolText(a_plan.waitForFSRDrain),
			BoolText(a_plan.lowPeakNativeRestore),
			GetVRRenderScaleMemoryPressureName(a_plan.memoryPressure),
			a_plan.estimatedCurrentBytes / kVRRenderScaleMiB,
			a_plan.estimatedTargetBytes / kVRRenderScaleMiB,
			a_plan.estimatedAdditionalBytes / kVRRenderScaleMiB,
			a_plan.projectedAdditionalBytes / kVRRenderScaleMiB,
			a_plan.projectedUsageBytes / kVRRenderScaleMiB,
			a_plan.admissionUsageLimitBytes / kVRRenderScaleMiB,
			a_plan.postTrimAdmissionUsageLimitBytes / kVRRenderScaleMiB,
			a_plan.projectedSystemCommitAdditionalBytes / kVRRenderScaleMiB,
			a_plan.projectedSystemCommitBytes / kVRRenderScaleMiB,
			a_plan.systemCommitAdmissionLimitBytes / kVRRenderScaleMiB,
			BoolText(a_plan.pressureCleanupRequired),
			BoolText(a_plan.projectedResidencyGuardActive),
			BoolText(a_plan.projectedResidencyPostTrimRelaxed),
			BoolText(a_plan.projectedResidencyDeferred),
			BoolText(a_plan.systemCommitGuardActive),
			BoolText(a_plan.doorHandoffHardReserveOnly),
			BoolText(a_plan.systemCommitDeferred),
			BoolText(a_plan.pressureDeferred),
			BoolText(a_plan.emergencySystemCommitGuardActive),
			a_plan.emergencySystemCommitProjectionMultiplier,
			a_plan.emergencySystemCommitMinimumProjectionBytes / kVRRenderScaleMiB,
			BoolText(a_plan.emergencySystemCommitProjectionValid),
			a_plan.emergencyProjectedSystemCommitAdditionalBytes / kVRRenderScaleMiB,
			a_plan.emergencyProjectedSystemCommitBytes / kVRRenderScaleMiB,
			a_plan.emergencySystemCommitAdmissionLimitBytes / kVRRenderScaleMiB,
			a_plan.emergencySystemCommitReserveBytes / kVRRenderScaleMiB,
			BoolText(a_plan.emergencySystemCommitSafe));
	}
	return true;
}

bool Upscaling::RecordVRRenderScaleTransitionPreparing(const VRRenderScaleDesiredProfile& a_request)
{
	const auto profile = BuildVRRenderScaleRequestProfile(*this, a_request);
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : a_request.queuedFrame;
	VRRenderScaleTransitionState previousState;
	uint64_t revision;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		if (vrRenderScaleTransitionController.targetEpoch != profile.transitionEpoch)
			return false;

		previousState = vrRenderScaleTransitionController.state;
		vrRenderScaleTransitionController.applying = profile;
		StoreVRRenderScaleTransitionStateLocked(VRRenderScaleTransitionState::Preparing);
		vrRenderScaleStableRuntimeProfileAuthoritative.store(false, std::memory_order_release);
		vrRenderScaleTransitionController.stateFrame = frame;
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid && metrics.transitionEpoch == profile.transitionEpoch)
			metrics.preparingFrame = metrics.preparingFrame != 0 ? metrics.preparingFrame : frame;
		revision = ++vrRenderScaleTransitionController.revision;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Controller] revision={} {} -> Preparing request={} epoch={} frame={} reason=request snapshot consumed",
			revision,
			GetVRRenderScaleTransitionStateName(previousState),
			profile.requestID,
			profile.transitionEpoch,
			frame);
	}
	return true;
}

void Upscaling::StoreVRRenderScaleTransitionStateLocked(VRRenderScaleTransitionState a_state) noexcept
{
	Util::GpuMemoryBudget::Get().SetPriorityWork(Util::GpuMemoryBudget::Owner::RenderScale, IsVRRenderScaleTransitionPending(a_state));
	vrRenderScaleTransitionController.state = a_state;
	vrRenderScaleTransitionState.store(a_state, std::memory_order_release);
}

void Upscaling::SetVRRenderScaleTransitionState(VRRenderScaleTransitionState a_state, const char* a_reason)
{
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	VRRenderScaleTransitionState previousState;
	uint64_t revision = 0;
	uint64_t requestID = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		previousState = vrRenderScaleTransitionController.state;
		if (previousState == a_state)
			return;

		StoreVRRenderScaleTransitionStateLocked(a_state);
		vrRenderScaleStableRuntimeProfileAuthoritative.store(
			a_state == VRRenderScaleTransitionState::Requested ||
				a_state == VRRenderScaleTransitionState::WaitingForSafePoint,
			std::memory_order_release);
		vrRenderScaleTransitionController.stateFrame = frame;
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid) {
			if (a_state == VRRenderScaleTransitionState::Preparing && metrics.preparingFrame == 0)
				metrics.preparingFrame = frame;
			if (a_state == VRRenderScaleTransitionState::Applying && metrics.applyingFrame == 0)
				metrics.applyingFrame = frame;
		}
		revision = ++vrRenderScaleTransitionController.revision;
		requestID = vrRenderScaleTransitionController.applying.valid ?
		                vrRenderScaleTransitionController.applying.requestID :
		                vrRenderScaleTransitionController.requested.requestID;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Controller] revision={} {} -> {} request={} frame={}{}{}",
			revision,
			GetVRRenderScaleTransitionStateName(previousState),
			GetVRRenderScaleTransitionStateName(a_state),
			requestID,
			frame,
			a_reason && *a_reason ? " reason=" : "",
			a_reason && *a_reason ? a_reason : "");
	}
}

bool Upscaling::PublishVRRenderScaleTransitionApplied(
	VRUpscalingTransitionOrigin a_origin,
	bool a_requiresStabilization,
	uint64_t a_epoch,
	uint32_t a_relatchContractGeneration)
{
	VRRenderScaleProfileSnapshot source{};
	uint32_t relatchContractGeneration = a_relatchContractGeneration;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		if (vrRenderScaleTransitionController.applying.valid &&
			(a_epoch == 0 || vrRenderScaleTransitionController.applying.transitionEpoch == a_epoch)) {
			source = vrRenderScaleTransitionController.applying;
		} else if (vrRenderScaleTransitionController.requested.valid &&
				   (a_epoch == 0 || vrRenderScaleTransitionController.requested.transitionEpoch == a_epoch)) {
			source = vrRenderScaleTransitionController.requested;
		}
		const auto& relatchPlan = vrRenderScaleTransitionController.relatchPlan;
		if (relatchContractGeneration == 0 && source.valid && relatchPlan.valid &&
			relatchPlan.transitionEpoch == source.transitionEpoch &&
			relatchPlan.target.method == source.method) {
			relatchContractGeneration = relatchPlan.contractGeneration;
		}
	}
	if (!source.valid)
		return false;

	source.transitionEpoch = a_epoch != 0 ? a_epoch : source.transitionEpoch;
	const auto appliedProfile = BuildVRRenderScaleAppliedProfile(
		*this,
		source,
		a_origin,
		relatchContractGeneration);
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	const bool vendorRuntimeReadyForReuse =
		!a_requiresStabilization && appliedProfile.active &&
		IsVendorUpscalingMethod(appliedProfile.method) &&
		IsVendorRuntimeReadyForActiveContract(appliedProfile.method);
	VRRenderScaleTransitionState previousState;
	VRRenderScaleTransitionState nextState;
	bool completedSynchronously = false;
	bool lifecycleRebound = false;
	uint64_t lifecyclePreviousEpoch = 0;
	uint64_t revision;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const bool sourceStillOwned =
			(vrRenderScaleTransitionController.applying.valid &&
				vrRenderScaleTransitionController.applying.requestID == source.requestID &&
				vrRenderScaleTransitionController.applying.transitionEpoch == source.transitionEpoch) ||
			(vrRenderScaleTransitionController.requested.valid &&
				vrRenderScaleTransitionController.requested.requestID == source.requestID &&
				vrRenderScaleTransitionController.requested.transitionEpoch == source.transitionEpoch);
		if (!sourceStillOwned ||
			(a_epoch != 0 &&
				vrRenderScaleTransitionController.targetEpoch != a_epoch)) {
			return false;
		}

		previousState = vrRenderScaleTransitionController.state;
		vrRenderScaleTransitionController.applied = appliedProfile;
		vrRenderScaleTransitionController.applying = {};
		auto& fidelity = vrRenderScaleTransitionController.fidelity;
		fidelity = {};
		fidelity.active = IsVendorUpscalingMethod(appliedProfile.method);
		fidelity.transitionEpoch = appliedProfile.transitionEpoch;
		fidelity.contractGeneration = appliedProfile.contractGeneration;
		fidelity.method = appliedProfile.method;
		fidelity.backend = appliedProfile.resources.backend;
		fidelity.expectedInputWidth = appliedProfile.renderEyeWidth;
		fidelity.expectedInputHeight = appliedProfile.renderEyeHeight;
		fidelity.expectedOutputWidth = appliedProfile.displayEyeWidth;
		fidelity.expectedOutputHeight = appliedProfile.displayEyeHeight;
		const bool newerRequestPending =
			vrRenderScaleTransitionController.targetEpoch != 0 &&
			appliedProfile.transitionEpoch != 0 &&
			vrRenderScaleTransitionController.targetEpoch != appliedProfile.transitionEpoch;
		completedSynchronously = !a_requiresStabilization && !newerRequestPending;
		if (completedSynchronously && appliedProfile.active &&
			IsVendorUpscalingMethod(appliedProfile.method)) {
			auto& lifecycle = appliedProfile.method == UpscaleMethod::kDLSS ?
			                      vrRenderScaleTransitionController.dlssLifecycle :
			                      vrRenderScaleTransitionController.fsrLifecycle;
			const auto& previousStable = vrRenderScaleTransitionController.stable;
			const bool previousLifecycleOwned =
				previousStable.valid && previousStable.active &&
				previousStable.transitionEpoch != 0 &&
				previousStable.transitionEpoch == lifecycle.transitionEpoch;
			const bool methodMatches =
				previousStable.method == appliedProfile.method &&
				lifecycle.method == appliedProfile.method;
			const bool backendMatches =
				previousStable.resources.backend == appliedProfile.resources.backend &&
				lifecycle.backend == appliedProfile.resources.backend;
			const bool resourceContractMatches =
				CompareVRRenderScaleResourceKeys(
					previousStable.resources,
					appliedProfile.resources)
					.exact;
			const bool generationMatches =
				appliedProfile.contractGeneration != 0 &&
				previousStable.contractGeneration == appliedProfile.contractGeneration &&
				lifecycle.requestedGeneration == appliedProfile.contractGeneration &&
				lifecycle.runtimeGeneration == appliedProfile.contractGeneration;
			if (VRVendorRelatchPolicy::CanRebindSynchronousVendorLifecycle({
					.completedSynchronously = completedSynchronously,
					.targetVendorActive = true,
					.sourceOwned = sourceStillOwned,
					.targetEpochOwned = appliedProfile.transitionEpoch != 0 &&
			                            vrRenderScaleTransitionController.targetEpoch ==
			                                appliedProfile.transitionEpoch,
					.previousLifecycleOwned = previousLifecycleOwned,
					.lifecycleReady =
						lifecycle.phase == VRVendorRuntimeLifecyclePhase::Ready &&
						lifecycle.resourcesPresent && lifecycle.readyForContract,
					.runtimeReady = vendorRuntimeReadyForReuse,
					.methodMatches = methodMatches,
					.backendMatches = backendMatches,
					.resourceContractMatches = resourceContractMatches,
					.generationMatches = generationMatches,
				})) {
				lifecyclePreviousEpoch = lifecycle.transitionEpoch;
				lifecycle.transitionEpoch = appliedProfile.transitionEpoch;
				lifecycle.stateFrame = frame;
				lifecycleRebound = true;
			}
		}
		if (newerRequestPending) {
			if (!a_requiresStabilization)
				vrRenderScaleTransitionController.stable = appliedProfile;
			nextState = VRRenderScaleTransitionState::Requested;
		} else if (a_requiresStabilization) {
			nextState = VRRenderScaleTransitionState::Stabilizing;
		} else {
			vrRenderScaleTransitionController.stable = appliedProfile;
			nextState = VRRenderScaleTransitionState::Active;
		}
		StoreVRRenderScaleTransitionStateLocked(nextState);
		vrRenderScaleStableRuntimeProfileAuthoritative.store(
			nextState == VRRenderScaleTransitionState::Requested ||
				nextState == VRRenderScaleTransitionState::WaitingForSafePoint,
			std::memory_order_release);
		vrRenderScaleTransitionController.stateFrame = frame;
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid && metrics.transitionEpoch == appliedProfile.transitionEpoch) {
			metrics.appliedFrame = frame;
			metrics.contractGeneration = appliedProfile.contractGeneration;
			metrics.origin = appliedProfile.origin;
			metrics.method = appliedProfile.method;
			metrics.resources = appliedProfile.resources;
			if (completedSynchronously) {
				metrics.stableFrame = frame;
				ArchiveVRRenderScaleTransitionMetricsLocked(true, false, frame);
			}
		}
		revision = ++vrRenderScaleTransitionController.revision;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Controller] revision={} {} -> {} request={} epoch={} generation={} method={} active={} render={}x{} display={}x{}",
			revision,
			GetVRRenderScaleTransitionStateName(previousState),
			GetVRRenderScaleTransitionStateName(nextState),
			appliedProfile.requestID,
			appliedProfile.transitionEpoch,
			appliedProfile.contractGeneration,
			magic_enum::enum_name(appliedProfile.method),
			BoolText(appliedProfile.active),
			appliedProfile.renderEyeWidth,
			appliedProfile.renderEyeHeight,
			appliedProfile.displayEyeWidth,
			appliedProfile.displayEyeHeight);
	}
	if (lifecycleRebound && ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][VendorLifecycle] revision={} rebound epoch={} -> {} method={} backend={} generation={} reason=synchronous contract reuse",
			revision,
			lifecyclePreviousEpoch,
			appliedProfile.transitionEpoch,
			magic_enum::enum_name(appliedProfile.method),
			magic_enum::enum_name(appliedProfile.resources.backend),
			appliedProfile.contractGeneration);
	}
	if (a_origin != VRUpscalingTransitionOrigin::PostLoadSync)
		SampleVRRenderScaleMemory(true, "contract applied");
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::Applied);
	if (completedSynchronously)
		RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::Stable);
#endif
	return true;
}

bool Upscaling::PublishVRRenderScaleTransitionStable(
	uint64_t a_expectedEpoch,
	uint32_t a_expectedGeneration,
	UpscaleMethod a_expectedMethod,
	bool a_compositorHoldLockOwned)
{
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	VRRenderScaleProfileSnapshot stableProfile{};
	VRRenderScaleTransitionState previousState;
	VRRenderScaleTransitionState nextState;
	uint64_t revision;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const auto& applied = vrRenderScaleTransitionController.applied;
		if (vrRenderScaleTransitionController.state !=
				VRRenderScaleTransitionState::Stabilizing ||
			!applied.valid ||
			applied.transitionEpoch != a_expectedEpoch ||
			applied.contractGeneration != a_expectedGeneration ||
			applied.method != a_expectedMethod ||
			(vrRenderScaleTransitionController.targetEpoch != 0 &&
				vrRenderScaleTransitionController.targetEpoch !=
					a_expectedEpoch)) {
			return false;
		}
		previousState = vrRenderScaleTransitionController.state;
		stableProfile = BuildVRRenderScaleAppliedProfile(
			*this,
			applied,
			applied.origin);
		vrRenderScaleTransitionController.stable = stableProfile;
		const bool newerTargetPending =
			vrRenderScaleTransitionController.targetEpoch != 0 &&
			stableProfile.transitionEpoch != 0 &&
			vrRenderScaleTransitionController.targetEpoch != stableProfile.transitionEpoch;
		nextState = newerTargetPending ?
		                VRRenderScaleTransitionState::Requested :
		                VRRenderScaleTransitionState::Active;
		StoreVRRenderScaleTransitionStateLocked(nextState);
		vrRenderScaleStableRuntimeProfileAuthoritative.store(
			nextState == VRRenderScaleTransitionState::Requested ||
				nextState == VRRenderScaleTransitionState::WaitingForSafePoint,
			std::memory_order_release);
		vrRenderScaleTransitionController.stateFrame = frame;
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid && metrics.transitionEpoch == stableProfile.transitionEpoch) {
			metrics.stableFrame = frame;
			ArchiveVRRenderScaleTransitionMetricsLocked(true, false, frame);
		}
		revision = ++vrRenderScaleTransitionController.revision;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Controller] revision={} {} -> {} stableRequest={} epoch={} generation={} frame={}",
			revision,
			GetVRRenderScaleTransitionStateName(previousState),
			GetVRRenderScaleTransitionStateName(nextState),
			stableProfile.requestID,
			stableProfile.transitionEpoch,
			stableProfile.contractGeneration,
			frame);
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::Stable);
#endif
	if (nextState == VRRenderScaleTransitionState::Active) {
		if (a_compositorHoldLockOwned) {
			const std::scoped_lock physicalLock(
				vrRenderScalePhysicalMutationMutex);
			(void)TryRetireVRRenderScalePostMutationSerializationLocked(
				a_expectedEpoch);
		} else {
			(void)TryRetireVRRenderScalePostMutationSerialization(
				a_expectedEpoch);
		}
	}
	return true;
}

void Upscaling::ResetVRRenderScaleTransitionController(const char* a_reason)
{
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	fsrResourceFailureRequestKey.reset();
	vrNativeRestorePresentationGuardEpoch.store(
		0,
		std::memory_order_release);
	ClearAllVRLowPeakNativeRestoreProgress();
	ClearAllVRFpsStabilizerAPITransitionProfileAdmissions();
	ClearVRNativeRestorePresentationWatchdog();
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	vrRenderScaleMemoryTrimFence = nullptr;
	vrRenderScaleMemoryTrimPending.store(false, std::memory_order_release);
	vrRenderScaleMemoryTrimOwnerEpoch = 0;
	vrRenderScaleMemoryTrimPendingReason = VRRenderScaleMemoryTrimReason::None;
	vrRenderScaleMemoryTrimRequestedFrame = 0;
	vrRenderScaleMemoryTrimFenceFailures = 0;
	vrRenderScaleMemorySnapshotValid.store(false, std::memory_order_release);
	deferredVRRenderScalePostLoadRecoveryEpoch.store(
		0,
		std::memory_order_release);
	VRRenderScaleTransitionState previousState;
	uint64_t revision;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		previousState = vrRenderScaleTransitionController.state;
		revision = vrRenderScaleTransitionController.revision + 1u;
		if (vrRenderScaleTransitionController.metrics.current.valid)
			ArchiveVRRenderScaleTransitionMetricsLocked(false, true, frame);
		const auto retirement = vrRenderScaleTransitionController.retirement;
		const auto engineTargetRetirement = vrRenderScaleTransitionController.engineTargetRetirement;
		const auto dlssLifecycle = vrRenderScaleTransitionController.dlssLifecycle;
		const auto fsrLifecycle = vrRenderScaleTransitionController.fsrLifecycle;
		const auto metrics = vrRenderScaleTransitionController.metrics;
		const auto presentation = vrRenderScaleTransitionController.presentation;
		vrRenderScaleTransitionController = {};
		StoreVRRenderScaleTransitionStateLocked(VRRenderScaleTransitionState::Idle);
		vrRenderScaleStableRuntimeProfileAuthoritative.store(false, std::memory_order_release);
		vrRenderScaleTransitionController.revision = revision;
		vrRenderScaleTransitionController.retirement = retirement;
		vrRenderScaleTransitionController.engineTargetRetirement = engineTargetRetirement;
		vrRenderScaleTransitionController.dlssLifecycle = dlssLifecycle;
		vrRenderScaleTransitionController.fsrLifecycle = fsrLifecycle;
		vrRenderScaleTransitionController.metrics = metrics;
		vrRenderScaleTransitionController.presentation = presentation;
	}

	if (ShouldEmitUpscalingDiagLogs() && previousState != VRRenderScaleTransitionState::Idle) {
		logger::debug(
			"[VRRenderScale][Controller] revision={} {} -> Idle{}{}",
			revision,
			GetVRRenderScaleTransitionStateName(previousState),
			a_reason && *a_reason ? " reason=" : "",
			a_reason && *a_reason ? a_reason : "");
	}
}

uint32_t Upscaling::GetActiveVRRenderScaleContractGeneration() const
{
	const auto& boot = perfMode.GetBootSnapshot();
	return IsVRRenderScaleModeLatched() && boot.valid ? boot.generation : 0u;
}

uint32_t Upscaling::GetVRVendorEvaluationContractGeneration(
	UpscaleMethod a_upscaleMethod) const
{
	if (!IsVendorUpscalingMethod(a_upscaleMethod))
		return 0;

	const auto& boot = perfMode.GetBootSnapshot();
	if (IsVRRenderScaleModeLatched() &&
		boot.valid &&
		boot.active &&
		boot.method == a_upscaleMethod)
		return boot.generation;

	const auto provider = GetExistingVRVendorProviderSnapshot();
	return VRVendorRelatchPolicy::SelectVendorEvaluationGeneration({
		.publishedProviderMatches =
			provider.valid && provider.method == a_upscaleMethod,
		.publishedProviderGeneration = provider.contractGeneration,
	});
}

bool Upscaling::IsVendorRuntimeReadyForActiveContract(UpscaleMethod a_upscaleMethod) const
{
	if (!globals::game::isVR || !IsVRRenderScaleModeLatched())
		return true;

	const uint32_t generation = GetActiveVRRenderScaleContractGeneration();
	if (generation == 0)
		return false;

	switch (a_upscaleMethod) {
	case UpscaleMethod::kDLSS:
		return VRVendorRelatchPolicy::IsDLSSLifecycleReady({
			.resetInvalidatesProvider =
				pendingDLSSReset.load(std::memory_order_acquire),
			.generationValid = generation != 0,
			.generationMatches =
				vrDLSSRuntimeResourceGeneration == generation,
			.runtimeReady = streamline.IsDLSSRuntimeReady(),
		});
	case UpscaleMethod::kFSR:
		return !pendingFSRReset.load(std::memory_order_acquire) &&
		       vrFSRRuntimeResourceGeneration == generation;
	default:
		return true;
	}
}

void Upscaling::MarkVendorRuntimeResourcesDirty(UpscaleMethod a_upscaleMethod, uint32_t a_generation)
{
	const uint32_t generation =
		a_generation != 0 ?
			a_generation :
			GetVRVendorEvaluationContractGeneration(a_upscaleMethod);
	switch (a_upscaleMethod) {
	case UpscaleMethod::kDLSS:
		pendingDLSSResetGeneration.store(generation, std::memory_order_release);
		pendingDLSSReset.store(true, std::memory_order_release);
		break;
	case UpscaleMethod::kFSR:
		pendingFSRResetGeneration.store(generation, std::memory_order_release);
		pendingFSRReset.store(true, std::memory_order_release);
		break;
	default:
		break;
	}
	RecordVRVendorRuntimeLifecycle(a_upscaleMethod, VRVendorRuntimeLifecyclePhase::Dirty, generation, "resources dirty");
}

void Upscaling::MarkVendorRuntimeResourcesReady(UpscaleMethod a_upscaleMethod, uint32_t a_generation)
{
	const uint32_t generation =
		a_generation != 0 ?
			a_generation :
			GetVRVendorEvaluationContractGeneration(a_upscaleMethod);
	switch (a_upscaleMethod) {
	case UpscaleMethod::kDLSS:
		vrDLSSRuntimeResourceGeneration = generation;
		pendingDLSSResetGeneration.store(0, std::memory_order_release);
		pendingDLSSReset.store(false, std::memory_order_release);
		break;
	case UpscaleMethod::kFSR:
		vrFSRRuntimeResourceGeneration = generation;
		pendingFSRResetGeneration.store(0, std::memory_order_release);
		pendingFSRReset.store(false, std::memory_order_release);
		break;
	default:
		break;
	}
	RecordVRVendorRuntimeLifecycle(a_upscaleMethod, VRVendorRuntimeLifecyclePhase::Ready, generation, "resources ready");
}

void Upscaling::ClearVendorRuntimeResourcesDirty(UpscaleMethod a_upscaleMethod, bool a_clearRuntimeGeneration)
{
	switch (a_upscaleMethod) {
	case UpscaleMethod::kDLSS:
		if (a_clearRuntimeGeneration)
			vrDLSSRuntimeResourceGeneration = 0;
		pendingDLSSResetGeneration.store(0, std::memory_order_release);
		pendingDLSSReset.store(false, std::memory_order_release);
		break;
	case UpscaleMethod::kFSR:
		if (a_clearRuntimeGeneration)
			vrFSRRuntimeResourceGeneration = 0;
		pendingFSRResetGeneration.store(0, std::memory_order_release);
		pendingFSRReset.store(false, std::memory_order_release);
		break;
	default:
		break;
	}
	const uint32_t runtimeGeneration =
		a_upscaleMethod == UpscaleMethod::kDLSS ? vrDLSSRuntimeResourceGeneration :
		a_upscaleMethod == UpscaleMethod::kFSR  ? vrFSRRuntimeResourceGeneration :
												  0u;
	const bool resourcesPresent =
		a_upscaleMethod == UpscaleMethod::kFSR ?
			(fidelityFX.HasFSRResources() || runtimeGeneration != 0) :
			runtimeGeneration != 0;
	RecordVRVendorRuntimeLifecycle(
		a_upscaleMethod,
		a_clearRuntimeGeneration || !resourcesPresent ?
			VRVendorRuntimeLifecyclePhase::Inactive :
			VRVendorRuntimeLifecyclePhase::Ready,
		runtimeGeneration,
		"resources cleared");
}

void Upscaling::RecordVRVendorRuntimeLifecycle(UpscaleMethod a_upscaleMethod, VRVendorRuntimeLifecyclePhase a_phase, uint32_t a_generation, const char* a_reason)
{
	if (a_upscaleMethod != UpscaleMethod::kDLSS && a_upscaleMethod != UpscaleMethod::kFSR)
		return;

	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	const uint32_t runtimeGeneration =
		a_upscaleMethod == UpscaleMethod::kDLSS ? vrDLSSRuntimeResourceGeneration : vrFSRRuntimeResourceGeneration;
	const bool resourcesPresent =
		a_upscaleMethod == UpscaleMethod::kFSR ?
			(fidelityFX.HasFSRResources() || runtimeGeneration != 0) :
			runtimeGeneration != 0;
	VRVendorRuntimeLifecycleSnapshot lifecycle{};
	uint64_t revision = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& target = a_upscaleMethod == UpscaleMethod::kDLSS ?
		                   vrRenderScaleTransitionController.dlssLifecycle :
		                   vrRenderScaleTransitionController.fsrLifecycle;
		const uint32_t requestedGeneration = a_generation != 0 ? a_generation : target.requestedGeneration;
		if (requestedGeneration != target.requestedGeneration) {
			target.attempts = 0;
			target.deferrals = 0;
			target.failures = 0;
		}
		target.method = a_upscaleMethod;
		target.backend = a_upscaleMethod == UpscaleMethod::kDLSS ?
		                     VRRenderScaleBackendKind::DLSS :
		                     (vrRenderScaleTransitionController.relatchPlan.target.method == UpscaleMethod::kFSR ?
									 vrRenderScaleTransitionController.relatchPlan.target.backend :
									 VRRenderScaleBackendKind::FSRHost);
		target.phase = a_phase;
		target.transitionEpoch = vrRenderScaleTransitionController.targetEpoch;
		target.requestedGeneration = requestedGeneration;
		target.runtimeGeneration = runtimeGeneration;
		target.stateFrame = frame;
		target.resourcesPresent = resourcesPresent;
		const auto increment = [](uint32_t& a_value) {
			if (a_value != std::numeric_limits<uint32_t>::max())
				++a_value;
		};
		if (a_phase == VRVendorRuntimeLifecyclePhase::Creating)
			increment(target.attempts);
		if (a_phase == VRVendorRuntimeLifecyclePhase::WaitingForDrain)
			increment(target.deferrals);
		if (a_phase == VRVendorRuntimeLifecyclePhase::Failed)
			increment(target.failures);
		target.readyForContract =
			a_phase == VRVendorRuntimeLifecyclePhase::Ready &&
			resourcesPresent &&
			requestedGeneration != 0 &&
			runtimeGeneration == requestedGeneration;
		lifecycle = target;
		revision = ++vrRenderScaleTransitionController.revision;
	}

	// Lifecycle phases can precede mutation, so only destructive creator or
	// provider-invalidation sites publish the DevBench boundary.
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][VendorLifecycle] revision={} epoch={} method={} backend={} phase={} requestedGeneration={} runtimeGeneration={} resources={} ready={} attempts={} deferrals={} failures={}{}{}",
			revision,
			lifecycle.transitionEpoch,
			magic_enum::enum_name(lifecycle.method),
			magic_enum::enum_name(lifecycle.backend),
			GetVRVendorRuntimeLifecyclePhaseName(lifecycle.phase),
			lifecycle.requestedGeneration,
			lifecycle.runtimeGeneration,
			BoolText(lifecycle.resourcesPresent),
			BoolText(lifecycle.readyForContract),
			lifecycle.attempts,
			lifecycle.deferrals,
			lifecycle.failures,
			a_reason && *a_reason ? " reason=" : "",
			a_reason && *a_reason ? a_reason : "");
	}
	if (a_phase == VRVendorRuntimeLifecyclePhase::Failed)
		RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind::Backend);
}

void Upscaling::ArchiveVRRenderScaleTransitionMetricsLocked([[maybe_unused]] bool a_completed, [[maybe_unused]] bool a_superseded, [[maybe_unused]] uint32_t a_frame)
{
	auto& metrics = vrRenderScaleTransitionController.metrics;
	if (!metrics.current.valid)
		return;

#ifdef DEVBENCH_BRIDGE_ENABLED
	metrics.current.completed = a_completed;
	metrics.current.superseded = a_superseded;
	const uint32_t startFrame = metrics.current.requestedFrame;
	metrics.current.totalFrames = startFrame != 0 ? ElapsedFrames(startFrame, a_frame) : 0u;
	metrics.recent[metrics.nextIndex] = metrics.current;
	metrics.nextIndex = (metrics.nextIndex + 1u) % static_cast<uint32_t>(metrics.recent.size());
	metrics.count = std::min<uint32_t>(metrics.count + 1u, static_cast<uint32_t>(metrics.recent.size()));
#endif
	metrics.current = {};
}

void Upscaling::RecordVRRenderScaleTransitionRetry(VRRenderScaleRetryKind a_kind
#ifdef DEVBENCH_BRIDGE_ENABLED
	,
	const char* a_reason, std::source_location a_source
#endif
	,
	uint64_t a_expectedEpoch)
{
	bool recorded = false;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (!metrics.valid || (a_expectedEpoch != 0 && metrics.transitionEpoch != a_expectedEpoch))
			return;

		const auto increment = [](uint32_t& a_value) {
			if (a_value != std::numeric_limits<uint32_t>::max())
				++a_value;
		};
		increment(metrics.retries);
		switch (a_kind) {
		case VRRenderScaleRetryKind::Pressure:
			increment(metrics.pressureDeferrals);
			break;
		case VRRenderScaleRetryKind::Retirement:
			increment(metrics.retirementDeferrals);
			break;
		case VRRenderScaleRetryKind::Backend:
			increment(metrics.backendDeferrals);
			break;
		case VRRenderScaleRetryKind::PreMutationReadiness:
			increment(metrics.backendDeferrals);
			increment(metrics.readinessDeferrals);
			break;
		default:
			break;
		}
		++vrRenderScaleTransitionController.revision;
		recorded = true;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (recorded)
		RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::Retry, a_kind,
			VRRenderScaleFailureKind::None, a_reason, a_source);
#endif
}

void Upscaling::RecordVRRenderScaleTransitionFailure(VRRenderScaleFailureKind a_kind)
{
	if (a_kind == VRRenderScaleFailureKind::None)
		return;

	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		if (a_kind == VRRenderScaleFailureKind::OutOfMemory) {
			const uint32_t failureFrame =
				globals::state ?
					std::max(globals::state->frameCount, 1u) :
					1u;
			vrRenderScaleLastOutOfMemoryFailureFrame.store(
				failureFrame,
				std::memory_order_release);
		}
		auto& metrics = vrRenderScaleTransitionController.metrics.current;
		if (metrics.valid) {
			const auto increment = [](uint32_t& a_value) {
				if (a_value != std::numeric_limits<uint32_t>::max())
					++a_value;
			};
			increment(metrics.failures);
			if (a_kind == VRRenderScaleFailureKind::OutOfMemory)
				increment(metrics.outOfMemoryFailures);
			if (a_kind == VRRenderScaleFailureKind::DeviceLost)
				increment(metrics.deviceLostFailures);
			metrics.lastFailure = a_kind;
			++vrRenderScaleTransitionController.revision;
		}
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::Failure, VRRenderScaleRetryKind::Other, a_kind);
#endif
}

void Upscaling::MarkVRUpscalingTransitionQueued(VRUpscalingTransitionOrigin a_origin)
{
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	{
		std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
		if (!pendingVRRenderScaleRequest)
			return;

		auto refreshedRequest = *pendingVRRenderScaleRequest;
		if (ShouldStoreVRUpscalingTransitionOrigin(refreshedRequest.origin, a_origin, true))
			refreshedRequest.origin = a_origin;
		// The initial saved profile already coalesced behind the loading menu. Keep its original age.
		if (!IsVRStartupRenderScaleRequest(refreshedRequest.transitionEpoch))
			refreshedRequest.queuedFrame = frame;
		pendingVRRenderScaleRequest = refreshedRequest;
	}
	InvalidateFrameScopedUpscalingState();
	SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, "transition safety deferral");
}

void Upscaling::ClearPendingVRUpscalingTransition()
{
	{
		std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
		pendingVRRenderScaleRequest.reset();
		deferredVRRenderScaleRequestAfterPhysicalRecovery.reset();
		deferredVRRenderScaleRequestPending.store(
			false,
			std::memory_order_release);
		latestVRRenderScaleRequestID.store(0, std::memory_order_release);
	}
	ResetVRRenderScaleTransitionController("pending request cleared");
	InvalidateFrameScopedUpscalingState();
}

bool Upscaling::HasPendingVRUpscalingTransition() const
{
	return GetPendingVRRenderScaleDesiredProfile().HasPendingSettings();
}

bool Upscaling::HasPendingVRRenderScaleTransition() const
{
	const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	if (!desiredProfile.HasPendingSettings())
		return false;

	return IsVRRenderScaleCurrentOrTargetRelevant(*this);
}

uint64_t Upscaling::GetPreparedVRRenderScaleRequestID() const
{
	const uint64_t requestID = preparedVRRenderScaleRequestID.load(
		std::memory_order_acquire);
	if (requestID == 0 ||
		preparedVRRenderScaleTransitionEpoch.load(
			std::memory_order_relaxed) == 0 ||
		preparedVRRenderScaleOptionsGeneration.load(
			std::memory_order_relaxed) == 0 ||
		preparedVRRenderScaleDeviceIdentity.load(
			std::memory_order_relaxed) !=
			reinterpret_cast<uintptr_t>(globals::d3d::device)) {
		return 0;
	}
	const uint32_t preparedQualityMode =
		preparedVRRenderScaleQualityMode.load(std::memory_order_relaxed);
	const float preparedRenderScale = GetQualityModeResolutionScale(
		ClampQualityModeUInt(preparedQualityMode));
	if (preparedVRRenderScaleDisplayEyeWidth.load(
			std::memory_order_relaxed) != perfMode.trueHMDEyeWidth ||
		preparedVRRenderScaleDisplayEyeHeight.load(
			std::memory_order_relaxed) != perfMode.trueHMDEyeHeight ||
		preparedVRRenderScaleRenderEyeWidth.load(
			std::memory_order_relaxed) != ScaleVRRenderDimension(perfMode.trueHMDEyeWidth,
											  preparedRenderScale) ||
		preparedVRRenderScaleRenderEyeHeight.load(
			std::memory_order_relaxed) != ScaleVRRenderDimension(perfMode.trueHMDEyeHeight,
											  preparedRenderScale)) {
		return 0;
	}
	const uint64_t shaderDefinesGeneration = globals::state ?
	                                             globals::state->GetShaderDefinesGeneration() :
	                                             0;
	if (preparedVRRenderScaleShaderDefinesGeneration.load(
			std::memory_order_relaxed) != shaderDefinesGeneration) {
		return 0;
	}
	return requestID;
}

void Upscaling::PreparePendingVRRenderScaleTransition(
	const VRRenderScaleDesiredProfile& a_request)
{
	if (!a_request.pending)
		return;

	const auto preparationKey =
		BuildVRRenderScalePreparationKey(*this, a_request);
	const bool directMenuRequest =
		VRVendorRelatchPolicy::HasDirectMenuRequestAuthority(
			a_request.directMenuEdit,
			a_request.requestID);
#ifdef DEVBENCH_BRIDGE_ENABLED
	const uint64_t preparationBeginQpc =
		QueryVRRenderScalePresentationQpc();
	uint64_t admissionReasonMask = 0;
	if (!a_request.pending || a_request.requestID == 0 ||
		a_request.transitionEpoch == 0 ||
		a_request.preparationOptionsGeneration == 0) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::InactiveRequest);
	}
	if (a_request.origin != VRUpscalingTransitionOrigin::CSMenu) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::WrongOrigin);
	}
	if (!directMenuRequest) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::NonDirectEdit);
	}
	if (!IsRenderScaleMethodEligible(a_request.method)) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::MethodIneligible);
	}
	if (!a_request.renderScaleModeEnabled) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::RenderScaleDisabled);
	}
	if (!IsRenderScaleQualityMode(a_request.qualityMode)) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::QualityIneligible);
	}
	if (!globals::d3d::device) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::MissingDevice);
	}
	if (!perfMode.trueHMDEyeWidth || !perfMode.trueHMDEyeHeight) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::InvalidDimensions);
	}
	if (IsSubmitStageDeviceLost()) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::DeviceLost);
	}
	if (postLoadRuntimeResetPending.load(std::memory_order_acquire)) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::PostLoadReset);
	}
	if ((a_request.method == UpscaleMethod::kDLSS &&
			pendingDLSSReset.load(std::memory_order_acquire)) ||
		(a_request.method == UpscaleMethod::kFSR &&
			pendingFSRReset.load(std::memory_order_acquire))) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::ProviderReset);
	}
	const bool shaderCacheBusy =
		globals::shaderCache && globals::shaderCache->IsCompiling();
	if (shaderCacheBusy) {
		AddVRRenderScalePreparationReason(
			admissionReasonMask,
			VRRenderScalePreparationReason::ShaderCacheBusy);
	}
#else
	const bool shaderCacheBusy =
		globals::shaderCache && globals::shaderCache->IsCompiling();
#endif
	const bool admissionEligible =
		a_request.pending &&
		a_request.requestID != 0 &&
		a_request.transitionEpoch != 0 &&
		a_request.preparationOptionsGeneration != 0 &&
		a_request.origin == VRUpscalingTransitionOrigin::CSMenu &&
		directMenuRequest &&
		IsRenderScaleMethodEligible(a_request.method) &&
		a_request.renderScaleModeEnabled &&
		IsRenderScaleQualityMode(a_request.qualityMode) &&
		globals::d3d::device &&
		perfMode.trueHMDEyeWidth && perfMode.trueHMDEyeHeight &&
		!IsSubmitStageDeviceLost() &&
		!postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
		!(a_request.method == UpscaleMethod::kDLSS &&
			pendingDLSSReset.load(std::memory_order_acquire)) &&
		!(a_request.method == UpscaleMethod::kFSR &&
			pendingFSRReset.load(std::memory_order_acquire)) &&
		!shaderCacheBusy;
#ifdef DEVBENCH_BRIDGE_ENABLED
	const uint64_t admissionEndQpc = QueryVRRenderScalePresentationQpc();
	RecordVRRenderScalePreparationEvent(
		BuildVRRenderScalePreparationEvent(
			preparationKey,
			VRRenderScalePreparationEventType::AdmissionCheck,
			admissionEligible ?
				VRRenderScalePreparationOutcome::Eligible :
				(shaderCacheBusy ?
						VRRenderScalePreparationOutcome::Busy :
						VRRenderScalePreparationOutcome::ProtectedFallback),
			admissionReasonMask,
			preparationBeginQpc,
			admissionEndQpc));
#endif
	if (!admissionEligible) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		const auto type = shaderCacheBusy ?
		                      VRRenderScalePreparationEventType::ShaderCacheBusyWait :
		                      VRRenderScalePreparationEventType::EarlyExit;
		const auto outcome = shaderCacheBusy ?
		                         VRRenderScalePreparationOutcome::Busy :
		                         VRRenderScalePreparationOutcome::ProtectedFallback;
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				type,
				outcome,
				admissionReasonMask,
				preparationBeginQpc,
				admissionEndQpc));
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::TotalPreparation,
				outcome,
				admissionReasonMask,
				preparationBeginQpc,
				admissionEndQpc));
#endif
		return;
	}

	const uint64_t attemptedRequestID =
		attemptedVRRenderScalePreparationRequestID.load(
			std::memory_order_acquire);
	if (!VRRenderScalePreparationPolicy::ShouldAttempt(
			a_request.requestID,
			attemptedRequestID)) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		const uint64_t endQpc = QueryVRRenderScalePresentationQpc();
		const uint64_t reasonMask = VRRenderScalePreparationReasonMask(
			VRRenderScalePreparationReason::AlreadyAttempted);
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::EarlyExit,
				VRRenderScalePreparationOutcome::NotNeeded,
				reasonMask,
				preparationBeginQpc,
				endQpc));
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::TotalPreparation,
				VRRenderScalePreparationOutcome::NotNeeded,
				reasonMask,
				preparationBeginQpc,
				endQpc));
#endif
		return;
	}
	attemptedVRRenderScalePreparationRequestID.store(
		a_request.requestID,
		std::memory_order_release);

	bool memoryReady = false;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const auto& memory = vrRenderScaleTransitionController.memory;
		memoryReady = memory.valid &&
		              memory.pressure == VRRenderScaleMemoryPressure::Normal;
	}
	if (!memoryReady) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		const uint64_t endQpc = QueryVRRenderScalePresentationQpc();
		const uint64_t reasonMask = VRRenderScalePreparationReasonMask(
			VRRenderScalePreparationReason::MemoryUnavailable);
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::EarlyExit,
				VRRenderScalePreparationOutcome::ProtectedFallback,
				reasonMask,
				preparationBeginQpc,
				endQpc));
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::TotalPreparation,
				VRRenderScalePreparationOutcome::ProtectedFallback,
				reasonMask,
				preparationBeginQpc,
				endQpc));
#endif
		return;
	}

	const uint32_t renderEyeWidth = preparationKey.renderEyeWidth;
	const uint32_t renderEyeHeight = preparationKey.renderEyeHeight;
	bool shadersReady = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
	Util::ShaderCompileTiming shadowTiming{};
#endif
	const bool shadowsRequired =
		globals::features::screenSpaceShadows.loaded &&
		globals::features::screenSpaceShadows.bendSettings.Enable != 0;
	bool shadowsReady = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t stageBeginQpc = QueryVRRenderScalePresentationQpc();
#endif
	if (shadowsRequired) {
		shadowsReady =
			globals::features::screenSpaceShadows.PrewarmVRRenderScaleShaders(
				renderEyeWidth * 2u,
				renderEyeHeight,
#ifdef DEVBENCH_BRIDGE_ENABLED
				std::addressof(shadowTiming)
#else
				nullptr
#endif
			);
		shadersReady = shadowsReady && shadersReady;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t stageEndQpc = QueryVRRenderScalePresentationQpc();
	RecordVRRenderScalePreparationEvent(
		BuildVRRenderScalePreparationEvent(
			preparationKey,
			VRRenderScalePreparationEventType::SSSRaymarchPrewarm,
			!shadowsRequired ?
				VRRenderScalePreparationOutcome::NotNeeded :
				(shadowsReady ?
						VRRenderScalePreparationOutcome::Ready :
						VRRenderScalePreparationOutcome::Failed),
			shadowsReady ? 0 : VRRenderScalePreparationReasonMask(VRRenderScalePreparationReason::ShaderFailure),
			stageBeginQpc,
			stageEndQpc,
			shadowTiming));
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	Util::ShaderCompileTiming ssgiTiming{};
#endif
	const bool ssgiRequired =
		globals::features::screenSpaceGI.loaded &&
		globals::features::screenSpaceGI.settings.Enabled;
	bool ssgiReady = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
	stageBeginQpc = QueryVRRenderScalePresentationQpc();
#endif
	if (ssgiRequired) {
		ssgiReady = globals::features::screenSpaceGI.PrewarmShaders(
#ifdef DEVBENCH_BRIDGE_ENABLED
			std::addressof(ssgiTiming)
#else
			nullptr
#endif
		);
		shadersReady = ssgiReady && shadersReady;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	stageEndQpc = QueryVRRenderScalePresentationQpc();
	RecordVRRenderScalePreparationEvent(
		BuildVRRenderScalePreparationEvent(
			preparationKey,
			VRRenderScalePreparationEventType::SSGIPrewarm,
			!ssgiRequired ?
				VRRenderScalePreparationOutcome::NotNeeded :
				(ssgiReady ?
						VRRenderScalePreparationOutcome::Ready :
						VRRenderScalePreparationOutcome::Failed),
			ssgiReady ? 0 : VRRenderScalePreparationReasonMask(VRRenderScalePreparationReason::ShaderFailure),
			stageBeginQpc,
			stageEndQpc,
			ssgiTiming));
	const uint64_t d3dObjectCreationQpcTicks =
		SaturatingAddVRRenderScaleTelemetry(
			shadowTiming.d3dObjectCreationQpcTicks,
			ssgiTiming.d3dObjectCreationQpcTicks);
	auto d3dObjectEvent = BuildVRRenderScalePreparationEvent(
		preparationKey,
		VRRenderScalePreparationEventType::D3DObjectCreation,
		d3dObjectCreationQpcTicks != 0 ?
			VRRenderScalePreparationOutcome::Observed :
			VRRenderScalePreparationOutcome::NotNeeded,
		0,
		0,
		0);
	d3dObjectEvent.durationQpcTicks = d3dObjectCreationQpcTicks;
	d3dObjectEvent.d3dObjectCreationQpcTicks =
		d3dObjectCreationQpcTicks;
	RecordVRRenderScalePreparationEvent(d3dObjectEvent);
#endif

	bool vendorResourcesReady = true;
	if (a_request.method == UpscaleMethod::kDLSS) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		stageBeginQpc = QueryVRRenderScalePresentationQpc();
#endif
		auto renderer = globals::game::renderer;
		auto* colorInput = renderer ?
		                       renderer->GetRuntimeData()
		                           .renderTargets[RE::RENDER_TARGETS::kMAIN]
		                           .texture :
		                       nullptr;
		if (!streamline.initialized || !streamline.featureDLSS || !colorInput) {
			vendorResourcesReady = false;
		} else {
			vendorResourcesReady =
				streamline.HasCompleteVRDLSSViewportResources(
					Streamline::DLSSViewportRole::FullEye,
					a_request.qualityMode,
					a_request.dlssPreset,
					perfMode.trueHMDEyeWidth,
					perfMode.trueHMDEyeHeight,
					REX::W32::AsReal(colorInput));
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		stageEndQpc = QueryVRRenderScalePresentationQpc();
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::DLSSPreparation,
				vendorResourcesReady ?
					VRRenderScalePreparationOutcome::Ready :
					VRRenderScalePreparationOutcome::Failed,
				vendorResourcesReady ? 0 :
									   VRRenderScalePreparationReasonMask(
										   VRRenderScalePreparationReason::ProviderFailure),
				stageBeginQpc,
				stageEndQpc));
#endif
	} else if (a_request.method == UpscaleMethod::kFSR) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		stageBeginQpc = QueryVRRenderScalePresentationQpc();
#endif
		const bool runtimeFSR =
			fidelityFX.ShouldUseRuntimeUpscalerForFSR(a_request.fsr4RuntimeEnabled) &&
			!fidelityFX.IsRuntimeUpscalerFailureLatched();
		if (runtimeFSR) {
			const bool runtimeFSR4 =
				a_request.fsr4RuntimeEnabled &&
				!fidelityFX.IsRuntimeFsr4FailureLatched() &&
				fidelityFX.IsRuntimeFsr4Available();
			vendorResourcesReady =
				fidelityFX.PrepareRuntimeUpscalerContextsForFSR(
					renderEyeWidth,
					renderEyeHeight,
					perfMode.trueHMDEyeWidth,
					perfMode.trueHMDEyeHeight,
					2u,
					runtimeFSR4) == FidelityFX::LifecycleResult::Ready;
		} else {
			vendorResourcesReady = fidelityFX.AreFSRResourcesCompatible(
				renderEyeWidth,
				renderEyeHeight,
				perfMode.trueHMDEyeWidth,
				perfMode.trueHMDEyeHeight,
				2u);
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		stageEndQpc = QueryVRRenderScalePresentationQpc();
		RecordVRRenderScalePreparationEvent(
			BuildVRRenderScalePreparationEvent(
				preparationKey,
				runtimeFSR && a_request.fsr4RuntimeEnabled ?
					VRRenderScalePreparationEventType::FSR4Preparation :
					VRRenderScalePreparationEventType::FSRPreparation,
				vendorResourcesReady ?
					VRRenderScalePreparationOutcome::Ready :
					VRRenderScalePreparationOutcome::Failed,
				vendorResourcesReady ? 0 :
									   VRRenderScalePreparationReasonMask(
										   VRRenderScalePreparationReason::ProviderFailure),
				stageBeginQpc,
				stageEndQpc));
#endif
	}

	const auto latestRequest = GetPendingVRRenderScaleDesiredProfile();
	const auto latestKey =
		BuildVRRenderScalePreparationKey(*this, latestRequest);
	const auto completionDisposition =
		VRRenderScalePreparationPolicy::SelectCompletionDisposition({
			.candidate = preparationKey,
			.latest = latestKey,
			.currentDeviceIdentity =
				reinterpret_cast<uintptr_t>(globals::d3d::device),
			.shadersReady = shadersReady,
			.providerReady = vendorResourcesReady,
		});
	const bool preparationComplete =
		completionDisposition ==
		VRRenderScalePreparationPolicy::CompletionDisposition::Publish;
	if (preparationComplete) {
		preparedVRRenderScaleRequestID.store(0, std::memory_order_release);
		preparedVRRenderScaleTransitionEpoch.store(
			preparationKey.transitionEpoch,
			std::memory_order_relaxed);
		preparedVRRenderScaleOptionsGeneration.store(
			preparationKey.optionsGeneration,
			std::memory_order_relaxed);
		preparedVRRenderScaleShaderDefinesGeneration.store(
			preparationKey.shaderDefinesGeneration,
			std::memory_order_relaxed);
		preparedVRRenderScaleDeviceIdentity.store(
			preparationKey.deviceIdentity,
			std::memory_order_relaxed);
		preparedVRRenderScaleQualityMode.store(
			preparationKey.qualityMode,
			std::memory_order_relaxed);
		preparedVRRenderScaleRenderEyeWidth.store(
			preparationKey.renderEyeWidth,
			std::memory_order_relaxed);
		preparedVRRenderScaleRenderEyeHeight.store(
			preparationKey.renderEyeHeight,
			std::memory_order_relaxed);
		preparedVRRenderScaleDisplayEyeWidth.store(
			preparationKey.displayEyeWidth,
			std::memory_order_relaxed);
		preparedVRRenderScaleDisplayEyeHeight.store(
			preparationKey.displayEyeHeight,
			std::memory_order_relaxed);
		preparedVRRenderScaleRequestID.store(
			a_request.requestID,
			std::memory_order_release);
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	VRRenderScalePreparationOutcome completionOutcome =
		VRRenderScalePreparationOutcome::ProtectedFallback;
	uint64_t completionReasonMask = 0;
	switch (completionDisposition) {
	case VRRenderScalePreparationPolicy::CompletionDisposition::Publish:
		completionOutcome = VRRenderScalePreparationOutcome::Ready;
		break;
	case VRRenderScalePreparationPolicy::CompletionDisposition::Cancelled:
		completionOutcome = VRRenderScalePreparationOutcome::Cancelled;
		break;
	case VRRenderScalePreparationPolicy::CompletionDisposition::Superseded:
		completionOutcome = VRRenderScalePreparationOutcome::Superseded;
		completionReasonMask = VRRenderScalePreparationReasonMask(
			VRRenderScalePreparationReason::Superseded);
		break;
	case VRRenderScalePreparationPolicy::CompletionDisposition::DeviceChanged:
		completionOutcome = VRRenderScalePreparationOutcome::DeviceChanged;
		completionReasonMask = VRRenderScalePreparationReasonMask(
			VRRenderScalePreparationReason::DeviceChanged);
		break;
	case VRRenderScalePreparationPolicy::CompletionDisposition::ShaderFailure:
		completionOutcome = VRRenderScalePreparationOutcome::Failed;
		completionReasonMask = VRRenderScalePreparationReasonMask(
			VRRenderScalePreparationReason::ShaderFailure);
		break;
	case VRRenderScalePreparationPolicy::CompletionDisposition::ProviderFailure:
		completionOutcome = VRRenderScalePreparationOutcome::Failed;
		completionReasonMask = VRRenderScalePreparationReasonMask(
			VRRenderScalePreparationReason::ProviderFailure);
		break;
	case VRRenderScalePreparationPolicy::CompletionDisposition::NotApplicable:
		completionOutcome = VRRenderScalePreparationOutcome::ProtectedFallback;
		break;
	}
	const uint64_t preparationEndQpc =
		QueryVRRenderScalePresentationQpc();
	RecordVRRenderScalePreparationEvent(
		BuildVRRenderScalePreparationEvent(
			preparationKey,
			VRRenderScalePreparationEventType::TotalPreparation,
			completionOutcome,
			completionReasonMask,
			preparationBeginQpc,
			preparationEndQpc));
	if (preparationComplete) {
		const auto telemetry =
			GetVRRenderScalePreparationTelemetrySnapshot();
		const VRRenderScalePreparationEvent* queued = nullptr;
		for (const auto& event : telemetry.events) {
			if (event.sessionID == telemetry.sessionID &&
				event.requestID == preparationKey.requestID &&
				event.transitionEpoch == preparationKey.transitionEpoch &&
				event.optionsGeneration ==
					preparationKey.optionsGeneration &&
				event.type ==
					VRRenderScalePreparationEventType::RequestQueued &&
				(!queued || event.sequence > queued->sequence)) {
				queued = std::addressof(event);
			}
		}
		if (queued) {
			auto latencyEvent = BuildVRRenderScalePreparationEvent(
				preparationKey,
				VRRenderScalePreparationEventType::RequestToPrepared,
				VRRenderScalePreparationOutcome::Observed,
				0,
				queued->endQpc,
				preparationEndQpc);
			latencyEvent.sessionID = telemetry.sessionID;
			RecordVRRenderScalePreparationEvent(latencyEvent);
		}
	}
#endif

	if (!shadersReady) {
		logger::warn(
			"[VRRenderScale] Optional profile preparation was incomplete for request {}; the protected relatch will retain normal fallback and recovery behavior.",
			a_request.requestID);
	} else if (!vendorResourcesReady) {
		logger::warn(
			"[VRRenderScale] Optional provider preparation was incomplete for request {}; the protected relatch will retain normal fallback and recovery behavior.",
			a_request.requestID);
	} else if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Diag] Profile preparation request {} before physical mutation: complete={} render={}x{} vendorReady={}",
			a_request.requestID,
			BoolText(preparationComplete),
			renderEyeWidth * 2u,
			renderEyeHeight,
			BoolText(vendorResourcesReady));
	}
}

bool Upscaling::ShouldStageVRRenderScaleTransition(bool a_renderScaleModeEnabled, uint32_t a_qualityMode) const
{
	if (!globals::game::isVR || !IsRenderScaleMethodEligible(GetConfiguredUpscaleMethodForTransition()))
		return false;

	const uint32_t qualityMode = std::min(a_qualityMode, kQualityModeMaxIndex);
	const uint32_t effectiveQualityMode = GetEffectiveUpscalingQualityMode();
	const bool currentRenderScaleMode =
		IsRenderScaleModeRequested() &&
		IsRenderScaleQualityMode(effectiveQualityMode);
	const bool targetRenderScaleQuality = IsRenderScaleQualityMode(qualityMode);
	const bool targetRenderScaleMode = a_renderScaleModeEnabled && targetRenderScaleQuality;
	const bool targetPerfMode = targetRenderScaleMode;
	const bool currentPerfMode =
		GetPerfModeRequested() ||
		IsVRRenderScaleModeLatched() ||
		perfMode.HasRestartRequiredChange();

	if (currentRenderScaleMode != targetRenderScaleMode)
		return true;

	if (effectiveQualityMode != qualityMode && (currentRenderScaleMode || targetRenderScaleMode || IsVRRenderScaleModeLatched() || perfMode.HasRestartRequiredChange()))
		return true;

	return currentPerfMode != targetPerfMode;
}

bool Upscaling::ShouldDeferVRUpscalingTransitionSettings() const
{
	if (!globals::game::isVR)
		return false;

	const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	const bool pendingRenderScaleTransition = HasPendingVRRenderScaleTransition();
	const bool bufferedStabilizerDoorHandoff =
		desiredProfile.transitionEpoch != 0 &&
		IsBufferedVRFpsStabilizerDoorHandoff(desiredProfile);
	if (!pendingRenderScaleTransition && !bufferedStabilizerDoorHandoff)
		return false;

	const auto* state = globals::state;
	if (!state)
		return false;

	const auto transitionOrigin = desiredProfile.origin;
	if (ShouldDeferExplicitVRRenderScaleRelatch(
			*this,
			transitionOrigin,
			state,
			desiredProfile.transitionEpoch)) {
		return true;
	}

	if (!IsPendingVRRenderScaleActivationTarget(*this))
		return false;

	if (postLoadRuntimeResetPending.load(std::memory_order_acquire))
		return true;

	return UsesVRRenderScaleStartupActivationProtection(*this, state, true);
}

bool Upscaling::ShouldWaitForVRUpscalingTransitionDelay() const
{
	const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	const bool bufferedStabilizerDoorHandoff =
		desiredProfile.transitionEpoch != 0 &&
		IsBufferedVRFpsStabilizerDoorHandoff(desiredProfile);
	if (!HasPendingVRRenderScaleTransition() && !bufferedStabilizerDoorHandoff)
		return false;
	// Startup already has an authoritative destination. The physical queue still enforces its frame boundary.
	if (IsVRStartupRenderScaleRequest(desiredProfile.transitionEpoch))
		return false;
	if (VRVendorRelatchPolicy::CanUseDirectMenuRequestPacing(
			desiredProfile.directMenuEdit,
			desiredProfile.requestID)) {
		// The next physical queue still enforces the hard same-frame boundary.
		// Waiting here as well would duplicate coalescing for a discrete menu edit.
		return false;
	}
	const uint32_t queuedFrame = desiredProfile.queuedFrame;
	if (queuedFrame == 0)
		return false;

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : queuedFrame;
	return currentFrame - queuedFrame < kVRUpscalingTransitionApplyDelayFrames;
}

void Upscaling::MarkPerfModeRenderTargetRecreateQueued(uint32_t a_delayFrames)
{
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	const uint32_t delayFrames = a_delayFrames != 0 ? a_delayFrames : kVRUpscalingTransitionApplyDelayFrames;
	pendingPerfModeRenderTargetRecreateFrame.store(frame, std::memory_order_release);
	pendingPerfModeRenderTargetRecreateNativeRestoreRetirementSerial.store(
		0,
		std::memory_order_release);
	const uint32_t previousDelay = pendingPerfModeRenderTargetRecreateDelayFrames.load(std::memory_order_acquire);
	if (previousDelay == 0 || delayFrames > previousDelay)
		pendingPerfModeRenderTargetRecreateDelayFrames.store(delayFrames, std::memory_order_release);
}

bool Upscaling::ShouldWaitForPerfModeRenderTargetRecreateDelay(
	bool a_bypassMultiFrameDelay) const
{
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	const uint32_t queuedFrame = pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire);
	if (queuedFrame == 0)
		return false;

	uint32_t delayFrames = pendingPerfModeRenderTargetRecreateDelayFrames.load(std::memory_order_acquire);
	if (delayFrames == 0)
		delayFrames = kVRUpscalingTransitionApplyDelayFrames;

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : queuedFrame;
	return VRVendorRelatchPolicy::ShouldDeferRelatchForRetryPacing({
		.queuedFrame = queuedFrame,
		.currentFrame = currentFrame,
		.delayFrames = delayFrames,
		.bypassMultiFrameDelay = a_bypassMultiFrameDelay,
	});
}

void Upscaling::ApplyPendingVRUpscalingTransition()
{
	if (!globals::game::isVR)
		return;

	if (!HasPendingVRUpscalingTransition())
		return;
	if (vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
			std::memory_order_acquire) != 0 ||
		vrRenderScalePostMutationSerializationEpoch.load(
			std::memory_order_acquire) != 0) {
		std::optional<VRRenderScaleDesiredProfile> deferred;
		{
			std::scoped_lock lock(pendingVRRenderScaleRequestMutex);
			if (pendingVRRenderScaleRequest &&
				!IsVRRenderScaleRecoveryOrigin(
					pendingVRRenderScaleRequest->origin)) {
				(void)StoreDeferredVRRenderScaleRequestLatestWinsLocked(
					*pendingVRRenderScaleRequest);
				deferred = pendingVRRenderScaleRequest;
				pendingVRRenderScaleRequest.reset();
			}
		}
		if (deferred) {
			SuspendVRRenderScaleControllerForDeferredRequest(*deferred);
			logger::warn(
				"[VRRenderScale] Suspended already-pending request id={} epoch={} until unresolved physical recovery completes.",
				deferred->requestID,
				deferred->transitionEpoch);
			return;
		}
	}

	if (ApplyOpenCompositeUpscalingBlocker(true))
		return;

	PreparePendingVRRenderScaleTransition(
		GetPendingVRRenderScaleDesiredProfile());

	static bool loggedVRUpscalingTransitionDefer = false;
	if (ShouldDeferVRUpscalingTransitionSettings()) {
		MarkVRUpscalingTransitionQueued(GetPendingVRRenderScaleDesiredProfile().origin);
		if (HasPendingVRRenderScaleTransition() && !loggedVRUpscalingTransitionDefer) {
			logger::debug("[VRRenderScale] Pending VR upscaling transition waiting for protected post-load/menu presentation to clear.");
			loggedVRUpscalingTransitionDefer = true;
		}
		return;
	}
	loggedVRUpscalingTransitionDefer = false;

	if (ShouldWaitForVRUpscalingTransitionDelay()) {
		SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, "request coalescing delay");
		return;
	}

	const auto pendingRequest = TakePendingVRRenderScaleRequest();
	if (!pendingRequest)
		return;

	const VRRenderScaleDesiredProfile request = *pendingRequest;
	if (!IsLatestVRRenderScaleRequest(request.requestID)) {
		if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[VRRenderScale][Diag] Dropped superseded immutable request id={} latest={}",
				request.requestID,
				latestVRRenderScaleRequestID.load(std::memory_order_acquire));
		}
		return;
	}
	if (!RecordVRRenderScaleTransitionPreparing(request)) {
		if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[VRRenderScale][Controller] Dropped stale consumed request id={} epoch={} currentEpoch={}.",
				request.requestID,
				request.transitionEpoch,
				GetVRRenderScaleTransitionSnapshot().targetEpoch);
		}
		return;
	}

	const auto targetMethod = request.method;
	const auto transitionOrigin = request.origin;
	const uint32_t targetQualityMode = std::min(request.qualityMode, kQualityModeMaxIndex);
	const auto targetRenderScale = VRRenderScaleModePolicy::Resolve(
		IsRenderScaleMethodEligible(targetMethod),
		IsRenderScaleQualityMode(targetQualityMode), request.renderScaleModePreference);
	const bool targetRenderScalePreference = targetRenderScale.preference;
	const bool targetRenderScaleMode = targetRenderScale.enabled;
	const bool targetPerfMode = request.perfModeEnabled && targetRenderScaleMode;
	const uint32_t targetDLSSPreset = ClampDLSSPresetUInt(request.dlssPreset);
	const auto& activeBoot = perfMode.GetBootSnapshot();
	const auto controllerBeforeApply =
		GetVRRenderScaleTransitionSnapshot();
	const VRRenderScaleProfileSnapshot* previousPublishedProfile =
		controllerBeforeApply.stable.valid ?
			std::addressof(controllerBeforeApply.stable) :
			(controllerBeforeApply.applied.valid ?
					std::addressof(controllerBeforeApply.applied) :
					nullptr);
	const bool methodChangedFromActiveContract =
		activeBoot.valid &&
		activeBoot.active &&
		activeBoot.method != targetMethod;
	const bool methodChangedFromPublishedContract =
		previousPublishedProfile &&
		previousPublishedProfile->method != targetMethod;

	uint32_t* currentUpscaleMode =
		(streamline.featureDLSS || targetMethod == UpscaleMethod::kDLSS) ?
			&settings.upscaleMethod :
			&settings.upscaleMethodNoDLSS;
	*currentUpscaleMode = static_cast<uint32_t>(targetMethod);

	const bool qualitySettingChanged =
		settings.qualityMode != targetQualityMode;
	const bool dlssPresetSettingChanged =
		settings.dlssPreset != targetDLSSPreset;
	const bool fsr4RuntimeSettingChanged =
		settings.fsr4RuntimeEnable != request.fsr4RuntimeEnabled;
	const uint32_t requestedRenderScaleMode =
		targetRenderScalePreference ? 1u : 0u;
	const bool renderScaleModeChanged =
		settings.renderScaleMode != requestedRenderScaleMode;
	settings.qualityMode = targetQualityMode;
	settings.dlssPreset = targetDLSSPreset;
	settings.fsr4RuntimeEnable = request.fsr4RuntimeEnabled;
	settings.renderScaleMode = requestedRenderScaleMode;

	const bool qualityChanged =
		IsRenderScaleMethodEligible(targetMethod) && qualitySettingChanged;
	const bool presetChanged =
		targetMethod == UpscaleMethod::kDLSS &&
		dlssPresetSettingChanged;
	const bool fsr4RuntimeSelectionChanged =
		targetMethod == UpscaleMethod::kFSR &&
		fsr4RuntimeSettingChanged;
	const bool vendorEvaluationRelatchRequired =
		VRVendorRelatchPolicy::NeedsVendorEvaluationRelatch({
			.isVR = globals::game::isVR,
			.methodChanged = methodChangedFromPublishedContract,
			.previousMethodUsesVendor =
				previousPublishedProfile &&
				IsVendorUpscalingMethod(previousPublishedProfile->method),
			.targetMethodUsesVendor =
				IsVendorUpscalingMethod(targetMethod),
			.targetMethodIsDLSS = targetMethod == UpscaleMethod::kDLSS,
			.targetMethodIsFSR = targetMethod == UpscaleMethod::kFSR,
			.targetRenderScaleActive = targetPerfMode,
			.fsrRuntimeSelectionChanged =
				fsr4RuntimeSelectionChanged,
		});
	const bool changed =
		qualityChanged ||
		presetChanged ||
		fsr4RuntimeSelectionChanged;

	if (!IsRenderScaleMethodEligible(targetMethod)) {
		if (ClampToggleUInt(settings.perfMode) != 0 || IsVRRenderScaleModeLatched() || perfMode.HasRestartRequiredChange())
			SetPerfModeRequested(false, "VR upscaling deferred transition", false, transitionOrigin);

		if (renderScaleModeChanged || methodChangedFromActiveContract) {
			InvalidateFrameScopedUpscalingState();
			RequestHistoryReset();
		}
		if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[VRRenderScale][Diag] Applied immutable request id={} origin={} method={} renderScaleMode=false quality={}",
				request.requestID,
				magic_enum::enum_name(transitionOrigin),
				magic_enum::enum_name(targetMethod),
				targetQualityMode);
		}
		if (vendorEvaluationRelatchRequired &&
			!pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_acquire)) {
			RequestPerfModeRenderTargetRecreate(
				"VR fixed-resolution vendor method change",
				transitionOrigin);
		}
		if (pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire))
			SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, "inactive target relatch queued");
		else {
			ArmVRNativeRestorePresentationGuard(request.transitionEpoch);
			(void)PublishVRRenderScaleTransitionApplied(
				transitionOrigin,
				true,
				request.transitionEpoch);
		}
		return;
	}

	bool perfModeRelatchRequested = false;
	if (ClampToggleUInt(settings.perfMode) != static_cast<uint32_t>(targetPerfMode) ||
		IsVRRenderScaleModeLatched() != targetPerfMode ||
		perfMode.HasRestartRequiredChange() ||
		(targetPerfMode &&
			!IsVRRenderScalePhysicalContractConverged(
				targetMethod,
				targetQualityMode,
				request.fsr4RuntimeEnabled))) {
		SetPerfModeRequested(targetPerfMode, "VR upscaling deferred transition", false, transitionOrigin);
		perfModeRelatchRequested = true;
	}
	const bool methodRelatchRequired =
		(targetPerfMode && methodChangedFromActiveContract) ||
		vendorEvaluationRelatchRequired;
	const bool fsrRuntimeRelatchRequired =
		IsVendorUpscalingMethod(targetMethod) &&
		fsr4RuntimeSelectionChanged &&
		(!targetPerfMode ||
			!IsVRRenderScalePhysicalContractConverged(
				targetMethod,
				targetQualityMode,
				request.fsr4RuntimeEnabled));
	// DLSS presets own distinct provider resources even at native resolution.
	const bool profileRelatchRequired =
		presetChanged ||
		((qualityChanged || renderScaleModeChanged) &&
			(IsVRRenderScaleModeLatched() || GetPerfModeRequested()));
	if (!perfModeRelatchRequested &&
		(methodRelatchRequired || fsrRuntimeRelatchRequired ||
			profileRelatchRequired)) {
		const char* relatchReason =
			methodRelatchRequired     ? "VR upscaling method change" :
			fsrRuntimeRelatchRequired ? "VR FSR runtime path change" :
			presetChanged             ? "VR DLSS profile change" :
										"VR render-scale profile change";
		RequestPerfModeRenderTargetRecreate(relatchReason, transitionOrigin);
	}

	if (changed || renderScaleModeChanged || methodChangedFromActiveContract) {
		InvalidateFrameScopedUpscalingState();
		RequestHistoryReset();
		if (targetMethod == UpscaleMethod::kDLSS)
			pendingDLSSHistoryReset.store(true, std::memory_order_release);
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][Diag] Applied immutable request id={} origin={} method={} renderScalePreference={} renderScaleMode={} perfMode={} quality={} dlssPreset={} changed={} presetChanged={}",
			request.requestID,
			magic_enum::enum_name(transitionOrigin),
			magic_enum::enum_name(targetMethod),
			BoolText(targetRenderScalePreference),
			BoolText(targetRenderScaleMode),
			BoolText(targetPerfMode),
			targetQualityMode,
			targetDLSSPreset,
			BoolText(changed || renderScaleModeChanged || methodChangedFromActiveContract),
			BoolText(presetChanged));
	}

	if (pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire))
		SetVRRenderScaleTransitionState(VRRenderScaleTransitionState::WaitingForSafePoint, "profile relatch queued");
	else {
		const bool requiresNativePresentationStabilization = !targetPerfMode;
		if (requiresNativePresentationStabilization)
			ArmVRNativeRestorePresentationGuard(request.transitionEpoch);
		if (PublishVRRenderScaleTransitionApplied(
				transitionOrigin,
				requiresNativePresentationStabilization,
				request.transitionEpoch)) {
			if (!requiresNativePresentationStabilization) {
				const float2 displaySize = perfMode.GetDisplayScreenSize();
				const float2 renderSize = targetPerfMode ?
				                              perfMode.GetRenderScreenSize() :
				                              displaySize;
				CompleteVRRenderScaleInfoTransition(
					request.transitionEpoch,
					"request already applied",
					targetPerfMode,
					targetMethod,
					displaySize,
					renderSize);
			}
		}
	}
}
