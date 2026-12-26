#pragma once

#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/VR/StabilizerIntegration.h"
#include "RE/B/BarterMenu.h"
#include "RE/D/DialogueMenu.h"
#include "RE/R/RaceSexMenu.h"
#include "RE/S/StatsMenu.h"
#include "State.h"
#include "Utils/Game.h"
#include <atomic>
#include <cstdint>
#include <memory>
#include <mutex>
#include <utility>

namespace UpscalingDetail
{
	extern std::mutex g_vrLoadingMenuGateReconciliationMutex;

	extern std::atomic_uint64_t g_vrLoadingTransitionSerial;

	extern std::atomic_bool g_vrLoadingTransitionSerialOpen;

	extern std::mutex g_vrLoadingTransitionSerialMutex;

	class ScopedVRLoadingSerialReadOwner
	{
	public:
		explicit ScopedVRLoadingSerialReadOwner(const std::unique_lock<std::mutex>& a_owner) noexcept :
			previousOwner(std::exchange(currentOwner, std::addressof(a_owner)))
		{}

		~ScopedVRLoadingSerialReadOwner() { currentOwner = previousOwner; }
		ScopedVRLoadingSerialReadOwner(const ScopedVRLoadingSerialReadOwner&) = delete;
		ScopedVRLoadingSerialReadOwner& operator=(const ScopedVRLoadingSerialReadOwner&) = delete;

		/** Acquire query ownership unless this thread already owns the same mutex here. */
		static std::unique_lock<std::mutex> LockForQuery()
		{
			std::unique_lock lock(g_vrLoadingTransitionSerialMutex, std::defer_lock);
			if (!currentOwner || currentOwner->mutex() != &g_vrLoadingTransitionSerialMutex || !currentOwner->owns_lock())
				lock.lock();
			return lock;
		}

	private:
		static inline thread_local const std::unique_lock<std::mutex>* currentOwner = nullptr;
		const std::unique_lock<std::mutex>* previousOwner;
	};

	extern VRVendorRelatchPolicy::LoadingMenuClose g_vrDeferredPostLoadFSRReset;

	extern std::atomic_uint64_t g_vrRetainedPostLoadPresentationSerial;

	extern std::atomic_uint32_t g_vrRetainedPostLoadPresentationCloseFrame;

	extern std::atomic_uint32_t g_vrLoadingTransitionSourceCellFormID;

	extern std::atomic_uint32_t g_vrLoadingTransitionDestinationCellFormID;

	extern std::atomic_uint32_t g_vrLoadingTransitionDestinationObservationWorldFrame;

	extern std::atomic_uint32_t g_vrLastResolvedWorldCellFormID;

	extern std::atomic_uint32_t g_vrLoadingTransitionCloseFrame;

	extern std::atomic_uint64_t g_vrLoadingTransitionCloseTickMs;

	extern std::atomic_uint64_t g_neuralMenuQueryEpoch;

	uint32_t GetVRPlayerCellFormID();

	void ClearVRFpsStabilizerPendingSyncLocked(Upscaling& a_upscaling);

	inline constexpr uint32_t kVRFastTravelMenuHandoffFrames = 4u;

	inline constexpr uint32_t kVRClosedBarterFastTravelWindowFrames = 1800u;

	inline constexpr uint32_t kVROrphanBarterMenuReopenGuardFrames = 60u;

	inline constexpr uint32_t kVRDLSSRapidRenderScaleFlipWindowFrames = 1800;

	inline constexpr uint32_t kVRDLSSRapidTransitionGuardFrames = 180;

	inline constexpr uint32_t kVRDLSSRapidTransitionCleanEyeMask = 0x3u;

	inline constexpr uint32_t kVRRenderScaleRapidRelatchWindowFrames = kVRDLSSRapidRenderScaleFlipWindowFrames;

	inline constexpr uint32_t kVRRenderScaleMemoryReliefFrames = kVRDLSSRapidTransitionGuardFrames;

	inline constexpr uint32_t kVRRenderScaleMemoryReliefCleanEyeMask = 0x3u;

	VRVendorRelatchPolicy::LoadingMenuClose TryReconcileMissedVRLoadingMenuClose(Upscaling& a_upscaling);

	inline bool IsVRRuntimeActive()
	{
		return globals::game::isVR;
	}

	bool IsLoadingMenuContextActive();

	bool IsLoadingMenuPhysicallyOpen();

	bool IsNonLoadingVRGameMenuPresentationContextActive();

	bool IsNonLoadingVRMenuPresentationContextActive();

	bool IsLoadingTransitionTailActive(const State* a_state);

	bool IsVRRenderScaleCurrentOrTargetRelevant(const Upscaling& a_upscaling);

	bool IsVRRenderScaleTransitionSafetyRelevant(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsVRRenderScaleTransitionSafetyRelevant(const Upscaling& a_upscaling);

	bool ShouldIncludeInactiveVRVendorReset(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsSaveLoadTransitionContextActive(const State* a_state);

	bool IsSaveLoadMutationContextActive(const State* a_state);

	bool IsSaveLoadTransitionContextActive();

	bool IsVRRenderScalePostLoadResetRelevant(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod);

	bool IsVRRenderScalePostLoadResetRelevant(const Upscaling& a_upscaling);

	bool IsUpscalingLoadTransitionContextActive(const Upscaling& a_upscaling, const State* a_state);

	bool IsUpscalingLoadTransitionContextActive(const Upscaling& a_upscaling);

	bool IsVRTransitionPresentationProtectionActive(const Upscaling& a_upscaling, const State* a_state);

	bool IsVRLoadingPresentationTailActive(const State* a_state);

	bool IsVRLoadingPresentationContextActive(const State* a_state);

	bool IsCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling& a_upscaling,
		uint64_t a_transitionEpoch);

	bool IsExactCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling& a_upscaling,
		uint64_t a_transitionEpoch);

