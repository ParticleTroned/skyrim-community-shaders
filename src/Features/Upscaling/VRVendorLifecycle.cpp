#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRProof.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/Detail/WorkFrame.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Menu.h"
#include "RE/R/RaceSexMenu.h"
#include "State.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include <algorithm>
#include <atomic>
#include <cstdint>
#include <exception>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <utility>

using namespace UpscalingDetail;

void Upscaling::ArmVRVendorWorkGate(
	VRVendorWorkGateSource a_source,
	const char* a_reason)
{
	if (!REL::Module::IsVR())
		return;

	const uint32_t source = VRVendorRelatchPolicy::ToMask(a_source);
	auto previousState = vrVendorWorkGateState.load(std::memory_order_acquire);
	uint64_t nextState = 0;
	do {
		nextState = VRVendorRelatchPolicy::AdvanceState(
			previousState,
			VRVendorRelatchPolicy::GetStateMask(previousState) | source);
	} while (!vrVendorWorkGateState.compare_exchange_weak(
		previousState,
		nextState,
		std::memory_order_acq_rel,
		std::memory_order_acquire));
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale] Vendor work gate acquired: source={} reason={} activeMask=0x{:X} epoch={}",
			source,
			a_reason ? a_reason : "unspecified",
			VRVendorRelatchPolicy::GetStateMask(nextState),
			VRVendorRelatchPolicy::GetStateEpoch(nextState));
	}
}

void Upscaling::ReleaseVRVendorWorkGate(
	VRVendorWorkGateSource a_source,
	const char* a_reason)
{
	const uint32_t source = VRVendorRelatchPolicy::ToMask(a_source);
	auto previousState = vrVendorWorkGateState.load(std::memory_order_acquire);
	uint64_t nextState = previousState;
	for (;;) {
		const uint32_t previousMask = VRVendorRelatchPolicy::GetStateMask(previousState);
		if ((previousMask & source) == 0)
			return;
		nextState = VRVendorRelatchPolicy::AdvanceState(
			previousState,
			previousMask & ~source);
		if (vrVendorWorkGateState.compare_exchange_weak(
				previousState,
				nextState,
				std::memory_order_acq_rel,
				std::memory_order_acquire)) {
			break;
		}
	}
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale] Vendor work gate released: source={} reason={} activeMask=0x{:X} epoch={}",
			source,
			a_reason ? a_reason : "unspecified",
			VRVendorRelatchPolicy::GetStateMask(nextState),
			VRVendorRelatchPolicy::GetStateEpoch(nextState));
	}
}

bool Upscaling::ReleaseVRVendorWorkGateIfUnchanged(
	uint64_t a_expectedState,
	VRVendorWorkGateSource a_source,
	const char* a_reason)
{
	const uint32_t source = VRVendorRelatchPolicy::ToMask(a_source);
	const uint32_t expectedMask = VRVendorRelatchPolicy::GetStateMask(a_expectedState);
	if ((expectedMask & source) == 0)
		return false;

	const uint64_t nextState = VRVendorRelatchPolicy::AdvanceState(
		a_expectedState,
		expectedMask & ~source);
	auto observedState = a_expectedState;
	if (!vrVendorWorkGateState.compare_exchange_strong(
			observedState,
			nextState,
			std::memory_order_acq_rel,
			std::memory_order_acquire)) {
		// The same source can be re-armed without changing its mask. Its epoch is
		// therefore part of ownership: convergence from an older load may never
		// release a newer LoadingMenu edge.
		return false;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale] Vendor work gate conditionally released: source={} reason={} activeMask=0x{:X} epoch={}",
			source,
			a_reason ? a_reason : "unspecified",
			VRVendorRelatchPolicy::GetStateMask(nextState),
			VRVendorRelatchPolicy::GetStateEpoch(nextState));
	}
	return true;
}

void Upscaling::ClearVRVendorWorkGates(const char* a_reason)
{
	auto previousState = vrVendorWorkGateState.load(std::memory_order_acquire);
	uint64_t nextState = 0;
	do {
		nextState = VRVendorRelatchPolicy::AdvanceState(
			previousState,
			VRVendorRelatchPolicy::kNoWorkGateSources);
	} while (!vrVendorWorkGateState.compare_exchange_weak(
		previousState,
		nextState,
		std::memory_order_acq_rel,
		std::memory_order_acquire));
	if (VRVendorRelatchPolicy::HasAny(VRVendorRelatchPolicy::GetStateMask(previousState)) &&
		ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale] All vendor work gates cleared: reason={} epoch={}",
			a_reason ? a_reason : "unspecified",
			VRVendorRelatchPolicy::GetStateEpoch(nextState));
	}
}

bool Upscaling::ReleaseVRGameEntryVendorWorkGates(
	uint64_t a_expectedState,
	const char* a_reason)
{
	const uint32_t expectedMask = VRVendorRelatchPolicy::GetStateMask(a_expectedState);
	const uint32_t nextMask =
		expectedMask & ~VRVendorRelatchPolicy::kGameEntryWorkGateSources;
	if (nextMask == expectedMask)
		return false;

	const uint64_t nextState =
		VRVendorRelatchPolicy::AdvanceState(a_expectedState, nextMask);
	auto observedState = a_expectedState;
	if (!vrVendorWorkGateState.compare_exchange_strong(
			observedState,
			nextState,
			std::memory_order_acq_rel,
			std::memory_order_acquire)) {
		// A newer load/menu edge owns the current bits. Never let convergence
		// observed for an older epoch clear an identical newly re-armed mask.
		return false;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale] Game-entry vendor work gates released: reason={} activeMask=0x{:X} epoch={}",
			a_reason ? a_reason : "unspecified",
			nextMask,
			VRVendorRelatchPolicy::GetStateEpoch(nextState));
	}
	return true;
}

Upscaling::VRExistingVendorProviderSnapshot Upscaling::GetExistingVRVendorProviderSnapshot() const
{
	VRExistingVendorProviderSnapshot provider{};
	if (!globals::game::isVR)
		return provider;

	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto resolveProviderBackend = [&](const VRRenderScaleProfileSnapshot& a_profile) {
		if (a_profile.active)
			return a_profile.resources.backend;
		if (a_profile.method == UpscaleMethod::kDLSS)
			return VRRenderScaleBackendKind::DLSS;
		if (a_profile.method != UpscaleMethod::kFSR)
			return VRRenderScaleBackendKind::None;

		if (fidelityFX.AreRuntimeUpscalerResourcesCompatible(
				a_profile.displayEyeWidth,
				a_profile.displayEyeHeight,
				a_profile.displayEyeWidth,
				a_profile.displayEyeHeight,
				2u,
				FidelityFX::RuntimeAutomaticVersion)) {
			return VRRenderScaleBackendKind::FSR4Runtime;
		}
		if (fidelityFX.AreRuntimeUpscalerResourcesCompatible(
				a_profile.displayEyeWidth,
				a_profile.displayEyeHeight,
				a_profile.displayEyeWidth,
				a_profile.displayEyeHeight,
				2u,
				FidelityFX::RuntimeFsr3Version)) {
			return VRRenderScaleBackendKind::FSRRuntime;
		}
		return fidelityFX.HasFSRResources() ?
		           VRRenderScaleBackendKind::FSRHost :
		           VRRenderScaleBackendKind::None;
	};
	const auto& boot = perfMode.GetBootSnapshot();
	if (boot.valid && boot.active && IsVendorUpscalingMethod(boot.method)) {
		const auto matchesBoot = [&](const VRRenderScaleProfileSnapshot& a_profile) {
			return a_profile.valid && a_profile.active &&
			       a_profile.method == boot.method &&
			       a_profile.contractGeneration == boot.generation &&
			       a_profile.qualityMode == boot.qualityMode &&
			       a_profile.dlssPreset == boot.dlssPreset &&
			       a_profile.renderEyeWidth == boot.renderEyeWidth &&
			       a_profile.renderEyeHeight == boot.renderEyeHeight &&
			       a_profile.displayEyeWidth == boot.displayEyeWidth &&
			       a_profile.displayEyeHeight == boot.displayEyeHeight;
		};
		const auto* published = matchesBoot(transition.applied) ?
		                            std::addressof(transition.applied) :
		                        matchesBoot(transition.stable) ?
		                            std::addressof(transition.stable) :
		                            nullptr;
		provider.valid = true;
		provider.renderScaleActive = true;
		provider.method = boot.method;
		provider.qualityMode = std::min<uint32_t>(boot.qualityMode, kQualityModeMaxIndex);
		provider.dlssPreset = ClampDLSSPresetUInt(boot.dlssPreset);
		provider.renderEyeWidth = boot.renderEyeWidth;
		provider.renderEyeHeight = boot.renderEyeHeight;
		provider.displayEyeWidth = boot.displayEyeWidth;
		provider.displayEyeHeight = boot.displayEyeHeight;
		provider.contractGeneration = boot.generation;
		if (published) {
			provider.resources = published->resources;
			provider.backend = resolveProviderBackend(*published);
		}
		return provider;
	}

	const auto* physical = transition.applied.valid ?
	                           std::addressof(transition.applied) :
	                       transition.stable.valid ?
	                           std::addressof(transition.stable) :
	                           nullptr;
	if (physical && IsVendorUpscalingMethod(physical->method)) {
		provider.valid = true;
		provider.renderScaleActive = physical->active;
		provider.method = physical->method;
		provider.backend = resolveProviderBackend(*physical);
		provider.qualityMode = std::min<uint32_t>(physical->qualityMode, kQualityModeMaxIndex);
		provider.dlssPreset = ClampDLSSPresetUInt(physical->dlssPreset);
		provider.renderEyeWidth = physical->renderEyeWidth;
		provider.renderEyeHeight = physical->renderEyeHeight;
		provider.displayEyeWidth = physical->displayEyeWidth;
		provider.displayEyeHeight = physical->displayEyeHeight;
		provider.contractGeneration = physical->contractGeneration;
		provider.resources = physical->resources;
		return provider;
	}
	return provider;
}

bool Upscaling::CanDispatchExistingVRVendorEvaluation(UpscaleMethod a_upscaleMethod) const
{
	return CanDispatchExistingVRVendorEvaluation(
		a_upscaleMethod,
		GetExistingVRVendorProviderSnapshot());
}

bool Upscaling::CanDispatchExistingVRVendorEvaluation(
	UpscaleMethod a_upscaleMethod,
	const VRExistingVendorProviderSnapshot& provider) const
{
	if (vrRenderScaleRelatchDrainEpoch.load(std::memory_order_acquire) != 0)
		return false;
	const bool vendorEvaluationSelected =
		provider.valid &&
		provider.method == a_upscaleMethod &&
		IsVendorUpscalingMethod(a_upscaleMethod);
	const auto& resourceKey = provider.resources;
	const bool publishedBackendMatchesMethod =
		a_upscaleMethod == UpscaleMethod::kDLSS ?
			provider.backend == VRRenderScaleBackendKind::DLSS :
		a_upscaleMethod == UpscaleMethod::kFSR ?
			(provider.backend == VRRenderScaleBackendKind::FSRHost ||
				provider.backend == VRRenderScaleBackendKind::FSRRuntime ||
				provider.backend == VRRenderScaleBackendKind::FSR4Runtime) :
			false;
	const bool exactPublishedResourceKey =
		provider.contractGeneration != 0 && resourceKey.valid &&
		resourceKey.active == provider.renderScaleActive &&
		resourceKey.method == provider.method &&
		publishedBackendMatchesMethod &&
		(provider.renderScaleActive ?
				resourceKey.backend == provider.backend :
				resourceKey.backend == VRRenderScaleBackendKind::None) &&
		resourceKey.qualityMode == provider.qualityMode &&
		(a_upscaleMethod != UpscaleMethod::kDLSS ||
			resourceKey.dlssPreset == provider.dlssPreset) &&
		resourceKey.renderEyeWidth == provider.renderEyeWidth &&
		resourceKey.renderEyeHeight == provider.renderEyeHeight &&
		resourceKey.displayEyeWidth == provider.displayEyeWidth &&
		resourceKey.displayEyeHeight == provider.displayEyeHeight &&
		resourceKey.contextCount == 2u;
	bool resourcesReady = vendorEvaluationSelected &&
	                      exactPublishedResourceKey &&
	                      IsCommonVendorResourceContractCurrent(a_upscaleMethod);
	if (a_upscaleMethod == UpscaleMethod::kDLSS) {
		const bool resetInvalidatesProvider =
			VRVendorRelatchPolicy::DoesPendingVendorResetInvalidateProvider(
				pendingDLSSReset.load(std::memory_order_acquire),
				pendingDLSSResetGeneration.load(std::memory_order_acquire),
				provider.contractGeneration);
		resourcesReady = resourcesReady &&
		                 VRVendorRelatchPolicy::IsExactExistingDLSSDispatchReady({
							 .resetInvalidatesProvider = resetInvalidatesProvider,
							 .generationValid = provider.contractGeneration != 0,
							 .generationMatches =
								 !provider.renderScaleActive ||
								 vrDLSSRuntimeResourceGeneration == provider.contractGeneration,
							 .runtimeReady = streamline.IsDLSSRuntimeReady(),
							 .completeViewportResources =
								 streamline.HasCompleteVRDLSSViewportResources(),
						 });
	} else if (a_upscaleMethod == UpscaleMethod::kFSR) {
		const auto providerBackend = provider.backend;
		const bool hostProvider =
			providerBackend == VRRenderScaleBackendKind::FSRHost;
		const bool runtimeFSR3Provider =
			providerBackend == VRRenderScaleBackendKind::FSRRuntime;
		const bool runtimeFSR4Provider =
			providerBackend == VRRenderScaleBackendKind::FSR4Runtime;
		const uint32_t runtimeVersion = runtimeFSR4Provider ?
		                                    FidelityFX::RuntimeAutomaticVersion :
		                                    FidelityFX::RuntimeFsr3Version;
		const bool runtimeResourcesMatch =
			hostProvider ||
			fidelityFX.AreRuntimeUpscalerResourcesCompatible(
				provider.displayEyeWidth,
				provider.displayEyeHeight,
				provider.displayEyeWidth,
				provider.displayEyeHeight,
				2u,
				runtimeVersion);
		const bool resetInvalidatesProvider =
			VRVendorRelatchPolicy::DoesPendingVendorResetInvalidateProvider(
				pendingFSRReset.load(std::memory_order_acquire),
				pendingFSRResetGeneration.load(std::memory_order_acquire),
				provider.contractGeneration);
		const bool providerContextsMatch =
			hostProvider ?
				fidelityFX.AreFSRResourcesCompatible(
					provider.renderEyeWidth,
					provider.renderEyeHeight,
					provider.displayEyeWidth,
					provider.displayEyeHeight,
					2u) :
				runtimeResourcesMatch;
		resourcesReady = resourcesReady &&
		                 !resetInvalidatesProvider &&
		                 (hostProvider || runtimeFSR3Provider ||
							 runtimeFSR4Provider) &&
		                 providerContextsMatch;
	}
	if (resourcesReady && a_upscaleMethod == UpscaleMethod::kFSR) {
		resourcesReady = provider.contractGeneration != 0 &&
		                 vrFSRRuntimeResourceGeneration == provider.contractGeneration;
	}
	if (resourcesReady && globals::game::isVR) {
		if (!provider.renderEyeWidth || !provider.renderEyeHeight ||
			!provider.displayEyeWidth || !provider.displayEyeHeight ||
			!vrIntermediateColorIn[0] || !vrIntermediateColorIn[0]->resource ||
			!vrIntermediateMotionVectors[0] || !vrIntermediateMotionVectors[0]->resource ||
			!vrIntermediateReactiveMask[0] || !vrIntermediateReactiveMask[0]->resource ||
			!vrIntermediateTransparencyMask[0] || !vrIntermediateTransparencyMask[0]->resource) {
			resourcesReady = false;
		} else {
			resourcesReady = AreActiveVRIntermediateTexturesCompatible(
				a_upscaleMethod,
				provider.renderEyeWidth,
				provider.renderEyeHeight,
				provider.displayEyeWidth,
				provider.displayEyeHeight,
				vrIntermediateColorIn[0]->resource.get(),
				vrIntermediateMotionVectors[0]->resource.get(),
				vrIntermediateReactiveMask[0]->resource.get(),
				vrIntermediateTransparencyMask[0]->resource.get(),
				provider.contractGeneration);

			if (resourcesReady && a_upscaleMethod == UpscaleMethod::kDLSS) {
				for (uint32_t eye = 0; eye < 2; ++eye) {
					sl::ViewportHandle resolvedViewport{};
					if (!streamline.TryResolveExistingVRDLSSViewport(
							Streamline::DLSSViewportRole::FullEye,
							eye,
							provider.qualityMode,
							provider.dlssPreset,
							provider.displayEyeWidth,
							provider.displayEyeHeight,
							vrIntermediateColorIn[eye]->resource.get(),
							resolvedViewport)) {
						resourcesReady = false;
						break;
					}
				}
			} else if (resourcesReady && a_upscaleMethod == UpscaleMethod::kFSR) {
				if (provider.backend == VRRenderScaleBackendKind::FSRHost) {
					resourcesReady = fidelityFX.AreFSRResourcesCompatible(
						provider.renderEyeWidth,
						provider.renderEyeHeight,
						provider.displayEyeWidth,
						provider.displayEyeHeight,
						2u);
				} else {
					const uint32_t runtimeVersion =
						provider.backend == VRRenderScaleBackendKind::FSR4Runtime ?
							FidelityFX::RuntimeAutomaticVersion :
							FidelityFX::RuntimeFsr3Version;
					resourcesReady = fidelityFX.AreRuntimeUpscalerResourcesCompatible(
						provider.displayEyeWidth,
						provider.displayEyeHeight,
						provider.displayEyeWidth,
						provider.displayEyeHeight,
						2u,
						runtimeVersion);
				}
			}
		}
	}

	return VRVendorRelatchPolicy::CanDispatchVendorEvaluation({
		.isVR = globals::game::isVR,
		.vendorEvaluationSelected = vendorEvaluationSelected,
		.resourcesReady = resourcesReady,
		.relatchInProgress = perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire),
	});
}

