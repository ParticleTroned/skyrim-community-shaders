#include "Features/Upscaling/VRVendorRelatchPolicy.h"

#include <atomic>
#include <cstdint>
#include <limits>
#include <semaphore>
#include <thread>

namespace
{
	using namespace VRVendorRelatchPolicy;

	constexpr bool CoversSameFrameNativeResolutionOwnership()
	{
		constexpr auto frame = 22066u;
		constexpr NativeResolutionPlanKey noNative{};
		constexpr NativeResolutionPlanKey published{ 4, 5, 2048, 2160 };
		auto cached = noNative;
		if (!CanReuseRuntimeResolutionPlan(frame, frame, cached, noNative) ||
			CanReuseRuntimeResolutionPlan(frame, frame, cached, published))
			return false;

		cached = published;
		auto changed = published;
		++changed.generation;
		if (!CanReuseRuntimeResolutionPlan(frame, frame, cached, published) ||
			CanReuseRuntimeResolutionPlan(frame, frame, cached, changed) ||
			CanReuseRuntimeResolutionPlan(frame, frame, cached, noNative))
			return false;

		cached = noNative;
		return CanReuseRuntimeResolutionPlan(frame, frame, cached, noNative) &&
		       !CanReuseRuntimeResolutionPlan(frame, frame + 1, cached, noNative) &&
		       !CanReuseRuntimeResolutionPlan(UINT32_MAX, UINT32_MAX, cached, noNative);
	}
	static_assert(CoversSameFrameNativeResolutionOwnership());

	constexpr WorldResolutionPlanWitness renderedWorld{ 19, { 4, 5, 2048, 2160 } };
	static_assert(renderedWorld.Matches(19, { 4, 5, 2048, 2160 }));
	static_assert(!renderedWorld.Matches(19, { 4, 6, 2048, 2160 }));
	static_assert(!renderedWorld.Matches(20, { 4, 5, 2048, 2160 }));
	static_assert(!WorldResolutionPlanWitness{}.Matches(UINT32_MAX, {}));

	constexpr LoadingMenuClose loadingClose{ 7, 100 };
	static_assert(loadingClose.Matches(7, 100, false));
	static_assert(!loadingClose.Matches(7, 101, false));
	static_assert(!loadingClose.Matches(8, 100, false));
	static_assert(!loadingClose.Matches(7, 100, true));
	static_assert(!LoadingMenuClose{}.Matches(0, 0, false));

	constexpr bool CoversDelayedCloseAfterStabilizerSyncCancellation()
	{
		constexpr LoadingMenuClose oldClose{ 7, 100 };
		constexpr LoadingMenuClose newClose{ 8, 150 };
		std::uint32_t queuedFrame = oldClose.frame;
		// The new open clears the pending sync before the old callback resumes.
		queuedFrame = 0;
		if (oldClose.Matches(newClose.serial, 0, true))
			queuedFrame = oldClose.frame;
		if (oldClose.Matches(newClose.serial, newClose.frame, false) || queuedFrame != 0)
			return false;
		if (newClose.Matches(newClose.serial, newClose.frame, false))
			queuedFrame = newClose.frame;
		return queuedFrame == newClose.frame;
	}
	static_assert(CoversDelayedCloseAfterStabilizerSyncCancellation());

	constexpr LoadingMenuClose startupSync{};
	static_assert(MatchesStabilizerSyncDiscovery(startupSync, 0, startupSync, 0, false));
	static_assert(!MatchesStabilizerSyncDiscovery(startupSync, 0, startupSync, 1, false));
	static_assert(!MatchesStabilizerSyncDiscovery(startupSync, 0, { 1, 0 }, 1, true));
	static_assert(MatchesStabilizerSyncDiscovery(loadingClose, 9, loadingClose, 9, false));
	static_assert(!MatchesStabilizerSyncDiscovery(loadingClose, 9, { 8, 0 }, 10, true));
	static_assert(!MatchesStabilizerSyncDiscovery(loadingClose, 9, { 8, 150 }, 11, false));
	static_assert(!MatchesStabilizerSyncDiscovery(loadingClose, 9, { 7, 101 }, 9, false));
	static_assert(!MatchesStabilizerSyncDiscovery(loadingClose, 9, loadingClose, 9, true));

	constexpr bool CoversSupersededStabilizerDestinationObservation()
	{
		constexpr StabilizerSyncOwner oldOwner{ { 7, 100 }, 9 };
		constexpr StabilizerSyncOwner nextOwner{ { 8, 150 }, 11 };
		constexpr std::uint32_t sameDestinationCell = 0x42;
		std::uint32_t observedCell = 0;
		std::uint32_t observedWorldFrame = 0;
		const auto publish = [&](StabilizerSyncOwner owner, std::uint32_t frame) {
			if (MatchesStabilizerSyncDiscovery(owner.close, owner.edge, nextOwner.close, nextOwner.edge, false) &&
				observedCell != sameDestinationCell) {
				observedWorldFrame = frame;
				observedCell = sameDestinationCell;
			}
		};

		// The newer open clears observation state before the old sampler resumes.
		publish(oldOwner, 110);
		if (observedCell != 0 || observedWorldFrame != 0)
			return false;

		publish(nextOwner, 151);
		const auto ready = [&](std::uint32_t worldFrame) {
			return IsStabilizerDestinationSyncReady({
				.completedWorldFrameAfterClose = worldFrame > nextOwner.close.frame,
				.sourceCellKnown = true,
				.currentCellKnown = true,
				.destinationCellChanged = true,
				.completedWorldFrameAfterDestinationObservation = worldFrame > observedWorldFrame,
			});
		};
		return observedCell == sameDestinationCell && observedWorldFrame == 151 &&
		       !ready(151) && ready(152);
	}
	static_assert(CoversSupersededStabilizerDestinationObservation());

	constexpr bool CoversStaleStabilizerConsumer()
	{
		constexpr StabilizerSyncOwner first{ { 12, 400 }, 20 };
		constexpr StabilizerSyncOwner second{ { 13, 400 }, 22 };
		constexpr StabilizerSyncOwner nextOpen{ { 13, 0 }, 21 };
		return CanClaimStabilizerSync(first, first, first, first, false) &&
		       !CanClaimStabilizerSync(first, first, first, nextOpen, true) &&
		       !CanClaimStabilizerSync(first, first, second, second, false) &&
		       !CanClaimStabilizerSync(second, first, second, second, false) &&
		       CanClaimStabilizerSync(second, second, second, second, false);
	}
	static_assert(CoversStaleStabilizerConsumer());

	constexpr bool CoversStabilizerSyncDisposition()
	{
		constexpr StabilizerSyncOwner owner{ { 12, 400 }, 20 };
		return CanClaimStabilizerSync(owner, owner, owner, owner, false) &&
		       SelectStabilizerSyncOutcome(true, false, false) == StabilizerSyncOutcome::Refused &&
		       SelectStabilizerSyncOutcome(true, true, false) == StabilizerSyncOutcome::Resolved &&
		       SelectStabilizerSyncOutcome(true, false, true) == StabilizerSyncOutcome::Resolved &&
		       SelectStabilizerSyncOutcome(false, false, false) == StabilizerSyncOutcome::NoProfile;
	}
	static_assert(CoversStabilizerSyncDisposition());

	constexpr bool CoversRetainedSaveLoadThenCellTransition()
	{
		constexpr std::uint64_t loadSerial = 7;
		constexpr std::uint32_t saveLoadClose = 100;
		constexpr std::uint32_t nextCellClose = 150;
		return IsRetainedSaveLoadTail(loadSerial, saveLoadClose, loadSerial, saveLoadClose, false) &&
		       !IsRetainedSaveLoadTail(loadSerial, saveLoadClose, loadSerial, nextCellClose, false) &&
		       !IsRetainedSaveLoadTail(loadSerial, saveLoadClose, loadSerial + 1, nextCellClose, false) &&
		       !IsRetainedSaveLoadTail(loadSerial, saveLoadClose, loadSerial, saveLoadClose, true);
	}
	static_assert(CoversRetainedSaveLoadThenCellTransition());

	constexpr bool CoversRetainedSaveLoadDestination()
	{
		const RetainedSaveLoadDestination matched{ 7, 7, 7, 100, 101, 102, 103, false, true };
		auto candidate = matched;
		candidate.recoveryLoadingSerial = 6;
		if (HasRetainedSaveLoadDestination(candidate))
			return false;
		candidate = matched;
		candidate.holdLoadingSerial = 8;
		if (HasRetainedSaveLoadDestination(candidate))
			return false;
		candidate = matched;
		candidate.completedWorldFrame = 100;
		if (HasRetainedSaveLoadDestination(candidate))
			return false;
		candidate = matched;
		candidate.completedWorldFrame = 101;
		if (HasRetainedSaveLoadDestination(candidate))
			return false;
		candidate = matched;
		candidate.completedWorldFrame = 104;
		if (HasRetainedSaveLoadDestination(candidate))
			return false;
		candidate = matched;
		candidate.loadingOpen = true;
		if (HasRetainedSaveLoadDestination(candidate))
			return false;
		candidate = matched;
		candidate.inGameLoadHold = false;
		return !HasRetainedSaveLoadDestination(candidate) &&
		       HasRetainedSaveLoadDestination(matched);
	}
	static_assert(CoversRetainedSaveLoadDestination());
	static_assert(IsRetainableSaveLoadRoute(true, false));
	static_assert(IsRetainableSaveLoadRoute(false, true));
	static_assert(!IsRetainableSaveLoadRoute(false, false));

	constexpr bool CoversPreLoadReadiness()
	{
		constexpr PreLoadReadiness ready{ true, true, true, true, true, false, 0 };
		if (!ShouldRequestPreLoadReadiness(ready))
			return false;
		for (auto field : { &PreLoadReadiness::outsideWorld, &PreLoadReadiness::fsrConfigured,
				 &PreLoadReadiness::renderScaleActive, &PreLoadReadiness::controllerIdle,
				 &PreLoadReadiness::applyAllowed, &PreLoadReadiness::stabilizerSyncActive }) {
			auto state = ready;
			state.*field = !(state.*field);
			if (ShouldRequestPreLoadReadiness(state))
				return false;
		}
		auto state = ready;
		state.requestsMade = kPreLoadReadinessMaxRequests - 1;
		if (!ShouldRequestPreLoadReadiness(state))
			return false;
		state.requestsMade = kPreLoadReadinessMaxRequests;
		return !ShouldRequestPreLoadReadiness(state) && !ShouldRequestPreLoadReadiness({});
	}
	static_assert(CoversPreLoadReadiness());

	static_assert(!ShouldDeferPresentationSuccessor(0, 0, false));
	static_assert(ShouldDeferPresentationSuccessor(7, 0, false));
	static_assert(!ShouldDeferPresentationSuccessor(7, 7, false));
	static_assert(!ShouldDeferPresentationSuccessor(7, 0, true));
	static_assert(ShouldDeferPresentationSuccessor(7, 7, false, PresentationRecoveryStage::NativeFallback));
	static_assert(ShouldDeferPresentationSuccessor(7, 7, false, PresentationRecoveryStage::Quarantined));
	static_assert(!IsPostMutationAttemptConsumed(PresentationRecoveryStage::NativeFallback, 8, 8, true, false));
	static_assert(IsPostMutationAttemptConsumed(PresentationRecoveryStage::NativeFallback, 8, 8, false, true));
	static_assert(IsPostMutationAttemptConsumed(PresentationRecoveryStage::NativeFallback, 7, 8, false, false));
	static_assert(IsPostMutationAttemptConsumed(PresentationRecoveryStage::NativeFallback, 0, 0, false, false));
	static_assert(IsPostMutationAttemptConsumed(PresentationRecoveryStage::Quarantined, 8, 8, false, false));

	constexpr bool CoversPhysicalRelatchFrameAdmission()
	{
		if (CanAttemptPhysicalRelatchThisFrame(0, 0, 1) ||
			CanAttemptPhysicalRelatchThisFrame(0, 1, 0)) {
			return false;
		}
		if (!CanAttemptPhysicalRelatchThisFrame(0, 1, 1))
			return false;
		if (CanAttemptPhysicalRelatchThisFrame(10, 1, 10))
			return false;
		if (!CanAttemptPhysicalRelatchThisFrame(10, 1, 11))
			return false;
		if (CanAttemptPhysicalRelatchThisFrame(10, 2, 10))
			return false;
		return true;
	}

	constexpr bool CoversConsumedEmergencyRecoveryAdmission()
	{
		return CanServiceQueuedPostMutationRecovery(false, false) &&
		       CanServiceQueuedPostMutationRecovery(false, true) &&
		       CanServiceQueuedPostMutationRecovery(true, false) &&
		       !CanServiceQueuedPostMutationRecovery(true, true);
	}

	constexpr bool CoversPresentationStabilizationSelection()
	{
		const auto fixedVendor = SelectPresentationStabilization(
			{ false, true, false, false });
		const auto scaledVendor = SelectPresentationStabilization(
			{ true, true, false, false });
		const auto deferredNative = SelectPresentationStabilization(
			{ false, false, true, false });
		const auto guardedNative = SelectPresentationStabilization(
			{ false, false, false, true });
		const auto stableNative = SelectPresentationStabilization(
			{ false, false, false, false });
		return !fixedVendor.vendorSubmitStage &&
		       fixedVendor.nativePresentation &&
		       fixedVendor.RequiresProof() &&
		       scaledVendor.vendorSubmitStage &&
		       !scaledVendor.nativePresentation &&
		       scaledVendor.RequiresProof() &&
		       !deferredNative.vendorSubmitStage &&
		       deferredNative.nativePresentation &&
		       !guardedNative.vendorSubmitStage &&
		       guardedNative.nativePresentation &&
		       !stableNative.RequiresProof();
	}

	constexpr bool CoversWorkGateMasks()
	{
		if (ToMask(WorkGateSource::None) != 0u ||
			ToMask(WorkGateSource::ProcessStartup) != (1u << 0) ||
			ToMask(WorkGateSource::MainMenu) != (1u << 1) ||
			ToMask(WorkGateSource::LoadingMenu) != (1u << 2) ||
			ToMask(WorkGateSource::PreLoadGame) != (1u << 3) ||
			ToMask(WorkGateSource::GameLoadNotification) != (1u << 4)) {
			return false;
		}

		constexpr WorkGateMask expectedGameEntrySources =
			ToMask(WorkGateSource::ProcessStartup) |
			ToMask(WorkGateSource::MainMenu) |
			ToMask(WorkGateSource::PreLoadGame) |
			ToMask(WorkGateSource::GameLoadNotification);
		if (kNoWorkGateSources != 0u ||
			kGameEntryWorkGateSources != expectedGameEntrySources ||
			kAllWorkGateSources != (expectedGameEntrySources | ToMask(WorkGateSource::LoadingMenu)) ||
			HasSource(kGameEntryWorkGateSources, WorkGateSource::LoadingMenu)) {
			return false;
		}

		for (WorkGateMask sources = 0; sources <= kAllWorkGateSources; ++sources) {
			if (HasAny(sources) != (sources != 0u) ||
				AcquireSource(sources, WorkGateSource::None) != sources ||
				ReleaseSource(sources, WorkGateSource::None) != sources ||
				HasSource(sources, WorkGateSource::None)) {
				return false;
			}

			for (std::uint32_t bit = 0; bit < 5; ++bit) {
				const auto source = static_cast<WorkGateSource>(1u << bit);
				const WorkGateMask sourceMask = ToMask(source);
				const WorkGateMask acquired = AcquireSource(sources, source);
				const WorkGateMask released = ReleaseSource(sources, source);
				if (HasSource(sources, source) != ((sources & sourceMask) != 0u) ||
					acquired != (sources | sourceMask) ||
					released != (sources & ~sourceMask) ||
					AcquireSource(acquired, source) != acquired ||
					ReleaseSource(released, source) != released) {
					return false;
				}
			}

			for (WorkGateMask candidates = 0; candidates <= kAllWorkGateSources; ++candidates) {
				if (HasAny(sources, candidates) != ((sources & candidates) != 0u)) {
					return false;
				}
			}
		}

		return true;
	}

	constexpr bool CoversWorkGateState()
	{
		constexpr WorkGateMask firstMask = ToMask(WorkGateSource::LoadingMenu);
		constexpr WorkGateState first = AdvanceState(0, firstMask);
		if (GetStateMask(first) != firstMask || GetStateEpoch(first) != 1u)
			return false;

		// Re-acquiring the same source advances ownership even though its bit is
		// unchanged, so convergence from the older epoch cannot clear it.
		constexpr WorkGateState reacquired = AdvanceState(first, firstMask);
		if (GetStateMask(reacquired) != firstMask || GetStateEpoch(reacquired) != 2u)
			return false;

		constexpr WorkGateMask secondMask =
			firstMask | ToMask(WorkGateSource::GameLoadNotification);
		constexpr WorkGateState second = AdvanceState(reacquired, secondMask);
		if (GetStateMask(second) != secondMask || GetStateEpoch(second) != 3u)
			return false;

		constexpr WorkGateState wrapped =
			(static_cast<WorkGateState>(std::numeric_limits<std::uint32_t>::max()) << kWorkGateStateMaskBits) |
			firstMask;
		constexpr WorkGateState afterWrap = AdvanceState(wrapped, secondMask);
		return GetStateMask(afterWrap) == secondMask && GetStateEpoch(afterWrap) == 0u;
	}