	bool IsVRFpsStabilizerDoorHandoffProfile(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		uint64_t a_transitionEpoch,
		uint32_t a_closeFrame,
		uint64_t a_currentLoadingSerial);

	bool HasResolvedVRFpsStabilizerDoorHandoffContext(
		const Upscaling& a_upscaling,
		const State* a_state,
		uint32_t a_closeFrame);

	template <class Controller>
	bool IsAppliedVRFpsStabilizerDoorHandoffReadyForPresentation(
		const Upscaling& a_upscaling,
		const Controller& a_controller,
		Upscaling::UpscaleMethod a_upscaleMethod,
		uint32_t a_contractGeneration)
	{
		const auto* state = globals::state;
		const uint32_t closeFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		const auto& applied = a_controller.applied;
		return HasResolvedVRFpsStabilizerDoorHandoffContext(a_upscaling, state, closeFrame) &&
		       !IsNonLoadingVRMenuPresentationContextActive() &&
		       (a_controller.state == Upscaling::VRRenderScaleTransitionState::Stabilizing ||
				   a_controller.state == Upscaling::VRRenderScaleTransitionState::Active) &&
		       a_controller.targetEpoch == applied.transitionEpoch &&
		       applied.active &&
		       IsVRFpsStabilizerDoorHandoffProfile(
				   applied,
				   a_controller.targetEpoch,
				   closeFrame,
				   g_vrLoadingTransitionSerial.load(
					   std::memory_order_acquire)) &&
		       applied.method == a_upscaleMethod &&
		       applied.contractGeneration != 0 &&
		       applied.contractGeneration == a_contractGeneration;
	}

	bool IsVRFpsStabilizerDoorHandoffPending(const Upscaling& a_upscaling);

	void MarkVRFpsStabilizerDoorRelatchQueued(
		Upscaling& a_upscaling,
		uint32_t a_minDelayFrames = 0);

	bool IsVRLoadingSubmitProtectionContextActive(const Upscaling& a_upscaling, const State* a_state);

	bool HasCompletedVRWorldFrameAfterLatestLoad(const State* a_state);

	bool IsExplicitSettingsVRRenderScaleTransitionOrigin(Upscaling::VRUpscalingTransitionOrigin a_origin);

	bool ShouldDeferExplicitVRRenderScaleRelatch(
		const Upscaling& a_upscaling,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		const State* a_state,
		uint64_t a_transitionEpoch);

	bool HasTerminalVRFpsStabilizerFallbackForCurrentLoad();

	void QueueVRFpsStabilizerSyncForCurrentLoadIfNeeded(Upscaling& a_upscaling);

	bool HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(const Upscaling& a_upscaling);

	bool UsesVRRenderScaleStartupActivationProtection(
		const Upscaling& a_upscaling,
		const State* a_state,
		bool a_activationTarget);

	bool CanActivateVRRenderScaleRuntime(const Upscaling& a_upscaling);

	bool CanStartVRRenderScaleRuntime(const Upscaling& a_upscaling);

	bool ShouldBlockVRRenderScaleBootLatchForPendingWork(const Upscaling& a_upscaling);

	bool QueueDeferredVRRenderScaleActivationIfReady(Upscaling& a_upscaling);

	bool IsVRTransitionMaskRepairSafetyContextActive(const State* a_state);

	bool IsVRFixedVendorRuntimeStableForPostLoad(const Upscaling& a_upscaling);

	bool IsVRFixedVendorPostLoadResetNoOp(const Upscaling& a_upscaling);

	bool ShouldDeferVRTransitionMaskRepair(const Upscaling& a_upscaling, const State* a_state);

	bool ShouldDeferVRLoadingPresentationMaskRepair(
		const Upscaling& a_upscaling,
		const State* a_state);

	bool ShouldDeferVRProjectedMaskRepair(const Upscaling& a_upscaling, const State* a_state);

	bool ShouldBypassVRFoveatedVendorDispatchForTransition(const Upscaling& a_upscaling, const State* a_state);

	bool IsMainMenuContextActive();

	bool IsMainOrLoadingMenuContextActive();

	bool IsVRNativeVendorDirectMenuPresentationContextActive(const Upscaling& a_upscaling, const State* a_state);

	bool IsRaceSexMenuContextActive(RE::UI* a_ui);

	bool IsStatsMenuContextActive();

	bool IsDialogueMenuContextActive();

	bool IsVRActivationPromptContextActive();

	bool IsVRObservedProjectedMenuTailActive(const State* a_state);

	bool IsVRRaceSexMenuEventContextActive(const State* a_state);

	bool IsBeforeFirstCompletedVRWorldFrame(const State* a_state);

	void TraceVRRaceSexStartupSignal(const char* a_source, bool a_forceLog = false);

	bool IsVRMenuBridgeTraceTailActive(const State* a_state);
}