bool Upscaling::HasTruthfulStableVRVendorResources(
	const VRRenderScaleProfileSnapshot& a_stable, bool a_requirePresentationAllowed) const
{
	if (!globals::game::isVR ||
		!a_stable.valid ||
		!a_stable.active ||
		a_stable.transitionEpoch == 0 ||
		a_stable.contractGeneration == 0 ||
		!IsVendorUpscalingMethod(a_stable.method)) {
		return false;
	}

	if (!HasMatchingVRStableResourceKey(a_stable))
		return false;

	const auto& boot = perfMode.GetBootSnapshot();
	if (!boot.valid ||
		!boot.active ||
		!boot.renderScaleEnabled ||
		!boot.perfModeEnabled ||
		(a_requirePresentationAllowed && !boot.submitStageVendorAllowed) ||
		boot.method != a_stable.method ||
		boot.generation != a_stable.contractGeneration ||
		boot.qualityMode != a_stable.qualityMode ||
		boot.dlssPreset != a_stable.dlssPreset ||
		boot.renderEyeWidth != a_stable.renderEyeWidth ||
		boot.renderEyeHeight != a_stable.renderEyeHeight ||
		boot.displayEyeWidth != a_stable.displayEyeWidth ||
		boot.displayEyeHeight != a_stable.displayEyeHeight ||
		vrIntermediateTextureGeneration != a_stable.contractGeneration ||
		!IsVendorRuntimeReadyForActiveContract(a_stable.method) ||
		!AreCommonVendorTexturesReady(a_stable.method)) {
		return false;
	}

	if (!vrIntermediateColorIn[0] || !vrIntermediateColorIn[0]->resource ||
		!vrIntermediateMotionVectors[0] || !vrIntermediateMotionVectors[0]->resource ||
		!vrIntermediateReactiveMask[0] || !vrIntermediateReactiveMask[0]->resource ||
		!vrIntermediateTransparencyMask[0] || !vrIntermediateTransparencyMask[0]->resource) {
		return false;
	}

	const VRExistingVendorProviderSnapshot provider{
		.valid = true,
		.renderScaleActive = true,
		.method = a_stable.method,
		.qualityMode = std::min(a_stable.qualityMode, kQualityModeMaxIndex),
		.dlssPreset = ClampDLSSPresetUInt(a_stable.dlssPreset),
		.renderEyeWidth = a_stable.renderEyeWidth,
		.renderEyeHeight = a_stable.renderEyeHeight,
		.displayEyeWidth = a_stable.displayEyeWidth,
		.displayEyeHeight = a_stable.displayEyeHeight,
		.contractGeneration = a_stable.contractGeneration,
	};
	return AreExistingVRSubmitVendorResourcesCompatible(
		a_stable.method,
		provider,
		a_stable.renderEyeWidth,
		a_stable.renderEyeHeight,
		a_stable.displayEyeWidth,
		a_stable.displayEyeHeight,
		vrIntermediateColorIn[0]->resource.get(),
		vrIntermediateMotionVectors[0]->resource.get(),
		vrIntermediateReactiveMask[0]->resource.get(),
		vrIntermediateTransparencyMask[0]->resource.get(),
		a_stable.contractGeneration);
}

bool Upscaling::IsVRVendorLifecycleGateRelevant() const
{
	if (!globals::game::isVR)
		return false;

	const auto& stabilizerConfig = GetVRFpsStabilizerSessionConfig();
	const bool stabilizerMayRequestRenderScale =
		IsVRFpsStabilizerSyncActive() &&
		((stabilizerConfig.interior.hasRenderScaleMode && stabilizerConfig.interior.renderScaleMode) ||
			(stabilizerConfig.exterior.hasRenderScaleMode && stabilizerConfig.exterior.renderScaleMode));
	return IsVRRenderScaleCurrentOrTargetRelevant(*this) ||
	       stabilizerMayRequestRenderScale;
}

uint64_t Upscaling::GetVRVendorEffectiveWorkGateState() const
{
	if (!globals::game::isVR)
		return 0;

	const uint64_t state = vrVendorWorkGateState.load(std::memory_order_acquire);
	if (!VRVendorRelatchPolicy::HasAny(VRVendorRelatchPolicy::GetStateMask(state)))
		return 0;

	return IsVRVendorLifecycleGateRelevant() ? state : 0;
}

Upscaling::VRVendorWorkGateSnapshot Upscaling::GetVRVendorWorkGateSnapshot(
	bool a_includeDispatchReadiness) const
{
	VRVendorWorkGateSnapshot snapshot{};
	snapshot.state = vrVendorWorkGateState.load(std::memory_order_acquire);
	snapshot.stateEpoch = VRVendorRelatchPolicy::GetStateEpoch(snapshot.state);
	snapshot.activeMask = VRVendorRelatchPolicy::GetStateMask(snapshot.state);
	snapshot.gameEntryOwnerMask =
		snapshot.activeMask & VRVendorRelatchPolicy::kGameEntryWorkGateSources;
	snapshot.processStartup = VRVendorRelatchPolicy::HasSource(
		snapshot.activeMask, VRVendorWorkGateSource::ProcessStartup);
	snapshot.mainMenu = VRVendorRelatchPolicy::HasSource(
		snapshot.activeMask, VRVendorWorkGateSource::MainMenu);
	snapshot.loadingMenu = VRVendorRelatchPolicy::HasSource(
		snapshot.activeMask, VRVendorWorkGateSource::LoadingMenu);
	snapshot.preLoadGame = VRVendorRelatchPolicy::HasSource(
		snapshot.activeMask, VRVendorWorkGateSource::PreLoadGame);
	snapshot.gameLoadNotification = VRVendorRelatchPolicy::HasSource(
		snapshot.activeMask, VRVendorWorkGateSource::GameLoadNotification);
	snapshot.active = VRVendorRelatchPolicy::HasAny(snapshot.activeMask);
	if (!globals::game::isVR) {
		// The gate is a VR-only ownership protocol. Keep flat-mode resource checks
		// independent of VR FPS Stabilizer discovery and VR presentation state.
		snapshot.activeMask = VRVendorRelatchPolicy::kNoWorkGateSources;
		snapshot.state = 0;
		snapshot.stateEpoch = 0;
		snapshot.gameEntryOwnerMask = VRVendorRelatchPolicy::kNoWorkGateSources;
		snapshot.active = false;
		snapshot.processStartup = false;
		snapshot.mainMenu = false;
		snapshot.loadingMenu = false;
		snapshot.preLoadGame = false;
		snapshot.gameLoadNotification = false;
		return snapshot;
	}

	snapshot.lifecycleGateRelevant = IsVRVendorLifecycleGateRelevant();
	snapshot.effectiveLifecycleMask =
		snapshot.lifecycleGateRelevant ? snapshot.activeMask : 0u;

	snapshot.postLoadResetPending = postLoadRuntimeResetPending.load(std::memory_order_acquire);
	snapshot.relatchQueued = pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire);
	snapshot.relatchInProgress = perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire);
	snapshot.relatchFramePending =
		pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire) != 0;
	snapshot.relatchPostLoadSettle =
		pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire);
	snapshot.relatchPending =
		snapshot.relatchQueued || snapshot.relatchInProgress ||
		snapshot.relatchFramePending || snapshot.relatchPostLoadSettle;
	snapshot.profileTransitionPending =
		HasPendingVRUpscalingTransition() ||
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
		HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this);
	snapshot.loadingTransitionSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
	snapshot.loadingTransitionSerialOpen =
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire);
	snapshot.loadingTransitionCloseFrame =
		g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
	snapshot.loadingTransitionSourceCellFormID =
		g_vrLoadingTransitionSourceCellFormID.load(std::memory_order_acquire);
	snapshot.loadingTransitionDestinationCellFormID =
		g_vrLoadingTransitionDestinationCellFormID.load(std::memory_order_acquire);
	snapshot.loadingTransitionDestinationObservationWorldFrame =
		g_vrLoadingTransitionDestinationObservationWorldFrame.load(std::memory_order_acquire);
	snapshot.lastResolvedWorldCellFormID =
		g_vrLastResolvedWorldCellFormID.load(std::memory_order_acquire);
	snapshot.currentPlayerCellFormID = GetVRPlayerCellFormID();
	snapshot.stabilizerPendingSyncFrame =
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire);
	snapshot.stabilizerResolvedSyncFrame =
		vrFpsStabilizerSyncResolvedFrame.load(std::memory_order_acquire);
	snapshot.configuredUpscaleMethod =
		static_cast<uint32_t>(GetConfiguredUpscaleMethodForTransition());
	snapshot.configuredQualityMode = GetEffectiveUpscalingQualityMode();
	snapshot.configuredRenderScaleMode = IsRenderScaleModeRequested();
	snapshot.configuredDLSSPreset = GetEffectiveDLSSPreset();

	auto* state = globals::state;
	snapshot.lastCompletedWorldRenderFrame = state ?
	                                             state->lastCompletedWorldRenderFrame :
	                                             std::numeric_limits<uint32_t>::max();
	auto* ui = globals::game::ui;
	snapshot.mainMenuActive = IsMainMenuContextActive();
	snapshot.loadingPresentationActive =
		IsLoadingMenuContextActive() ||
		IsLoadingMenuPhysicallyOpen() ||
		IsVRLoadingPresentationContextActive(state);
	snapshot.raceSexPresentationActive =
		IsRaceSexMenuContextActive(ui) ||
		IsVRRaceSexMenuEventContextActive(state);
	snapshot.saveLoadProtectionActive = IsSaveLoadTransitionContextActive(state);
	snapshot.ordinarySaveToken = state ? state->GetOrdinarySaveRenderRecoveryToken() : 0;
	snapshot.ordinarySavePersistenceBlocked = state && state->IsPersistentMutationBlocked();
	snapshot.ordinarySavePresentationReady = CanResumeOrdinarySavePresentation();
	{
		std::lock_guard lock(ordinarySaveRecoveryMutex);
		snapshot.ordinarySaveProof = ordinarySaveRecovery;
	}
	snapshot.completedWorldFrame = HasCompletedVRWorldFrameAfterLatestLoad(state);
	snapshot.recoveryPending = snapshot.postLoadResetPending;
	snapshot.gameEntryReleaseReady =
		VRVendorRelatchPolicy::CanReleaseGameEntryVendorGate({
			.hasGateOwner = snapshot.gameEntryOwnerMask != 0,
			.mainMenuActive = snapshot.mainMenuActive,
			.loadingPresentationActive = snapshot.loadingPresentationActive,
			.raceSexPresentationActive = snapshot.raceSexPresentationActive,
			.saveLoadProtectionActive = snapshot.saveLoadProtectionActive,
			.completedWorldFrame = snapshot.completedWorldFrame,
			.recoveryPending = snapshot.recoveryPending,
			.relatchPending = snapshot.relatchPending,
			.profileTransitionPending = snapshot.profileTransitionPending,
		});
	snapshot.lifecycleMutationDeferred =
		snapshot.lifecycleGateRelevant &&
		!VRVendorRelatchPolicy::CanMutateVendorLifecycle({
			.isVR = globals::game::isVR,
			.gateSources = snapshot.effectiveLifecycleMask,
			.postLoadResetPending = snapshot.postLoadResetPending,
			.relatchPending = snapshot.relatchQueued || snapshot.relatchFramePending || snapshot.relatchPostLoadSettle,
			.relatchInProgress = snapshot.relatchInProgress,
		});
	if (a_includeDispatchReadiness) {
		snapshot.existingVendorDispatchReady =
			CanDispatchExistingVRVendorEvaluation(GetRuntimeUpscaleMethod());
	}
	return snapshot;
}