	constexpr bool CoversGameEntryConvergence()
	{
		constexpr GameEntryConvergence ready{
			.hasGateOwner = true,
			.completedWorldFrame = true,
		};
		auto queuedRelatch = ready;
		queuedRelatch.relatchPending = true;
		auto queuedProfileTransition = ready;
		queuedProfileTransition.profileTransitionPending = true;
		if (!CanReleaseGameEntryVendorGate(queuedRelatch) ||
			!CanReleaseGameEntryVendorGate(queuedProfileTransition)) {
			return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 9); ++bits) {
			const GameEntryConvergence state{
				.hasGateOwner = (bits & (1u << 0)) != 0,
				.mainMenuActive = (bits & (1u << 1)) != 0,
				.loadingPresentationActive = (bits & (1u << 2)) != 0,
				.raceSexPresentationActive = (bits & (1u << 3)) != 0,
				.saveLoadProtectionActive = (bits & (1u << 4)) != 0,
				.completedWorldFrame = (bits & (1u << 5)) != 0,
				.recoveryPending = (bits & (1u << 6)) != 0,
				.relatchPending = (bits & (1u << 7)) != 0,
				.profileTransitionPending = (bits & (1u << 8)) != 0,
			};
			const bool expected =
				state.hasGateOwner &&
				!state.mainMenuActive &&
				!state.loadingPresentationActive &&
				!state.raceSexPresentationActive &&
				!state.saveLoadProtectionActive &&
				state.completedWorldFrame &&
				!state.recoveryPending;
			if (CanReleaseGameEntryVendorGate(state) != expected) {
				return false;
			}
		}