void Upscaling::ReleaseVRGameEntryVendorWorkGatesIfConverged()
{
	if (!VRVendorRelatchPolicy::HasAny(
			VRVendorRelatchPolicy::GetStateMask(
				vrVendorWorkGateState.load(std::memory_order_acquire)))) {
		return;
	}
	auto snapshot = GetVRVendorWorkGateSnapshot(false);
	if (snapshot.loadingMenu &&
		!snapshot.loadingPresentationActive &&
		snapshot.completedWorldFrame) {
		// Recover from a missed/nonstandard UI close only after renderer evidence
		// proves that the destination world owns presentation. A queued relatch
		// remains an independent lifecycle gate, so this cannot admit mutation.
		ReleaseVRVendorWorkGateIfUnchanged(
			snapshot.state,
			VRVendorWorkGateSource::LoadingMenu,
			"LoadingMenu physically closed after destination convergence");
		snapshot = GetVRVendorWorkGateSnapshot(false);
	}
	if (!snapshot.gameEntryReleaseReady)
		return;

	const bool released = ReleaseVRGameEntryVendorWorkGates(
		snapshot.state,
		"stable destination convergence");
	if (released && globals::state) {
		logger::debug(
			"[VRRenderScale] Vendor work gate released after stable game entry at frame {}.",
			globals::state->frameCount);
	}
}

void Upscaling::ArmSubmitStageVendorResumeCooldown(
	uint32_t a_currentFrame,
	bool a_proofDrivenRelease,
	const VRRenderScaleOwnedReleaseReceipt* a_ownedRelease)
{
	const std::scoped_lock resumeStateLock(
		submitStageVendorResumeStableEyeMaskMutex);
	const uint32_t currentFrame = std::max(a_currentFrame, 1u);
	const bool emitDiagLogs = ShouldEmitUpscalingDiagLogs();
	perfMode.SetSubmitStageVendorAllowed(false);
	ClearSubmitStageVendorResumeStability();
	submitStageOwnedReleaseReceipt = a_ownedRelease ? *a_ownedRelease : VRRenderScaleOwnedReleaseReceipt{};
	submitStageDLSSViewportPreparationGeneration.store(0, std::memory_order_release);
	submitStageDLSSViewportPreparationPending.store(false, std::memory_order_release);
	submitStageDLSSViewportPreparationFailed.store(false, std::memory_order_release);
	// A consumed owned wait may preserve stereo-proof release; uncertain histories retain settling.
	submitStageVendorResumeFrame.store(currentFrame, std::memory_order_release);
	submitStageVendorResumeProofDrivenRelease.store(
		a_proofDrivenRelease,
		std::memory_order_release);
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::GuardArmed, "vendor_resume_guard_armed");
#endif
	if (emitDiagLogs) {
		logger::debug(
			"[VRRenderScale][Diag] Armed submit-stage vendor resume proof method={} guardFrame={} proofDriven={} pendingDLSS={} pendingFSR={} fsrResources={}",
			magic_enum::enum_name(GetRuntimeUpscaleMethod()),
			currentFrame,
			BoolText(a_proofDrivenRelease),
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			BoolText(fidelityFX.HasFSRResources()));
	}
}

void Upscaling::ClearSubmitStageVendorResumeCooldown()
{
	const std::scoped_lock resumeStateLock(
		submitStageVendorResumeStableEyeMaskMutex);
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::GuardCleared, "vendor_resume_guard_cleared");
#endif
	submitStageVendorResumeFrame.store(0, std::memory_order_release);
	submitStageVendorResumeProofDrivenRelease.store(false, std::memory_order_release);
	submitStageOwnedReleaseReceipt = {};
	ClearSubmitStageVendorResumeStability();
	submitStageDLSSViewportPreparationGeneration.store(0, std::memory_order_release);
	submitStageDLSSViewportPreparationPending.store(false, std::memory_order_release);
	submitStageDLSSViewportPreparationFailed.store(false, std::memory_order_release);
	perfMode.SetSubmitStageVendorAllowed(true);
}

void Upscaling::ClearSubmitStageVendorResumeStability()
{
	const std::scoped_lock lock(
		submitStageVendorResumeStableEyeMaskMutex);
	++submitStageVendorResumeStabilitySerial;
	submitStageVendorResumeStableFrames.store(0, std::memory_order_release);
	submitStageVendorResumeLastStableFrame.store(0, std::memory_order_release);
	submitStageVendorResumeStableEyeMaskCycle = 0;
	submitStageVendorResumeStableEyeMaskFrame = 0;
	submitStageVendorResumeStableEyeMask = 0;
	submitStageVendorResumeReleaseCandidateCycle.store(
		0,
		std::memory_order_release);
}

void Upscaling::TryPromoteVRRenderScaleSubmitStageContract(uint32_t a_currentFrame, uint64_t a_compositorCycleToken, uint32_t a_eyeIndex, bool a_stableCandidate, UpscaleMethod a_upscaleMethod, uint32_t a_generation, uint32_t a_inputWidth, uint32_t a_inputHeight, uint32_t a_outputWidth, uint32_t a_outputHeight, bool a_stabilizerDoorHandoff)
{
	RevalidateVRRenderScaleOwnedRelease();
	if (!a_stableCandidate) {
		ClearSubmitStageVendorResumeStability();
		return;
	}
	if (a_compositorCycleToken == 0)
		return;
	if (ShouldDeferVRVendorLifecycleMutation()) {
		// Promotion is retried after the load/relatch owner releases. Preparing a
		// bounded Streamline slot here would otherwise recycle vendor resources
		// while the lifecycle gate explicitly forbids that mutation.
		ClearSubmitStageVendorResumeStability();
		return;
	}
	if (submitStageVendorResumeReleaseCandidateCycle.load(std::memory_order_acquire) != 0)
		return;
	uint64_t stabilitySerial = 0;
	{
		const std::scoped_lock lock(
			submitStageVendorResumeStableEyeMaskMutex);
		stabilitySerial = submitStageVendorResumeStabilitySerial;
	}
	const auto revokeProofDrivenRelease = [&](
#ifdef DEVBENCH_BRIDGE_ENABLED
											  const char* a_reason
#endif
										  ) {
		const std::scoped_lock lock(
			submitStageVendorResumeStableEyeMaskMutex);
		if (stabilitySerial == submitStageVendorResumeStabilitySerial) {
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (submitStageVendorResumeProofDrivenRelease.load(std::memory_order_acquire))
				RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::ProofRevoked, a_reason);
#endif
			submitStageVendorResumeProofDrivenRelease.store(
				false,
				std::memory_order_release);
		}
	};

	auto dlssViewportPreparation = Streamline::DLSSViewportPreparationResult::Ready;
	if (a_upscaleMethod == UpscaleMethod::kDLSS) {
		// Recycle the exact bounded viewport slots while submit-stage vendor
		// presentation is still gated, so the first visible eye cannot discover
		// an asynchronous slot miss and misclassify it as a DLSS failure.
		const bool newPreparationGeneration =
			submitStageDLSSViewportPreparationGeneration.exchange(a_generation, std::memory_order_acq_rel) != a_generation;
		if (newPreparationGeneration) {
			submitStageDLSSViewportPreparationPending.store(false, std::memory_order_release);
			submitStageDLSSViewportPreparationFailed.store(false, std::memory_order_release);
		}

		const uint32_t qualityMode = GetRuntimeQualityMode();
		const uint32_t dlssPreset = GetRuntimeDLSSPreset();
#ifdef DEVBENCH_BRIDGE_ENABLED
		VRRenderScaleRetryTelemetry::ViewportObservation fullEyeObservation{};
		VRRenderScaleRetryTelemetry::ViewportObservation centerObservation{};
#endif
		const auto fullEyeViewportPreparation = streamline.PrepareVRDLSSViewport(
			Streamline::DLSSViewportRole::FullEye,
			qualityMode,
			dlssPreset
#ifdef DEVBENCH_BRIDGE_ENABLED
			,
			&fullEyeObservation
#endif
		);
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleViewportPreparation(fullEyeObservation, fullEyeViewportPreparation, a_generation);
#endif
		auto foveatedCenterViewportPreparation = Streamline::DLSSViewportPreparationResult::Ready;
		if (fullEyeViewportPreparation != Streamline::DLSSViewportPreparationResult::Failed &&
			IsFoveatedVendorDispatchEnabled(a_upscaleMethod)) {
			foveatedCenterViewportPreparation = streamline.PrepareVRDLSSViewport(
				Streamline::DLSSViewportRole::SubmitStageFoveatedCenter,
				qualityMode,
				dlssPreset
#ifdef DEVBENCH_BRIDGE_ENABLED
				,
				&centerObservation
#endif
			);
#ifdef DEVBENCH_BRIDGE_ENABLED
			RecordVRRenderScaleViewportPreparation(centerObservation, foveatedCenterViewportPreparation, a_generation);
#endif
		}
		const auto combineViewportPreparationResults = [](auto a_lhs, auto a_rhs) {
			if (a_lhs == Streamline::DLSSViewportPreparationResult::Failed ||
				a_rhs == Streamline::DLSSViewportPreparationResult::Failed) {
				return Streamline::DLSSViewportPreparationResult::Failed;
			}
			if (a_lhs == Streamline::DLSSViewportPreparationResult::Pending ||
				a_rhs == Streamline::DLSSViewportPreparationResult::Pending) {
				return Streamline::DLSSViewportPreparationResult::Pending;
			}
			return Streamline::DLSSViewportPreparationResult::Ready;
		};
		dlssViewportPreparation =
			combineViewportPreparationResults(fullEyeViewportPreparation, foveatedCenterViewportPreparation);
		if (dlssViewportPreparation !=
			Streamline::DLSSViewportPreparationResult::Ready) {
			revokeProofDrivenRelease(
#ifdef DEVBENCH_BRIDGE_ENABLED
				"dlss_viewport_preparation_not_ready"
#endif
			);
		}

		if (dlssViewportPreparation == Streamline::DLSSViewportPreparationResult::Pending) {
			submitStageDLSSViewportPreparationFailed.store(false, std::memory_order_release);
			if (!submitStageDLSSViewportPreparationPending.exchange(true, std::memory_order_acq_rel)) {
				RecordVRVendorRuntimeLifecycle(
					a_upscaleMethod,
					VRVendorRuntimeLifecyclePhase::WaitingForDrain,
					a_generation,
					"submit-stage viewport recycle");
				RecordVRRenderScaleTransitionRetry(VRRenderScaleRetryKind::Backend
#ifdef DEVBENCH_BRIDGE_ENABLED
					,
					"dlss_viewport_recycle"
#endif
				);
			}
		} else if (dlssViewportPreparation == Streamline::DLSSViewportPreparationResult::Failed) {
			submitStageDLSSViewportPreparationPending.store(false, std::memory_order_release);
			if (MarkSubmitStageDeviceLostIfDeviceRemoved("submit-stage DLSS viewport preparation"))
				return;
			if (!submitStageDLSSViewportPreparationFailed.exchange(true, std::memory_order_acq_rel)) {
				RecordVRVendorRuntimeLifecycle(
					a_upscaleMethod,
					VRVendorRuntimeLifecyclePhase::Failed,
					a_generation,
					"submit-stage viewport recycle");
			}
		} else {
			const bool viewportPreparationWasPending =
				submitStageDLSSViewportPreparationPending.exchange(false, std::memory_order_acq_rel);
			const bool viewportPreparationHadFailed =
				submitStageDLSSViewportPreparationFailed.exchange(false, std::memory_order_acq_rel);
			if (newPreparationGeneration || viewportPreparationWasPending || viewportPreparationHadFailed) {
				RecordVRVendorRuntimeLifecycle(
					a_upscaleMethod,
					VRVendorRuntimeLifecyclePhase::Ready,
					a_generation,
					"submit-stage viewport ready");
			}
		}
	}

	RevalidateVRRenderScaleOwnedRelease();
	if (!RecordVRRenderScaleFidelityObservation(
			a_upscaleMethod,
			a_eyeIndex,
			true,
			a_generation,
			a_inputWidth,
			a_inputHeight,
			a_outputWidth,
			a_outputHeight,
			false)) {
		revokeProofDrivenRelease(
#ifdef DEVBENCH_BRIDGE_ENABLED
			"fidelity_observation_rejected"
#endif
		);
		ClearSubmitStageVendorResumeStability();
		return;
	}

	const uint32_t currentFrame = std::max(a_currentFrame, 1u);
	const uint32_t eyeMaskBit = 1u << std::min<uint32_t>(a_eyeIndex, 1u);
	uint32_t stableEyeMask = 0;
	const std::unique_lock stabilityLock(
		submitStageVendorResumeStableEyeMaskMutex);
	if (stabilitySerial != submitStageVendorResumeStabilitySerial)
		return;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (submitStageOwnedReleaseReceipt.consumed && !submitStageOwnedReleaseReceipt.preparationRecorded &&
		submitStageVendorResumeProofDrivenRelease.load(std::memory_order_acquire) &&
		dlssViewportPreparation == Streamline::DLSSViewportPreparationResult::Ready) {
		submitStageOwnedReleaseReceipt.preparationRecorded = true;
		RecordVRRenderScaleOwnedReleaseEvent(VRRenderScaleRetryTelemetry::EventType::OwnedProviderPrepared,
			submitStageOwnedReleaseReceipt, submitStageVendorResumeProofDrivenRelease.load(std::memory_order_acquire), "exact_target_provider_prepared_before_vendor_dispatch");
	}
#endif
	if (submitStageVendorResumeStableEyeMaskCycle !=
			a_compositorCycleToken ||
		submitStageVendorResumeStableEyeMaskFrame != currentFrame) {
		submitStageVendorResumeStableEyeMaskCycle =
			a_compositorCycleToken;
		submitStageVendorResumeStableEyeMaskFrame = currentFrame;
		submitStageVendorResumeStableEyeMask = 0;
	}
	submitStageVendorResumeStableEyeMask |= eyeMaskBit;
	stableEyeMask = submitStageVendorResumeStableEyeMask;

	constexpr uint32_t kBothVREyesMask = 0x3u;
	if ((stableEyeMask & kBothVREyesMask) != kBothVREyesMask)
		return;

	uint32_t stableFrames = submitStageVendorResumeStableFrames.load(std::memory_order_acquire);
	const uint32_t lastStableFrame = submitStageVendorResumeLastStableFrame.load(std::memory_order_acquire);
	if (lastStableFrame != currentFrame) {
		stableFrames =
			lastStableFrame != 0 && currentFrame == lastStableFrame + 1 ?
				stableFrames + 1u :
				1u;
		submitStageVendorResumeStableFrames.store(stableFrames, std::memory_order_release);
		submitStageVendorResumeLastStableFrame.store(currentFrame, std::memory_order_release);
	}

	const uint32_t requiredStableFrames =
		a_stabilizerDoorHandoff ? kVRSubmitStageVendorDoorHandoffStableFrames : kVRSubmitStageVendorRelatchStableFrames;
	const uint32_t guardStartFrame =
		submitStageVendorResumeFrame.load(std::memory_order_acquire);
	const bool settleRequirementSatisfied =
		a_stabilizerDoorHandoff ||
		submitStageVendorResumeProofDrivenRelease.load(
			std::memory_order_acquire) ||
		ElapsedFrames(guardStartFrame, currentFrame) >=
			kVRUpscalingTransitionApplyDelayFrames;
#ifdef DEVBENCH_BRIDGE_ENABLED
	if (settleRequirementSatisfied && !a_stabilizerDoorHandoff &&
		!submitStageVendorResumeProofDrivenRelease.load(std::memory_order_acquire)) {
		RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::SettleGuardSatisfied,
			"minimum_settle_age_observed", requiredStableFrames);
	}
#endif
	if (!VRVendorRelatchPolicy::CanPublishSubmitStagePromotionCandidate({
			.coherentStereoCycle = true,
			.providerPreparationReady =
				dlssViewportPreparation ==
				Streamline::DLSSViewportPreparationResult::Ready,
			.settleRequirementSatisfied = settleRequirementSatisfied,
			.consecutiveStableCycles = stableFrames,
			.requiredStableCycles = requiredStableFrames,
		})) {
		return;
	}

	submitStageVendorResumeReleaseCandidateCycle.store(
		a_compositorCycleToken,
		std::memory_order_release);
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::PromotionCandidate,
		a_stabilizerDoorHandoff ? "door_handoff_stereo_qualified" : "stereo_and_settle_qualified",
		requiredStableFrames, a_stabilizerDoorHandoff);
#endif
	logger::debug(
		"[VRRenderScale] Qualified submit-stage vendor evaluation after {} stable candidate frames; promotion is scheduled for the next compositor cycle.",
		stableFrames);
}

void Upscaling::ServiceSubmitStageVendorResumePromotion(
	uint64_t a_compositorCycleToken)
{
	if (a_compositorCycleToken == 0) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PromotionFastSkips);
#endif
		return;
	}
	RevalidateVRRenderScaleOwnedRelease();
	const uint64_t publishedReleaseCandidateCycle =
		submitStageVendorResumeReleaseCandidateCycle.load(
			std::memory_order_acquire);
	if (publishedReleaseCandidateCycle == 0 ||
		a_compositorCycleToken <= publishedReleaseCandidateCycle) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::PromotionFastSkips);
#endif
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::PromotionCandidates);
#endif

	const std::scoped_lock resumeStateLock(
		submitStageVendorResumeStableEyeMaskMutex);
	const uint64_t releaseCandidateCycle =
		submitStageVendorResumeReleaseCandidateCycle.load(
			std::memory_order_acquire);
	if (releaseCandidateCycle == 0 ||
		a_compositorCycleToken <= releaseCandidateCycle) {
		return;
	}

	if (HasPendingVRUpscalingTransition() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		IsSubmitStageDeviceLost()) {
		ClearSubmitStageVendorResumeStability();
		return;
	}
	const auto runtimeMethod = GetRuntimeUpscaleMethod();
	if (!IsVendorUpscalingMethod(runtimeMethod) ||
		HasPendingVRVendorRuntimeReset(*this, runtimeMethod)) {
		ClearSubmitStageVendorResumeStability();
		return;
	}
	const bool promotionStillValid =
		IsVRRenderScalePhysicalContractConverged(
			runtimeMethod,
			GetRuntimeQualityMode());
	if (!promotionStillValid) {
		ClearSubmitStageVendorResumeStability();
		return;
	}

#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType::Promoted, "vendor_evaluation_enabled");
#endif
	ClearSubmitStageVendorResumeCooldown();
	ClearSubmitStageBoundsFallbackWatchdog();
	logger::debug(
		"[VRRenderScale] Enabled submit-stage vendor evaluation at compositor cycle {} after qualified cycle {}.",
		a_compositorCycleToken,
		releaseCandidateCycle);
}

void Upscaling::RecordSubmitStageBoundsFallback(UpscaleMethod a_upscaleMethod, uint32_t a_currentFrame, uint32_t a_generation, uint32_t a_actualWidth, uint32_t a_actualHeight, uint32_t a_expectedWidth, uint32_t a_expectedHeight)
{
	const uint32_t currentFrame = std::max(a_currentFrame, 1u);
	const uint32_t previousLastFrame = submitStageBoundsFallbackLastFrame.load(std::memory_order_acquire);
	const uint32_t previousGeneration = submitStageBoundsFallbackGeneration.load(std::memory_order_acquire);
	const bool resetSequence =
		previousLastFrame == 0 ||
		previousGeneration != a_generation ||
		currentFrame < previousLastFrame ||
		currentFrame - previousLastFrame > 1u;

	submitStageBoundsFallbackMethod.store(static_cast<uint32_t>(a_upscaleMethod), std::memory_order_release);
	submitStageBoundsFallbackGeneration.store(a_generation, std::memory_order_release);
	submitStageBoundsFallbackActualWidth.store(a_actualWidth, std::memory_order_release);
	submitStageBoundsFallbackActualHeight.store(a_actualHeight, std::memory_order_release);
	submitStageBoundsFallbackExpectedWidth.store(a_expectedWidth, std::memory_order_release);
	submitStageBoundsFallbackExpectedHeight.store(a_expectedHeight, std::memory_order_release);
	if (resetSequence)
		submitStageBoundsFallbackStartFrame.store(currentFrame, std::memory_order_release);
	submitStageBoundsFallbackLastFrame.store(currentFrame, std::memory_order_release);
}

void Upscaling::ClearSubmitStageBoundsFallbackWatchdog()
{
	submitStageBoundsFallbackLastFrame.store(0, std::memory_order_release);
	submitStageBoundsFallbackStartFrame.store(0, std::memory_order_release);
	submitStageBoundsFallbackRecoveryFrame.store(0, std::memory_order_release);
	submitStageBoundsFallbackMethod.store(static_cast<uint32_t>(UpscaleMethod::kNONE), std::memory_order_release);
	submitStageBoundsFallbackActualWidth.store(0, std::memory_order_release);
	submitStageBoundsFallbackActualHeight.store(0, std::memory_order_release);
	submitStageBoundsFallbackExpectedWidth.store(0, std::memory_order_release);
	submitStageBoundsFallbackExpectedHeight.store(0, std::memory_order_release);
	submitStageBoundsFallbackGeneration.store(0, std::memory_order_release);
}

void Upscaling::ServiceSubmitStageBoundsFallbackWatchdog(bool a_forceRecovery)
{
	const uint32_t lastFrame =
		submitStageBoundsFallbackLastFrame.load(
			std::memory_order_acquire);
	if (lastFrame == 0 || !globals::game::isVR) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		RecordVRRenderScaleCPUPerformanceCounter(
			VRRenderScaleCPUPerformanceCounter::BoundsGuardFastSkips);
#endif
		return;
	}
#ifdef DEVBENCH_BRIDGE_ENABLED
	RecordVRRenderScaleCPUPerformanceCounter(
		VRRenderScaleCPUPerformanceCounter::BoundsGuardCandidates);
#endif

	auto* state = globals::state;
	if (!state)
		return;

	const uint32_t startFrame = submitStageBoundsFallbackStartFrame.load(std::memory_order_acquire);
	if (startFrame == 0)
		return;

	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	if (currentFrame < lastFrame || currentFrame - lastFrame > 2u) {
		ClearSubmitStageBoundsFallbackWatchdog();
		return;
	}

	if (!IsVRRenderScaleModeLatched() || IsSubmitStageDeviceLost()) {
		ClearSubmitStageBoundsFallbackWatchdog();
		return;
	}

	const auto runtimeMethod = GetRuntimeUpscaleMethod();
	const auto fallbackMethod = static_cast<UpscaleMethod>(submitStageBoundsFallbackMethod.load(std::memory_order_acquire));
	if (!IsVendorUpscalingMethod(runtimeMethod) || fallbackMethod != runtimeMethod) {
		ClearSubmitStageBoundsFallbackWatchdog();
		return;
	}
	const auto& activeContract = perfMode.GetBootSnapshot();
	const uint32_t activeGeneration = activeContract.valid ? activeContract.generation : 0u;
	const uint32_t fallbackGeneration = submitStageBoundsFallbackGeneration.load(std::memory_order_acquire);
	if (fallbackGeneration != activeGeneration) {
		ClearSubmitStageBoundsFallbackWatchdog();
		return;
	}

	if (HasPendingVRUpscalingTransition() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) {
		return;
	}

	// A stuck post-load reset is part of the recovery target here; only defer for
	// active save/load and menu contexts that still need presentation protection.
	const bool settingsDeferContext =
		state->pendingPostLoadRuntimeReset ||
		IsCommunityShadersMenuOpen();
	if (settingsDeferContext ||
		IsVRLoadingPresentationContextActive(state)) {
		ClearSubmitStageBoundsFallbackWatchdog();
		return;
	}

	if (!a_forceRecovery && ElapsedFrames(startFrame, currentFrame) < kVRSubmitStageBoundsFallbackWatchdogFrames)
		return;

	// Claim the post-load owner and publish its recovery relatch atomically. A
	// concurrent load must not be able to publish R2 between this request and the
	// transfer-owned pending-bit clear below.
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	if (HasPendingVRUpscalingTransition() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) {
		return;
	}
	const bool postLoadResetPending = postLoadRuntimeResetPending.load(std::memory_order_acquire);
	const bool vendorResetPending = HasPendingVRVendorRuntimeReset(*this, runtimeMethod);
	const uint32_t recoveryFrame = submitStageBoundsFallbackRecoveryFrame.load(std::memory_order_acquire);
	if (recoveryFrame != 0 &&
		ElapsedFrames(recoveryFrame, currentFrame) < kVRSubmitStageBoundsFallbackRecoveryBackoffFrames) {
		return;
	}

	const uint32_t elapsedFrames = ElapsedFrames(startFrame, currentFrame);
	const uint32_t actualWidth = submitStageBoundsFallbackActualWidth.load(std::memory_order_acquire);
	const uint32_t actualHeight = submitStageBoundsFallbackActualHeight.load(std::memory_order_acquire);
	const uint32_t expectedWidth = submitStageBoundsFallbackExpectedWidth.load(std::memory_order_acquire);
	const uint32_t expectedHeight = submitStageBoundsFallbackExpectedHeight.load(std::memory_order_acquire);

	RequestPerfModeRenderTargetRecreate("persistent VR render-scale scene submit bounds mismatch", VRUpscalingTransitionOrigin::RecoveryRelatch);
	const bool relatchQueued = pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire);
	submitStageBoundsFallbackRecoveryFrame.store(currentFrame, std::memory_order_release);
	if (!relatchQueued) {
		logger::warn(
			"[VRRenderScale] Recovery relatch request was rejected after {} frame(s) of scene submit bounds mismatch. method={} actual={}x{} expected={}x{}",
			elapsedFrames,
			magic_enum::enum_name(runtimeMethod),
			actualWidth,
			actualHeight,
			expectedWidth,
			expectedHeight);
		return;
	}

	if (runtimeMethod == UpscaleMethod::kDLSS) {
		MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
		pendingDLSSHistoryReset.store(true, std::memory_order_release);
		ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
	} else if (runtimeMethod == UpscaleMethod::kFSR) {
		MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
		ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
		pendingDLSSHistoryReset.store(false, std::memory_order_release);
	}
	ArmSubmitStageVendorResumeCooldown(currentFrame);
	ClearSubmitStageFoveatedVendorRetryBackoff();
	if (postLoadResetPending)
		postLoadRuntimeResetPending.store(false, std::memory_order_release);

	logger::warn(
		"[VRRenderScale] Queued recovery relatch after {} frame(s) of scene submit bounds mismatch. method={} actual={}x{} expected={}x{} pendingReset={}",
		elapsedFrames,
		magic_enum::enum_name(runtimeMethod),
		actualWidth,
		actualHeight,
		expectedWidth,
		expectedHeight,
		BoolText(postLoadResetPending || vendorResetPending));
}

void Upscaling::ArmSubmitStageFoveatedVendorRetryBackoff(uint32_t a_currentFrame, UpscaleMethod a_upscaleMethod) noexcept
{
	const uint32_t currentFrame = std::max(a_currentFrame, 1u);
	submitStageFoveatedVendorRetryMethod.store(static_cast<uint32_t>(a_upscaleMethod), std::memory_order_release);
	submitStageFoveatedVendorRetryFrame.store(currentFrame + kVRSubmitStageFoveatedFailureRetryFrames, std::memory_order_release);
}

void Upscaling::ClearSubmitStageFoveatedVendorRetryBackoff()
{
	submitStageFoveatedVendorRetryFrame.store(0, std::memory_order_release);
	submitStageFoveatedVendorRetryMethod.store(static_cast<uint32_t>(UpscaleMethod::kNONE), std::memory_order_release);
}

void Upscaling::ClearVRDLSSRapidTransitionGuard()
{
	vrDLSSRapidTransitionGuardEndFrame.store(0, std::memory_order_release);
	vrDLSSRapidTransitionCleanEyeMask.store(0, std::memory_order_release);
	vrDLSSRapidTransitionGuardLogged.store(false, std::memory_order_release);
}