		return true;
	}

	constexpr bool CoversStartupMainMenuStateDefinition()
	{
		StartupMainMenuStateDefinition state{};
		if (ShouldDefineStartupMainMenuState(state))
			return false;

		state.startupMainMenuObserved = true;
		state.shaderCompilationComplete = true;
		if (!ShouldDefineStartupMainMenuState(state))
			return false;

		state.completedWorldFrame = true;
		if (ShouldDefineStartupMainMenuState(state))
			return false;

		state.completedWorldFrame = false;
		state.alreadyDefined = true;
		return !ShouldDefineStartupMainMenuState(state);
	}

	constexpr bool CoversStartupRenderScaleDirectHandoff()
	{
		StartupRenderScaleDirectHandoff state{};
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::Inactive) {
			return false;
		}

		state.active = true;
		state.targetActive = true;
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::WaitForBootSizing) {
			return false;
		}

		state.bootSizingContractExact = true;
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::QueuePhysicalContract) {
			return false;
		}

		state.physicalRelatchPending = true;
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::WaitForPhysicalContract) {
			return false;
		}

		state.physicalRelatchPending = false;
		state.physicalRelatchInProgress = true;
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::WaitForPhysicalContract) {
			return false;
		}

		state.physicalContractConverged = true;
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::Complete) {
			return false;
		}

		state.targetActive = false;
		if (SelectStartupRenderScaleDirectHandoffAction(state) !=
			StartupRenderScaleDirectHandoffAction::Cancel) {
			return false;
		}

		if (!ShouldForceSubmitBoundsRecovery({}) ||
			ShouldForceSubmitBoundsRecovery({
				.displaySizedSubmitDuringPressure = true,
			}) ||
			ShouldForceSubmitBoundsRecovery({
				.startupDirectHandoffActive = true,
			})) {
			return false;
		}

		return true;
	}

	constexpr bool CoversRenderScaleRuntimeActivation()
	{
		RenderScaleRuntimeActivation state{};
		if (CanPresentRenderScaleRuntime(state))
			return false;

		state.loaded = true;
		if (CanPresentRenderScaleRuntime(state))
			return false;

		state.completedWorldFrame = true;
		if (!CanPresentRenderScaleRuntime(state))
			return false;

		state.loadingPresentationActive = true;
		if (CanPresentRenderScaleRuntime(state))
			return false;

		state.unresolvedProfileSync = true;
		state.postLoadResetPending = true;
		state.establishedPhysicalContract = true;
		if (!CanPresentRenderScaleRuntime(state))
			return false;

		state.establishedPhysicalContract = false;
		return !CanPresentRenderScaleRuntime(state);
	}

	constexpr bool CoversRenderTransitionCoverAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 4); ++bits) {
			const RenderTransitionCoverAdmission state{

				.renderChangePublished = (bits & (1u << 0)) != 0,
				.loadingSerialMatches = (bits & (1u << 1)) != 0,
				.loadingTransitionOpenOrTail = (bits & (1u << 2)) != 0,
				.presentationCoverActive = (bits & (1u << 3)) != 0,
			};
			const bool expected =
				state.renderChangePublished &&
				state.loadingSerialMatches &&
				state.loadingTransitionOpenOrTail &&
				!state.presentationCoverActive;
			if (ShouldArmRenderTransitionCover(state) != expected)
				return false;
		}

		return true;
	}

	constexpr bool CoversLoadingFadeHoldAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 5); ++bits) {
			const LoadingFadeHoldAdmission state{

				.blackFade = (bits & (1u << 0)) != 0,
				.fadingIn = (bits & (1u << 1)) != 0,
				.presentationCoverActive = (bits & (1u << 2)) != 0,
				.loadingMenuClosed = (bits & (1u << 3)) != 0,
				.releaseAlreadyScheduled = (bits & (1u << 4)) != 0,
			};
			const bool expected =
				state.blackFade &&
				state.fadingIn &&
				state.presentationCoverActive &&
				state.loadingMenuClosed &&
				!state.releaseAlreadyScheduled;
			if (ShouldHoldLoadingFadeIn(state) != expected)
				return false;
		}

		return true;
	}

	constexpr bool CoversLoadingPresentationReleaseAdmission()
	{
		LoadingPresentationReleaseAdmission ready{};
		if (!IsLoadingPresentationReleaseReady(ready))
			return false;

		for (std::uint32_t bit = 0; bit < 9; ++bit) {
			LoadingPresentationReleaseAdmission blocked{};
			switch (bit) {
			case 0:
				blocked.engineSaveLoadActivityActive = true;
				break;
			case 1:
				blocked.statePostLoadResetPending = true;
				break;
			case 2:
				blocked.hmdClearMaskDeferred = true;
				break;
			case 3:
				blocked.upscalingPostLoadResetPending = true;
				break;
			case 4:
				blocked.renderTargetRecreatePending = true;
				break;
			case 5:
				blocked.renderTargetRecreateInProgress = true;
				break;
			case 6:
				blocked.upscalingTransitionPending = true;
				break;
			case 7:
				blocked.stabilizerSyncScheduled = true;
				break;
			case 8:
				blocked.stabilizerSyncUnresolved = true;
				break;
			default:
				return false;
			}
			if (IsLoadingPresentationReleaseReady(blocked))
				return false;
		}

		return true;
	}

	constexpr bool CoversSerializedPresentationReadiness()
	{
		constexpr SerializedPresentationReadiness ready{
			.compositorHoldActive = true,
			.serializationOwnsAppliedContract = true,
			.exactAppliedContract = true,
			.completedDestinationWorldFrame = true,
			.physicalContractConverged = true,
			.serializationLoadingSerial = 41,
			.compositorHoldLoadingSerial = 41,
			.currentLoadingSerial = 41,
		};
		if (!CanArmSerializedSaveLoadCompletionGrace(ready, true, false) ||
			CanArmSerializedSaveLoadCompletionGrace(ready, false, false) ||
			CanArmSerializedSaveLoadCompletionGrace(ready, true, true) ||
			!CanQualifySerializedPresentationPromotion(ready, false, false) ||
			CanQualifySerializedPresentationPromotion(ready, true, false) ||
			CanQualifySerializedPresentationPromotion(ready, false, true)) {
			return false;
		}

		for (std::uint32_t bit = 0; bit < 15; ++bit) {
			auto blocked = ready;
			switch (bit) {
			case 0:
				blocked.compositorHoldActive = false;
				break;
			case 1:
				blocked.unresolvedPhysicalMutation = true;
				break;
			case 2:
				blocked.serializationOwnsAppliedContract = false;
				break;
			case 3:
				blocked.exactAppliedContract = false;
				break;
			case 4:
				blocked.completedDestinationWorldFrame = false;
				break;
			case 5:
				blocked.engineSaveLoadActivityActive = true;
				break;
			case 6:
				blocked.statePostLoadResetPending = true;
				break;
			case 7:
				blocked.upscalingPostLoadResetPending = true;
				break;
			case 8:
				blocked.renderTargetRecreatePending = true;
				break;
			case 9:
				blocked.renderTargetRecreateInProgress = true;
				break;
			case 10:
				blocked.vendorRuntimeResetPending = true;
				break;
			case 11:
				blocked.physicalContractConverged = false;
				break;
			case 12:
				blocked.serializationLoadingSerial = 0;
				break;
			case 13:
				blocked.compositorHoldLoadingSerial = 42;
				break;
			case 14:
				blocked.currentLoadingSerial = 42;
				break;
			default:
				return false;
			}
			if (HasSerializedPresentationReadiness(blocked) ||
				CanArmSerializedSaveLoadCompletionGrace(blocked, true, false) ||
				CanQualifySerializedPresentationPromotion(blocked, false, false)) {
				return false;
			}
		}

		return true;
	}

	constexpr bool CoversBufferedDoorRequestCoalescing()
	{
		constexpr BufferedDoorRequestCoalescingAdmission match{
			.existingRequestValid = true,
			.incomingRequestValid = true,
			.existingBufferedDoorHandoff = true,
			.incomingBufferedDoorHandoff = true,
			.sameOrigin = true,
			.sameCompleteTarget = true,
			.existingLoadingSerial = 41,
			.incomingLoadingSerial = 41,
		};
		if (!CanCoalesceBufferedDoorRequest(match))
			return false;

		auto rejected = match;
		rejected.existingRequestValid = false;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.incomingRequestValid = false;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.existingBufferedDoorHandoff = false;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.incomingBufferedDoorHandoff = false;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.sameOrigin = false;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.sameCompleteTarget = false;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.existingLoadingSerial = 0;
		if (CanCoalesceBufferedDoorRequest(rejected))
			return false;
		rejected = match;
		rejected.incomingLoadingSerial = 42;
		return !CanCoalesceBufferedDoorRequest(rejected);
	}

	constexpr bool CoversStabilizerDestinationSyncReadiness()
	{
		if (SelectStabilizerSourceCell(0x1234u, 0x5678u) != 0x1234u)
			return false;
		if (SelectStabilizerSourceCell(0u, 0x5678u) != 0x5678u)
			return false;

		for (std::uint32_t bits = 0; bits < (1u << 2); ++bits) {
			const bool settingsMatch = (bits & (1u << 0)) != 0;
			const bool controllerMatch = (bits & (1u << 1)) != 0;
			if (ShouldPublishStabilizerDestinationProfile(
					settingsMatch,
					controllerMatch) !=
				(!settingsMatch || !controllerMatch)) {
				return false;
			}
		}
		if (!CanBypassPreparedMenuRequestDelay(true, 7, 7) ||
			CanBypassPreparedMenuRequestDelay(false, 7, 7) ||
			CanBypassPreparedMenuRequestDelay(true, 0, 0) ||
			CanBypassPreparedMenuRequestDelay(true, 7, 8)) {
			return false;
		}
		if (!CanUseDirectMenuRequestPacing(true, 7) ||
			CanUseDirectMenuRequestPacing(false, 7) ||
			CanUseDirectMenuRequestPacing(true, 0)) {
			return false;
		}
		if (!HasDirectMenuRequestAuthority(true, 7) ||
			HasDirectMenuRequestAuthority(false, 7) ||
			HasDirectMenuRequestAuthority(true, 0)) {
			return false;
		}
		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			const bool directMenuEdit = (bits & (1u << 0)) != 0;
			const bool validRequestID = (bits & (1u << 1)) != 0;
			const bool exactRequestPrepared = (bits & (1u << 2)) != 0;
			const std::uint64_t requestID = validRequestID ? 7 : 0;
			const std::uint64_t preparedRequestID =
				exactRequestPrepared ? requestID : 8;
			const bool directAuthority = directMenuEdit && validRequestID;
			if (HasDirectMenuRequestAuthority(directMenuEdit, requestID) !=
				directAuthority) {
				return false;
			}
			if (CanUseDirectMenuRequestPacing(directMenuEdit, requestID) !=
				directAuthority) {
				return false;
			}
			if (CanBypassPreparedMenuRequestDelay(
					directAuthority,
					requestID,
					preparedRequestID) !=
				(directAuthority && exactRequestPrepared)) {
				return false;
			}
			if (CanQueuedMenuProfileOwnRuntimeOptions({
					.stableValid = true,
					.stableActive = false,
					.targetValid = true,
					.targetActive = true,
					.sameMethod = true,
					.directMenuRequest = directAuthority,
					.exactRequestPrepared = exactRequestPrepared,
				}) != (directAuthority && exactRequestPrepared)) {
				return false;
			}
		}
		for (std::uint32_t bits = 0; bits < (1u << 2); ++bits) {
			const bool valueChanged = (bits & (1u << 0)) != 0;
			const bool editCommitted = (bits & (1u << 1)) != 0;
			const auto dispatch = SelectMenuEditDispatch(
				valueChanged,
				editCommitted);
			if (dispatch.publishRequest != (valueChanged || editCommitted) ||
				dispatch.directMenuEdit != editCommitted) {
				return false;
			}
		}

		for (std::uint32_t bits = 0; bits < (1u << 7); ++bits) {
			const StabilizerControllerTargetAdmission admission{
				.profileValid = (bits & (1u << 0)) != 0,
				.targetEpochKnown = (bits & (1u << 1)) != 0,
				.profileOwnsTargetEpoch = (bits & (1u << 2)) != 0,
				.methodMatches = (bits & (1u << 3)) != 0,
				.qualityMatches = (bits & (1u << 4)) != 0,
				.renderScaleModeMatches = (bits & (1u << 5)) != 0,
				.dlssPresetMatchesOrIrrelevant = (bits & (1u << 6)) != 0,
			};
			const bool expected = bits == ((1u << 7) - 1u);
			if (MatchesStabilizerControllerTarget(admission) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 6); ++bits) {
			const StabilizerDestinationSyncReadiness readiness{
				.completedWorldFrameAfterClose = (bits & (1u << 0)) != 0,
				.sourceCellKnown = (bits & (1u << 1)) != 0,
				.currentCellKnown = (bits & (1u << 2)) != 0,
				.destinationCellChanged = (bits & (1u << 3)) != 0,
				.completedWorldFrameAfterDestinationObservation =
					(bits & (1u << 4)) != 0,
				.identityFallbackElapsed = (bits & (1u << 5)) != 0,
			};
			const bool expected =
				readiness.completedWorldFrameAfterClose &&
				(!readiness.sourceCellKnown ||
					(!readiness.currentCellKnown ?
							readiness.identityFallbackElapsed :
						readiness.destinationCellChanged ?
							readiness.completedWorldFrameAfterDestinationObservation :
							readiness.identityFallbackElapsed));
			if (IsStabilizerDestinationSyncReady(readiness) != expected)
				return false;
		}

		return true;
	}

	constexpr bool CoversLifecycleMutationAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			for (WorkGateMask gateSources = 0; gateSources <= kAllWorkGateSources; ++gateSources) {
				const LifecycleMutationAdmission state{

					.gateSources = gateSources,
					.postLoadResetPending = (bits & (1u << 0)) != 0,
					.relatchPending = (bits & (1u << 1)) != 0,
					.relatchInProgress = (bits & (1u << 2)) != 0,
				};
				const bool expected =
					(state.gateSources == kNoWorkGateSources &&
						!state.postLoadResetPending &&
						!state.relatchPending &&
						!state.relatchInProgress);
				if (CanMutateVendorLifecycle(state) != expected) {
					return false;
				}
			}
		}

		return true;
	}

	constexpr bool CoversDispatchAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			const DispatchAdmission state{

				.vendorEvaluationSelected = (bits & (1u << 0)) != 0,
				.resourcesReady = (bits & (1u << 1)) != 0,
				.relatchInProgress = (bits & (1u << 2)) != 0,
			};
			const bool expected =
				state.vendorEvaluationSelected &&
				state.resourcesReady &&
				(!state.relatchInProgress);
			if (CanDispatchVendorEvaluation(state) != expected) {
				return false;
			}
		}

		return true;
	}

	constexpr bool CoversMainPassProviderQuiesceAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 6); ++bits) {
			const MainPassProviderQuiesceAdmission state{

				.relatchPending = (bits & (1u << 0)) != 0,
				.relatchPlanValid = (bits & (1u << 1)) != 0,
				.relatchPlanOwnsTargetEpoch = (bits & (1u << 2)) != 0,
				.vendorEvaluationSelected = (bits & (1u << 3)) != 0,
				.previousProviderMatches = (bits & (1u << 4)) != 0,
				.destroysProviderResources = (bits & (1u << 5)) != 0,
			};
			const bool expected = bits == ((1u << 6) - 1u);
			if (ShouldQuiesceMainPassProvider(state) != expected)
				return false;
		}

		return true;
	}

	constexpr bool CoversNativeRestorePresentationAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			const NativeRestorePresentationAdmission admission{
				.targetUsesVendorEvaluation = (bits & (1u << 0)) != 0,
				.exactPhysicalNativeContinuity = (bits & (1u << 1)) != 0,
				.exactRuntimeContract = (bits & (1u << 2)) != 0,
			};
			const bool expected =
				admission.exactPhysicalNativeContinuity &&
				(admission.exactRuntimeContract ||
					!admission.targetUsesVendorEvaluation);
			if (CanAcceptNativeRestorePresentation(admission) != expected)
				return false;
		}
		return true;
	}

	constexpr bool CoversInactiveContractNativeReleaseAdmission()
	{
		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			const InactiveContractNativeReleaseAdmission admission{
				.controllerOwnsPublishedInactiveContract =
					(bits & (1u << 0)) != 0,
				.exactNativePresentationObservation =
					(bits & (1u << 1)) != 0,
				.releaseLifecycleReady = (bits & (1u << 2)) != 0,
			};
			const bool expected =
				admission.controllerOwnsPublishedInactiveContract &&
				admission.exactNativePresentationObservation &&
				admission.releaseLifecycleReady;
			if (CanReleasePublishedInactiveContract(admission) != expected)
				return false;
		}
		return true;
	}

	constexpr bool CoversBoundedNativeRestorePresentationRecovery()
	{
		for (std::uint32_t attempt = 0; attempt <= 4u; ++attempt) {
			for (std::uint32_t bits = 0; bits < (1u << 2); ++bits) {
				const bool candidatePending = (bits & (1u << 0)) != 0;
				const bool duplicateCycle = (bits & (1u << 1)) != 0;
				const bool expectedSchedule =
					attempt < kNativeRestoreMaximumRecoveryAttempts &&
					!candidatePending &&
					!duplicateCycle;
				if (CanScheduleNativeRestorePresentationRecovery(
						attempt,
						candidatePending,
						duplicateCycle) != expectedSchedule) {
					return false;
				}
			}

			const auto expected = attempt == 1u ?
			                          NativeRestorePresentationRecoveryAction::RetryPresentationValidation :
			                      attempt == 2u ?
			                          NativeRestorePresentationRecoveryAction::PublishInactiveContractFailOpen :
			                          NativeRestorePresentationRecoveryAction::Exhausted;
			if (SelectNativeRestorePresentationRecoveryAction(attempt) != expected)
				return false;
		}
		return SelectNativeRestorePresentationRecoveryAction(
				   std::numeric_limits<std::uint32_t>::max()) ==
		       NativeRestorePresentationRecoveryAction::Exhausted;
	}

	constexpr bool CoversVendorResourcePredicates()
	{
		for (std::uint32_t bits = 0; bits < (1u << 7); ++bits) {
			const QueuedMenuRuntimeOptionsAdmission state{
				.stableValid = (bits & (1u << 0)) != 0,
				.stableActive = (bits & (1u << 1)) != 0,
				.targetValid = (bits & (1u << 2)) != 0,
				.targetActive = (bits & (1u << 3)) != 0,
				.sameMethod = (bits & (1u << 4)) != 0,
				.directMenuRequest = (bits & (1u << 5)) != 0,
				.exactRequestPrepared = (bits & (1u << 6)) != 0,
			};
			const bool expected =
				state.stableValid && !state.stableActive &&
				state.targetValid && state.targetActive &&
				state.sameMethod && state.directMenuRequest &&
				state.exactRequestPrepared;
			if (CanQueuedMenuProfileOwnRuntimeOptions(state) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			const bool vendorEvaluation = (bits & (1u << 0)) != 0;
			const bool preservedResources = (bits & (1u << 1)) != 0;
			const bool recreatedResources = (bits & (1u << 2)) != 0;
			if (UsesVendorEvaluation(vendorEvaluation) != vendorEvaluation ||
				RequiresFSRCompatibility(vendorEvaluation) != vendorEvaluation ||
				NeedsFSRResourceRecreate(vendorEvaluation, preservedResources) !=
					(vendorEvaluation && !preservedResources) ||
				NeedsDeferredFSRReset(vendorEvaluation, preservedResources, recreatedResources) !=
					(vendorEvaluation && !preservedResources && !recreatedResources)) {
				return false;
			}
		}

		for (std::uint32_t bits = 0; bits < (1u << 8); ++bits) {
			const CompatibleFSRRelatchReuseAdmission state{
				.targetIsFSR = (bits & (1u << 0)) != 0,
				.previousWasFSR = (bits & (1u << 1)) != 0,
				.resetPending = (bits & (1u << 2)) != 0,
				.memoryPressureNormal = (bits & (1u << 3)) != 0,
				.postLoadResetPending = (bits & (1u << 4)) != 0,
				.preservingActiveContract = (bits & (1u << 5)) != 0,
				.deviceLost = (bits & (1u << 6)) != 0,
				.resourcesCompatible = (bits & (1u << 7)) != 0,
			};
			const bool expected =
				state.targetIsFSR && state.previousWasFSR &&
				!state.resetPending && state.memoryPressureNormal &&
				!state.postLoadResetPending && !state.preservingActiveContract &&
				!state.deviceLost && state.resourcesCompatible;
			if (CanReuseCompatibleFSRResources(state) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 11); ++bits) {
			const InactivePhysicalTargetReuseAdmission state{
				.targetInactive = (bits & (1u << 0)) != 0,
				.previousProfileValid = (bits & (1u << 1)) != 0,
				.previousProfileInactive = (bits & (1u << 2)) != 0,
				.previousProfileFullResolution = (bits & (1u << 3)) != 0,
				.dimensionsUnchanged = (bits & (1u << 4)) != 0,
				.publishableLayout = (bits & (1u << 5)) != 0,
				.stateScreenDimensionsMatch = (bits & (1u << 6)) != 0,
				.resourcePublicationMatches = (bits & (1u << 7)) != 0,
				.retirementIdle = (bits & (1u << 8)) != 0,
				.postLoadRecoveryInactive = (bits & (1u << 9)) != 0,
				.deviceOperational = (bits & (1u << 10)) != 0,
			};
			const bool expected = bits == ((1u << 11) - 1u);
			if (CanReusePublishableInactivePhysicalTargets(state) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 10); ++bits) {
			const PreparedDLSSActivationReuseAdmission state{
				.directMenuRelatch = (bits & (1u << 0)) != 0,
				.targetActive = (bits & (1u << 1)) != 0,
				.targetIsDLSS = (bits & (1u << 2)) != 0,
				.previousWasDLSS = (bits & (1u << 3)) != 0,
				.resetPending = (bits & (1u << 4)) != 0,
				.memoryPressureNormal = (bits & (1u << 5)) != 0,
				.postLoadResetPending = (bits & (1u << 6)) != 0,
				.preservingActiveContract = (bits & (1u << 7)) != 0,
				.deviceLost = (bits & (1u << 8)) != 0,
				.exactFullEyeProviderReady = (bits & (1u << 9)) != 0,
			};
			const bool expected =
				state.directMenuRelatch && state.targetActive &&
				state.targetIsDLSS && state.previousWasDLSS &&
				!state.resetPending && state.memoryPressureNormal &&
				!state.postLoadResetPending &&
				!state.preservingActiveContract && !state.deviceLost &&
				state.exactFullEyeProviderReady;
			if (CanReusePreparedDLSSForActivation(state) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 12); ++bits) {
			const InactiveDLSSActivationRetentionAdmission state{
				.immutableSettingsRequest = (bits & (1u << 0)) != 0,
				.targetActive = (bits & (1u << 1)) != 0,
				.targetIsDLSS = (bits & (1u << 2)) != 0,
				.currentInactiveDLSS = (bits & (1u << 3)) != 0,
				.resetPending = (bits & (1u << 4)) != 0,
				.memoryPressureNormal = (bits & (1u << 5)) != 0,
				.memoryReliefActive = false,
				.postLoadResetPending = (bits & (1u << 6)) != 0,
				.recoveryOwned = (bits & (1u << 7)) != 0,
				.preservingActiveContract = (bits & (1u << 8)) != 0,
				.deviceLost = (bits & (1u << 9)) != 0,
				.deviceMatches = (bits & (1u << 10)) != 0,
				.retainedAllocationPreviouslyAdmitted = false,
				.exactFullEyeAllocationReady = true,
				.exactFoveatedCenterAllocationReady = false,
				.targetSlotsAvailableWithoutRecycle = (bits & (1u << 11)) != 0,
			};
			const bool expected =
				state.immutableSettingsRequest && state.targetActive &&
				state.targetIsDLSS && state.currentInactiveDLSS &&
				!state.resetPending && state.memoryPressureNormal &&
				!state.postLoadResetPending &&
				!state.recoveryOwned && !state.preservingActiveContract &&
				!state.deviceLost && state.deviceMatches &&
				state.targetSlotsAvailableWithoutRecycle;
			if (CanRetainInactiveDLSSForActivation(state) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 4); ++bits) {
			const InactiveDLSSActivationRetentionAdmission state{
				.immutableSettingsRequest = true,
				.targetActive = true,
				.targetIsDLSS = true,
				.currentInactiveDLSS = true,
				.resetPending = false,
				.memoryPressureNormal = true,
				.memoryReliefActive = (bits & (1u << 0)) != 0,
				.postLoadResetPending = false,
				.recoveryOwned = false,
				.preservingActiveContract = false,
				.deviceLost = false,
				.deviceMatches = true,
				.retainedAllocationPreviouslyAdmitted = (bits & (1u << 1)) != 0,
				.exactFullEyeAllocationReady = (bits & (1u << 2)) != 0,
				.exactFoveatedCenterAllocationReady = (bits & (1u << 3)) != 0,
				.targetSlotsAvailableWithoutRecycle = true,
			};
			const bool expected =
				(!state.memoryReliefActive ||
					state.retainedAllocationPreviouslyAdmitted) &&
				(state.exactFullEyeAllocationReady ||
					state.exactFoveatedCenterAllocationReady);
			if (CanRetainInactiveDLSSForActivation(state) != expected)
				return false;
		}

		InactiveDLSSActivationRetentionAdmission nativeFoveatedDLSS{
			.immutableSettingsRequest = true,
			.targetActive = true,
			.targetIsDLSS = true,
			.currentInactiveDLSS = true,
			.resetPending = false,
			.memoryPressureNormal = true,
			.memoryReliefActive = false,
			.postLoadResetPending = false,
			.recoveryOwned = false,
			.preservingActiveContract = false,
			.deviceLost = false,
			.deviceMatches = true,
			.exactFullEyeAllocationReady = false,
			.exactFoveatedCenterAllocationReady = true,
			.targetSlotsAvailableWithoutRecycle = true,
		};
		if (!CanRetainInactiveDLSSForActivation(nativeFoveatedDLSS))
			return false;
		nativeFoveatedDLSS.memoryReliefActive = true;
		if (CanRetainInactiveDLSSForActivation(nativeFoveatedDLSS))
			return false;
		nativeFoveatedDLSS.retainedAllocationPreviouslyAdmitted = true;
		if (!CanRetainInactiveDLSSForActivation(nativeFoveatedDLSS))
			return false;
		nativeFoveatedDLSS.exactFoveatedCenterAllocationReady = false;
		if (CanRetainInactiveDLSSForActivation(nativeFoveatedDLSS))
			return false;
		nativeFoveatedDLSS.exactFoveatedCenterAllocationReady = true;
		nativeFoveatedDLSS.resetPending = true;
		if (CanRetainInactiveDLSSForActivation(nativeFoveatedDLSS))
			return false;

		for (std::uint32_t bits = 0; bits < (1u << 7); ++bits) {
			const RuntimeFSRFallbackReuseAdmission state{

				.targetIsFSR = (bits & (1u << 0)) != 0,
				.runtimePathChanged = (bits & (1u << 1)) != 0,
				.runtimeFailureLatched = (bits & (1u << 2)) != 0,
				.fsrResetPending = (bits & (1u << 3)) != 0,
				.postLoadResetPending = (bits & (1u << 4)) != 0,
				.primaryDeviceLost = (bits & (1u << 5)) != 0,
				.hostResourcesCompatible = (bits & (1u << 6)) != 0,
			};
			const bool expected =
				state.targetIsFSR && state.runtimePathChanged &&
				state.runtimeFailureLatched && !state.fsrResetPending &&
				!state.postLoadResetPending && !state.primaryDeviceLost &&
				state.hostResourcesCompatible;
			if (CanReuseHostFSRAfterRuntimeFailure(state) != expected)
				return false;
		}

		for (std::uint32_t bits = 0; bits < (1u << 4); ++bits) {
			const CommonResourceRecoveryAdmission state{
				.resourcesMissing = (bits & (1u << 0)) != 0,
				.lifecycleOwnerActive = (bits & (1u << 1)) != 0,
				.deviceLost = (bits & (1u << 2)) != 0,
				.sameTerminalRequest = (bits & (1u << 3)) != 0,
			};
			const bool expected = state.resourcesMissing &&
			                      !state.lifecycleOwnerActive && !state.deviceLost &&
			                      !state.sameTerminalRequest;
			if (CanAttemptCommonResourceRecovery(state) != expected)
				return false;
		}

		return true;
	}

	constexpr bool CoversStereoRelatchAdmission()
	{
		for (std::uint32_t currentFrame = 0; currentFrame < 3; ++currentFrame) {
			for (std::uint32_t admissionFrame = 0; admissionFrame < 3; ++admissionFrame) {
				for (std::uint32_t eyeMask = 0; eyeMask < 8; ++eyeMask) {
					for (std::uint64_t relatchEpoch = 0; relatchEpoch < 3; ++relatchEpoch) {
						for (std::uint64_t deferredEpoch = 0; deferredEpoch < 3; ++deferredEpoch) {
							const std::uint32_t stereoMask = eyeMask & 0x3u;
							const bool expected =
								relatchEpoch != 0 &&
								relatchEpoch != deferredEpoch &&
								currentFrame == admissionFrame &&
								(stereoMask == 0x1u || stereoMask == 0x2u);
							if (ShouldDeferPhysicalRelatchForStereo(
									currentFrame,
									admissionFrame,
									eyeMask,
									relatchEpoch,
									deferredEpoch) != expected) {
								return false;
							}
						}
					}
				}
			}
		}
		return true;
	}

	constexpr bool CoversNativeRestoreSequence()
	{
		constexpr std::uint64_t epoch = 7;
		NativeRestoreProgress progress{};
		std::uint32_t vendorTeardownStarts = 0;
		std::uint32_t sharedRetirementStarts = 0;
		std::uint32_t physicalRecreations = 0;

		// First admission starts one teardown transaction.
		if (SelectNativeRestoreAction(
				epoch,
				progress.ownerEpoch,
				progress.phase) !=
			NativeRestoreAction::BeginVendorTeardown) {
			return false;
		}
		if (!BeginNativeRestore(progress, epoch))
			return false;
		if (!HasNativeRestoreTransaction(progress))
			return false;
		++vendorTeardownStarts;

		// Repeated backend-pending frames only poll that transaction.
		for (std::uint32_t poll = 0; poll < 2; ++poll) {
			if (SelectNativeRestoreAction(
					epoch,
					progress.ownerEpoch,
					progress.phase) !=
				NativeRestoreAction::PollVendorTeardown) {
				return false;
			}
		}
		if (BeginNativeRestore(progress, epoch + 1) ||
			SelectNativeRestoreAction(
				epoch + 1,
				progress.ownerEpoch,
				progress.phase) !=
				NativeRestoreAction::PollVendorTeardown) {
			return false;
		}

		// Shared resources can retire before a later vendor step becomes ready.
		// Preserve that exact serial while the vendor transaction is still pending.
		constexpr std::uint64_t retirementSerial = 41;
		if (!RecordNativeRestoreRetirement(
				progress,
				epoch,
				retirementSerial) ||
			progress.phase != NativeRestorePhase::VendorTeardownPending ||
			CompleteNativeRestoreRetirement(
				progress,
				epoch,
				retirementSerial)) {
			return false;
		}

		// A later ready poll advances to the already-issued retirement instead of
		// incorrectly treating the transaction as a no-resource completion.
		if (!CompleteNativeRestoreVendorTeardown(progress, epoch) ||
			progress.phase != NativeRestorePhase::SharedRetirementPending ||
			progress.retirementSerial != retirementSerial) {
			return false;
		}
		++sharedRetirementStarts;
		if (SelectNativeRestoreAction(
				epoch,
				progress.ownerEpoch,
				progress.phase) !=
				NativeRestoreAction::DrainCurrentRetirement ||
			CompleteNativeRestoreRetirement(
				progress,
				epoch,
				retirementSerial - 1) ||
			!CompleteNativeRestoreRetirement(
				progress,
				epoch,
				retirementSerial)) {
			return false;
		}

		// The general cleanup service may observe the fence between relatch ticks.
		// Its durable completion must resume recreation instead of restarting reset.
		if (SelectNativeRestoreAction(
				epoch,
				progress.ownerEpoch,
				progress.phase) !=
			NativeRestoreAction::RecreatePhysicalTargets) {
			return false;
		}
		++physicalRecreations;

		if (vendorTeardownStarts != 1 ||
			sharedRetirementStarts != 1 ||
			physicalRecreations != 1) {
			return false;
		}

		// A no-resource teardown is completed explicitly; it does not inherit the
		// latest unrelated retirement serial.
		progress = {};
		if (HasNativeRestoreTransaction(progress))
			return false;
		if (!BeginNativeRestore(progress, epoch + 1) ||
			!CompleteNativeRestoreVendorTeardown(progress, epoch + 1) ||
			progress.retirementSerial != 0 ||
			progress.phase != NativeRestorePhase::Complete) {
			return false;
		}
		if (SelectNativeRestoreAction(
				epoch + 1,
				progress.ownerEpoch,
				progress.phase) !=
			NativeRestoreAction::RecreatePhysicalTargets) {
			return false;
		}

		// Guard admission is valid only for the controller's exact owner epoch.
		// A terminal abort clears the transaction and permits a later epoch to
		// begin instead of inheriting an unbounded retry/black-keepalive loop.
		if (!CanArmNativeRestoreGuard(epoch + 1, epoch + 1) ||
			CanArmNativeRestoreGuard(epoch + 1, epoch + 2) ||
			AbortNativeRestore(progress, epoch) ||
			!AbortNativeRestore(progress, epoch + 1) ||
			HasNativeRestoreTransaction(progress) ||
			!BeginNativeRestore(progress, epoch + 2) ||
			progress.ownerEpoch != epoch + 2 ||
			progress.phase != NativeRestorePhase::VendorTeardownPending) {
			return false;
		}

		return true;
	}

	constexpr bool CoversProvenNativeRestoreRetirementResume()
	{
		constexpr NativeRestoreFenceReadyResumeAdmission ready{
			.relatchPending = true,
			.queuedEpoch = 17,
			.controllerTargetEpoch = 17,
			.progress = {
				.ownerEpoch = 17,
				.retirementSerial = 41,
				.phase = NativeRestorePhase::Complete,
			},
			.operation = {
				.valid = true,
				.destroyDLSSResources = true,
				.destroySharedResources = true,
				.preserveVRIntermediateTextures = false,
			},
			.completedRetirementSerial = 42,
			.queuedFrame = 100,
			.currentFrame = 103,
			.queuedDelayFrames = 6,
			.ordinaryRetryFrames = 6,
			.queuedNativeRestoreRetirementSerial = 41,
			.loadingMenuOpen = false,
			.loadingSerialMatches = true,
		};
		if (!CanResumeNativeRestoreAfterProvenRetirement(ready))
			return false;

		const auto rejected = [](const NativeRestoreFenceReadyResumeAdmission& a_admission) {
			return !CanResumeNativeRestoreAfterProvenRetirement(a_admission);
		};
		auto candidate = ready;
		candidate.relatchPending = false;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.queuedEpoch = 0;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.queuedEpoch = 18;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.controllerTargetEpoch = 18;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.progress.ownerEpoch = 18;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.progress.phase = NativeRestorePhase::SharedRetirementPending;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.progress.retirementSerial = 0;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.completedRetirementSerial = 40;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.operation.valid = false;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.operation.destroyDLSSResources = false;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.operation.destroySharedResources = false;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.operation.preserveVRIntermediateTextures = true;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.ordinaryRetryFrames = 0;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.queuedDelayFrames = 12;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.queuedNativeRestoreRetirementSerial = 0;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.queuedNativeRestoreRetirementSerial = 40;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.queuedFrame = 0;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.currentFrame = 99;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.currentFrame = 100;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.currentFrame = 106;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.loadingMenuOpen = true;
		if (!rejected(candidate))
			return false;
		candidate = ready;
		candidate.loadingSerialMatches = false;
		return rejected(candidate);
	}

	constexpr bool CoversNativeRestoreActionSelection()
	{
		for (std::uint64_t requestedEpoch = 0; requestedEpoch < 3; ++requestedEpoch) {
			for (std::uint64_t ownerEpoch = 0; ownerEpoch < 3; ++ownerEpoch) {
				for (std::uint32_t phaseValue = 0; phaseValue < 4; ++phaseValue) {
					const auto phase = static_cast<NativeRestorePhase>(phaseValue);
					NativeRestoreAction expected = NativeRestoreAction::BeginVendorTeardown;
					if (requestedEpoch != 0 && ownerEpoch != requestedEpoch && ownerEpoch != 0) {
						if (phase == NativeRestorePhase::VendorTeardownPending)
							expected = NativeRestoreAction::PollVendorTeardown;
						else if (phase == NativeRestorePhase::SharedRetirementPending)
							expected = NativeRestoreAction::DrainPreviousRetirement;
					} else if (requestedEpoch != 0 && ownerEpoch == requestedEpoch) {
						switch (phase) {
						case NativeRestorePhase::VendorTeardownPending:
							expected = NativeRestoreAction::PollVendorTeardown;
							break;
						case NativeRestorePhase::SharedRetirementPending:
							expected = NativeRestoreAction::DrainCurrentRetirement;
							break;
						case NativeRestorePhase::Complete:
							expected = NativeRestoreAction::RecreatePhysicalTargets;
							break;
						default:
							break;
						}
					}

					if (SelectNativeRestoreAction(
							requestedEpoch,
							ownerEpoch,
							phase) != expected) {
						return false;
					}
				}
			}
		}
		return true;
	}

	constexpr bool CoversNativeRestoreTeardownDisposition()
	{
		constexpr std::uint64_t epoch = 11;
		constexpr std::uint64_t retirementSerial = 29;
		for (std::uint32_t value = 0; value < 4; ++value) {
			const auto outcome = static_cast<NativeRestoreTeardownOutcome>(value);
			const auto disposition = SelectNativeRestoreTeardownDisposition(outcome);
			if ((outcome == NativeRestoreTeardownOutcome::Ready) !=
				(disposition == NativeRestoreTeardownDisposition::Complete)) {
				return false;
			}
			if ((outcome == NativeRestoreTeardownOutcome::Pending) !=
				(disposition == NativeRestoreTeardownDisposition::Retry)) {
				return false;
			}
			if ((outcome == NativeRestoreTeardownOutcome::FailedBeforeRelease ||
					outcome == NativeRestoreTeardownOutcome::FailedAfterMutation) !=
				(disposition == NativeRestoreTeardownDisposition::Abort)) {
				return false;
			}

			NativeRestoreProgress progress{};
			if (!BeginNativeRestore(progress, epoch))
				return false;
			if (disposition == NativeRestoreTeardownDisposition::Complete) {
				if (!CompleteNativeRestoreVendorTeardown(progress, epoch))
					return false;
			} else if (disposition == NativeRestoreTeardownDisposition::Abort) {
				if (!AbortNativeRestore(progress, epoch))
					return false;
			}
			const bool permitsImmediateRecreation =
				SelectNativeRestoreAction(epoch, progress.ownerEpoch, progress.phase) ==
				NativeRestoreAction::RecreatePhysicalTargets;
			if (permitsImmediateRecreation !=
				(outcome == NativeRestoreTeardownOutcome::Ready)) {
				return false;
			}

			progress = {};
			if (!BeginNativeRestore(progress, epoch) ||
				!RecordNativeRestoreRetirement(progress, epoch, retirementSerial)) {
				return false;
			}
			if (disposition == NativeRestoreTeardownDisposition::Complete) {
				if (!CompleteNativeRestoreVendorTeardown(progress, epoch))
					return false;
			} else if (disposition == NativeRestoreTeardownDisposition::Abort) {
				if (!AbortNativeRestore(progress, epoch))
					return false;
			}
			if (SelectNativeRestoreAction(epoch, progress.ownerEpoch, progress.phase) ==
				NativeRestoreAction::RecreatePhysicalTargets) {
				return false;
			}
			if (outcome == NativeRestoreTeardownOutcome::Ready) {
				if (!CompleteNativeRestoreRetirement(progress, epoch, retirementSerial) ||
					SelectNativeRestoreAction(epoch, progress.ownerEpoch, progress.phase) !=
						NativeRestoreAction::RecreatePhysicalTargets) {
					return false;
				}
			}
		}
		return true;
	}

	constexpr bool CoversNativeRestoreOperationStrength()
	{
		const NativeRestoreOperation preserveShared{
			.valid = true,
			.destroySharedResources = true,
			.preserveVRIntermediateTextures = true,
		};
		const NativeRestoreOperation retireShared{
			.valid = true,
			.destroySharedResources = true,
			.preserveVRIntermediateTextures = false,
		};
		if (preserveShared.Covers(retireShared) ||
			!retireShared.Covers(preserveShared)) {
			return false;
		}

		const NativeRestoreOperation weakFSRTeardown{
			.valid = true,
			.destroyFSRResources = true,
		};
		const NativeRestoreOperation strongFSRTeardown{
			.valid = true,
			.destroyFSRResources = true,
			.waitForFSRIdleTeardown = true,
		};
		return !weakFSRTeardown.Covers(strongFSRTeardown) &&
		       strongFSRTeardown.Covers(weakFSRTeardown) &&
		       !NativeRestoreOperation{}.Covers(weakFSRTeardown);
	}

	constexpr bool CoversNativeRestoreOwnership()
	{
		constexpr std::uint64_t epoch = 17;
		if (!UsesEpochOwnedNativeRestore({
				.lowPeakNativeRestore = true,
				.previousVendorWasDLSS = true,
				.targetEpoch = epoch,
			})) {
			return false;
		}
		if (!UsesEpochOwnedNativeRestore({
				.lowPeakNativeRestore = true,
				.previousVendorWasFSR = true,
				.targetEpoch = epoch,
			})) {
			return false;
		}
		if (UsesEpochOwnedNativeRestore({
				.lowPeakNativeRestore = true,
				.targetEpoch = epoch,
			})) {
			return false;
		}
		if (UsesEpochOwnedNativeRestore({
				.lowPeakNativeRestore = true,
				.previousVendorWasFSR = true,
			})) {
			return false;
		}
		if (UsesEpochOwnedNativeRestore({
				.previousVendorWasDLSS = true,
				.targetEpoch = epoch,
			}) ||
			UsesEpochOwnedNativeRestore({
				.previousVendorWasFSR = true,
				.targetEpoch = epoch,
			})) {
			return false;
		}
		if (!UsesEpochOwnedNativeRestore({
				.targetEpoch = epoch,
				.progressOwnerEpoch = epoch,
			})) {
			return false;
		}
		return !UsesEpochOwnedNativeRestore({
			.targetEpoch = epoch,
			.progressOwnerEpoch = epoch + 1,
		});
	}

	constexpr bool CoversStableNativeRestorePreservation()
	{
		constexpr StableNativeRestoreAdmission stable{
			.physicalResizeNeeded = true,
			.previousBootActiveVendor = true,
			.targetRenderScaleActive = false,
			.stableValid = true,
			.stableActiveVendor = true,
			.stableMatchesBootContract = true,
		};
		if (!PreservesStableVendorContractDuringNativeRestore(stable) ||
			UsesLowPeakNativeRestore(stable)) {
			return false;
		}

		auto noStable = stable;
		noStable.stableValid = false;
		if (PreservesStableVendorContractDuringNativeRestore(noStable) ||
			!UsesLowPeakNativeRestore(noStable)) {
			return false;
		}

		auto activation = stable;
		activation.targetRenderScaleActive = true;
		return !PreservesStableVendorContractDuringNativeRestore(activation) &&
		       !UsesLowPeakNativeRestore(activation);
	}

	constexpr bool CoversSystemCommitProjectionGuard()
	{
		if (!UsesSystemCommitProjectionGuard({
				.residencyOverlapAllocation = true,
				.systemCommitValid = true,
				.systemCommitLimitKnown = true,
			})) {
			return false;
		}
		return !UsesSystemCommitProjectionGuard({
				   .residencyOverlapAllocation = false,
				   .systemCommitValid = true,
				   .systemCommitLimitKnown = true,
			   }) &&
		       !UsesSystemCommitProjectionGuard({
				   .residencyOverlapAllocation = true,
				   .systemCommitValid = false,
				   .systemCommitLimitKnown = true,
			   }) &&
		       !UsesSystemCommitProjectionGuard({
				   .residencyOverlapAllocation = true,
				   .systemCommitValid = true,
				   .systemCommitLimitKnown = false,
			   });
	}

	constexpr bool CoversStableDoorContractRetention()
	{
		for (std::uint32_t bits = 0; bits < (1u << 3); ++bits) {
			const bool doorHandoff = (bits & (1u << 0)) != 0;
			const bool hardSafetyDeferred = (bits & (1u << 1)) != 0;
			const bool physicalMutationOccurred = (bits & (1u << 2)) != 0;
			const bool expected =
				doorHandoff && hardSafetyDeferred && !physicalMutationOccurred;
			if (ShouldRetainStableDoorContract(
					doorHandoff,
					hardSafetyDeferred,
					physicalMutationOccurred) != expected) {
				return false;
			}
		}
		return true;
	}

	constexpr bool CoversNativeRestoreMemoryReliefOwnership()
	{
		return !ShouldApplyGenericMemoryReliefCleanup(false, true, true, true) &&
		       !ShouldApplyGenericMemoryReliefCleanup(true, true, true, true) &&
		       ShouldApplyGenericMemoryReliefCleanup(true, false, true, true) &&
		       ShouldApplyGenericMemoryReliefCleanup(true, true, false, true) &&
		       ShouldApplyGenericMemoryReliefCleanup(true, true, true, false);
	}

	constexpr bool CoversDeferredDispatchSelection()
	{
		for (std::uint32_t bits = 0; bits < (1u << 5); ++bits) {
			const DeferredDispatchAdmission state{
				.mutationDeferred = (bits & (1u << 0)) != 0,
				.physicalMutationStarted = (bits & (1u << 1)) != 0,
				.hardFailure = (bits & (1u << 2)) != 0,
				.exactProviderReady = (bits & (1u << 3)) != 0,
				.completedOutputReady = (bits & (1u << 4)) != 0,
			};
			auto expected = DeferredDispatchAction::PresentationStretch;
			if (state.hardFailure || state.physicalMutationStarted) {
				expected = DeferredDispatchAction::FailClosed;
			} else if (state.exactProviderReady) {
				expected = DeferredDispatchAction::EvaluateExisting;
			} else if (state.completedOutputReady) {
				expected = DeferredDispatchAction::ReuseCompletedOutput;
			} else if (!state.mutationDeferred) {
				expected = DeferredDispatchAction::EvaluateExisting;
			}
			if (SelectDeferredDispatchAction(state) != expected)
				return false;
		}

		return true;
	}

	constexpr bool CoversSubmitStagePromotionAdmission()
	{
		SubmitStagePromotionAdmission state{
			.coherentStereoCycle = true,
			.providerPreparationReady = true,
			.settleRequirementSatisfied = true,
			.consecutiveStableCycles = 3,
			.requiredStableCycles = 3,
		};
		if (!CanPublishSubmitStagePromotionCandidate(state))
			return false;

		state.coherentStereoCycle = false;
		if (CanPublishSubmitStagePromotionCandidate(state))
			return false;
		state.coherentStereoCycle = true;
		state.providerPreparationReady = false;
		if (CanPublishSubmitStagePromotionCandidate(state))
			return false;
		state.providerPreparationReady = true;
		state.settleRequirementSatisfied = false;
		if (CanPublishSubmitStagePromotionCandidate(state))
			return false;
		state.settleRequirementSatisfied = true;
		state.consecutiveStableCycles = 2;
		if (CanPublishSubmitStagePromotionCandidate(state))
			return false;
		state.consecutiveStableCycles = 3;
		state.requiredStableCycles = 0;
		return !CanPublishSubmitStagePromotionCandidate(state);
	}

	constexpr bool CoversProofDrivenPromotionAdmission()
	{
		ProofDrivenPromotionAdmission state{
			.immutableSettingsTransition = true,
			.exactAttemptMetrics = true,
		};
		if (!CanUseProofDrivenPromotion(state))
			return false;

		state.immutableSettingsTransition = false;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.immutableSettingsTransition = true;
		state.exactAttemptMetrics = false;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.exactAttemptMetrics = true;
		state.retries = 1;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.readinessDeferrals = 1;
		if (!CanUseProofDrivenPromotion(state))
			return false;
		state.retries = 7;
		state.readinessDeferrals = 7;
		if (!CanUseProofDrivenPromotion(state))
			return false;
		state.readinessDeferrals = 6;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.readinessDeferrals = 8;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.retries = std::numeric_limits<std::uint32_t>::max() - 1u;
		state.readinessDeferrals = state.retries;
		if (!CanUseProofDrivenPromotion(state))
			return false;
		++state.retries;
		++state.readinessDeferrals;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.retries = 0;
		state.readinessDeferrals = 0;
		state.failures = 1;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.failures = 0;
		state.recoveryOwned = true;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.recoveryOwned = false;
		state.providerNeutralRecovery = true;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.providerNeutralRecovery = false;
		state.emergencyRecovery = true;
		if (CanUseProofDrivenPromotion(state))
			return false;
		state.emergencyRecovery = false;
		state.presentationDeadlineFallback = true;
		return !CanUseProofDrivenPromotion(state);
	}

	constexpr bool CoversReadinessRetryAdmission()
	{
		if (kReadinessPollRetryFrames != 1u ||
			CanRetryReadinessWithoutSettleGuard({}))
			return false;

		const ReadinessRetryAdmission ready{
			.promotion = {
				.immutableSettingsTransition = true,
				.exactAttemptMetrics = true,
			},
			.pendingBeforeRelease = true,
			.physicalMutationStarted = false,
			.providerQuarantined = false,
		};
		if (!CanRetryReadinessWithoutSettleGuard(ready))
			return false;

		auto state = ready;
		for (std::uint32_t retry = 1; retry <= 3; ++retry) {
			state.promotion.retries = retry;
			state.promotion.readinessDeferrals = retry;
			if (!CanRetryReadinessWithoutSettleGuard(state))
				return false;
		}
		++state.promotion.retries;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.readinessDeferrals = 1;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state.promotion.retries = std::numeric_limits<std::uint32_t>::max();
		state.promotion.readinessDeferrals = state.promotion.retries;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;

		state = ready;
		state.pendingBeforeRelease = false;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.physicalMutationStarted = true;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.providerQuarantined = true;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;

		state = ready;
		state.promotion.immutableSettingsTransition = false;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.exactAttemptMetrics = false;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.failures = 1;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.recoveryOwned = true;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.providerNeutralRecovery = true;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.emergencyRecovery = true;
		if (CanRetryReadinessWithoutSettleGuard(state))
			return false;
		state = ready;
		state.promotion.presentationDeadlineFallback = true;
		return !CanRetryReadinessWithoutSettleGuard(state);
	}

	constexpr bool CoversInitialRelatchPacing()
	{
		InitialRelatchPacingAdmission state{
			.newPhysicalTuple = true,
			.directMenuRequest = false,
			.immutableSettingsRequest = true,
			.protectedRecovery = false,
			.requestID = 7,
			.requestQueuedFrame = 10,
			.currentFrame = 16,
			.coalescingFrames = 6,
			.ordinaryDelayFrames = 6,
			.minimumDelayFrames = 0,
		};
		if (SelectInitialRelatchDelayFrames(state) != 1)
			return false;

		state.currentFrame = 15;
		if (SelectInitialRelatchDelayFrames(state) != 6)
			return false;
		state.currentFrame = 5;
		if (SelectInitialRelatchDelayFrames(state) != 6)
			return false;
		state.currentFrame = 16;
		state.protectedRecovery = true;
		if (SelectInitialRelatchDelayFrames(state) != 6)
			return false;
		state.protectedRecovery = false;
		state.newPhysicalTuple = false;
		if (SelectInitialRelatchDelayFrames(state) != 6)
			return false;
		state.newPhysicalTuple = true;
		state.immutableSettingsRequest = false;
		state.directMenuRequest = true;
		if (SelectInitialRelatchDelayFrames(state) != 1)
			return false;
		state.minimumDelayFrames = 9;
		return SelectInitialRelatchDelayFrames(state) == 9;
	}

	constexpr bool CoversStereoDispatchContractIdentity()
	{
		return IsSameStereoDispatchContract(7, 7, 2, 2) &&
		       IsSameStereoDispatchContract(0, 0, 2, 2) &&
		       !IsSameStereoDispatchContract(7, 8, 2, 2) &&
		       !IsSameStereoDispatchContract(7, 7, 2, 3);
	}

	constexpr bool CoversPendingVendorResetOwnership()
	{
		return !DoesPendingVendorResetInvalidateProvider(false, 0, 7) &&
		       !DoesPendingVendorResetInvalidateProvider(true, 8, 7) &&
		       DoesPendingVendorResetInvalidateProvider(true, 7, 7) &&
		       DoesPendingVendorResetInvalidateProvider(true, 0, 7) &&
		       DoesPendingVendorResetInvalidateProvider(true, 8, 0);
	}

	constexpr bool CoversDLSSReadinessTiers()
	{
		DLSSProviderReadiness state{
			.resetInvalidatesProvider = false,
			.generationValid = true,
			.generationMatches = true,
			.runtimeReady = true,
			.completeViewportResources = false,
		};
		if (!IsDLSSLifecycleReady(state) ||
			IsExactExistingDLSSDispatchReady(state)) {
			return false;
		}

		state.completeViewportResources = true;
		if (!IsDLSSLifecycleReady(state) ||
			!IsExactExistingDLSSDispatchReady(state)) {
			return false;
		}

		state.resetInvalidatesProvider = true;
		if (IsDLSSLifecycleReady(state) ||
			IsExactExistingDLSSDispatchReady(state)) {
			return false;
		}
		state.resetInvalidatesProvider = false;
		state.generationValid = false;
		if (IsDLSSLifecycleReady(state) ||
			IsExactExistingDLSSDispatchReady(state)) {
			return false;
		}
		state.generationValid = true;
		state.generationMatches = false;
		if (IsDLSSLifecycleReady(state) ||
			IsExactExistingDLSSDispatchReady(state)) {
			return false;
		}
		state.generationMatches = true;
		state.runtimeReady = false;
		return !IsDLSSLifecycleReady(state) &&
		       !IsExactExistingDLSSDispatchReady(state);
	}

	constexpr bool CoversSynchronousVendorLifecycleRebind()
	{
		for (std::uint32_t bits = 0; bits < (1u << 11); ++bits) {
			const SynchronousVendorLifecycleRebindAdmission state{
				.completedSynchronously = (bits & (1u << 0)) != 0,
				.targetVendorActive = (bits & (1u << 1)) != 0,
				.sourceOwned = (bits & (1u << 2)) != 0,
				.targetEpochOwned = (bits & (1u << 3)) != 0,
				.previousLifecycleOwned = (bits & (1u << 4)) != 0,
				.lifecycleReady = (bits & (1u << 5)) != 0,
				.runtimeReady = (bits & (1u << 6)) != 0,
				.methodMatches = (bits & (1u << 7)) != 0,
				.backendMatches = (bits & (1u << 8)) != 0,
				.resourceContractMatches = (bits & (1u << 9)) != 0,
				.generationMatches = (bits & (1u << 10)) != 0,
			};
			const bool expected = bits == ((1u << 11) - 1u);
			if (CanRebindSynchronousVendorLifecycle(state) != expected)
				return false;
		}
		return true;
	}

	constexpr bool CoversDLSSSlotRecycleOwnership()
	{
		DLSSSlotRecycleAdmission state{
			.globalTeardownPending = false,
			.roleRecyclePending = true,
			.victimSlot = 1,
			.requestedSlot = 0,
			.slotCount = 2,
		};
		if (!CanUseDLSSSlotDuringRecycle(state))
			return false;

		state.requestedSlot = 1;
		if (CanUseDLSSSlotDuringRecycle(state))
			return false;
		state.requestedSlot = 0;
		state.globalTeardownPending = true;
		if (CanUseDLSSSlotDuringRecycle(state))
			return false;
		state.globalTeardownPending = false;
		state.victimSlot = 2;
		if (CanUseDLSSSlotDuringRecycle(state))
			return false;
		state.roleRecyclePending = false;
		state.requestedSlot = 2;
		if (CanUseDLSSSlotDuringRecycle(state))
			return false;
		state.requestedSlot = 0;
		return CanUseDLSSSlotDuringRecycle(state);
	}

	constexpr bool CoversNativeRestoreSuccessorAdmission()
	{
		constexpr std::uint64_t restoreEpoch = 17;
		NativeRestoreProgress progress{};
		if (ShouldDeferNativeRestoreSuccessor({
				.incomingEpoch = restoreEpoch,
			})) {
			return false;
		}
		if (!ShouldDeferNativeRestoreSuccessor({
				.incomingEpoch = restoreEpoch + 1,
				.presentationGuardEpoch = restoreEpoch,
			})) {
			return false;
		}
		if (ShouldDeferNativeRestoreSuccessor({
				.incomingEpoch = restoreEpoch,
				.presentationGuardEpoch = restoreEpoch,
			})) {
			return false;
		}
		if (!BeginNativeRestore(progress, restoreEpoch))
			return false;
		if (!ShouldDeferNativeRestoreSuccessor({
				.incomingEpoch = restoreEpoch + 1,
				.progress = progress,
			}) ||
			ShouldDeferNativeRestoreSuccessor({
				.incomingEpoch = restoreEpoch,
				.progress = progress,
			}) ||
			ShouldDeferNativeRestoreSuccessor({
				.recoveryOrigin = true,
				.incomingEpoch = restoreEpoch + 1,
				.presentationGuardEpoch = restoreEpoch,
				.progress = progress,
			})) {
			return false;
		}
		return ShouldDeferNativeRestoreSuccessor({
			.incomingEpoch = 0,
			.progress = progress,
		});
	}

	constexpr bool CoversProviderRetirementSuccessorAdmission()
	{
		ProviderRetirementSuccessorAdmission state{
			.incomingUsesProvider = true,
			.stableProfileValid = true,
			.resetPending = true,
		};
		if (!ShouldDeferProviderRetirementSuccessor(state))
			return false;

		state.resetPending = false;
		state.lifecycleRetiring = true;
		if (!ShouldDeferProviderRetirementSuccessor(state))
			return false;

		state.lifecycleRetiring = false;
		if (ShouldDeferProviderRetirementSuccessor(state))
			return false;

		state.resetPending = true;
		state.stableUsesProvider = true;
		if (ShouldDeferProviderRetirementSuccessor(state))
			return false;

		state.stableUsesProvider = false;
		state.incomingUsesProvider = false;
		if (ShouldDeferProviderRetirementSuccessor(state))
			return false;

		state.incomingUsesProvider = true;
		state.recoveryOrigin = true;
		if (ShouldDeferProviderRetirementSuccessor(state))
			return false;

		state.recoveryOrigin = false;
		state.stableProfileValid = false;
		return !ShouldDeferProviderRetirementSuccessor(state);
	}

	constexpr bool CoversAppliedContractGenerationSelection()
	{
		AppliedContractGenerationSelection selection{
			.bootContractActive = true,
			.vendorEvaluationSelected = true,
			.relatchPlanOwnsTransition = true,
			.bootGeneration = 11,
			.sourceGeneration = 17,
			.relatchGeneration = 19,
		};
		if (SelectAppliedContractGeneration(selection) != 11)
			return false;

		selection.bootContractActive = false;
		if (SelectAppliedContractGeneration(selection) != 19)
			return false;

		selection.relatchPlanOwnsTransition = false;
		if (SelectAppliedContractGeneration(selection) != 17)
			return false;

		selection.sourceGeneration = 0;
		if (SelectAppliedContractGeneration(selection) != 0)
			return false;

		selection.relatchPlanOwnsTransition = true;
		selection.relatchGeneration = 0;
		if (SelectAppliedContractGeneration(selection) != 0)
			return false;

		selection.vendorEvaluationSelected = false;
		selection.relatchGeneration = 23;
		selection.bootGeneration = 0;
		return SelectAppliedContractGeneration(selection) == 0;
	}

	constexpr bool CoversVendorEvaluationRelatchSelection()
	{
		VendorEvaluationRelatchSelection selection{
			.methodChanged = true,
			.targetMethodUsesVendor = true,
			.targetMethodIsDLSS = true,
		};
		if (NeedsVendorEvaluationRelatch(selection))
			return false;

		selection.targetRenderScaleActive = true;
		if (!NeedsVendorEvaluationRelatch(selection))
			return false;

		selection.targetRenderScaleActive = false;
		selection.previousMethodUsesVendor = true;
		if (!NeedsVendorEvaluationRelatch(selection))
			return false;

		selection.previousMethodUsesVendor = false;
		selection.targetMethodIsDLSS = false;
		selection.targetMethodIsFSR = true;
		if (!NeedsVendorEvaluationRelatch(selection))
			return false;

		selection.targetMethodIsFSR = false;
		selection.targetMethodUsesVendor = false;
		selection.previousMethodUsesVendor = true;
		if (!NeedsVendorEvaluationRelatch(selection))
			return false;

		selection.methodChanged = false;
		selection.previousMethodUsesVendor = false;
		selection.targetMethodIsFSR = true;
		selection.fsrRuntimeSelectionChanged = true;
		if (!NeedsVendorEvaluationRelatch(selection))
			return false;

		selection.targetMethodIsFSR = false;
		selection.fsrRuntimeSelectionChanged = false;
		return !NeedsVendorEvaluationRelatch(selection);
	}

	constexpr bool CoversPhysicalRelatchAdmission()
	{
		PhysicalRelatchAdmission admission{};
		if (AllowsPhysicalRelatch(admission))
			return false;

		admission.vendorEvaluationSelected = true;
		if (!AllowsPhysicalRelatch(admission))
			return false;

		admission.vendorEvaluationSelected = false;
		admission.renderScaleActive = true;
		if (!AllowsPhysicalRelatch(admission))
			return false;

		admission.renderScaleActive = false;
		admission.nativeRestoreRecovery = true;
		if (!AllowsPhysicalRelatch(admission))
			return false;

		// FSR to TAA or None before Render Scale latched: nothing is active or
		// eligible and no vendor is selected, but the startup targets are reduced.
		admission = {};
		admission.reducedStartupTargets = true;
		return AllowsPhysicalRelatch(admission);
	}

	constexpr bool CoversVendorEvaluationGenerationSelection()
	{
		VendorEvaluationGenerationSelection selection{
			.renderScaleActive = true,
			.publishedProviderMatches = true,
			.renderScaleGeneration = 11,
			.publishedProviderGeneration = 17,
		};
		if (SelectVendorEvaluationGeneration(selection) != 11)
			return false;

		selection.renderScaleActive = false;
		if (SelectVendorEvaluationGeneration(selection) != 17)
			return false;

		selection.publishedProviderMatches = false;
		if (SelectVendorEvaluationGeneration(selection) != 0)
			return false;

		selection.publishedProviderMatches = true;
		selection.publishedProviderGeneration = 0;
		return SelectVendorEvaluationGeneration(selection) == 0;
	}

	constexpr bool CoversRelatchResourceTrackingSyncAdmission()
	{
		RelatchResourceTrackingSyncAdmission admission{
			.syncPending = true,
			.appliedProfileValid = true,
			.appliedOwnsCurrentTarget = true,
			.appliedStatePublishable = true,
		};
		if (!CanSyncRelatchResourceTracking(admission))
			return false;

		admission.physicalRelatchPending = true;
		if (CanSyncRelatchResourceTracking(admission))
			return false;
		admission.physicalRelatchPending = false;
		admission.physicalRelatchInProgress = true;
		if (CanSyncRelatchResourceTracking(admission))
			return false;
		admission.physicalRelatchInProgress = false;
		admission.appliedOwnsCurrentTarget = false;
		if (CanSyncRelatchResourceTracking(admission))
			return false;
		admission.appliedOwnsCurrentTarget = true;
		admission.foveatedChanged = true;
		if (CanSyncRelatchResourceTracking(admission))
			return false;
		admission.foveatedChanged = false;
		admission.peripheryTAAChanged = true;
		return !CanSyncRelatchResourceTracking(admission);
	}

	constexpr bool CoversVendorPresentationContractAdmission()
	{
		VendorPresentationContractAdmission admission{
			.appliedProfileValid = true,
			.vendorMethodSelected = true,
			.appliedProfileActive = true,
			.bootContractActive = true,
			.activeBootMatchesApplied = true,
		};
		if (!CanStabilizeVendorPresentationContract(admission))
			return false;

		admission.activeBootMatchesApplied = false;
		if (CanStabilizeVendorPresentationContract(admission))
			return false;

		admission.appliedProfileActive = false;
		admission.bootContractActive = false;
		admission.nativeDimensionsMatch = true;
		if (!CanStabilizeVendorPresentationContract(admission))
			return false;

		admission.nativeDimensionsMatch = false;
		if (CanStabilizeVendorPresentationContract(admission))
			return false;

		admission.nativeDimensionsMatch = true;
		admission.bootContractActive = true;
		if (CanStabilizeVendorPresentationContract(admission))
			return false;

		admission.bootContractActive = false;
		admission.vendorMethodSelected = false;
		return !CanStabilizeVendorPresentationContract(admission);
	}

	constexpr bool CoversPostLoadRecoverySettleDeadline()
	{
		PostLoadRecoverySettleAdmission state{
			.cleanupDrained = false,
			.currentFrame = 200,
			.admissionWaitStartFrame = 80,
			.settledSamples = 0,
			.requiredSettledSamples = 2,
			.timeoutFrames = 120,
		};
		if (SelectPostLoadRecoverySettleAction(state) !=
			PostLoadRecoverySettleAction::EvaluateDeadlineOnce) {
			return false;
		}

		state.cleanupDrained = true;
		state.currentFrame = 199;
		if (SelectPostLoadRecoverySettleAction(state) !=
			PostLoadRecoverySettleAction::WaitForSettledSamples) {
			return false;
		}

		state.settledSamples = 2;
		if (SelectPostLoadRecoverySettleAction(state) !=
			PostLoadRecoverySettleAction::UseSettledSamples) {
			return false;
		}

		state.currentFrame = 200;
		if (SelectPostLoadRecoverySettleAction(state) !=
			PostLoadRecoverySettleAction::EvaluateDeadlineOnce) {
			return false;
		}

		// The absolute deadline is owned by the recovery, not cleanup completion or
		// the first passing sample. Cleanup stalls and changing samples cannot
		// bypass or restart it once it expires.
		state.settledSamples = 0;
		if (SelectPostLoadRecoverySettleAction(state) !=
			PostLoadRecoverySettleAction::EvaluateDeadlineOnce) {
			return false;
		}
		state.settledSamples = 1;
		return SelectPostLoadRecoverySettleAction(state) ==
		       PostLoadRecoverySettleAction::EvaluateDeadlineOnce;
	}

	constexpr bool CoversPostLoadRecoveryDeadlineAdmission()
	{
		PostLoadRecoveryDeadlineAdmission ready{
			.deadlineExpired = true,
			.attemptConsumed = false,
			.attemptInProgress = false,
			.physicalMutationStarted = false,
			.recoveryOwned = true,
			.loadingSerialOwned = true,
			.cleanupAndTrimComplete = true,
			.retirementReady = true,
			.memorySampleFresh = true,
			.pressureAcceptable = true,
			.gpuHeadroomSufficient = true,
			.projectedSystemCommitSafe = true,
			.deviceHealthy = true,
			.noRecentOutOfMemory = true,
		};
		if (SelectPostLoadRecoveryDeadlineAction(ready) !=
			PostLoadRecoveryDeadlineAction::AttemptOnce) {
			return false;
		}

		auto blocked = ready;
		blocked.deadlineExpired = false;
		if (SelectPostLoadRecoveryDeadlineAction(blocked) !=
			PostLoadRecoveryDeadlineAction::NotExpired) {
			return false;
		}
		blocked.physicalMutationStarted = true;
		if (SelectPostLoadRecoveryDeadlineAction(blocked) !=
			PostLoadRecoveryDeadlineAction::NotExpired) {
			return false;
		}

		auto mutated = ready;
		mutated.physicalMutationStarted = true;
		if (SelectPostLoadRecoveryDeadlineAction(mutated) !=
			PostLoadRecoveryDeadlineAction::ContinueMutatedRecovery) {
			return false;
		}
		mutated.attemptConsumed = true;
		mutated.projectedSystemCommitSafe = false;
		if (SelectPostLoadRecoveryDeadlineAction(mutated) !=
			PostLoadRecoveryDeadlineAction::ContinueMutatedRecovery) {
			return false;
		}
		mutated.loadingSerialOwned = false;
		if (SelectPostLoadRecoveryDeadlineAction(mutated) !=
			PostLoadRecoveryDeadlineAction::RetainStableContract) {
			return false;
		}

		blocked = ready;
		blocked.attemptConsumed = true;
		if (SelectPostLoadRecoveryDeadlineAction(blocked) !=
			PostLoadRecoveryDeadlineAction::RetainStableContract) {
			return false;
		}

		auto claimed = ready;
		claimed.attemptConsumed = true;
		claimed.attemptInProgress = true;
		if (SelectPostLoadRecoveryDeadlineAction(claimed) !=
			PostLoadRecoveryDeadlineAction::ContinueClaimedAttempt) {
			return false;
		}
		claimed.gpuHeadroomSufficient = false;
		if (SelectPostLoadRecoveryDeadlineAction(claimed) !=
			PostLoadRecoveryDeadlineAction::WaitForClaimedAttempt) {
			return false;
		}
		claimed.attemptBudgetExpired = true;
		if (SelectPostLoadRecoveryDeadlineAction(claimed) !=
			PostLoadRecoveryDeadlineAction::FallbackClaimedAttempt) {
			return false;
		}
		claimed.attemptBudgetExpired = false;
		claimed.gpuHeadroomSufficient = true;
		claimed.loadingSerialOwned = false;
		if (SelectPostLoadRecoveryDeadlineAction(claimed) !=
			PostLoadRecoveryDeadlineAction::RetainStableContract) {
			return false;
		}

		for (std::uint32_t bit = 0; bit < 10; ++bit) {
			blocked = ready;
			switch (bit) {
			case 0:
				blocked.recoveryOwned = false;
				break;
			case 1:
				blocked.loadingSerialOwned = false;
				break;
			case 2:
				blocked.cleanupAndTrimComplete = false;
				break;
			case 3:
				blocked.retirementReady = false;
				break;
			case 4:
				blocked.memorySampleFresh = false;
				break;
			case 5:
				blocked.pressureAcceptable = false;
				break;
			case 6:
				blocked.gpuHeadroomSufficient = false;
				break;
			case 7:
				blocked.projectedSystemCommitSafe = false;
				break;
			case 8:
				blocked.deviceHealthy = false;
				break;
			case 9:
				blocked.noRecentOutOfMemory = false;
				break;
			default:
				return false;
			}
			if (SelectPostLoadRecoveryDeadlineAction(blocked) !=
				PostLoadRecoveryDeadlineAction::RetainStableContract) {
				return false;
			}
		}
		return true;
	}

	constexpr bool CoversPostLoadVendorTeardownOnlyAdmission()
	{
		PostLoadVendorTeardownAdmission highPressure{
			.phase = PostLoadVendorTeardownPhase::Idle,
			.deadlineExpired = true,
			.attemptConsumed = false,
			.physicalMutationStarted = false,
			.recoveryOwned = true,
			.loadingSerialOwned = true,
			.recoveryRelatch = true,
			.reducedDLSSContract = true,
			.stableDLSSContractExisted = true,
			.stableVendorResourcesTruthful = false,
			.destroysDLSSResources = true,
			.destroysOtherVendorResources = false,
			.preservesStablePresentationResources = false,
			.cleanupAndTrimComplete = true,
			.retirementReady = true,
			.memorySampleFresh = true,
			.highGPUPressure = true,
			.pressureAcceptable = false,
			.gpuHeadroomSufficient = false,
			.projectedSystemCommitSafe = true,
			.deviceHealthy = true,
			.noRecentOutOfMemory = true,
		};
		if (SelectPostLoadVendorTeardownAction(highPressure) !=
			PostLoadVendorTeardownAction::BeginTeardown) {
			return false;
		}

		auto draining = highPressure;
		draining.phase = PostLoadVendorTeardownPhase::Draining;
		draining.attemptConsumed = true;
		draining.retirementReady = false;
		draining.memorySampleFresh = false;
		if (SelectPostLoadVendorTeardownAction(draining) !=
			PostLoadVendorTeardownAction::ContinueTeardown) {
			return false;
		}
		auto drainingDeviceLost = draining;
		drainingDeviceLost.deviceHealthy = false;
		if (SelectPostLoadVendorTeardownAction(drainingDeviceLost) !=
			PostLoadVendorTeardownAction::AbortForDeviceLoss) {
			return false;
		}
		auto drainingExpired = draining;
		drainingExpired.retryBudgetExpired = true;
		if (SelectPostLoadVendorTeardownAction(drainingExpired) !=
			PostLoadVendorTeardownAction::FallbackToNative) {
			return false;
		}

		auto released = highPressure;
		released.phase = PostLoadVendorTeardownPhase::Released;
		released.attemptConsumed = true;
		released.destroysDLSSResources = false;
		if (SelectPostLoadVendorTeardownAction(released) !=
			PostLoadVendorTeardownAction::WaitForCreatorAdmission) {
			return false;
		}
		auto releasedExpired = released;
		releasedExpired.retryBudgetExpired = true;
		if (SelectPostLoadVendorTeardownAction(releasedExpired) !=
			PostLoadVendorTeardownAction::FallbackToNative) {
			return false;
		}
		auto releasedDeviceLost = released;
		releasedDeviceLost.deviceHealthy = false;
		if (SelectPostLoadVendorTeardownAction(releasedDeviceLost) !=
			PostLoadVendorTeardownAction::AbortForDeviceLoss) {
			return false;
		}
		released.highGPUPressure = false;
		released.pressureAcceptable = true;
		released.gpuHeadroomSufficient = true;
		if (SelectPostLoadVendorTeardownAction(released) !=
			PostLoadVendorTeardownAction::AdmitCreator) {
			return false;
		}

		// The release exception must remain inactive in every neighboring context:
		// startup/menu/door work, FSR/native targets, truthful stable contracts,
		// mixed-provider teardown, incomplete cleanup, unsafe commit, and stale owners.
		for (std::uint32_t bit = 0; bit < 17; ++bit) {
			auto excluded = highPressure;
			switch (bit) {
			case 0:
				excluded.deadlineExpired = false;
				break;
			case 1:
				excluded.attemptConsumed = true;
				break;
			case 2:
				excluded.physicalMutationStarted = true;
				break;
			case 3:
				excluded.recoveryOwned = false;
				break;
			case 4:
				excluded.loadingSerialOwned = false;
				break;
			case 5:
				excluded.recoveryRelatch = false;
				break;
			case 6:
				excluded.reducedDLSSContract = false;
				break;
			case 7:
				excluded.stableDLSSContractExisted = false;
				break;
			case 8:
				excluded.stableVendorResourcesTruthful = true;
				break;
			case 9:
				excluded.destroysDLSSResources = false;
				break;
			case 10:
				excluded.destroysOtherVendorResources = true;
				break;
			case 11:
				excluded.preservesStablePresentationResources = true;
				break;
			case 12:
				excluded.cleanupAndTrimComplete = false;
				break;
			case 13:
				excluded.retirementReady = false;
				break;
			case 14:
				excluded.memorySampleFresh = false;
				break;
			case 15:
				excluded.highGPUPressure = false;
				break;
			case 16:
				excluded.projectedSystemCommitSafe = false;
				break;
			default:
				return false;
			}
			if (SelectPostLoadVendorTeardownAction(excluded) !=
				PostLoadVendorTeardownAction::Inactive) {
				return false;
			}
		}

		auto unhealthy = highPressure;
		unhealthy.deviceHealthy = false;
		if (SelectPostLoadVendorTeardownAction(unhealthy) !=
			PostLoadVendorTeardownAction::Inactive) {
			return false;
		}
		auto afterOOM = highPressure;
		afterOOM.noRecentOutOfMemory = false;
		return SelectPostLoadVendorTeardownAction(afterOOM) ==
		       PostLoadVendorTeardownAction::Inactive;
	}

	constexpr bool CoversPostLoadRecoveryStableFallbackOwnership()
	{
		PostLoadRecoveryStableFallbackOwnership owner{
			.recoveryActive = true,
			.physicalMutationStarted = false,
			.recoveryEpoch = 7,
			.expectedRecoveryEpoch = 7,
			.transitionEpoch = 11,
			.expectedTransitionEpoch = 11,
			.loadingSerial = 13,
			.currentLoadingSerial = 13,
		};
		if (!CanClaimPostLoadRecoveryStableFallback(owner))
			return false;

		for (std::uint32_t bit = 0; bit < 7; ++bit) {
			auto stale = owner;
			switch (bit) {
			case 0:
				stale.recoveryActive = false;
				break;
			case 1:
				stale.physicalMutationStarted = true;
				break;
			case 2:
				stale.expectedRecoveryEpoch = 0;
				break;
			case 3:
				++stale.recoveryEpoch;
				break;
			case 4:
				stale.expectedTransitionEpoch = 0;
				break;
			case 5:
				++stale.transitionEpoch;
				break;
			case 6:
				++stale.currentLoadingSerial;
				break;
			default:
				return false;
			}
			if (CanClaimPostLoadRecoveryStableFallback(stale))
				return false;
		}
		return true;
	}

	constexpr bool CoversPostLoadStableFallbackRequestAction()
	{
		PostLoadStableFallbackRequest request{
			.retainedStableContract = true,
			.desiredTargetValid = true,
			.desiredTargetActive = true,
			.desiredTargetHasImmutableIdentity = true,
			.desiredTargetRecoveryOrigin = false,
		};
		if (SelectPostLoadStableFallbackRequestAction(request) !=
			PostLoadStableFallbackRequestAction::ReplayAfterStableRetention) {
			return false;
		}

		for (std::uint32_t bit = 0; bit < 3; ++bit) {
			auto invalidReplay = request;
			switch (bit) {
			case 0:
				invalidReplay.desiredTargetValid = false;
				break;
			case 1:
				invalidReplay.desiredTargetHasImmutableIdentity = false;
				break;
			case 2:
				invalidReplay.desiredTargetRecoveryOrigin = true;
				break;
			default:
				return false;
			}
			if (SelectPostLoadStableFallbackRequestAction(invalidReplay) !=
				PostLoadStableFallbackRequestAction::Discard) {
				return false;
			}
		}

		request.retainedStableContract = false;
		if (SelectPostLoadStableFallbackRequestAction(request) !=
			PostLoadStableFallbackRequestAction::HoldStartupNativeUntilRestart) {
			return false;
		}
		request.desiredTargetActive = false;
		return SelectPostLoadStableFallbackRequestAction(request) ==
		       PostLoadStableFallbackRequestAction::Discard;
	}

	constexpr bool CoversStartupNativeFallbackExplicitRetryAdmission()
	{
		StartupNativeFallbackExplicitRetryAdmission admission{
			.fallbackActive = true,
			.explicitCSMenuRequest = true,
			.savedTargetActive = true,
			.startupPresentationReleased = true,
			.completedWorldFrame = true,
			.exactNativeRuntimePlan = true,
			.bootLatchAbsent = true,
			.transitionIdle = true,
			.physicalRecoveryResolved = true,
			.memorySampleFresh = true,
			.memoryPressureRecovered = true,
			.deviceHealthy = true,
			.noRecentOutOfMemory = true,
			.shaderPipelineEnabled = true,
		};
		if (!CanAdmitStartupNativeFallbackExplicitRetry(admission))
			return false;

		for (std::uint32_t bit = 0; bit < 14; ++bit) {
			auto rejected = admission;
			switch (bit) {
			case 0:
				rejected.fallbackActive = false;
				break;
			case 1:
				rejected.explicitCSMenuRequest = false;
				break;
			case 2:
				rejected.savedTargetActive = false;
				break;
			case 3:
				rejected.startupPresentationReleased = false;
				break;
			case 4:
				rejected.completedWorldFrame = false;
				break;
			case 5:
				rejected.exactNativeRuntimePlan = false;
				break;
			case 6:
				rejected.bootLatchAbsent = false;
				break;
			case 7:
				rejected.transitionIdle = false;
				break;
			case 8:
				rejected.physicalRecoveryResolved = false;
				break;
			case 9:
				rejected.memorySampleFresh = false;
				break;
			case 10:
				rejected.memoryPressureRecovered = false;
				break;
			case 11:
				rejected.deviceHealthy = false;
				break;
			case 12:
				rejected.noRecentOutOfMemory = false;
				break;
			case 13:
				rejected.shaderPipelineEnabled = false;
				break;
			default:
				return false;
			}
			if (CanAdmitStartupNativeFallbackExplicitRetry(rejected))
				return false;
		}

		return true;
	}

	constexpr bool CoversStartupNativeFallbackControlActions()
	{
		StartupNativeFallbackControlRequest request{};
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::PassThrough) {
			return false;
		}

		request.fallbackActive = true;
		for (const bool targetActive : { false, true }) {
			request.targetActive = targetActive;
			request.csMenuOrigin = false;
			request.directMenuEdit = true;
			request.retryAdmitted = true;
			for (const auto control : {
					 StartupNativeFallbackControl::None,
					 StartupNativeFallbackControl::DisableSavedProfile,
					 StartupNativeFallbackControl::RetrySavedProfile }) {
				request.control = control;
				if (SelectStartupNativeFallbackControlAction(request) !=
					StartupNativeFallbackControlAction::Reject) {
					return false;
				}
			}
		}

		request.csMenuOrigin = true;
		request.directMenuEdit = false;
		request.retryAdmitted = false;
		request.control = StartupNativeFallbackControl::None;
		request.targetActive = false;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::Reject) {
			return false;
		}
		request.targetActive = true;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::Reject) {
			return false;
		}

		request.control =
			StartupNativeFallbackControl::DisableSavedProfile;
		request.targetActive = false;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::Reject) {
			return false;
		}
		request.directMenuEdit = true;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::ResolveDisabled) {
			return false;
		}
		request.targetActive = true;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::Reject) {
			return false;
		}

		request.control =
			StartupNativeFallbackControl::RetrySavedProfile;
		request.targetActive = false;
		request.retryAdmitted = true;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::Reject) {
			return false;
		}
		request.targetActive = true;
		request.retryAdmitted = false;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::Reject) {
			return false;
		}
		request.retryAdmitted = true;
		if (SelectStartupNativeFallbackControlAction(request) !=
			StartupNativeFallbackControlAction::ResolveRetry) {
			return false;
		}

		StartupNativeFallbackPublication publication{
			.action = StartupNativeFallbackControlAction::ResolveDisabled,
			.requestID = 17,
			.transitionEpoch = 23,
			.authoritativeRequestValid = true,
			.authoritativeStateRequested = true,
			.authoritativeRequestID = 17,
			.authoritativeTransitionEpoch = 23,
			.latestRequestID = 17,
		};
		if (!CanResolveStartupNativeFallback(publication))
			return false;
		publication.requestID = 0;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.requestID = 17;
		publication.transitionEpoch = 0;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.transitionEpoch = 23;
		publication.authoritativeRequestValid = false;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.authoritativeRequestValid = true;
		publication.authoritativeStateRequested = false;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.authoritativeStateRequested = true;
		publication.action = StartupNativeFallbackControlAction::PassThrough;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.action = StartupNativeFallbackControlAction::ResolveDisabled;
		publication.authoritativeRequestID = 18;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.authoritativeRequestID = 17;
		publication.authoritativeTransitionEpoch = 24;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.authoritativeTransitionEpoch = 23;
		publication.latestRequestID = 18;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.latestRequestID = 17;
		publication.action = StartupNativeFallbackControlAction::ResolveRetry;
		if (CanResolveStartupNativeFallback(publication))
			return false;
		publication.retryRevalidated = true;
		if (!CanResolveStartupNativeFallback(publication))
			return false;

		StartupNativeFallbackAuthorityState authority{
			.publication = publication,
			.fallbackActive = true,
		};
		if (!TryResolveStartupNativeFallback(authority) ||
			authority.fallbackActive ||
			TryResolveStartupNativeFallback(authority)) {
			return false;
		}

		authority = {
			.publication = publication,
			.fallbackActive = true,
		};
		authority.publication.latestRequestID = 18;
		if (TryResolveStartupNativeFallback(authority) ||
			!authority.fallbackActive) {
			return false;
		}
		authority.publication.latestRequestID = 17;
		authority.publication.authoritativeRequestValid = false;
		return !TryResolveStartupNativeFallback(authority) &&
		       authority.fallbackActive;
	}

	bool CoversStartupNativeFallbackAtomicInvalidation()
	{
		using State = StartupNativeFallbackAtomicState;
		std::atomic<State> state{ kStartupNativeFallbackActive };

		if (!TryResolveStartupNativeFallbackAtomic(state) ||
			IsStartupNativeFallbackActive(state.load(std::memory_order_acquire)) ||
			TryResolveStartupNativeFallbackAtomic(state)) {
			return false;
		}

		// Invalidation after a successful resolution must re-arm terminal fallback.
		InvalidateStartupNativeFallbackRetry(state);
		SetStartupNativeFallbackActive(state, false);
		auto observed = state.load(std::memory_order_acquire);
		if (!IsStartupNativeFallbackActive(observed) ||
			!IsStartupNativeFallbackRetryInvalidated(observed) ||
			TryResolveStartupNativeFallbackAtomic(state)) {
			return false;
		}

		// A resolution that follows invalidation must leave the terminal word intact.
		state.store(kStartupNativeFallbackActive, std::memory_order_release);
		InvalidateStartupNativeFallbackRetry(state);
		if (TryResolveStartupNativeFallbackAtomic(state))
			return false;
		SetStartupNativeFallbackActive(state, true);
		SetStartupNativeFallbackActive(state, false);
		observed = state.load(std::memory_order_acquire);
		if (!IsStartupNativeFallbackActive(observed) ||
			!IsStartupNativeFallbackRetryInvalidated(observed)) {
			return false;
		}

		// These two operations are the complete concurrent boundary. Regardless of
		// which wins, invalidation must leave terminal fallback armed.
		for (std::uint32_t iteration = 0; iteration < 128; ++iteration) {
			state.store(kStartupNativeFallbackActive, std::memory_order_release);
			std::binary_semaphore resolveStart{ 0 };
			std::binary_semaphore invalidateStart{ 0 };
			std::thread resolver([&] {
				resolveStart.acquire();
				(void)TryResolveStartupNativeFallbackAtomic(state);
			});
			std::thread invalidator([&] {
				invalidateStart.acquire();
				InvalidateStartupNativeFallbackRetry(state);
			});
			resolveStart.release();
			invalidateStart.release();
			resolver.join();
			invalidator.join();

			observed = state.load(std::memory_order_acquire);
			if (!IsStartupNativeFallbackActive(observed) ||
				!IsStartupNativeFallbackRetryInvalidated(observed)) {
				return false;
			}
		}

		return true;
	}

	constexpr bool CoversBoundedPostMutationRecovery()
	{
		PostMutationRecoveryAdmission state{
			.mutationEpoch = 17,
			.mutationStartTickMs = 1000,
			.currentTickMs = 2999,
			.emergencyAttemptDelayMs = 2000,
			.attemptConsumed = false,
			.recoveryOwned = true,
			.loadingSerialOwned = true,
			.cleanupAndTrimComplete = true,
			.retirementReady = true,
			.deviceHealthy = true,
			.targetValid = true,
			.emergencyMemorySafe = true,
		};
		if (SelectPostMutationRecoveryAction(state) !=
			PostMutationRecoveryAction::ContinueConservative) {
			return false;
		}
		state.currentTickMs = 3000;
		if (SelectPostMutationRecoveryAction(state) !=
			PostMutationRecoveryAction::AttemptOnce) {
			return false;
		}
		if (!CanQueuePostMutationEmergencyRecovery(false, false, false) ||
			CanQueuePostMutationEmergencyRecovery(true, false, false) ||
			CanQueuePostMutationEmergencyRecovery(false, true, false) ||
			CanQueuePostMutationEmergencyRecovery(true, true, false) ||
			CanQueuePostMutationEmergencyRecovery(true, false, true) ||
			CanQueuePostMutationEmergencyRecovery(false, true, true) ||
			CanQueuePostMutationEmergencyRecovery(true, true, true)) {
			return false;
		}
		// Reproduce the post-load loop: consuming the queue clears pending before
		// submit-stage stabilization can consume the emergency creator attempt. The
		// already-published recovery must still suppress another physical relatch.
		if (CanQueuePostMutationEmergencyRecovery(false, false, true))
			return false;

		PostMutationEmergencyRecoveryTiming timing{
			.progressPhase = PostMutationProgressPhase::MutationEntered,
			.mutationStartTickMs = 1000,
			.lastProgressTickMs = 1000,
			.currentTickMs = 2999,
			.initialDelayMs = 2000,
			.progressingStallDelayMs = 15000,
		};
		if (HasPostMutationEmergencyRecoveryStalled(timing))
			return false;
		timing.currentTickMs = 3000;
		if (!HasPostMutationEmergencyRecoveryStalled(timing))
			return false;
		// Contract publication and presentation stabilization are forward
		// progress. They must not be replaced by the short initial watchdog.
		timing.progressPhase = PostMutationProgressPhase::PresentationStabilizing;
		timing.lastProgressTickMs = 2500;
		timing.currentTickMs = 17499;
		if (HasPostMutationEmergencyRecoveryStalled(timing))
			return false;
		timing.currentTickMs = 17500;
		if (!HasPostMutationEmergencyRecoveryStalled(timing))
			return false;

		for (std::uint32_t bit = 0; bit < 8; ++bit) {
			auto blocked = state;
			switch (bit) {
			case 0:
				blocked.attemptConsumed = true;
				break;
			case 1:
				blocked.recoveryOwned = false;
				break;
			case 2:
				blocked.loadingSerialOwned = false;
				break;
			case 3:
				blocked.cleanupAndTrimComplete = false;
				break;
			case 4:
				blocked.retirementReady = false;
				break;
			case 5:
				blocked.deviceHealthy = false;
				break;
			case 6:
				blocked.targetValid = false;
				break;
			case 7:
				blocked.emergencyMemorySafe = false;
				break;
			default:
				return false;
			}
			if (SelectPostMutationRecoveryAction(blocked) !=
				PostMutationRecoveryAction::ContinueConservative) {
				return false;
			}
		}

		// Wall-clock termination is centralized outside this admission helper so
		// the caller can run one final fence/provider poll before failing. Even an
		// expired admission remains conservative here.
		state.attemptConsumed = true;
		state.currentTickMs = 16000;
		if (SelectPostMutationRecoveryAction(state) !=
			PostMutationRecoveryAction::ContinueConservative) {
			return false;
		}

		state.mutationEpoch = 0;
		if (SelectPostMutationRecoveryAction(state) !=
			PostMutationRecoveryAction::NotApplicable) {
			return false;
		}
		state.mutationEpoch = 17;
		state.mutationStartTickMs = 0;
		return SelectPostMutationRecoveryAction(state) ==
		       PostMutationRecoveryAction::NotApplicable;
	}

	constexpr bool CoversRelatchRetryPacing()
	{
		if (StartupPressureRetryFrames(120, 0, 6) != 120 ||
			StartupPressureRetryFrames(600, 0, 6) != 600 ||
			StartupPressureRetryFrames(600, 6500, 6) != 6 ||
			StartupPressureRetryFrames(120, 1500, 6) != 3 ||
			StartupPressureRetryFrames(120, 500, 6) != 1 ||
			StartupPressureRetryFrames(6, 1, 6) != 1 ||
			StartupPressureRetryFrames(1, 6500, 6) != 1)
			return false;

		RelatchRetryPacingAdmission state{
			.queuedFrame = 100,
			.currentFrame = 100,
			.delayFrames = 6,
			.bypassMultiFrameDelay = false,
		};
		if (!ShouldDeferRelatchForRetryPacing(state))
			return false;

		// Emergency recovery cannot spin within the queueing frame.
		state.bypassMultiFrameDelay = true;
		if (!ShouldDeferRelatchForRetryPacing(state))
			return false;

		// On the next frame it may waive only the remaining ordinary backoff.
		state.currentFrame = 101;
		if (ShouldDeferRelatchForRetryPacing(state))
			return false;
		state.bypassMultiFrameDelay = false;
		if (!ShouldDeferRelatchForRetryPacing(state))
			return false;

		state.currentFrame = 106;
		if (ShouldDeferRelatchForRetryPacing(state))
			return false;

		// A zero-delay request still observes the same-frame serialization floor.
		state.currentFrame = state.queuedFrame;
		state.delayFrames = 0;
		if (!ShouldDeferRelatchForRetryPacing(state))
			return false;
		state.currentFrame = 101;
		if (ShouldDeferRelatchForRetryPacing(state))
			return false;

		// A reset/wrap makes the old queued timestamp incomparable. Do not let
		// unsigned subtraction manufacture a very long or accidental retry delay.
		state.queuedFrame = 100;
		state.currentFrame = 1;
		state.delayFrames = 300;
		state.bypassMultiFrameDelay = false;
		if (ShouldDeferRelatchForRetryPacing(state))
			return false;

		state.queuedFrame = 0;
		state.currentFrame = 0;
		return !ShouldDeferRelatchForRetryPacing(state);
	}

	constexpr bool CoversPostMutationEmergencyMemoryAdmission()
	{
		if (kPostMutationEmergencyMinimumProjectionBytes !=
				4ull * 1024ull * 1024ull * 1024ull ||
			kPostMutationEmergencyCommitReserveBytes !=
				2ull * 1024ull * 1024ull * 1024ull ||
			GetPostMutationEmergencyProjectionMultiplier(true) != 4u ||
			GetPostMutationEmergencyProjectionMultiplier(false) != 8u) {
			return false;
		}

		PostMutationEmergencyMemoryAdmission admission{
			.systemCommitValid = true,
			.currentCommitBytes = 50,
			.commitLimitBytes = 100,
			.estimatedAdditionalBytes = 10,
			.projectionMultiplier = 4,
			.minimumProjectedAdditionalBytes = 24,
			.reserveBytes = 2,
		};
		auto evaluation = EvaluatePostMutationEmergencyMemory(admission);
		if (!evaluation.projectionValid ||
			evaluation.projectedAdditionalBytes != 40 ||
			evaluation.projectedCommitBytes != 90 ||
			evaluation.admissionLimitBytes != 98 ||
			!evaluation.safe ||
			!CanAdmitPostMutationEmergencyMemory(admission)) {
			return false;
		}

		// A fresh claim sample can move the same immutable 4x projection from
		// strictly safe to equality, which is deliberately rejected.
		admission.currentCommitBytes = 58;
		if (CanAdmitPostMutationEmergencyMemory(admission))
			return false;
		admission.currentCommitBytes = 59;
		if (CanAdmitPostMutationEmergencyMemory(admission))
			return false;
		admission.currentCommitBytes = 57;
		if (!CanAdmitPostMutationEmergencyMemory(admission))
			return false;

		// The floor dominates a small estimate; native restore retains 8x.
		admission.currentCommitBytes = 50;
		admission.estimatedAdditionalBytes = 5;
		if (EvaluatePostMutationEmergencyMemory(admission)
				.projectedAdditionalBytes != 24) {
			return false;
		}
		admission.projectionMultiplier = 8;
		if (EvaluatePostMutationEmergencyMemory(admission)
				.projectedAdditionalBytes != 40) {
			return false;
		}

		admission.systemCommitValid = false;
		if (CanAdmitPostMutationEmergencyMemory(admission))
			return false;
		admission.systemCommitValid = true;
		admission.commitLimitBytes = admission.reserveBytes;
		if (CanAdmitPostMutationEmergencyMemory(admission))
			return false;
		admission.commitLimitBytes = 100;
		admission.projectionMultiplier = 0;
		if (CanAdmitPostMutationEmergencyMemory(admission))
			return false;
		admission.projectionMultiplier = 4;
		admission.minimumProjectedAdditionalBytes = 0;
		admission.estimatedAdditionalBytes =
			std::numeric_limits<std::uint64_t>::max();
		if (CanAdmitPostMutationEmergencyMemory(admission))
			return false;

		admission.projectionMultiplier = 1;
		admission.estimatedAdditionalBytes = 10;
		admission.currentCommitBytes =
			std::numeric_limits<std::uint64_t>::max() - 5;
		return !CanAdmitPostMutationEmergencyMemory(admission);
	}

	constexpr bool CoversRelatchAllocationEstimate()
	{
		RelatchAllocationEstimate estimate{
			.currentBytes = 80,
			.targetBytes = 100,
			.reuseRenderTargets = true,
			.targetUsesVendorResources = true,
			.reuseSharedVendorResources = true,
			.canReuseVendorRuntime = true,
			.reuseWarmTargetRuntime = false,
			.targetVendorRuntimeReady = true,
			.recreateTargetVendorResources = false,
			.commonTargetVendorResourcesReady = true,
		};
		auto evaluation = EvaluateRelatchAllocation(estimate);
		if (evaluation.additionalBytes != 20 ||
			evaluation.requiresFullTargetAllocation) {
			return false;
		}

		// Identical logical keys do not reduce the estimate when the physical
		// target table or target vendor runtime must actually be recreated.
		estimate.currentBytes = estimate.targetBytes;
		estimate.reuseRenderTargets = false;
		evaluation = EvaluateRelatchAllocation(estimate);
		if (evaluation.additionalBytes != 100 ||
			!evaluation.requiresFullTargetAllocation) {
			return false;
		}
		estimate.reuseRenderTargets = true;
		estimate.recreateTargetVendorResources = true;
		if (EstimateRelatchAdditionalBytes(estimate) != 100)
			return false;
		estimate.recreateTargetVendorResources = false;
		estimate.commonTargetVendorResourcesReady = false;
		if (EstimateRelatchAdditionalBytes(estimate) != 100)
			return false;
		estimate.commonTargetVendorResourcesReady = true;
		estimate.canReuseVendorRuntime = false;
		if (EstimateRelatchAdditionalBytes(estimate) != 100)
			return false;
		estimate.reuseWarmTargetRuntime = true;
		if (EstimateRelatchAdditionalBytes(estimate) != 0)
			return false;

		// A plan that tears down shared resources or lacks the selected physical
		// runtime must budget the full target even when logical keys match.
		estimate.canReuseVendorRuntime = true;
		estimate.reuseWarmTargetRuntime = false;
		estimate.reuseSharedVendorResources = false;
		if (EstimateRelatchAdditionalBytes(estimate) != 100)
			return false;
		estimate.reuseSharedVendorResources = true;
		estimate.targetVendorRuntimeReady = false;
		if (EstimateRelatchAdditionalBytes(estimate) != 100)
			return false;

		// Vendor-only readiness is irrelevant to a provider-neutral target.
		estimate.targetUsesVendorResources = false;
		return EstimateRelatchAdditionalBytes(estimate) == 0;
	}

	constexpr bool CoversPostMutationSerializationRetirementAdmission()
	{
		PostMutationSerializationRetirementAdmission admission{
			.serializationEpoch = 11,
			.expectedSerializationEpoch = 11,
			.unresolvedPhysicalMutationEpoch = 0,
			.terminalFailureClaimed = false,
		};
		if (!CanRetirePostMutationSerialization(admission))
			return false;

		for (std::uint32_t failure = 0; failure < 5; ++failure) {
			auto rejected = admission;
			switch (failure) {
			case 0:
				rejected.serializationEpoch = 0;
				break;
			case 1:
				rejected.expectedSerializationEpoch = 0;
				break;
			case 2:
				rejected.expectedSerializationEpoch = 12;
				break;
			case 3:
				rejected.unresolvedPhysicalMutationEpoch = 11;
				break;
			case 4:
				rejected.terminalFailureClaimed = true;
				break;
			default:
				return false;
			}
			if (CanRetirePostMutationSerialization(rejected))
				return false;
		}
		return true;
	}

	constexpr bool CoversPostMutationProgressDeadlineSelection()
	{
		PostMutationTerminalDeadlinePolicy policy{
			.progressPhase = PostMutationProgressPhase::MutationEntered,
			.debuggerAttached = false,
			.stalledDeadlineMs = 15000,
			.progressingDeadlineMs = 60000,
			.debuggerDeadlineMs = 120000,
		};
		if (SelectPostMutationTerminalDeadline(policy) != 15000)
			return false;
		policy.progressPhase = PostMutationProgressPhase::None;
		if (IsPostMutationRecoveryActivelyProgressing(policy.progressPhase) ||
			SelectPostMutationTerminalDeadline(policy) != 15000) {
			return false;
		}
		policy.progressPhase =
			PostMutationProgressPhase::EmergencyRecoveryRequested;
		if (IsPostMutationRecoveryActivelyProgressing(
				policy.progressPhase) ||
			SelectPostMutationTerminalDeadline(policy) != 15000) {
			return false;
		}

		policy.progressPhase =
			PostMutationProgressPhase::RecoveryResourcesReady;
		if (IsPostMutationRecoveryActivelyProgressing(policy.progressPhase) ||
			SelectPostMutationTerminalDeadline(policy) != 15000) {
			return false;
		}
		policy.progressPhase =
			PostMutationProgressPhase::EmergencyCreatorClaimed;
		if (!IsPostMutationRecoveryActivelyProgressing(policy.progressPhase) ||
			SelectPostMutationTerminalDeadline(policy) != 60000) {
			return false;
		}
		policy.progressPhase =
			PostMutationProgressPhase::PresentationStabilizing;
		if (SelectPostMutationTerminalDeadline(policy) != 60000)
			return false;
		policy.debuggerAttached = true;
		return SelectPostMutationTerminalDeadline(policy) == 120000;
	}

	constexpr bool CoversExtendedRecoveryLivenessCue()
	{
		ExtendedRecoveryLivenessState state{
			.holdEpoch = 7,
			.holdStartTickMs = 100,
			.currentTickMs = 6599,
			.cueStartDelayMs = 6500,
			.terminalFailureClaimed = false,
		};
		if (ShouldShowExtendedRecoveryLivenessCue(state))
			return false;
		state.currentTickMs = 6600;
		if (!ShouldShowExtendedRecoveryLivenessCue(state))
			return false;
		state.terminalFailureClaimed = true;
		if (ShouldShowExtendedRecoveryLivenessCue(state))
			return false;
		state.terminalFailureClaimed = false;
		state.holdEpoch = 0;
		if (ShouldShowExtendedRecoveryLivenessCue(state))
			return false;
		state.holdEpoch = 7;
		state.holdStartTickMs = 0;
		return !ShouldShowExtendedRecoveryLivenessCue(state);
	}

	constexpr bool CoversPostMutationRecoveryTransitionTransfer()
	{
		PostMutationRecoveryTransitionTransfer transfer{
			.recoveryActive = true,
			.physicalMutationStarted = true,
			.recoveryEpoch = 3,
			.expectedRecoveryEpoch = 3,
			.transitionEpoch = 5,
			.expectedSourceTransitionEpoch = 5,
			.destinationTransitionEpoch = 7,
			.loadingSerial = 11,
			.currentLoadingSerial = 11,
		};
		if (!CanTransferPostMutationRecoveryTransition(transfer))
			return false;

		for (std::uint32_t bit = 0; bit < 8; ++bit) {
			auto stale = transfer;
			switch (bit) {
			case 0:
				stale.recoveryActive = false;
				break;
			case 1:
				stale.physicalMutationStarted = false;
				break;
			case 2:
				stale.expectedRecoveryEpoch = 0;
				break;
			case 3:
				++stale.recoveryEpoch;
				break;
			case 4:
				stale.expectedSourceTransitionEpoch = 0;
				break;
			case 5:
				++stale.transitionEpoch;
				break;
			case 6:
				stale.destinationTransitionEpoch = 0;
				break;
			case 7:
				++stale.currentLoadingSerial;
				break;
			default:
				return false;
			}
			if (CanTransferPostMutationRecoveryTransition(stale))
				return false;
		}
		return true;
	}

	constexpr bool CoversPostLoadRecoveryTransitionBinding()
	{
		PostLoadRecoveryTransitionBinding owner{
			.recoveryActive = true,
			.physicalMutationStarted = false,
			.recoveryEpoch = 7,
			.expectedRecoveryEpoch = 7,
			.transitionEpoch = 0,
			.expectedTransitionEpoch = 11,
			.loadingSerial = 13,
			.currentLoadingSerial = 13,
		};
		if (!CanBindPostLoadRecoveryTransition(owner))
			return false;
		owner.transitionEpoch = owner.expectedTransitionEpoch;
		if (!CanBindPostLoadRecoveryTransition(owner))
			return false;

		for (std::uint32_t bit = 0; bit < 7; ++bit) {
			auto stale = owner;
			switch (bit) {
			case 0:
				stale.recoveryActive = false;
				break;
			case 1:
				stale.physicalMutationStarted = true;
				break;
			case 2:
				stale.expectedRecoveryEpoch = 0;
				break;
			case 3:
				++stale.recoveryEpoch;
				break;
			case 4:
				stale.expectedTransitionEpoch = 0;
				break;
			case 5:
				++stale.transitionEpoch;
				break;
			case 6:
				++stale.currentLoadingSerial;
				break;
			default:
				return false;
			}
			if (CanBindPostLoadRecoveryTransition(stale))
				return false;
		}
		return true;
	}

	constexpr bool CoversPostLoadRecoveryRelatchOwnerSelection()
	{
		PostLoadRecoveryRelatchOwnership owner{
			.recoveryActive = true,
			.physicalMutationStarted = false,
			.recoveryEpoch = 7,
			.expectedRecoveryEpoch = 7,
			.transitionEpoch = 0,
			.targetTransitionEpoch = 11,
			.serializationEpoch = 0,
			.loadingSerial = 13,
			.currentLoadingSerial = 13,
		};
		if (SelectPostLoadRecoveryRelatchOwnerAction(owner) !=
			PostLoadRecoveryRelatchOwnerAction::BindTarget) {
			return false;
		}
		owner.transitionEpoch = owner.targetTransitionEpoch;
		if (SelectPostLoadRecoveryRelatchOwnerAction(owner) !=
			PostLoadRecoveryRelatchOwnerAction::EvaluateTarget) {
			return false;
		}

		owner.physicalMutationStarted = true;
		owner.transitionEpoch = 17;
		owner.serializationEpoch = 17;
		if (SelectPostLoadRecoveryRelatchOwnerAction(owner) !=
			PostLoadRecoveryRelatchOwnerAction::EvaluateTransferSource) {
			return false;
		}
		owner.targetTransitionEpoch = owner.serializationEpoch;
		if (SelectPostLoadRecoveryRelatchOwnerAction(owner) !=
			PostLoadRecoveryRelatchOwnerAction::EvaluateTarget) {
			return false;
		}

		owner.targetTransitionEpoch = 11;
		owner.transitionEpoch = 19;
		if (SelectPostLoadRecoveryRelatchOwnerAction(owner) !=
			PostLoadRecoveryRelatchOwnerAction::RejectStale) {
			return false;
		}
		owner.transitionEpoch = owner.serializationEpoch;
		owner.serializationEpoch = 0;
		if (SelectPostLoadRecoveryRelatchOwnerAction(owner) !=
			PostLoadRecoveryRelatchOwnerAction::RejectStale) {
			return false;
		}
		owner.serializationEpoch = owner.transitionEpoch;
		owner.recoveryActive = false;
		return SelectPostLoadRecoveryRelatchOwnerAction(owner) ==
		       PostLoadRecoveryRelatchOwnerAction::RejectStale;
	}

	constexpr bool CoversMissedLoadingMenuCloseReconciliation()
	{
		MissedLoadingMenuCloseAdmission state{
			.armed = true,
			.eventOpen = true,
			.serialOpen = true,
			.stateMirrorAvailable = true,
			.stateMirrorClosed = true,
			.uiMirrorAvailable = true,
			.uiMirrorClosed = true,
			.openGenerationAuthorized = true,
			.completedWorldFrameAvailable = true,
			.firstClosedWorldFrameRecorded = false,
			.eventGeneration = 5,
			.expectedEventGeneration = 5,
			.loadingSerial = 7,
			.expectedLoadingSerial = 7,
			.completedWorldFrame = 101,
			.armWorldFrame = 100,
			.firstClosedWorldFrame = 0,
		};
		if (SelectMissedLoadingMenuCloseAction(state) !=
			MissedLoadingMenuCloseAction::RecordFirstClosedWorldFrame) {
			return false;
		}
		state.firstClosedWorldFrameRecorded = true;
		state.firstClosedWorldFrame = state.completedWorldFrame;
		if (SelectMissedLoadingMenuCloseAction(state) !=
			MissedLoadingMenuCloseAction::Wait) {
			return false;
		}
		++state.completedWorldFrame;
		if (SelectMissedLoadingMenuCloseAction(state) !=
			MissedLoadingMenuCloseAction::PublishClose) {
			return false;
		}

		auto stale = state;
		++stale.eventGeneration;
		if (SelectMissedLoadingMenuCloseAction(stale) !=
			MissedLoadingMenuCloseAction::Disarm) {
			return false;
		}
		stale = state;
		stale.uiMirrorClosed = false;
		if (SelectMissedLoadingMenuCloseAction(stale) !=
			MissedLoadingMenuCloseAction::ResetClosedWorldFrame) {
			return false;
		}
		stale = state;
		stale.completedWorldFrame = stale.armWorldFrame;
		if (SelectMissedLoadingMenuCloseAction(stale) !=
			MissedLoadingMenuCloseAction::ResetClosedWorldFrame) {
			return false;
		}
		stale = state;
		stale.openGenerationAuthorized = false;
		return SelectMissedLoadingMenuCloseAction(stale) ==
		       MissedLoadingMenuCloseAction::ResetClosedWorldFrame;
	}

	constexpr bool CoversPresentationDeadlineActions()
	{
		return SelectPresentationDeadlineAction(false, false) ==
		           PresentationDeadlineAction::ReleasePresentation &&
		       SelectPresentationDeadlineAction(true, false) ==
		           PresentationDeadlineAction::RequestPreMutationFallback &&
		       SelectPresentationDeadlineAction(false, true) ==
		           PresentationDeadlineAction::ContinueCoveredRecovery &&
		       SelectPresentationDeadlineAction(true, true) ==
		           PresentationDeadlineAction::ContinueCoveredRecovery &&
		       !OwnsPresentationDeadlineFallback(5, 5, 0, 13) &&
		       OwnsPresentationDeadlineFallback(5, 5, 0, 0) &&
		       OwnsPresentationDeadlineFallback(5, 5, 13, 13) &&
		       !OwnsPresentationDeadlineFallback(0, 5, 0, 13) &&
		       !OwnsPresentationDeadlineFallback(5, 7, 13, 13) &&
		       !OwnsPresentationDeadlineFallback(5, 5, 11, 13);
	}

	constexpr bool CoversPreMutationNativeFallbackDeadlineTransfer()
	{
		PreMutationNativeFallbackDeadlineClock clock{
			.fallbackLoadingSerial = 13,
			.currentLoadingSerial = 13,
			.fallbackStartTickMs = 1000,
			.currentLoadingCloseTickMs = 0,
			.currentLoadingSerialOpen = false,
		};
		if (SelectPreMutationNativeFallbackStartTick(clock) != 1000)
			return false;

		clock.currentLoadingSerial = 14;
		clock.currentLoadingSerialOpen = true;
		clock.currentLoadingCloseTickMs = 20000;
		if (SelectPreMutationNativeFallbackStartTick(clock) != 0)
			return false;

		clock.currentLoadingSerialOpen = false;
		clock.currentLoadingCloseTickMs = 25000;
		const auto transferredStartTickMs =
			SelectPreMutationNativeFallbackStartTick(clock);
		if (transferredStartTickMs != 25000 ||
			HasElapsedMonotonicDeadline(
				transferredStartTickMs,
				39999,
				15000) ||
			!HasElapsedMonotonicDeadline(
				transferredStartTickMs,
				40000,
				15000)) {
			return false;
		}

		// Once the transferred tuple is published, repeated callbacks for that
		// same serial retain its original close tick rather than renewing it.
		clock.fallbackLoadingSerial = 14;
		clock.fallbackStartTickMs = 25000;
		clock.currentLoadingCloseTickMs = 31000;
		if (SelectPreMutationNativeFallbackStartTick(clock) != 25000)
			return false;

		clock.currentLoadingSerial = 15;
		clock.currentLoadingCloseTickMs = 0;
		if (SelectPreMutationNativeFallbackStartTick(clock) != 0)
			return false;
		clock.currentLoadingCloseTickMs = 50000;
		return SelectPreMutationNativeFallbackStartTick(clock) == 50000;
	}

	constexpr PostMutationTerminalAdmission MakePostMutationTerminalAdmission()
	{
		return {
			.serializationEpoch = 17,
			.expectedSerializationEpoch = 17,
			.unresolvedPhysicalMutationEpoch = 17,
			.chainSerial = 23,
			.expectedChainSerial = 23,
			.chainStartTickMs = 1000,
			.expectedChainStartTickMs = 1000,
			.currentTickMs = 16000,
			.terminalDeadlineMs = 15000,
			.terminalAlreadySignaled = false,
		};
	}

	constexpr bool CoversPostMutationTerminalLiveOwnerAdmission()
	{
		auto state = MakePostMutationTerminalAdmission();
		if (!CanClaimPostMutationTerminalFailure(state))
			return false;

		// Coherent physical publication may clear the physical epoch while the
		// serialization owner remains live until stereo presentation retires it.
		state.unresolvedPhysicalMutationEpoch = 0;
		if (!CanClaimPostMutationTerminalFailure(state))
			return false;

		state = MakePostMutationTerminalAdmission();
		state.serializationEpoch = 0;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		state.expectedSerializationEpoch = 0;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		++state.serializationEpoch;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		++state.unresolvedPhysicalMutationEpoch;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		state.terminalAlreadySignaled = true;
		return !CanClaimPostMutationTerminalFailure(state);
	}

	constexpr bool CoversPostMutationTerminalExactChainAdmission()
	{
		auto state = MakePostMutationTerminalAdmission();
		state.chainSerial = 0;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		state.expectedChainSerial = 0;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		++state.chainSerial;
		return !CanClaimPostMutationTerminalFailure(state);
	}

	constexpr bool CoversPostMutationTerminalDeadlineAdmission()
	{
		auto state = MakePostMutationTerminalAdmission();
		state.currentTickMs = 15999;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state.currentTickMs = 16000;
		if (!CanClaimPostMutationTerminalFailure(state))
			return false;

		// Zero is an explicit immediate-terminal request, not an elapsed timeout.
		state.currentTickMs = state.chainStartTickMs;
		state.terminalDeadlineMs = 0;
		return CanClaimPostMutationTerminalFailure(state);
	}

	constexpr bool CoversPostMutationTerminalNonRenewal()
	{
		auto state = MakePostMutationTerminalAdmission();
		// Rewriting the start tick under the same chain identity cannot extend the
		// original deadline or manufacture a different terminal claim.
		state.chainStartTickMs = 2000;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		state.expectedChainStartTickMs = 2000;
		if (CanClaimPostMutationTerminalFailure(state))
			return false;
		state = MakePostMutationTerminalAdmission();
		state.expectedChainStartTickMs = 0;
		return !CanClaimPostMutationTerminalFailure(state);
	}

	constexpr bool CoversMenuContextInvalidationDeferral()
	{
		return !ShouldDeferMenuContextInvalidation(100, 100, false) &&
		       ShouldDeferMenuContextInvalidation(100, 100, true) &&
		       !ShouldDeferMenuContextInvalidation(99, 100, true) &&
		       !ShouldDeferMenuContextInvalidation(
				   std::numeric_limits<std::uint32_t>::max(),
				   100,
				   true);
	}

	constexpr bool CoversMenuPresentationDecisionLatching()
	{
		// Closing between eyes cannot drop the peer eye out of an established
		// committed-layer presentation.
		const bool firstEyeAttempt = ResolveMenuPresentationAttempt(
			false, false, true, true);
		const bool secondEyeAfterClose = ResolveMenuPresentationAttempt(
			true, firstEyeAttempt, false, false);
		// Opening between eyes cannot pull only the peer eye into the menu path.
		const bool firstEyeNoAttempt = ResolveMenuPresentationAttempt(
			false, false, false, false);
		const bool secondEyeAfterOpen = ResolveMenuPresentationAttempt(
			true, firstEyeNoAttempt, true, true);
		return firstEyeAttempt && secondEyeAfterClose &&
		       !firstEyeNoAttempt && !secondEyeAfterOpen &&
		       ResolveMenuPresentationAttempt(false, false, true, false) &&
		       ResolveMenuPresentationAttempt(false, false, false, true);
	}

	static_assert(CoversWorkGateMasks());
	static_assert(CoversWorkGateState());
	static_assert(CoversGameEntryConvergence());
	static_assert(CoversStartupMainMenuStateDefinition());
	static_assert(CoversStartupRenderScaleDirectHandoff());
	static_assert(CoversRenderScaleRuntimeActivation());
	static_assert(CoversRenderTransitionCoverAdmission());
	static_assert(CoversLoadingFadeHoldAdmission());
	static_assert(CoversLoadingPresentationReleaseAdmission());
	static_assert(CoversSerializedPresentationReadiness());
	static_assert(CoversStabilizerDestinationSyncReadiness());
	static_assert(CoversBufferedDoorRequestCoalescing());
	static_assert(CoversPhysicalRelatchFrameAdmission());
	static_assert(CoversConsumedEmergencyRecoveryAdmission());
	static_assert(CoversPresentationStabilizationSelection());
	static_assert(CoversLifecycleMutationAdmission());
	static_assert(CoversDispatchAdmission());
	static_assert(CoversMainPassProviderQuiesceAdmission());
	static_assert(CoversNativeRestorePresentationAdmission());
	static_assert(CoversInactiveContractNativeReleaseAdmission());
	static_assert(kNativeRestoreMaximumRecoveryAttempts == 2u);
	static_assert(CoversBoundedNativeRestorePresentationRecovery());
	static_assert(CoversVendorResourcePredicates());
	static_assert(CoversStereoRelatchAdmission());
	static_assert(CoversNativeRestoreSequence());
	static_assert(CoversProvenNativeRestoreRetirementResume());
	static_assert(CoversNativeRestoreActionSelection());
	static_assert(CoversNativeRestoreTeardownDisposition());
	static_assert(CoversNativeRestoreOperationStrength());
	static_assert(CoversNativeRestoreOwnership());
	static_assert(CoversStableNativeRestorePreservation());
	static_assert(CoversSystemCommitProjectionGuard());
	static_assert(CoversStableDoorContractRetention());
	static_assert(CoversNativeRestoreMemoryReliefOwnership());
	static_assert(CoversDeferredDispatchSelection());
	static_assert(CoversSubmitStagePromotionAdmission());
	static_assert(CoversProofDrivenPromotionAdmission());
	static_assert(CoversReadinessRetryAdmission());
	static_assert(CoversInitialRelatchPacing());
	static_assert(CoversStereoDispatchContractIdentity());
	static_assert(CoversPendingVendorResetOwnership());
	static_assert(CoversDLSSReadinessTiers());
	static_assert(CoversDLSSSlotRecycleOwnership());
	static_assert(CoversSynchronousVendorLifecycleRebind());
	static_assert(CoversNativeRestoreSuccessorAdmission());
	static_assert(CoversProviderRetirementSuccessorAdmission());
	static_assert(CoversAppliedContractGenerationSelection());
	static_assert(CoversVendorEvaluationRelatchSelection());
	static_assert(CoversPhysicalRelatchAdmission());
	static_assert(CoversVendorEvaluationGenerationSelection());
	static_assert(CoversRelatchResourceTrackingSyncAdmission());
	static_assert(CoversVendorPresentationContractAdmission());
	static_assert(CoversPostLoadRecoverySettleDeadline());
	static_assert(CoversPostLoadRecoveryDeadlineAdmission());
	static_assert(CoversPostLoadVendorTeardownOnlyAdmission());
	static_assert(CoversPostLoadRecoveryStableFallbackOwnership());
	static_assert(CoversPostLoadStableFallbackRequestAction());
	static_assert(CoversStartupNativeFallbackExplicitRetryAdmission());
	static_assert(CoversStartupNativeFallbackControlActions());
	static_assert(CoversBoundedPostMutationRecovery());
	static_assert(CoversRelatchRetryPacing());
	static_assert(CoversPostMutationEmergencyMemoryAdmission());
	static_assert(CoversRelatchAllocationEstimate());
	static_assert(CoversPostMutationSerializationRetirementAdmission());
	static_assert(CoversExtendedRecoveryLivenessCue());
	static_assert(CoversPostMutationProgressDeadlineSelection());
	static_assert(CoversPostLoadRecoveryTransitionBinding());
	static_assert(CoversPostLoadRecoveryRelatchOwnerSelection());
	static_assert(CoversPostMutationRecoveryTransitionTransfer());
	static_assert(CoversPresentationDeadlineActions());
	static_assert(CoversPreMutationNativeFallbackDeadlineTransfer());
	static_assert(CoversMissedLoadingMenuCloseReconciliation());
	static_assert(CoversPostMutationTerminalLiveOwnerAdmission());
	static_assert(CoversPostMutationTerminalExactChainAdmission());
	static_assert(CoversPostMutationTerminalDeadlineAdmission());
	static_assert(CoversPostMutationTerminalNonRenewal());
	static_assert(CoversMenuContextInvalidationDeferral());
	static_assert(CoversMenuPresentationDecisionLatching());
}

int main()
{
	return CoversStartupNativeFallbackAtomicInvalidation() ? 0 : 1;
}