void Upscaling::RecordVRDLSSRenderScaleRelatch(bool a_previousActive, bool a_currentActive, UpscaleMethod a_previousMethod, UpscaleMethod a_currentMethod, Upscaling::VRUpscalingTransitionOrigin a_origin, uint32_t a_frame)
{
	if (!globals::game::isVR)
		return;

	if (a_previousMethod != UpscaleMethod::kDLSS && a_currentMethod != UpscaleMethod::kDLSS) {
		vrDLSSRapidRenderScaleFlipFrame.store(0, std::memory_order_release);
		vrDLSSRapidRenderScaleFlipCount.store(0, std::memory_order_release);
		ClearVRDLSSRapidTransitionGuard();
		return;
	}

	if (a_previousActive == a_currentActive)
		return;

	const bool stabilizerTransitionScope =
		a_origin == VRUpscalingTransitionOrigin::VRAPI ||
		a_origin == VRUpscalingTransitionOrigin::PostLoadSync ||
		IsSaveLoadMutationContextActive(globals::state);
	if (!stabilizerTransitionScope) {
		vrDLSSRapidRenderScaleFlipFrame.store(0, std::memory_order_release);
		vrDLSSRapidRenderScaleFlipCount.store(0, std::memory_order_release);
		ClearVRDLSSRapidTransitionGuard();
		return;
	}

	if (!IsFoveatedVendorDispatchEnabled(UpscaleMethod::kDLSS)) {
		ClearVRDLSSRapidTransitionGuard();
		return;
	}

	const uint32_t currentFrame = std::max(a_frame, 1u);
	const uint32_t previousFlipFrame = vrDLSSRapidRenderScaleFlipFrame.load(std::memory_order_acquire);
	const bool rapidFlip =
		previousFlipFrame != 0 &&
		currentFrame >= previousFlipFrame &&
		currentFrame - previousFlipFrame <= kVRDLSSRapidRenderScaleFlipWindowFrames;
	const uint32_t previousFlipCount = vrDLSSRapidRenderScaleFlipCount.load(std::memory_order_acquire);
	const uint32_t flipCount = rapidFlip ? std::min(previousFlipCount + 1u, 255u) : 1u;
	vrDLSSRapidRenderScaleFlipFrame.store(currentFrame, std::memory_order_release);
	vrDLSSRapidRenderScaleFlipCount.store(flipCount, std::memory_order_release);

	if (flipCount < 2u)
		return;

	const uint32_t guardEndFrame = currentFrame + kVRDLSSRapidTransitionGuardFrames;
	vrDLSSRapidTransitionGuardEndFrame.store(guardEndFrame, std::memory_order_release);
	vrDLSSRapidTransitionCleanEyeMask.store(0, std::memory_order_release);
	vrDLSSRapidTransitionGuardLogged.store(false, std::memory_order_release);
	ClearSubmitStageFoveatedVendorRetryBackoff();
	streamline.InvalidateDLSSOptionsCache();
	streamline.ResetFrameTracking();
	RequestHistoryReset();

	logger::debug(
		"[VRRenderScale] Armed DLSS rapid-transition guard after {} render-scale flip(s). previousActive={} currentActive={} frame={} guardUntil={}",
		flipCount,
		BoolText(a_previousActive),
		BoolText(a_currentActive),
		currentFrame,
		guardEndFrame);
}

bool Upscaling::ShouldBypassVRDLSSFoveatedForRapidTransition()
{
	if (!globals::game::isVR)
		return false;

	const uint32_t guardEndFrame = vrDLSSRapidTransitionGuardEndFrame.load(std::memory_order_acquire);
	if (guardEndFrame == 0)
		return false;

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	if (currentFrame > guardEndFrame) {
		ClearVRDLSSRapidTransitionGuard();
		return false;
	}

	if (!vrDLSSRapidTransitionGuardLogged.exchange(true, std::memory_order_acq_rel)) {
		logger::debug(
			"[VRRenderScale] DLSS rapid-transition guard forcing full-eye DLSS until clean evaluation or frame {}.",
			guardEndFrame);
	}
	return true;
}

void Upscaling::RecordVRDLSSFullEyeEvaluation(uint32_t a_eyeIndex, bool a_success)
{
	if (!globals::game::isVR || a_eyeIndex >= 2)
		return;

	const uint32_t guardEndFrame = vrDLSSRapidTransitionGuardEndFrame.load(std::memory_order_acquire);
	if (guardEndFrame == 0)
		return;

	const uint32_t currentFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 1u;
	if (currentFrame > guardEndFrame) {
		ClearVRDLSSRapidTransitionGuard();
		return;
	}

	if (!a_success) {
		vrDLSSRapidTransitionCleanEyeMask.store(0, std::memory_order_release);
		return;
	}

	const uint32_t eyeBit = 1u << a_eyeIndex;
	const uint32_t cleanMask = vrDLSSRapidTransitionCleanEyeMask.fetch_or(eyeBit, std::memory_order_acq_rel) | eyeBit;
	if ((cleanMask & kVRDLSSRapidTransitionCleanEyeMask) == kVRDLSSRapidTransitionCleanEyeMask) {
		ClearVRDLSSRapidTransitionGuard();
		logger::debug("[VRRenderScale] Cleared DLSS rapid-transition guard after clean full-eye evaluation for both eyes.");
	}
}

bool Upscaling::HandleFSRLifecycleDeviceLoss(
	FidelityFX::LifecycleResult a_result,
	const char* a_context)
{
	if (a_result != FidelityFX::LifecycleResult::DeviceLost)
		return false;

	// FidelityFX probes immediately at the failing SDK boundary, before a later
	// call can obscure the removal reason. Publish that exact result through the
	// existing render-scale device-loss state machine instead of treating it as a
	// retryable provider failure.
	MarkSubmitStageDeviceLost(
		fidelityFX.GetLastFSRDeviceRemovedReason(),
		a_context ? a_context : "FidelityFX lifecycle");
	return true;
}

Upscaling::VRVendorResourceResetResult Upscaling::HandleVRDLSSResourceTeardownResult(
	Streamline::DLSSResourceTeardownResult a_result,
	uint32_t a_generation,
	const char* a_lifecycleReason,
	const char* a_deviceLostContext)
{
	if (a_result == Streamline::DLSSResourceTeardownResult::Ready) {
		ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, true);
		return VRVendorResourceResetResult::Ready;
	}

	const bool failedAfterMutation =
		a_result == Streamline::DLSSResourceTeardownResult::FailedAfterMutation;
	const bool failed =
		a_result == Streamline::DLSSResourceTeardownResult::Failed ||
		failedAfterMutation;
	if (failed && MarkSubmitStageDeviceLostIfDeviceRemoved(a_deviceLostContext)) {
		return failedAfterMutation ?
		           VRVendorResourceResetResult::FailedAfterMutation :
		           VRVendorResourceResetResult::Failed;
	}

	MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, a_generation);
	const bool pending = a_result == Streamline::DLSSResourceTeardownResult::Pending;
	RecordVRVendorRuntimeLifecycle(
		UpscaleMethod::kDLSS,
		pending ? VRVendorRuntimeLifecyclePhase::WaitingForDrain : VRVendorRuntimeLifecyclePhase::Failed,
		a_generation,
		a_lifecycleReason);
	if (pending)
		return VRVendorResourceResetResult::Pending;
	return failedAfterMutation ?
	           VRVendorResourceResetResult::FailedAfterMutation :
	           VRVendorResourceResetResult::Failed;
}

Upscaling::VRVendorResourceResetResult Upscaling::ResetVRSubmitStageState(bool a_destroyDLSSResources, bool a_destroySharedResources, bool a_preserveVRIntermediateTextures, bool* a_readinessDeferredBeforeRelease, uint64_t a_relatchDrainEpoch)
{
	if (a_readinessDeferredBeforeRelease)
		*a_readinessDeferredBeforeRelease = false;
	if (!globals::game::isVR)
		return VRVendorResourceResetResult::Ready;
	const uint64_t transitionEpoch = GetVRRenderScaleTransitionSnapshot().targetEpoch;
	if (a_destroySharedResources && !a_preserveVRIntermediateTextures && !CanAdmitVRIntermediateRetirement(transitionEpoch)) {
		if (a_destroyDLSSResources) {
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS);
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kDLSS, VRVendorRuntimeLifecyclePhase::WaitingForDrain, 0, "submit-stage retirement drain");
		}
		return VRVendorResourceResetResult::Pending;
	}

	InvalidateSubmitTemporalSnapshot();
	InvalidateFrameScopedUpscalingState();
	UnbindUpscalingResources();
	auto dlssResetResult = VRVendorResourceResetResult::Ready;
	if (a_destroyDLSSResources) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		const bool hadDLSSResources =
			streamline.HasDLSSResourcesPendingTeardown();
#endif
		const auto dlssTeardownResult = streamline.DestroyDLSSResources(a_relatchDrainEpoch);
		if (a_readinessDeferredBeforeRelease)
			*a_readinessDeferredBeforeRelease = dlssTeardownResult == Streamline::DLSSResourceTeardownResult::Pending;
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (hadDLSSResources &&
			(dlssTeardownResult == Streamline::DLSSResourceTeardownResult::Ready ||
				dlssTeardownResult ==
					Streamline::DLSSResourceTeardownResult::FailedAfterMutation)) {
			VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
				transitionEpoch,
				VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
					ProviderInvalidation,
				static_cast<uint32_t>(UpscaleMethod::kDLSS));
		}
#endif
		dlssResetResult = HandleVRDLSSResourceTeardownResult(
			dlssTeardownResult,
			0,
			"submit-stage teardown",
			"VR submit-stage DLSS resource teardown");
		if (dlssResetResult != VRVendorResourceResetResult::Ready) {
			// The applied provider and its shared intermediates remain one physical
			// contract until Streamline proves the backend idle. Retiring them on a
			// Pending poll lets presentation fallback repopulate the same slots and
			// restarts this teardown on every relatch tick.
			return dlssResetResult;
		}
	} else {
		streamline.InvalidateDLSSOptionsCache();
	}

	if (a_destroySharedResources) {
		if (a_preserveVRIntermediateTextures) {
			submitStageFoveatedCenterState = {};
			if (!submitStageNeuralStereoState.IsCycleLatched())
				submitStageNeuralStereoState = {};
			foveatedRectCache = {};
			DestroyPeripheryTAAResources();
		} else {
			DestroyFoveatedResources();
			DestroyVRIntermediateTextures();
		}
		ResetVRMenuFinalCompositeLayer();
	}
	if (!a_destroySharedResources || a_preserveVRIntermediateTextures) {
		peripheryTAAHistoryReadIndex = 0;
		peripheryTAAHistory.Reset();
	}

	submitStagePreparedFrame = std::numeric_limits<uint32_t>::max();
	submitStagePreparedGeneration = 0;
	submitStagePreparedFramePresentationOnly = false;
	submitStagePreparedFrameFoveatedRegionEncode = false;
	submitStagePreparedEyeMask = 0;
	submitStagePreparedInputProof = {};
	submitStageCurrentEyePreparedInputs = {};
	submitStageCurrentEyeSourceOwners = {};
	submitStagePreparedColorSourceOwner = nullptr;
	submitStagePreparedDepthSourceOwner = nullptr;
	submitStagePreparedMotionVectorSourceOwner = nullptr;
	submitStageVendorAdmissionCycle = 0;
	submitStageVendorAdmissionGeneration = 0;
	submitStageVendorAdmissionMethod = static_cast<uint32_t>(UpscaleMethod::kNONE);
	submitStageVendorAdmissionPresentationOnly = true;
	submitStageVendorAdmissionExactProviderReady = false;
	submitStageVendorAdmissionAuthoritativeDLSSProfile = false;
	submitStageVendorAdmissionDLSSQualityMode = 0;
	submitStageVendorAdmissionDLSSPreset = kDLSSPresetK;
	submitStageVendorAdmissionFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorAdmissionEyeMask = 0;
	submitStageHotPresentationContract = {};
	submitStageVendorOutputFrame = std::numeric_limits<uint32_t>::max();
	submitStageVendorOutputGeneration = 0;
	submitStageVendorOutputCompositorCycle = 0;
	submitStageVendorOutputPairProducerToken = 0;
	submitStageVendorOutputSourceWorldFrame =
		std::numeric_limits<uint32_t>::max();
	submitStageVendorOutputSourceTexture = nullptr;
	submitStageVendorOutputSourceOwner = nullptr;
	submitStageVendorEyeState = {};
	submitStageFoveatedCenterState = {};
	submitStageRuntimeFSRStereoState = {};
	if (!submitStageNeuralStereoState.IsCycleLatched())
		submitStageNeuralStereoState = {};
	submitStageForceFullEyeVendorFallback = false;
	ClearSubmitStageVendorResumeCooldown();
	ClearSubmitStageBoundsFallbackWatchdog();
	ClearSubmitStageFoveatedVendorRetryBackoff();
	ClearVRDLSSRapidTransitionGuard();
	submitStageMirrorFrame = std::numeric_limits<uint32_t>::max();
	submitStageMirrorEyeReady = {};
	submitStageMirrorSourceTexture = nullptr;
	submitStageFoveatedPeripheryTAAFrame = std::numeric_limits<uint32_t>::max();
	submitStageFoveatedPeripheryTAAEyeReady = {};
	vrRenderScaleResourceTrackingSyncPending.store(false, std::memory_order_release);
	historyResetTrackingInitialized = false;
	historyResetLatchedFrame = std::numeric_limits<uint32_t>::max();
	historyResetThisFrame = false;
	menuCameraMVsValid = false;
	menuCameraMVsPreparedFrame = std::numeric_limits<uint32_t>::max();
	RequestHistoryReset();
	return dlssResetResult;
}

void Upscaling::BeginVRRenderScaleInfoTransition(
	uint64_t a_epoch,
	const char* a_reason)
{
	if (!globals::game::isVR || a_epoch == 0)
		return;

	auto* state = globals::state;
	if (!state)
		return;

	uint32_t transitionStartFrame = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		if (vrRenderScaleTransitionController.transitionStartFrame != 0 &&
			vrRenderScaleTransitionController.transitionStartEpoch == a_epoch) {
			return;
		}

		transitionStartFrame = std::max(state->frameCount, 1u);
		vrRenderScaleTransitionController.transitionStartEpoch = a_epoch;
		vrRenderScaleTransitionController.transitionStartFrame = transitionStartFrame;
		++vrRenderScaleTransitionController.revision;
	}

	if (state->IsDeveloperMode()) {
		logger::debug(
			"[VRRenderScale] Transition timing started at frame {}{}{}",
			transitionStartFrame,
			a_reason && *a_reason ? ": " : "",
			a_reason && *a_reason ? a_reason : "");
	}
}

void Upscaling::CompleteVRRenderScaleInfoTransition(
	uint64_t a_expectedEpoch,
	const char* a_phase,
	bool a_active,
	UpscaleMethod a_method,
	const float2& a_displaySize,
	const float2& a_renderSize)
{
	if (!globals::game::isVR || a_expectedEpoch == 0)
		return;

	auto* state = globals::state;
	if (!state)
		return;

	uint32_t transitionStartFrame = 0;
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const auto& controller = vrRenderScaleTransitionController;
		if (controller.transitionStartFrame == 0 ||
			controller.transitionStartEpoch != a_expectedEpoch ||
			controller.targetEpoch != a_expectedEpoch ||
			controller.state != VRRenderScaleTransitionState::Active ||
			!controller.stable.valid ||
			controller.stable.transitionEpoch != a_expectedEpoch) {
			return;
		}

		transitionStartFrame = controller.transitionStartFrame;
		vrRenderScaleTransitionController.transitionStartEpoch = 0;
		vrRenderScaleTransitionController.transitionStartFrame = 0;
		++vrRenderScaleTransitionController.revision;
	}

	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	const uint32_t elapsedFrames = ElapsedFrames(transitionStartFrame, currentFrame);
	const uint32_t displayWidth = ClampPositiveDimension(a_displaySize.x);
	const uint32_t displayHeight = ClampPositiveDimension(a_displaySize.y);
	const uint32_t renderWidth = ClampPositiveDimension(a_renderSize.x);
	const uint32_t renderHeight = ClampPositiveDimension(a_renderSize.y);

	logger::debug(
		"[VRRenderScale] Stable after {} frame(s): state={} method={} render={}x{} display={}x{} quality={} phase={}",
		elapsedFrames,
		a_active ? "on" : "off",
		magic_enum::enum_name(a_method),
		renderWidth,
		renderHeight,
		displayWidth,
		displayHeight,
		GetRuntimeQualityMode(),
		a_phase && *a_phase ? a_phase : "unknown");
}

void Upscaling::ClearVRRenderScaleInfoTransition()
{
	std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
	if (vrRenderScaleTransitionController.transitionStartFrame == 0 &&
		vrRenderScaleTransitionController.transitionStartEpoch == 0) {
		return;
	}

	vrRenderScaleTransitionController.transitionStartEpoch = 0;
	vrRenderScaleTransitionController.transitionStartFrame = 0;
	++vrRenderScaleTransitionController.revision;
}

Upscaling::VRVendorResourceResetResult Upscaling::ResetVRVendorRuntimeResources(bool a_destroyDLSSResources, bool a_destroyPeripheryTAAResources, bool a_destroyFSRResources, bool a_waitForFSRIdleTeardown, bool a_fsrTeardownAlreadyReady, bool a_destroySharedResources, bool a_preserveVRIntermediateTextures, bool a_includePendingFSRReset, bool* a_readinessDeferredBeforeRelease, uint64_t a_relatchDrainEpoch)
{
	if (a_readinessDeferredBeforeRelease)
		*a_readinessDeferredBeforeRelease = false;
	if (!globals::game::isVR)
		return VRVendorResourceResetResult::Ready;

	// The SDK may own a partial context after a failed create. Keep that opaque
	// ownership untouched while an independent provider restores presentation.
	const bool retainQuarantinedFSRResources =
		fidelityFX.IsHostFSRStateQuarantined();
	const bool destroyFSRResources =
		!retainQuarantinedFSRResources &&
		(a_destroyFSRResources ||
			(a_includePendingFSRReset &&
				pendingFSRReset.load(std::memory_order_acquire)));
	if (a_destroyDLSSResources)
		RecordVRVendorRuntimeLifecycle(UpscaleMethod::kDLSS, VRVendorRuntimeLifecyclePhase::Destroying, 0, "vendor reset");
	if (destroyFSRResources)
		RecordVRVendorRuntimeLifecycle(UpscaleMethod::kFSR, VRVendorRuntimeLifecyclePhase::Destroying, 0, "vendor reset");
	const bool emitDiagLogs = ShouldEmitUpscalingDiagLogs();
	if (emitDiagLogs) {
		logger::debug(
			"[Upscaling][Diag] Reset VR vendor runtime resources destroyDLSS={} destroyPeripheryTAA={} destroyShared={} preserveFSRIntermediates={} destroyFSR={} requestedDestroyFSR={} waitForFSRIdle={} fsrTeardownReady={} pendingDLSS={} pendingFSR={} fsrResources={} fsrTeardownPending={}",
			BoolText(a_destroyDLSSResources),
			BoolText(a_destroyPeripheryTAAResources),
			BoolText(a_destroySharedResources),
			BoolText(a_preserveVRIntermediateTextures),
			BoolText(destroyFSRResources),
			BoolText(a_destroyFSRResources),
			BoolText(a_waitForFSRIdleTeardown),
			BoolText(a_fsrTeardownAlreadyReady),
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			BoolText(fidelityFX.HasFSRResources()),
			BoolText(fidelityFX.HasFSRResourcesPendingTeardown()));
	}
	auto fsrTeardownResult = FidelityFX::LifecycleResult::Ready;
	if (destroyFSRResources && !a_fsrTeardownAlreadyReady)
		fsrTeardownResult = fidelityFX.PollFSRResourceTeardownReady("VR vendor runtime FSR resource teardown",
			vrRenderScaleRelatchDrain.needsFSR ? a_relatchDrainEpoch : 0);
	if (fsrTeardownResult != FidelityFX::LifecycleResult::Ready) {
		if (a_readinessDeferredBeforeRelease)
			*a_readinessDeferredBeforeRelease = fsrTeardownResult == FidelityFX::LifecycleResult::Pending &&
			                                    !fidelityFX.IsHostFSRStateQuarantined() &&
			                                    !fidelityFX.IsRuntimeUpscalerFailureLatched();
		HandleFSRLifecycleDeviceLoss(
			fsrTeardownResult,
			"VR vendor runtime FSR resource drain");
		MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
		RecordVRVendorRuntimeLifecycle(
			UpscaleMethod::kFSR,
			fsrTeardownResult == FidelityFX::LifecycleResult::Pending ?
				VRVendorRuntimeLifecyclePhase::WaitingForDrain :
				VRVendorRuntimeLifecyclePhase::Failed,
			0,
			"vendor reset drain");
		return fsrTeardownResult == FidelityFX::LifecycleResult::Pending ?
		           VRVendorResourceResetResult::Pending :
		           VRVendorResourceResetResult::Failed;
	}

	const auto submitStageResetResult = ResetVRSubmitStageState(
		a_destroyDLSSResources,
		a_destroySharedResources,
		a_preserveVRIntermediateTextures,
		a_readinessDeferredBeforeRelease,
		vrRenderScaleRelatchDrain.needsDLSS ? a_relatchDrainEpoch : 0);
	if (submitStageResetResult != VRVendorResourceResetResult::Ready)
		return submitStageResetResult;

	if (destroyFSRResources) {
#ifdef DEVBENCH_BRIDGE_ENABLED
		const bool hadFSRResources = fidelityFX.HasFSRResources();
#endif
		const auto destroyResult = fidelityFX.DestroyFSRResources(a_waitForFSRIdleTeardown && !a_fsrTeardownAlreadyReady,
			vrRenderScaleRelatchDrain.needsFSR ? a_relatchDrainEpoch : 0);
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (hadFSRResources &&
			destroyResult == FidelityFX::LifecycleResult::Ready) {
			VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
				GetVRRenderScaleTransitionSnapshot().targetEpoch,
				VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
					ProviderInvalidation,
				static_cast<uint32_t>(UpscaleMethod::kFSR));
		}
#endif
		if (destroyResult != FidelityFX::LifecycleResult::Ready) {
			HandleFSRLifecycleDeviceLoss(
				destroyResult,
				"VR vendor runtime FSR resource teardown");
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR);
			RecordVRVendorRuntimeLifecycle(
				UpscaleMethod::kFSR,
				destroyResult == FidelityFX::LifecycleResult::Pending ?
					VRVendorRuntimeLifecyclePhase::WaitingForDrain :
					VRVendorRuntimeLifecyclePhase::Failed,
				0,
				"vendor reset teardown");
			return destroyResult == FidelityFX::LifecycleResult::Pending ?
			           VRVendorResourceResetResult::Pending :
			           VRVendorResourceResetResult::FailedAfterMutation;
		}
		ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, true);
	}

	if (a_destroySharedResources)
		DestroyCommonUpscalingTextures();
	if (a_destroyPeripheryTAAResources)
		DestroyPeripheryTAAResources();
	return VRVendorResourceResetResult::Ready;
}

Upscaling::VRVendorResourceResetResult Upscaling::RecreateVendorRuntimeResources(UpscaleMethod a_upscaleMethod, bool a_recreateTemporalResources)
{
	if (!IsVendorUpscalingMethod(a_upscaleMethod))
		return VRVendorResourceResetResult::Ready;
	const uint32_t contractGeneration =
		GetVRVendorEvaluationContractGeneration(a_upscaleMethod);
	RecordVRVendorRuntimeLifecycle(
		a_upscaleMethod,
		VRVendorRuntimeLifecyclePhase::Creating,
		contractGeneration,
		"vendor recreate");

	const bool emitDiagLogs = ShouldEmitUpscalingDiagLogs();
	if (emitDiagLogs) {
		logger::debug(
			"[Upscaling][Diag] Recreate vendor runtime resources method={} recreateTemporal={} render={}x{} display={}x{} pendingDLSS={} pendingFSR={} fsrResourcesBefore={}",
			magic_enum::enum_name(a_upscaleMethod),
			BoolText(a_recreateTemporalResources),
			ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.x),
			ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.y),
			ClampPositiveDimension(runtimeResolutionPlan.finalOutputSize.x),
			ClampPositiveDimension(runtimeResolutionPlan.finalOutputSize.y),
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			BoolText(fidelityFX.HasFSRResources()));
	}
	CreateUpscalingTextureResources(a_upscaleMethod);
	std::string commonTextureFailure;
	if (!AreCommonVendorTexturesReady(a_upscaleMethod, &commonTextureFailure)) {
		MarkVendorRuntimeResourcesDirty(a_upscaleMethod, contractGeneration);
		logger::error(
			"[Upscaling] Refusing to publish {} vendor runtime with incomplete or dimension-incompatible common textures: {}.",
			magic_enum::enum_name(a_upscaleMethod), commonTextureFailure);
		return VRVendorResourceResetResult::Failed;
	}
	auto fsrCreateResult = FidelityFX::LifecycleResult::Ready;
	if (a_recreateTemporalResources && a_upscaleMethod == UpscaleMethod::kFSR)
		fsrCreateResult = fidelityFX.CreateFSRResources();
	if (a_upscaleMethod == UpscaleMethod::kDLSS) {
		MarkVendorRuntimeResourcesReady(a_upscaleMethod, contractGeneration);
	} else if (a_upscaleMethod == UpscaleMethod::kFSR) {
		if (fsrCreateResult != FidelityFX::LifecycleResult::Ready) {
			HandleFSRLifecycleDeviceLoss(
				fsrCreateResult,
				"VR vendor runtime FSR resource recreation");
			MarkVendorRuntimeResourcesDirty(a_upscaleMethod, contractGeneration);
			RecordVRVendorRuntimeLifecycle(
				a_upscaleMethod,
				fsrCreateResult == FidelityFX::LifecycleResult::Pending ?
					VRVendorRuntimeLifecyclePhase::WaitingForDrain :
					VRVendorRuntimeLifecyclePhase::Failed,
				contractGeneration,
				"FSR recreate");
		}
	}
	if (a_upscaleMethod == UpscaleMethod::kFSR && emitDiagLogs) {
		logger::debug(
			"[Upscaling][Diag] Recreate FSR runtime resources result recreateTemporal={} fsrResourcesAfter={}",
			BoolText(a_recreateTemporalResources),
			BoolText(fidelityFX.HasFSRResources()));
	}
	return fsrCreateResult == FidelityFX::LifecycleResult::Ready ?
	           VRVendorResourceResetResult::Ready :
	       fsrCreateResult == FidelityFX::LifecycleResult::Pending ?
	           VRVendorResourceResetResult::Pending :
	           VRVendorResourceResetResult::Failed;
}

bool Upscaling::ApplyPendingVendorRuntimeReset(UpscaleMethod a_upscaleMethod, const char* a_context)
{
	if (!globals::game::isVR)
		return true;

	const bool dlssResetPending = pendingDLSSReset.load(std::memory_order_acquire);
	const bool fsrResetPending = pendingFSRReset.load(std::memory_order_acquire);
	const bool currentMethodDLSS = a_upscaleMethod == UpscaleMethod::kDLSS;
	const bool currentMethodFSR = a_upscaleMethod == UpscaleMethod::kFSR;
	const uint32_t activeContractGeneration =
		GetVRVendorEvaluationContractGeneration(a_upscaleMethod);
	const bool activeGenerationMismatch =
		activeContractGeneration != 0 &&
		((currentMethodDLSS && vrDLSSRuntimeResourceGeneration != 0 && vrDLSSRuntimeResourceGeneration != activeContractGeneration) ||
			(currentMethodFSR && vrFSRRuntimeResourceGeneration != 0 && vrFSRRuntimeResourceGeneration != activeContractGeneration));
	if (currentMethodDLSS && !dlssResetPending && !fsrResetPending &&
		!fsrResourceFailureRequestKey && !activeGenerationMismatch) {
		return true;
	}
	const uint64_t fsrResourceRequestKey =
		BuildFSRResourceLifecycleRequestKey(*this, UpscaleMethod::kFSR);
	if (fsrResourceFailureRequestKey &&
		*fsrResourceFailureRequestKey != fsrResourceRequestKey) {
		fsrResourceFailureRequestKey.reset();
	}
	const bool sameTerminalFSRRequest =
		IsSameTerminalFSRResourceRequest(*this, fsrResourceRequestKey);
	if (currentMethodFSR && sameTerminalFSRRequest)
		return false;
	const bool retainTerminalInactiveFSRResources =
		ShouldRetainInactiveFSROwnership(*this, a_upscaleMethod, sameTerminalFSRRequest);
	const auto latchTerminalFSRFailure = [&](FidelityFX::LifecycleResult a_result) {
		if (HandleFSRLifecycleDeviceLoss(
				a_result,
				"vendor runtime FSR lifecycle")) {
			return;
		}
		if (a_result == FidelityFX::LifecycleResult::Failed)
			fsrResourceFailureRequestKey = fsrResourceRequestKey;
	};
	const bool includeInactiveVendorReset = ShouldIncludeInactiveVRVendorReset(*this, a_upscaleMethod);
	const bool activeResetPending =
		activeGenerationMismatch ||
		(currentMethodDLSS && dlssResetPending) ||
		(currentMethodFSR && fsrResetPending);
	const bool inactiveResetPending =
		includeInactiveVendorReset &&
		((currentMethodDLSS && fsrResetPending && !retainTerminalInactiveFSRResources) ||
			(currentMethodFSR && dlssResetPending));
	if (!activeResetPending && !inactiveResetPending)
		return true;

	if (IsUpscalingLoadTransitionContextActive(*this)) {
		return true;
	}
	if (pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) {
		return true;
	}

	const char* context = a_context ? a_context : "";
	bool retireDLSS = false;
	bool retireFSR = false;
	bool rebuildDLSS = false;
	bool rebuildFSR = false;
	const uint32_t pendingDLSSResetContractGeneration = pendingDLSSResetGeneration.load(std::memory_order_acquire);
	const uint32_t pendingFSRResetContractGeneration = pendingFSRResetGeneration.load(std::memory_order_acquire);
	const auto areCurrentFSRResourcesCompatible = [&]() {
		if (runtimeResolutionPlan.finalOutputSize.x <= 0.0f ||
			runtimeResolutionPlan.finalOutputSize.y <= 0.0f ||
			runtimeResolutionPlan.engineRenderSize.x <= 0.0f ||
			runtimeResolutionPlan.engineRenderSize.y <= 0.0f) {
			return false;
		}

		const uint32_t displayWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(runtimeResolutionPlan.finalOutputSize.x) / 2u);
		const uint32_t displayHeight = ClampPositiveDimension(runtimeResolutionPlan.finalOutputSize.y);
		const uint32_t renderWidthPerEye = std::max<uint32_t>(1u, ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.x) / 2u);
		const uint32_t renderHeight = ClampPositiveDimension(runtimeResolutionPlan.engineRenderSize.y);
		return fidelityFX.AreFSRProviderContextsCompatible(
			renderWidthPerEye,
			renderHeight,
			displayWidthPerEye,
			displayHeight,
			2u,
			GetRuntimeFSR4Enabled());
	};

	static bool loggedVendorResetFailure = false;
	static bool loggedVendorResetDeferral = false;
	try {
		retireFSR =
			includeInactiveVendorReset &&
			!currentMethodFSR &&
			!retainTerminalInactiveFSRResources &&
			pendingFSRReset.exchange(false, std::memory_order_relaxed);
		if (retireFSR) {
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kFSR, VRVendorRuntimeLifecyclePhase::Destroying, pendingFSRResetContractGeneration, "inactive runtime retirement");
			logger::debug("[Upscaling] Retiring {}inactive FSR resources before {} runtime reset", context, magic_enum::enum_name(a_upscaleMethod));
			const auto pollResult = fidelityFX.PollFSRResourceTeardownReady("inactive FSR resource teardown before vendor runtime reset");
			if (pollResult != FidelityFX::LifecycleResult::Ready) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, pendingFSRResetContractGeneration);
				RecordVRVendorRuntimeLifecycle(
					UpscaleMethod::kFSR,
					pollResult == FidelityFX::LifecycleResult::Pending ?
						VRVendorRuntimeLifecyclePhase::WaitingForDrain :
						VRVendorRuntimeLifecyclePhase::Failed,
					pendingFSRResetContractGeneration,
					"inactive runtime retirement");
				latchTerminalFSRFailure(pollResult);
				retireFSR = false;
				if (pollResult == FidelityFX::LifecycleResult::Pending) {
					LogWarnOnceFmt(
						loggedVendorResetDeferral,
						"[Upscaling] Deferred {}runtime reset because inactive FidelityFX resources are still in use",
						context);
				} else {
					logger::error("[Upscaling] Failed to prove inactive FidelityFX resources idle before {}runtime reset", context);
				}
				return false;
			}
			UnbindUpscalingResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
			const bool hadFSRResources = fidelityFX.HasFSRResources();
#endif
			const auto destroyResult = fidelityFX.DestroyFSRResources(false);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (hadFSRResources &&
				destroyResult == FidelityFX::LifecycleResult::Ready) {
				VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
					GetVRRenderScaleTransitionSnapshot().targetEpoch,
					VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
						ProviderInvalidation,
					static_cast<uint32_t>(UpscaleMethod::kFSR));
			}
#endif
			if (destroyResult != FidelityFX::LifecycleResult::Ready) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, pendingFSRResetContractGeneration);
				RecordVRVendorRuntimeLifecycle(
					UpscaleMethod::kFSR,
					destroyResult == FidelityFX::LifecycleResult::Pending ?
						VRVendorRuntimeLifecyclePhase::WaitingForDrain :
						VRVendorRuntimeLifecyclePhase::Failed,
					pendingFSRResetContractGeneration,
					"inactive runtime teardown");
				latchTerminalFSRFailure(destroyResult);
				retireFSR = false;
				return false;
			}
			ClearVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, true);
			RequestHistoryReset();
			retireFSR = false;
		}

		retireDLSS = includeInactiveVendorReset && !currentMethodDLSS && pendingDLSSReset.exchange(false, std::memory_order_relaxed);
		if (retireDLSS) {
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kDLSS, VRVendorRuntimeLifecyclePhase::Destroying, pendingDLSSResetContractGeneration, "inactive runtime retirement");
			logger::debug("[Upscaling] Retiring {}inactive DLSS resources before {} runtime reset", context, magic_enum::enum_name(a_upscaleMethod));
			UnbindUpscalingResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
			const bool hadDLSSResources =
				streamline.HasDLSSResourcesPendingTeardown();
#endif
			const auto dlssTeardownResult = streamline.DestroyDLSSResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (hadDLSSResources &&
				(dlssTeardownResult == Streamline::DLSSResourceTeardownResult::Ready ||
					dlssTeardownResult ==
						Streamline::DLSSResourceTeardownResult::FailedAfterMutation)) {
				VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
					GetVRRenderScaleTransitionSnapshot().targetEpoch,
					VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
						ProviderInvalidation,
					static_cast<uint32_t>(UpscaleMethod::kDLSS));
			}
#endif
			const auto dlssResetResult = HandleVRDLSSResourceTeardownResult(
				dlssTeardownResult,
				pendingDLSSResetContractGeneration,
				"inactive runtime retirement",
				"inactive DLSS resource teardown before vendor runtime reset");
			if (dlssResetResult != VRVendorResourceResetResult::Ready) {
				if (dlssResetResult == VRVendorResourceResetResult::Pending) {
					LogWarnOnceFmt(
						loggedVendorResetDeferral,
						"[Upscaling] Deferred {}runtime reset because inactive Streamline resources are still in use",
						context);
				} else {
					logger::error("[Upscaling] Failed to retire {}inactive Streamline resources before runtime reset", context);
				}
				retireDLSS = false;
				return false;
			}
			pendingDLSSHistoryReset.store(false, std::memory_order_release);
			ClearVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, true);
			RequestHistoryReset();
			retireDLSS = false;
		}

		const bool pendingDLSSResetClaimed = currentMethodDLSS && pendingDLSSReset.exchange(false, std::memory_order_relaxed);
		const bool pendingFSRResetClaimed = currentMethodFSR && pendingFSRReset.exchange(false, std::memory_order_relaxed);
		rebuildDLSS = currentMethodDLSS && (activeGenerationMismatch || pendingDLSSResetClaimed);
		rebuildFSR = currentMethodFSR && (activeGenerationMismatch || pendingFSRResetClaimed);
		if (!rebuildDLSS && !rebuildFSR)
			return true;

		if (rebuildDLSS) {
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kDLSS, VRVendorRuntimeLifecyclePhase::Creating, activeContractGeneration, "runtime reset rebuild");
			logger::debug("[Upscaling] Rebuilding {}DLSS feature after VR reset", context);
			UnbindUpscalingResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
			const bool hadDLSSResources =
				streamline.HasDLSSResourcesPendingTeardown();
#endif
			const auto dlssTeardownResult = streamline.DestroyDLSSResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (hadDLSSResources &&
				(dlssTeardownResult == Streamline::DLSSResourceTeardownResult::Ready ||
					dlssTeardownResult ==
						Streamline::DLSSResourceTeardownResult::FailedAfterMutation)) {
				VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
					GetVRRenderScaleTransitionSnapshot().targetEpoch,
					VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
						ProviderInvalidation,
					static_cast<uint32_t>(UpscaleMethod::kDLSS));
			}
#endif
			const auto dlssResetResult = HandleVRDLSSResourceTeardownResult(
				dlssTeardownResult,
				activeContractGeneration,
				"runtime reset rebuild",
				"vendor runtime DLSS resource teardown");
			if (dlssResetResult != VRVendorResourceResetResult::Ready) {
				if (dlssResetResult == VRVendorResourceResetResult::Pending) {
					LogWarnOnceFmt(
						loggedVendorResetDeferral,
						"[Upscaling] Deferred rebuild of {}DLSS resources after VR reset because Streamline resources are still in use",
						context);
				} else {
					logger::error("[Upscaling] Failed to tear down {}DLSS resources for runtime rebuild", context);
				}
				rebuildDLSS = false;
				return false;
			}
			RequestHistoryReset();
			MarkVendorRuntimeResourcesReady(UpscaleMethod::kDLSS, activeContractGeneration);
			rebuildDLSS = false;
		} else if (rebuildFSR) {
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kFSR, VRVendorRuntimeLifecyclePhase::Creating, activeContractGeneration, "runtime reset rebuild");
			logger::debug("[Upscaling] Rebuilding {}FSR resources after VR reset", context);
			const auto pollResult = fidelityFX.PollFSRResourceTeardownReady("vendor runtime FSR resource teardown");
			if (pollResult != FidelityFX::LifecycleResult::Ready) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, activeContractGeneration);
				RecordVRVendorRuntimeLifecycle(
					UpscaleMethod::kFSR,
					pollResult == FidelityFX::LifecycleResult::Pending ?
						VRVendorRuntimeLifecyclePhase::WaitingForDrain :
						VRVendorRuntimeLifecyclePhase::Failed,
					activeContractGeneration,
					"runtime reset rebuild");
				latchTerminalFSRFailure(pollResult);
				if (pollResult == FidelityFX::LifecycleResult::Pending) {
					LogWarnOnceFmt(
						loggedVendorResetDeferral,
						"[Upscaling] Deferred rebuild of {}FSR resources after VR reset because FidelityFX resources are still in use",
						context);
				} else {
					logger::error("[Upscaling] Failed to prove FidelityFX resources idle before {}runtime rebuild", context);
				}
				rebuildFSR = false;
				return false;
			}
			UnbindUpscalingResources();
#ifdef DEVBENCH_BRIDGE_ENABLED
			const bool hadFSRResources = fidelityFX.HasFSRResources();
#endif
			const auto destroyResult = fidelityFX.DestroyFSRResources(false);
#ifdef DEVBENCH_BRIDGE_ENABLED
			if (hadFSRResources &&
				destroyResult == FidelityFX::LifecycleResult::Ready) {
				VRRenderScaleDevBenchBridge::RecordPhysicalMutationBoundary(
					GetVRRenderScaleTransitionSnapshot().targetEpoch,
					VRRenderScaleDevBenchBridge::PhysicalMutationBoundarySource::
						ProviderInvalidation,
					static_cast<uint32_t>(UpscaleMethod::kFSR));
			}
#endif
			if (destroyResult != FidelityFX::LifecycleResult::Ready) {
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, activeContractGeneration);
				RecordVRVendorRuntimeLifecycle(
					UpscaleMethod::kFSR,
					destroyResult == FidelityFX::LifecycleResult::Pending ?
						VRVendorRuntimeLifecyclePhase::WaitingForDrain :
						VRVendorRuntimeLifecyclePhase::Failed,
					activeContractGeneration,
					"runtime reset teardown");
				latchTerminalFSRFailure(destroyResult);
				rebuildFSR = false;
				return false;
			}
			const auto createResult = fidelityFX.CreateFSRResources();
			const bool compatibleResourcesCreated =
				createResult == FidelityFX::LifecycleResult::Ready &&
				areCurrentFSRResourcesCompatible();
			if (!compatibleResourcesCreated) {
				HandleFSRLifecycleDeviceLoss(
					createResult,
					"vendor runtime FSR resource creation");
				MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, activeContractGeneration);
				RecordVRVendorRuntimeLifecycle(
					UpscaleMethod::kFSR,
					createResult == FidelityFX::LifecycleResult::Pending ?
						VRVendorRuntimeLifecyclePhase::WaitingForDrain :
						VRVendorRuntimeLifecyclePhase::Failed,
					activeContractGeneration,
					createResult == FidelityFX::LifecycleResult::Ready ?
						"runtime reset incompatible FSR resources" :
						"runtime reset FSR create");
				if (createResult == FidelityFX::LifecycleResult::Failed ||
					createResult == FidelityFX::LifecycleResult::Ready)
					fsrResourceFailureRequestKey = fsrResourceRequestKey;
				rebuildFSR = false;
				return false;
			}
			RequestHistoryReset();
			MarkVendorRuntimeResourcesReady(UpscaleMethod::kFSR, activeContractGeneration);
			rebuildFSR = false;
		}
	} catch (const std::exception& e) {
		if (rebuildDLSS)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, activeContractGeneration);
		else if (retireDLSS)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, pendingDLSSResetContractGeneration);
		if (rebuildFSR)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, activeContractGeneration);
		else if (retireFSR)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, pendingFSRResetContractGeneration);
		if (rebuildDLSS || retireDLSS)
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kDLSS, VRVendorRuntimeLifecyclePhase::Failed, rebuildDLSS ? activeContractGeneration : pendingDLSSResetContractGeneration, "runtime reset exception");
		if (rebuildFSR || retireFSR)
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kFSR, VRVendorRuntimeLifecyclePhase::Failed, rebuildFSR ? activeContractGeneration : pendingFSRResetContractGeneration, "runtime reset exception");
		if (rebuildFSR || retireFSR)
			fsrResourceFailureRequestKey = fsrResourceRequestKey;
		MarkSubmitStageDeviceLostIfNeeded(e, "vendor runtime reset");
		LogWarnOnceFmt(
			loggedVendorResetFailure,
			"[Upscaling] Failed to rebuild {}{} resources after VR reset: {}",
			context,
			magic_enum::enum_name(a_upscaleMethod),
			e.what());
		return false;
	} catch (...) {
		if (rebuildDLSS)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, activeContractGeneration);
		else if (retireDLSS)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kDLSS, pendingDLSSResetContractGeneration);
		if (rebuildFSR)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, activeContractGeneration);
		else if (retireFSR)
			MarkVendorRuntimeResourcesDirty(UpscaleMethod::kFSR, pendingFSRResetContractGeneration);
		if (rebuildDLSS || retireDLSS)
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kDLSS, VRVendorRuntimeLifecyclePhase::Failed, rebuildDLSS ? activeContractGeneration : pendingDLSSResetContractGeneration, "runtime reset exception");
		if (rebuildFSR || retireFSR)
			RecordVRVendorRuntimeLifecycle(UpscaleMethod::kFSR, VRVendorRuntimeLifecyclePhase::Failed, rebuildFSR ? activeContractGeneration : pendingFSRResetContractGeneration, "runtime reset exception");
		if (rebuildFSR || retireFSR)
			fsrResourceFailureRequestKey = fsrResourceRequestKey;
		MarkSubmitStageDeviceLostIfDeviceRemoved("vendor runtime reset");
		LogWarnOnceFmt(
			loggedVendorResetFailure,
			"[Upscaling] Failed to rebuild {}{} resources after VR reset",
			context,
			magic_enum::enum_name(a_upscaleMethod));
		return false;
	}

	return true;
}

void Upscaling::RequestVRSubmitStageHistoryReset()
{
	if (!globals::game::isVR)
		return;

	RequestHistoryReset();
}

bool Upscaling::TryRetainFSRForCompletedSaveLoad(
	UpscaleMethod a_upscaleMethod, uint64_t a_recoveryEpoch)
{
	auto* state = globals::state;
	if (a_upscaleMethod != UpscaleMethod::kFSR || a_recoveryEpoch == 0 || !state ||
		!state->IsEngineSaveLoadKnownIdle() || state->pendingPostLoadRuntimeReset ||
		IsMainMenuContextActive() || IsLoadingMenuContextActive() ||
		IsNonLoadingVRMenuPresentationContextActive() ||
		HasPendingVRUpscalingTransition() || perfMode.HasRestartRequiredChange() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire) != 0 ||
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire) != 0 ||
		submitStageVendorResumeFrame.load(std::memory_order_acquire) != 0 ||
		IsSubmitStageDeviceLost() || HasPendingVRVendorRuntimeReset(*this, a_upscaleMethod) ||
		HasPendingVRIntermediateTextureCleanup() || IsVRFpsStabilizerSyncActive()) {
		return false;
	}

	std::unique_lock loadingGateLock(g_vrLoadingMenuGateReconciliationMutex, std::defer_lock);
	std::unique_lock loadingSerialLock(g_vrLoadingTransitionSerialMutex, std::defer_lock);
	std::lock(loadingGateLock, loadingSerialLock);
	const ScopedVRLoadingSerialReadOwner loadingSerialReadOwner(loadingSerialLock);
	const auto loadSerial = g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	const auto closeFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_relaxed);
	const auto transition = GetVRRenderScaleTransitionSnapshot();
	const auto& recovery = transition.postLoadRecovery;
	const auto holdState = static_cast<VRPostLoadCompositorHoldState>(
		vrPostLoadCompositorHoldState.load(std::memory_order_acquire));
	if (!VRVendorRelatchPolicy::HasRetainedSaveLoadDestination({
			.loadingSerial = loadSerial,
			.recoveryLoadingSerial = recovery.loadingSerial,
			.holdLoadingSerial = vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire),
			.closeFrame = closeFrame,
			.recoveryStartFrame = recovery.startFrame,
			.completedWorldFrame = state->lastCompletedWorldRenderFrame,
			.currentFrame = state->frameCount,
			.loadingOpen = g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
	                       IsLoadingMenuContextActive(),
			.inGameLoadHold = (holdState == VRPostLoadCompositorHoldState::Armed ||
								  holdState == VRPostLoadCompositorHoldState::Holding) &&
	                          vrPostLoadCompositorHoldLoadingMenuClosed.load(std::memory_order_acquire) &&
	                          static_cast<VRPostLoadCompositorHoldRoute>(
								  vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire)) ==
	                              VRPostLoadCompositorHoldRoute::InGameLoad,
		}) ||
		!recovery.active || recovery.recoveryEpoch != a_recoveryEpoch ||
		recovery.engineTargetCreateEntered ||
		transition.state != VRRenderScaleTransitionState::Active) {
		return false;
	}

	const auto boot = perfMode.GetBootSnapshot();
	const auto& applied = transition.applied;
	const auto& stable = transition.stable;
	if (GetConfiguredUpscaleMethodForTransition() != a_upscaleMethod ||
		!IsRenderScaleModeRequested() || !GetVRRenderScaleModeRequested() ||
		GetEffectiveUpscalingQualityMode() != boot.qualityMode ||
		applied.fsr4RuntimeEnabled != settings.fsr4RuntimeEnable ||
		stable.transitionEpoch != applied.transitionEpoch ||
		!IsVRRenderScaleAppliedVendorContractExact(transition, boot, a_upscaleMethod) ||
		!HasTruthfulStableVRVendorResources(stable) ||
		!IsVRRenderScalePhysicalContractConverged(a_upscaleMethod, boot.qualityMode) ||
		!CanDispatchExistingVRVendorEvaluation(a_upscaleMethod)) {
		return false;
	}

	// Evaluation uses the existing provider. The compositor hold still owns
	// release and requires fresh, exact stereo outputs. Keep the game-entry
	// lifecycle work gate while the save/load mutation grace remains active.
	RequestHistoryReset();
	g_vrDeferredPostLoadFSRReset = {};
	postLoadRuntimeResetPending.store(false, std::memory_order_release);
	g_vrRetainedPostLoadPresentationSerial.store(loadSerial, std::memory_order_relaxed);
	g_vrRetainedPostLoadPresentationCloseFrame.store(closeFrame, std::memory_order_release);
	logger::info(
		"[VRRenderScale][PostLoad] Retained FSR provider after save load serial={} recoveryEpoch={} generation={} worldFrame={} frame={}",
		loadSerial, a_recoveryEpoch, boot.generation, state->lastCompletedWorldRenderFrame, state->frameCount);
	return true;
}

bool Upscaling::ApplyPendingPostLoadRuntimeReset(UpscaleMethod a_upscaleMethod)
{
	if (!postLoadRuntimeResetPending.load(std::memory_order_acquire))
		return true;
	const std::scoped_lock queueLock(
		perfModeRenderTargetRecreateQueueMutex);
	if (!postLoadRuntimeResetPending.load(std::memory_order_acquire))
		return true;
	if (ShouldDeferVRRenderScalePresentationSuccessor()) {
		DeferVRRenderScalePresentationRelatch(true);
		postLoadRuntimeResetPending.store(false, std::memory_order_release);
		return true;
	}

	const uint64_t recoveryEpoch = pendingPostLoadRuntimeResetEpoch.load(std::memory_order_acquire);

	auto* state = globals::state;
	if (TryRetainFSRForCompletedSaveLoad(a_upscaleMethod, recoveryEpoch)) {
		CompleteVRRenderScalePostLoadRecovery(recoveryEpoch, 0);
		return true;
	}
	if (IsSaveLoadMutationContextActive(state))
		return true;

	const auto deferredClose = std::exchange(g_vrDeferredPostLoadFSRReset, {});
	if (deferredClose.serial != 0) {
		const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
		if (deferredClose.Matches(
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed),
				g_vrLoadingTransitionCloseFrame.load(std::memory_order_relaxed),
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))) {
			QueueVendorRuntimeResetAfterLoadingMenu(*this);
		}
	}

	const bool renderScalePostLoadResetRelevant = IsVRRenderScalePostLoadResetRelevant(*this, a_upscaleMethod);
	const auto relatchMethod = GetConfiguredUpscaleMethodForTransition();

	if (!postLoadRuntimeResetPending.exchange(false, std::memory_order_acq_rel))
		return true;

	if (!globals::game::isVR) {
		ClearVRVendorWorkGates("flat-mode post-load recovery");
		return true;
	}

	if (!renderScalePostLoadResetRelevant) {
		CompleteVRRenderScalePostLoadRecovery(recoveryEpoch, 0);
		return true;
	}

	if (!IsVRFpsStabilizerDoorHandoffPending(*this))
		PrepareVRRenderScalePostLoadRecovery(recoveryEpoch);

	// Never destroy the active vendor/common resources from Main_PostProcessing:
	// Skyrim has already rendered the world into this frame by then, so a reset
	// here exposes the partially cleared eye texture to OpenVR. The serialized
	// physical relatch runs at the established frame-safe mutation point. The
	// LoadingMenu close owns any required vendor dirtiness; if the physical
	// profile and resources already match, the relatch remains a true no-op.
	const auto preResetBootSnapshot = perfMode.GetBootSnapshot();
	RequestPerfModeRenderTargetRecreate(
		"post-load runtime recovery",
		VRUpscalingTransitionOrigin::RecoveryRelatch,
		&preResetBootSnapshot);
	if (recoveryEpoch != 0 &&
		pendingPostLoadRuntimeResetEpoch.load(std::memory_order_acquire) != recoveryEpoch) {
		// A higher-priority CSX-menu request accepted the physical transaction and
		// deliberately superseded this recovery owner. Its ordinary relatch gates
		// now own progress; do not resurrect the completed post-load reset.
		return true;
	}

	const bool recoveryOwnedByRelatch =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) &&
		pendingPerfModeRenderTargetRecreateRecoveryEpoch.load(std::memory_order_acquire) == recoveryEpoch;
	if (!recoveryOwnedByRelatch) {
		// Fail closed without exposing an in-frame teardown. Open Composite owns
		// presentation when blocked; otherwise retry until the relatch can accept
		// the recovery epoch.
		if (IsOpenCompositeUpscalingBlocked()) {
			CompleteVRRenderScalePostLoadRecovery(recoveryEpoch, 0);
			return true;
		}

		postLoadRuntimeResetPending.store(true, std::memory_order_release);
		if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[Upscaling][Diag] VR post-load runtime recovery waiting for the protected relatch to accept epoch {}",
				recoveryEpoch);
		}
		return false;
	}

	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[Upscaling][Diag] Transferred VR post-load runtime recovery to protected relatch method={} relatchMethod={} recoveryEpoch={} frame={} pendingDLSS={} pendingFSR={} fsrResources={}",
			magic_enum::enum_name(a_upscaleMethod),
			magic_enum::enum_name(relatchMethod),
			recoveryEpoch,
			state ? state->frameCount : 0u,
			BoolText(pendingDLSSReset.load(std::memory_order_acquire)),
			BoolText(pendingFSRReset.load(std::memory_order_acquire)),
			BoolText(fidelityFX.HasFSRResources()));
	}
	// The protected relatch now owns the recovery epoch. Game-entry ownership is
	// released only by destination convergence; an older recovery completion may
	// never bulk-clear a newer rapid-load owner.
	return true;
}

bool Upscaling::ShouldReuseOrdinarySaveResources() const
{
	return globals::game::isVR && globals::state && IsVRRenderScaleModeLatched() &&
	       globals::state->GetOrdinarySaveRenderRecoveryToken() != 0;
}

std::optional<VROrdinarySaveRecovery::Identity> Upscaling::GetOrdinarySavePresentationIdentity() const
{
	auto* state = globals::state;
	if (!ShouldReuseOrdinarySaveResources() || state->pendingPostLoadRuntimeReset ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		ShouldDeferVRVendorLifecycleMutation() || HasPendingVRUpscalingTransition() ||
		IsNonLoadingVRMenuPresentationContextActive() || IsLoadingMenuContextActive() ||
		IsVRLoadingSubmitProtectionContextActive(*this, state)) {
		return std::nullopt;
	}
	const auto method = GetRuntimeUpscaleMethod();
	if (HasPendingVRVendorRuntimeReset(*this, method) || IsSubmitStageDeviceLost() ||
		!IsVendorRuntimeReadyForActiveContract(method) || !IsCommonVendorResourceContractCurrent(method) ||
		!IsVRRenderScalePhysicalContractConverged(method, GetRuntimeQualityMode())) {
		return std::nullopt;
	}
	const auto token = state->GetOrdinarySaveRenderRecoveryToken();
	const auto generation = GetActiveVRRenderScaleContractGeneration();
	return VROrdinarySaveRecovery::Identity{
		token, BuildResourceCheckStableKey(*this, method), generation, static_cast<uint32_t>(method),
		commonVendorResourceGeneration, vrIntermediateTextureGeneration
	};
}

bool Upscaling::CanResumeOrdinarySavePresentation() const
{
	const auto identity = GetOrdinarySavePresentationIdentity();
	if (!identity)
		return false;
	const auto cycle = submitTemporalCompositorCycle.load(std::memory_order_acquire);
	std::lock_guard lock(ordinarySaveRecoveryMutex);
	return ordinarySaveRecovery.CanResume(*identity, globals::state->lastCompletedWorldRenderFrame, cycle);
}

void Upscaling::ObserveOrdinarySavePresentation(uint32_t a_frame, uint64_t a_cycle, uint32_t a_eye,
	const VRSubmitInputFreshnessPolicy::SubmitBoundaryIdentity& a_boundary,
	const VROrdinarySaveRecovery::Identity& a_identity, bool a_inputsReady)
{
	auto* state = globals::state;
	const auto currentIdentity = a_inputsReady ? GetOrdinarySavePresentationIdentity() : std::nullopt;
	const bool ready = currentIdentity && *currentIdentity == a_identity &&
	                   state->lastWorldRenderFrame == a_frame && state->lastCompletedWorldRenderFrame == a_frame;
	std::lock_guard lock(ordinarySaveRecoveryMutex);
	const auto previousQualifiedFrame = ordinarySaveRecovery.qualifiedFrame;
	ordinarySaveRecovery.Observe(a_identity, a_frame, a_cycle, a_eye, a_boundary, ready);
	if (!previousQualifiedFrame && ordinarySaveRecovery.qualifiedFrame) {
		logger::debug("[Upscaling] Ordinary save {} qualified stereo recovery at frame {}; persistence remains guarded.",
			a_identity.saveToken, a_frame);
	}
}

bool Upscaling::ShouldDeferVRVendorLifecycleMutation() const
{
	if (!globals::game::isVR)
		return false;
	if (vrRenderScaleRelatchDrainEpoch.load(std::memory_order_acquire) != 0 && !g_vrRelatchFrameBoundaryActive)
		return true;

	const uint32_t gateSources = VRVendorRelatchPolicy::GetStateMask(
		vrVendorWorkGateState.load(std::memory_order_acquire));
	const bool postLoadResetPendingNow =
		postLoadRuntimeResetPending.load(std::memory_order_acquire);
	const bool relatchQueued =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire);
	const bool relatchFramePending =
		pendingPerfModeRenderTargetRecreateFrame.load(std::memory_order_acquire) != 0;
	const bool relatchPostLoadSettle =
		pendingPerfModeRenderTargetRecreatePostLoadSettle.load(std::memory_order_acquire);
	const bool relatchInProgress =
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire);
	if (!VRVendorRelatchPolicy::HasAny(gateSources) &&
		!postLoadResetPendingNow &&
		!relatchQueued &&
		!relatchFramePending &&
		!relatchPostLoadSettle &&
		!relatchInProgress) {
		return false;
	}
	if (!IsVRVendorLifecycleGateRelevant())
		return false;

	return !VRVendorRelatchPolicy::CanMutateVendorLifecycle({
		.isVR = true,
		.gateSources = gateSources,
		.postLoadResetPending = postLoadResetPendingNow,
		.relatchPending = relatchQueued || relatchFramePending || relatchPostLoadSettle,
		.relatchInProgress = relatchInProgress,
	});
}
