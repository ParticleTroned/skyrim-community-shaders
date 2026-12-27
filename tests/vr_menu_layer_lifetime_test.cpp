#include "Features/Upscaling/VRVendorRelatchPolicy.h"
#include "Features/Upscaling/VRLoadingState.h"

#include <algorithm>
#include <atomic>
#include <cstdint>
#include <iostream>
#include <limits>
#include <memory>
#include <stdexcept>
#include <string_view>

namespace
{
#include "vr_map_event_state_under_test.h"
	static_assert(std::atomic<VRMapMenuEventState>::is_always_lock_free);
	using UpscalingDetail::GetVRLoadingState;
	bool explicitMenu = true;
	bool activationPrompt = false;
	bool presentationTail = false;
	bool stableStartupDestination = false;
	bool csMenu = false;
	bool loadingPresentation = false;
	bool loadingSubmitProtection = false;
	uint32_t menuQueries = 0;
	uint32_t tailQueries = 0;
	uint32_t g_vrMenuSemanticEpochDepth = 0;
	uint32_t g_vrMenuBridgeDirectDrawDepth = 0;
	const void* higherCallContext = nullptr;
	bool AreVRMenuBridgeDrawScopesClosed() { return !higherCallContext && g_vrMenuBridgeDirectDrawDepth == 0; }
#include "vr_menu_bridge_scope_under_test.h"
	bool IsCommunityShadersMenuOpen() { return csMenu; }
	bool ShouldEmitUpscalingDiagLogs() { return false; }
	void Require(bool a_condition, const char* a_message)
	{
		if (!a_condition)
			throw std::runtime_error(a_message);
	}
}
namespace RE
{
	struct MapMenu
	{
		static constexpr auto MENU_NAME = "MapMenu";
	};
	struct LoadingMenu
	{
		static constexpr std::string_view MENU_NAME = "Loading Menu";
	};
	struct DialogueMenu
	{
		static constexpr std::string_view MENU_NAME = "Dialogue Menu";
	};
	struct MenuOpenCloseEvent
	{
		std::string_view menuName;
		bool opening;
	};
	struct UI
	{
		bool paused = false;
		bool GameIsPaused() const { return paused; }
	};
}
namespace globals
{
	struct State
	{
		bool isMapMenuOpen = false;
		uint32_t frameCount = 0;
		std::atomic_uint32_t frameCountAtomic{ 0 };
	} stateValue;
	State* state = &stateValue;
	namespace game
	{
		bool isVR = true;
		RE::UI uiValue;
		RE::UI* ui = &uiValue;
	}
}
namespace
{
#include "vr_map_context_under_test.h"
	std::atomic_bool g_vrStatsMenuOpenFromEvent{ false };
	std::atomic_bool g_vrDialogueMenuOpenFromEvent{ false };
	std::atomic_bool g_vrRaceSexMenuOpenFromEvent{ false };
	bool IsMainMenuContextActive() { return false; }
	bool IsLoadingMenuContextActive() { return false; }
	bool IsVRLoadingPresentationContextActive(const globals::State*) { return loadingPresentation; }
	template <class T>
	bool IsVRLoadingSubmitProtectionContextActive(const T&, const globals::State*)
	{
		return loadingSubmitProtection;
	}
	bool IsSkyrimMenuPresentationContextActive(const void*, bool = false)
	{
		++menuQueries;
		return explicitMenu;
	}
	bool IsVRActivationPromptContextActive() { return globals::game::isVR && activationPrompt; }
	bool IsStatsMenuContextActive() { return g_vrStatsMenuOpenFromEvent.load(); }
	bool IsDialogueMenuContextActive() { return g_vrDialogueMenuOpenFromEvent.load(); }
	bool IsKnownGameMenuContextActive(bool = false);
#include "vr_explicit_menu_context_under_test.h"
#include "vr_known_menu_context_under_test.h"
#include "vr_non_loading_menu_context_under_test.h"
	using State = globals::State;
	std::atomic_uint32_t g_vrMenuPresentationTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrDialogueCloseTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrLoadingMenuPresentationTailEndFrame{ 0 };
	bool HasStableVRStartupDestination() { return stableStartupDestination; }
#include "vr_menu_frame_tail_under_test.h"
	bool IsVRMenuPresentationTailActive(const globals::State* state)
	{
		++tailQueries;
		return presentationTail || IsFrameTailActive(state, g_vrMenuPresentationTailEndFrame) || HasPendingVRLoadingMenuTail(state);
	}
#include "vr_menu_presentation_tail_under_test.h"
}
namespace logger
{
	template <class... Args>
	void debug(const char*, const Args&...)
	{}
}

struct Upscaling
{
	enum class NeuralStereoFallbackReason
	{
		SubmitPresentationGate
	};
	static constexpr size_t kVRMenuTransactionMaxEpochs = 32;
#include "vr_menu_transaction_under_test.h"
	struct Texture
	{
		bool srv = true;
		bool resource = true;
	};
	VRMenuFrameTransaction vrMenuFrameTransaction;
	std::unique_ptr<Texture> vrMenuFinalCompositeLayer = std::make_unique<Texture>();
	std::unique_ptr<Texture> vrMenuCommittedCompositeLayer = std::make_unique<Texture>();
	uint32_t vrMenuFinalCompositeFrame = UINT32_MAX;
	uint32_t vrMenuFinalCompositeLayerDrawCount = 0;
	uint32_t vrMenuDrawInterfaceDepth = 0;
	bool vrMenuParallelBridgeDrawInProgress = false;
	bool vrMenuCommittedLayerValid = false;
	bool vrMenuCommittedLayerOpaque = false;
	uint32_t vrMenuCommittedLayerFrame = UINT32_MAX;
	uint32_t vrMenuCommittedLayerOperationCount = 0;
	uint32_t vrMenuCommittedLayerPlanGeneration = 0;
	uint64_t vrMenuCommittedLayerGeneration = 0;
	uint32_t activePlanGeneration = 1;
	std::atomic<uint64_t> vrMenuPresentationContextChangeSequence{ 0 };
	uint64_t vrMenuPresentationContextChangeConsumedSequence = 0;
	bool vrMapMenuUISupersamplingActive = false;
	uint64_t vrMenuDesktopPairGeneration = 0;
	uint32_t vrMenuDesktopPairFrame = UINT32_MAX;
	uint32_t vrMenuDesktopPairPlanGeneration = 0;
	uint32_t vrMenuDesktopPairReadyMask = 0;
	bool vrMenuDesktopPairPendingPresent = false;
	uint32_t vrMenuDesktopRetainedPairPlanGeneration = 0;
	bool vrMenuDesktopRetainedPairValid = false;
	bool transportPresent = true;
	bool IsVRMenuTransportContractPresent() const { return transportPresent; }
	bool RequiresNeuralMenuLayer(uint32_t currentFrame) const
	{
#include "vr_neural_menu_requirement_under_test.h"
		return requiresNeuralMenuLayer();
	}
	bool CanCaptureBridge(bool menuWorldUIBridge, bool statsWorldUIEligible,
		bool mapWorldUIEligible, bool dialogueWorldUIEligible, bool activationWorldUIEligible,
		bool loadingDirectBridge, bool mainMenuDirectBridge, uint64_t contextChangeSequence) const
	{
		auto decide = [](const char*, bool result) { return result; };
#include "vr_menu_capture_owner_under_test.h"
		return true;
	}

	uint32_t GetActiveVRRenderScaleContractGeneration() const { return activePlanGeneration; }
	bool IsVRMapMenuPresentationActive() const;
	void ReleaseVRMapMenuUISupersampling() { vrMapMenuUISupersamplingActive = false; }
	void PoisonVRMenuFrameTransaction(const char*) { vrMenuFrameTransaction.poisoned = true; }
	void BeginVRMenuFinalCompositeFrame(uint32_t);
	void ResetVRMenuDesktopEyePairState();
	void InvalidateVRMenuCommittedLayer(const char*);
	void NotifyVRMenuPresentationContextChange(const char*);
	void ConsumeVRMenuPresentationContextChange(uint32_t);
	bool AreVRMenuCaptureScopesClosed() const noexcept;
	bool SealVRMenuFrameTransaction(uint32_t);
	bool CanPresentVRMenuCommittedLayer(uint32_t) const;
	bool CanContinueVRDialogueFoveation(bool) const;
	bool CanPresentDesktopLayer(void*);
	bool CaptureVRMapMenuLayer(uint32_t) { return false; }
	bool PrepareHeadsetMenuTransaction(uint32_t currentFrame)
	{
		const bool vrRenderScaleMode = globals::game::isVR;
		[[maybe_unused]] NeuralStereoFallbackReason neuralSubmitAdmissionFallbackReason{};
#include "vr_menu_submit_admission_under_test.h"
		return true;
	}
	struct HeadsetMenuState
	{
		bool liveSceneMenuPause;
		bool menuTextProtectionContext;
		bool menuDecisionAlreadyLatched;
		bool lateMenuCompositeReady;
	};
	HeadsetMenuState ReadHeadsetMenuState(uint32_t currentFrame) const
	{
		const bool vrRenderScaleMode = globals::game::isVR;
		const bool presentationRenderTarget = false;
		const bool currentMenuPresentationContext = IsVRMenuPresentationContextActive();
		const bool communityShadersMenuOpen = IsCommunityShadersMenuOpen();
#include "vr_menu_headset_readiness_under_test.h"
		return { liveSceneMenuPause, menuTextProtectionContext, menuDecisionAlreadyLatched, lateMenuCompositeReady };
	}
	bool IsHeadsetMenuLayerReady(uint32_t currentFrame) const
	{
		return ReadHeadsetMenuState(currentFrame).lateMenuCompositeReady;
	}
	bool IsHeadsetMenuLayerRequested(uint32_t currentFrame) const
	{
		const bool vrRenderScaleMode = globals::game::isVR;
		const bool presentationRenderTarget = false;
		const bool effectiveMenuTextProtectionContext =
			vrMenuFrameTransaction.frame == currentFrame && vrMenuFrameTransaction.presentationDecisionLatched ?
				vrMenuFrameTransaction.presentationMenuTextProtectionContext :
				ReadHeadsetMenuState(currentFrame).menuTextProtectionContext;
#include "vr_menu_headset_request_under_test.h"
		return submitStageMenuFinalCompositeRequested;
	}
	bool neuralSubmitConfigured = false;
	bool submitPresentationContext = false;
	struct
	{
		bool foveatedActive = true;
		bool knownMenuContextActive = false;
		bool menuContextActive = false;
	} resolutionPlan;
	bool BeginHeadsetMenuPresentation(uint32_t currentFrame, const HeadsetMenuState& state)
	{
		const bool vrRenderScaleMode = globals::game::isVR;
		const bool liveSceneMenuPause = state.liveSceneMenuPause;
		const bool menuTextProtectionContext = state.menuTextProtectionContext;
		const bool communityShadersMenuOpen = IsCommunityShadersMenuOpen();
		bool menuPresentationAttempt = false;
#include "vr_menu_headset_attempt_under_test.h"
		return menuPresentationAttempt;
	}
	bool BeginHeadsetMenuPresentation(uint32_t currentFrame)
	{
		return BeginHeadsetMenuPresentation(currentFrame, ReadHeadsetMenuState(currentFrame));
	}
	bool vendorDispatchEnabled = true;
	bool IsFoveatedVendorDispatchEnabled(int) const { return vendorDispatchEnabled; }
	bool RequestsFoveation(uint32_t currentFrame, bool peerInputFreshnessProven = true, bool neuralSubmitBaseEligible = false)
	{
		const bool vrRenderScaleMode = globals::game::isVR;
		const auto state = ReadHeadsetMenuState(currentFrame);
		const bool liveSceneMenuPause = state.liveSceneMenuPause;
		const bool menuDecisionAlreadyLatched = state.menuDecisionAlreadyLatched;
		const bool lateMenuCompositeReady = state.lateMenuCompositeReady;
		const bool menuContinuityAllowed = neuralSubmitBaseEligible;
		const bool fullResolutionNeural = false;
		const bool presentationOnly = false;
		const bool vendorLifecycleMutationDeferred = false;
		const bool foveatedTransitionBypass = false;
		const bool foveatedFailureBackoffActive = false;
		const int upscaleMethod = 0;
		const bool menuPresentationAttempt = BeginHeadsetMenuPresentation(currentFrame, state);
#include "vr_menu_foveation_under_test.h"
		return foveatedRequested;
	}
	bool HasUnconditionalOriginalMenuFallback(uint32_t a_frame) const
	{
		const globals::State frameState{ .frameCount = a_frame };
		const auto* state = &frameState;
		const bool decision = true;
		auto suppress = []() { return false; };
#include "vr_menu_original_fallback_under_test.h"
		return false;
	}
};

#include "vr_map_presentation_context_under_test.h"
#include "vr_menu_begin_frame_under_test.h"
#include "vr_menu_desktop_admission_under_test.h"
#include "vr_menu_layer_lifetime_under_test.h"

namespace
{
	void PrepareLayer(Upscaling& a_upscaling, uint32_t a_frame)
	{
		a_upscaling.BeginVRMenuFinalCompositeFrame(a_frame);
		auto& transaction = a_upscaling.vrMenuFrameTransaction;
		transaction.recognizedOperations = 3;
		transaction.capturedOperations = 3;
		transaction.suppressedOperations = 3;
		transaction.renderComplete = true;
		a_upscaling.vrMenuFinalCompositeLayerDrawCount = 3;
	}

	void PublishLayer(Upscaling& a_upscaling, uint32_t a_frame)
	{
		PrepareLayer(a_upscaling, a_frame);
		Require(a_upscaling.SealVRMenuFrameTransaction(a_frame), "complete layer did not publish");
		a_upscaling.vrMenuDesktopPairPendingPresent = true;
		a_upscaling.vrMenuDesktopRetainedPairValid = true;
	}

	void TestDesktopLayerAdmission()
	{
		Upscaling upscaling;
		globals::game::isVR = true;
		explicitMenu = true;
		PublishLayer(upscaling, 70);
		globals::state->frameCount = 70;
		Require(upscaling.CanPresentDesktopLayer(&upscaling), "complete current owned layer must reach desktop presentation");
		globals::state->frameCount = 71;
		Require(!upscaling.CanPresentDesktopLayer(&upscaling), "stale frame must not replay an old desktop layer");
		upscaling.BeginVRMenuFinalCompositeFrame(71);
		Require(!upscaling.CanPresentDesktopLayer(&upscaling), "untouched menu frame must retain the game's desktop mirror");
		upscaling.vrMenuFrameTransaction.suppressedOperations = 1;
		Require(!upscaling.CanPresentDesktopLayer(&upscaling), "unsealed owned frame must not publish a partial desktop layer");
		upscaling.vrMenuFrameTransaction.poisoned = true;
		Require(upscaling.CanPresentDesktopLayer(&upscaling), "failed owned frame must retain the complete fallback layer");
		upscaling.vrMenuCommittedLayerPlanGeneration++;
		Require(!upscaling.CanPresentDesktopLayer(&upscaling), "fallback layer from another render contract must be rejected");
	}

	void TestIntermittentDialogueCapture()
	{
		Upscaling upscaling;
		explicitMenu = false;
		g_vrDialogueMenuOpenFromEvent = true;
		PublishLayer(upscaling, 80);
		Require(upscaling.IsHeadsetMenuLayerReady(80) && upscaling.IsHeadsetMenuLayerRequested(80),
			"fresh dialogue layer was rejected");
		Require(upscaling.BeginHeadsetMenuPresentation(80), "captured dialogue failed to acquire presentation");
		Require(!upscaling.HasUnconditionalOriginalMenuFallback(80), "original submit omitted captured dialogue");
		for (uint32_t frame = 81; frame != 86; ++frame) {
			upscaling.BeginVRMenuFinalCompositeFrame(frame);
			if (frame == 82)
				upscaling.vrMenuFrameTransaction.recognizedOperations = 1;
			if (frame == 83)
				upscaling.vrMenuFrameTransaction.menuLayerRequired = true;
			if (frame == 84)
				upscaling.vrMenuFrameTransaction.poisoned = true;
			Require(upscaling.PrepareHeadsetMenuTransaction(frame), "untouched frame blocked the first eye's vendor path");
			Require(upscaling.vrMenuCommittedLayerValid, "untouched frame destroyed the stored fallback");
			Require(!upscaling.IsHeadsetMenuLayerReady(frame), "uncaptured dialogue frame admitted a frozen headset layer");
			Require(!upscaling.IsHeadsetMenuLayerRequested(frame), "native dialogue was overlaid with old subtitles");
			Require(!upscaling.BeginHeadsetMenuPresentation(frame), "untouched dialogue frame acquired presentation");
			Require(upscaling.PrepareHeadsetMenuTransaction(frame), "untouched failed transaction blocked the second eye's vendor path");
			Require(!upscaling.BeginHeadsetMenuPresentation(frame), "peer eye changed the untouched frame's decision");
			Require(upscaling.HasUnconditionalOriginalMenuFallback(frame), "stored subtitles suppressed untouched native dialogue");
		}
		PublishLayer(upscaling, 86);
		Require(upscaling.vrMenuCommittedLayerFrame == 86 && upscaling.vrMenuCommittedLayerGeneration == 2,
			"dialogue capture did not resume with fresh content");
		Require(upscaling.IsHeadsetMenuLayerReady(86) && upscaling.IsHeadsetMenuLayerRequested(86) &&
					upscaling.BeginHeadsetMenuPresentation(86),
			"resumed dialogue capture failed to present");
		g_vrDialogueMenuOpenFromEvent = false;
		upscaling.NotifyVRMenuPresentationContextChange("dialogue-close-between-eyes");
		upscaling.BeginVRMenuFinalCompositeFrame(86);
		Require(upscaling.IsHeadsetMenuLayerReady(86) && upscaling.IsHeadsetMenuLayerRequested(86) &&
					upscaling.BeginHeadsetMenuPresentation(86),
			"dialogue close changed the peer eye's layer");
		upscaling.BeginVRMenuFinalCompositeFrame(87);
		Require(!upscaling.IsHeadsetMenuLayerReady(87) && !upscaling.IsHeadsetMenuLayerRequested(87),
			"closed dialogue kept presenting subtitles");
	}

	void TestDialogueFoveation()
	{
		Upscaling upscaling;
		auto publishDialogue = [&](uint32_t frame) {
			PrepareLayer(upscaling, frame);
			upscaling.vrMenuFrameTransaction.RecordWorldUIOwner(true, false, false);
			Require(upscaling.SealVRMenuFrameTransaction(frame), "dialogue did not seal");
		};
		explicitMenu = false;
		presentationTail = false;
		upscaling.BeginVRMenuFinalCompositeFrame(90);
		menuQueries = 0;
		Require(upscaling.RequestsFoveation(90), "gameplay lost foveation");
		Require(menuQueries == 1, "gameplay submit scanned the menu list more than once");
		g_vrDialogueMenuOpenFromEvent = true;
		Require(upscaling.RequestsFoveation(90), "dialogue opening split the gameplay eye pair");
		publishDialogue(91);
		Require(upscaling.RequestsFoveation(91), "isolated dialogue forced full-eye upscaling");
		Require(!upscaling.RequestsFoveation(91, false), "stale world inputs admitted foveation");
		g_vrDialogueMenuOpenFromEvent = false;
		explicitMenu = true;
		upscaling.NotifyVRMenuPresentationContextChange("dialogue-to-barter");
		Require(upscaling.RequestsFoveation(91), "menu replacement changed the second eye's dialogue policy");
		g_vrDialogueMenuOpenFromEvent = true;
		explicitMenu = false;
		upscaling.BeginVRMenuFinalCompositeFrame(92);
		Require(!upscaling.RequestsFoveation(92), "uncaptured dialogue lost full-eye protection");
		g_vrDialogueMenuOpenFromEvent = false;
		Require(!upscaling.RequestsFoveation(92), "uncaptured dialogue close split the eye pair");
		g_vrDialogueMenuOpenFromEvent = true;
		PublishLayer(upscaling, 93);
		Require(!upscaling.RequestsFoveation(93), "HUD-only capture authorized dialogue foveation");
		explicitMenu = true;
		publishDialogue(94);
		Require(!upscaling.RequestsFoveation(94), "nested menu inherited dialogue foveation");
		explicitMenu = false;
		globals::game::ui->paused = true;
		publishDialogue(95);
		Require(!upscaling.RequestsFoveation(95), "paused world admitted dialogue foveation");
		globals::game::ui->paused = false;
		upscaling.neuralSubmitConfigured = true;
		publishDialogue(96);
		Require(!upscaling.RequestsFoveation(96), "dialogue bypassed neural continuity policy");
		Require(upscaling.RequestsFoveation(96, true, true), "valid neural continuity lost foveation");
		upscaling.neuralSubmitConfigured = false;
		publishDialogue(97);
		upscaling.vrMenuFrameTransaction.poisoned = true;
		Require(!upscaling.RequestsFoveation(97), "poisoned capture admitted foveation");
		publishDialogue(98);
		upscaling.NotifyVRMenuPresentationContextChange("changed-before-submit");
		Require(!upscaling.RequestsFoveation(98), "changed context admitted a stale dialogue capture");
		publishDialogue(99);
		upscaling.vrMenuCommittedLayerFrame = 98;
		Require(!upscaling.RequestsFoveation(99), "retained layer authorized foveation");
		publishDialogue(100);
		upscaling.resolutionPlan.foveatedActive = false;
		upscaling.RequestsFoveation(100);
		Require(!upscaling.vrMenuFrameTransaction.presentationDialogueContinuity, "disabled foveation acquired dialogue policy");
		upscaling.resolutionPlan.foveatedActive = true;
		publishDialogue(101);
		csMenu = true;
		Require(!upscaling.RequestsFoveation(101), "CS overlay inherited dialogue foveation");
		csMenu = false;
		publishDialogue(102);
		upscaling.submitPresentationContext = true;
		Require(!upscaling.RequestsFoveation(102), "loading protection inherited dialogue foveation");
		upscaling.submitPresentationContext = false;
		Require(!upscaling.RequestsFoveation(102), "the second eye dropped loading protection");
		publishDialogue(103);
		Require(!upscaling.RequestsFoveation(103, false) && !upscaling.RequestsFoveation(103),
			"the second eye promoted dialogue foveation after the first lacked stereo inputs");
		publishDialogue(104);
		Require(upscaling.RequestsFoveation(104), "fresh dialogue failed to recover on the next frame");
		upscaling.submitPresentationContext = true;
		Require(!upscaling.RequestsFoveation(104), "latched dialogue bypassed the second eye's presentation protection");
		upscaling.submitPresentationContext = false;
		publishDialogue(105);
		upscaling.vendorDispatchEnabled = false;
		Require(!upscaling.RequestsFoveation(105), "disabled vendor dispatch admitted dialogue foveation");
		upscaling.vendorDispatchEnabled = true;
		Require(!upscaling.RequestsFoveation(105), "second eye enabled a vendor path declined by the first");
		g_vrDialogueMenuOpenFromEvent = false;
	}

	void TestDialogueWorldUIOwners()
	{
		Upscaling upscaling;
		explicitMenu = false;
		g_vrDialogueMenuOpenFromEvent = true;
		for (uint32_t flags = 0; flags < 8; ++flags) {
			const uint32_t frame = 110 + flags;
			PrepareLayer(upscaling, frame);
			auto& transaction = upscaling.vrMenuFrameTransaction;
			transaction.RecordWorldUIOwner(true, false, false);
			transaction.RecordWorldUIOwner((flags & 1) != 0, (flags & 2) != 0, (flags & 4) != 0);
			transaction.RecordWorldUIOwner(true, false, false);
			Require(upscaling.SealVRMenuFrameTransaction(frame), "mixed capture lost normal presentation");
			Require(upscaling.RequestsFoveation(frame) == (flags == 1), "mixed WORLDUI sources claimed exclusive dialogue ownership");
		}
		g_vrDialogueMenuOpenFromEvent = false;
	}

	void TestDialogueCloseFoveation()
	{
		Upscaling upscaling;
		explicitMenu = false;
		const RE::MenuOpenCloseEvent close{ RE::DialogueMenu::MENU_NAME, false };
		const RE::MenuOpenCloseEvent barter{ "BarterMenu", true };
		const auto previousFrame = globals::state->frameCount;
		const auto previousPublishedFrame = globals::state->frameCountAtomic.load();
		globals::state->frameCountAtomic = 120;
		ExtendVRMenuPresentationTail(6, &close);
		Require(g_vrDialogueCloseTailEndFrame == g_vrMenuPresentationTailEndFrame.load() &&
					g_vrDialogueCloseTailEndFrame == 126,
			"dialogue close did not share the presentation deadline");
		auto startFrame = [&](uint32_t frame) {
			globals::state->frameCount = frame;
			globals::state->frameCountAtomic = frame;
			upscaling.BeginVRMenuFinalCompositeFrame(frame);
		};
		startFrame(120);
		Require(upscaling.RequestsFoveation(120), "empty dialogue close tail forced full-eye upscaling");
		startFrame(121);
		upscaling.vrMenuFrameTransaction.menuLayerRequired = true;
		Require(!upscaling.RequestsFoveation(121), "missing required UI treated as an empty close tail");
		activationPrompt = true;
		startFrame(122);
		PublishLayer(upscaling, 122);
		Require(!upscaling.RequestsFoveation(122), "unrelated HUD layer inherited dialogue foveation");
		startFrame(123);
		Require(!upscaling.RequestsFoveation(123), "uncaptured activation prompt treated as empty dialogue tail");
		startFrame(124);
		PrepareLayer(upscaling, 124);
		upscaling.vrMenuFrameTransaction.RecordWorldUIOwner(false, true, false);
		Require(upscaling.SealVRMenuFrameTransaction(124) && upscaling.RequestsFoveation(124),
			"fresh activation prompt prolonged the dialogue pause");
		activationPrompt = false;
		startFrame(125);
		ExtendVRMenuPresentationTail(4);
		Require(upscaling.RequestsFoveation(125), "short observation ended dialogue continuity early");
		startFrame(126);
		Require(!upscaling.RequestsFoveation(126), "observation extended the expired dialogue exception");
		ExtendVRMenuPresentationTail(6, &close);
		ExtendVRMenuPresentationTail(6, &barter);
		startFrame(127);
		Require(!upscaling.RequestsFoveation(127), "barter inherited a previous dialogue close");
		const RE::MenuOpenCloseEvent loading{ RE::LoadingMenu::MENU_NAME, true };
		ExtendVRMenuPresentationTail(6, &close);
		ExtendVRMenuPresentationTail(9, &loading);
		Require(g_vrDialogueCloseTailEndFrame == 0 && g_vrMenuPresentationTailEndFrame == 133 &&
					g_vrLoadingMenuPresentationTailEndFrame == 136,
			"Loading must cancel dialogue continuity without extending the regular menu deadline");
		ExtendVRMenuPresentationTail(12, &close);
		startFrame(128);
		Require(!upscaling.RequestsFoveation(128), "Dialogue close bypassed an independent loading deadline");
		stableStartupDestination = true;
		startFrame(129);
		Require(upscaling.RequestsFoveation(129), "Completed startup retained a stale loading deadline");
		stableStartupDestination = false;
		startFrame(136);
		Require(upscaling.RequestsFoveation(136), "Expired loading deadline continued to block dialogue");
		startFrame(137);
		g_vrMenuSemanticEpochDepth = 1;
		Require(!upscaling.RequestsFoveation(137), "An open bridge was treated as an empty dialogue close");
		g_vrMenuSemanticEpochDepth = 0;
		startFrame(138);
		upscaling.vrMenuDrawInterfaceDepth = 1;
		Require(!upscaling.RequestsFoveation(138), "In-progress menu drawing was treated as an empty scene");
		upscaling.vrMenuDrawInterfaceDepth = 0;
		g_vrDialogueCloseTailEndFrame = 0;
		g_vrLoadingMenuPresentationTailEndFrame = 0;
		g_vrMenuPresentationTailEndFrame = 0;
		globals::state->frameCount = previousFrame;
		globals::state->frameCountAtomic = previousPublishedFrame;
	}

	void TestOriginalLoadingFallback()
	{
		for (const bool loading : { false, true }) {
			for (const bool protectedSubmit : { false, true }) {
				Upscaling upscaling;
				explicitMenu = true;
				loadingPresentation = loading;
				loadingSubmitProtection = protectedSubmit;
				PublishLayer(upscaling, 1000);
				upscaling.BeginVRMenuFinalCompositeFrame(1001);
				Require(upscaling.HasUnconditionalOriginalMenuFallback(1001) == (loading || !protectedSubmit),
					"untouched loading frame bypassed its submit protection or lost its native fade");
				upscaling.vrMenuFrameTransaction.suppressedOperations = 1;
				Require(!upscaling.HasUnconditionalOriginalMenuFallback(1001), "original loading fallback omitted owned UI work");
				upscaling.vrMenuFrameTransaction.poisoned = true;
				Require(upscaling.HasUnconditionalOriginalMenuFallback(1001), "failed owned loading capture blocked fail-open submit");
			}
		}
		loadingPresentation = loadingSubmitProtection = false;
	}

	void TestOwnedFailureStereoAdmission()
	{
		Upscaling upscaling;
		explicitMenu = true;
		PublishLayer(upscaling, 1010);
		upscaling.BeginVRMenuFinalCompositeFrame(1011);
		upscaling.vrMenuFrameTransaction.suppressedOperations = 1;
		upscaling.vrMenuFrameTransaction.poisoned = true;
		Require(!upscaling.PrepareHeadsetMenuTransaction(1011), "failed owned work entered first-eye vendor presentation");
		Require(upscaling.vrMenuFrameTransaction.presentationDecisionLatched,
			"failed owned work did not latch the first eye's decision");
		Require(!upscaling.PrepareHeadsetMenuTransaction(1011), "failed owned work entered second-eye vendor presentation");
		globals::state->frameCount = 1011;
		Require(upscaling.CanPresentDesktopLayer(&upscaling), "failed owned capture discarded its desktop fallback");
	}

	void TestCommittedLayerValidation()
	{
		for (uint32_t failure = 0; failure != 8; ++failure) {
			Upscaling upscaling;
			explicitMenu = true;
			PublishLayer(upscaling, 90);
			switch (failure) {
			case 0:
				globals::game::isVR = false;
				break;
			case 1:
				upscaling.vrMenuFrameTransaction.frame = 89;
				break;
			case 2:
				upscaling.vrMenuCommittedLayerValid = false;
				break;
			case 3:
				upscaling.vrMenuCommittedCompositeLayer.reset();
				break;
			case 4:
				upscaling.vrMenuCommittedCompositeLayer->resource = false;
				break;
			case 5:
				upscaling.vrMenuCommittedCompositeLayer->srv = false;
				break;
			case 6:
				upscaling.vrMenuCommittedLayerOperationCount = 0;
				break;
			case 7:
				++upscaling.activePlanGeneration;
				break;
			}
			Require(!upscaling.CanPresentVRMenuCommittedLayer(90), "invalid committed layer passed shared presentation guard");
			globals::game::isVR = true;
		}
	}

	void TestCloseFrameRecapture()
	{
		Upscaling upscaling;
		explicitMenu = true;
		presentationTail = true;
		PublishLayer(upscaling, 100);
		upscaling.NotifyVRMenuPresentationContextChange("map-close");
		// The event precedes refresh of State::isMapMenuOpen. A final native
		// consumer can therefore publish again after the close invalidation.
		PublishLayer(upscaling, 101);
		Require(upscaling.vrMenuPresentationContextChangeConsumedSequence == 1, "close event was not consumed");
		explicitMenu = false;
		for (uint32_t frame = 102; frame < 132; ++frame) {
			upscaling.BeginVRMenuFinalCompositeFrame(frame);
			Require(!upscaling.vrMenuCommittedLayerValid, "closed map layer survived in the presentation tail");
			Require(!upscaling.vrMenuDesktopPairPendingPresent && !upscaling.vrMenuDesktopRetainedPairValid,
				"desktop retained closed map content");
		}
		Require(presentationTail, "menu pixel retirement changed the presentation route tail");
	}

	void TestStereoCloseBoundary()
	{
		Upscaling upscaling;
		explicitMenu = true;
		PublishLayer(upscaling, 200);
		upscaling.vrMenuFrameTransaction.presentationDecisionLatched = true;
		upscaling.vrMenuFrameTransaction.presentationStarted = true;
		explicitMenu = false;
		upscaling.NotifyVRMenuPresentationContextChange("map-close-between-eyes");
		upscaling.BeginVRMenuFinalCompositeFrame(200);
		Require(upscaling.vrMenuCommittedLayerValid, "right eye lost the left eye's layer");
		Require(upscaling.vrMenuPresentationContextChangeConsumedSequence == 0, "close was consumed between eyes");
		upscaling.BeginVRMenuFinalCompositeFrame(201);
		Require(!upscaling.vrMenuCommittedLayerValid, "closed stereo layer survived the next frame");
		Require(!upscaling.vrMenuFrameTransaction.poisoned, "next clean world frame was poisoned");
	}

	void TestPublishedMapCloseOverridesCachedOpen()
	{
		Upscaling upscaling;
		explicitMenu = false;
		presentationTail = true;
		globals::state->isMapMenuOpen = true;
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Open;
		PublishLayer(upscaling, 250);
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Closed;
		upscaling.NotifyVRMenuPresentationContextChange("map-close-before-cache-refresh");
		Require(!IsKnownGameMenuContextActive() && !IsNonLoadingVRGameMenuPresentationContextActive() &&
					!upscaling.IsVRMapMenuPresentationActive(),
			"published map close was overridden by cached open state");
		upscaling.BeginVRMenuFinalCompositeFrame(251);
		Require(!upscaling.vrMenuCommittedLayerValid, "cached map state kept the closed layer alive");
		Require(!upscaling.vrMenuFrameTransaction.poisoned, "close poisoned a new world transaction");
		globals::state->isMapMenuOpen = false;
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Open;
		Require(IsKnownGameMenuContextActive() && upscaling.IsVRMapMenuPresentationActive(),
			"reopen waited for the cached menu state");
		PublishLayer(upscaling, 252);
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Unknown;
		Require(!IsMapMenuContextActive(), "unknown map state ignored cached close");
		globals::state->isMapMenuOpen = true;
		Require(IsMapMenuContextActive(), "unknown map state ignored cached open");
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Closed;
		globals::game::isVR = false;
		Require(IsMapMenuContextActive(), "VR events changed non-VR menu state");
		Require(!upscaling.IsVRMapMenuPresentationActive(), "non-VR state admitted a VR map");
		globals::state->isMapMenuOpen = false;
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Open;
		Require(IsMapMenuContextActive(), "non-VR lost its event-open fallback");
		globals::game::isVR = true;
		globals::state->isMapMenuOpen = false;
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Unknown;
	}

	void TestInitialMapStatePublication()
	{
		struct UI
		{
			bool sampledOpen;
			VRMapMenuEventState eventDuringSample;
			bool IsMenuOpen(const char*) const
			{
				if (eventDuringSample != VRMapMenuEventState::Unknown)
					g_vrMapMenuStateFromEvent.store(eventDuringSample, std::memory_order_release);
				return sampledOpen;
			}
		};
		constexpr VRMapMenuEventState states[]{ VRMapMenuEventState::Unknown, VRMapMenuEventState::Closed, VRMapMenuEventState::Open };
		for (auto before : states) {
			for (bool sampledOpen : { false, true }) {
				for (auto during : states) {
					g_vrMapMenuStateFromEvent = before;
					UI sample{ sampledOpen, during };
					auto* ui = &sample;
#include "vr_map_initial_state_under_test.h"
					const auto expected = during != VRMapMenuEventState::Unknown ? during :
					                      before != VRMapMenuEventState::Unknown ? before :
					                      sampledOpen                            ? VRMapMenuEventState::Open :
					                                                               VRMapMenuEventState::Closed;
					Require(g_vrMapMenuStateFromEvent.load() == expected,
						"initial UI sample replaced an authoritative map event");
				}
			}
		}
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Unknown;
	}

	void TestMapContextWithoutState()
	{
		auto* savedState = globals::state;
		globals::state = nullptr;
		for (bool vr : { false, true }) {
			globals::game::isVR = vr;
			g_vrMapMenuStateFromEvent = VRMapMenuEventState::Unknown;
			Require(!IsMapMenuContextActive(), "missing state admitted an unknown map");
			g_vrMapMenuStateFromEvent = VRMapMenuEventState::Closed;
			Require(!IsMapMenuContextActive(), "missing state reopened a closed map");
			g_vrMapMenuStateFromEvent = VRMapMenuEventState::Open;
			Require(IsMapMenuContextActive(), "missing state discarded a published open event");
		}
		globals::game::isVR = true;
		globals::state = savedState;
		g_vrMapMenuStateFromEvent = VRMapMenuEventState::Unknown;
	}

	void TestMissingCloseAndReopen()
	{
		Upscaling upscaling;
		explicitMenu = true;
		PublishLayer(upscaling, 300);
		explicitMenu = false;
		upscaling.BeginVRMenuFinalCompositeFrame(301);
		Require(!upscaling.vrMenuCommittedLayerValid, "missing close event retained stale pixels");
		explicitMenu = true;
		upscaling.NotifyVRMenuPresentationContextChange("map-reopen");
		PublishLayer(upscaling, 302);
		Require(upscaling.vrMenuCommittedLayerFrame == 302 && upscaling.vrMenuCommittedLayerGeneration == 2,
			"reopened map did not publish fresh content");
	}

	void TestOpenMenuFallbackAndOtherInvalidations()
	{
		Upscaling upscaling;
		explicitMenu = true;
		presentationTail = false;
		PublishLayer(upscaling, 400);
		upscaling.BeginVRMenuFinalCompositeFrame(401);
		Require(upscaling.vrMenuCommittedLayerValid, "open menu lost its complete fallback layer");
		upscaling.vrMenuFrameTransaction.poisoned = true;
		upscaling.BeginVRMenuFinalCompositeFrame(401);
		Require(upscaling.vrMenuCommittedLayerValid, "failed open-menu transaction lost its fallback");
		csMenu = true;
		upscaling.BeginVRMenuFinalCompositeFrame(402);
		Require(!upscaling.vrMenuCommittedLayerValid, "CSX menu did not retire the game layer");
		csMenu = false;
		PublishLayer(upscaling, 403);
		++upscaling.activePlanGeneration;
		upscaling.BeginVRMenuFinalCompositeFrame(404);
		Require(!upscaling.vrMenuCommittedLayerValid, "changed resolution plan retained an incompatible layer");
	}

	void TestContextQueryBudget()
	{
		Upscaling upscaling;
		explicitMenu = true;
		presentationTail = true;
		PublishLayer(upscaling, 500);
		menuQueries = tailQueries = 0;
		upscaling.BeginVRMenuFinalCompositeFrame(501);
		Require(menuQueries == 1 && tailQueries == 0, "open menu repeated context queries");
		explicitMenu = false;
		menuQueries = tailQueries = 0;
		upscaling.BeginVRMenuFinalCompositeFrame(502);
		Require(menuQueries == 1 && tailQueries == 0, "closing menu queried an unused presentation tail");
		menuQueries = tailQueries = 0;
		upscaling.BeginVRMenuFinalCompositeFrame(503);
		Require(menuQueries == 0 && tailQueries == 0, "empty world frame queried menu context");
		upscaling.vrMenuFrameTransaction.presentationDecisionLatched = true;
		menuQueries = tailQueries = 0;
		upscaling.BeginVRMenuFinalCompositeFrame(503);
		Require(menuQueries == 0 && tailQueries == 0, "latched stereo decision queried mutable menu state");
	}

	void TestPlanChangeBetweenEyes()
	{
		Upscaling upscaling;
		explicitMenu = true;
		PublishLayer(upscaling, 600);
		upscaling.vrMenuFrameTransaction.presentationDecisionLatched = true;
		upscaling.vrMenuFrameTransaction.presentationStarted = true;
		++upscaling.activePlanGeneration;
		upscaling.BeginVRMenuFinalCompositeFrame(600);
		Require(!upscaling.vrMenuCommittedLayerValid && upscaling.vrMenuFrameTransaction.poisoned,
			"resolution change between eyes bypassed the existing fail-open path");
	}

	void TestUnsealedWorkWithoutRetainedLayer()
	{
		for (bool tailActive : { false, true }) {
			for (uint32_t work = 0; work != 5; ++work) {
				Upscaling upscaling;
				explicitMenu = false;
				presentationTail = tailActive;
				upscaling.BeginVRMenuFinalCompositeFrame(650);
				auto& transaction = upscaling.vrMenuFrameTransaction;
				switch (work) {
				case 0:
					transaction.recognizedOperations = 1;
					break;
				case 1:
					transaction.capturedOperations = 1;
					break;
				case 2:
					transaction.suppressedOperations = 1;
					break;
				case 3:
					transaction.mapDisplayEpochs = 1;
					break;
				case 4:
					transaction.presentationStarted = true;
					break;
				}
				menuQueries = tailQueries = 0;
				upscaling.BeginVRMenuFinalCompositeFrame(650);
				Require(transaction.poisoned == !tailActive && menuQueries == 1 && tailQueries == 1,
					"unsealed work bypassed context validation without a retained layer");
				upscaling.NotifyVRMenuPresentationContextChange("map-close-with-unsealed-work");
				upscaling.BeginVRMenuFinalCompositeFrame(650);
				Require(transaction.poisoned, "presentation tail concealed an explicit context change");
			}
		}
	}

	void TestFailedCaptureRetirement()
	{
		for (uint32_t failure = 0; failure != 7; ++failure) {
			Upscaling upscaling;
			explicitMenu = true;
			presentationTail = true;
			PublishLayer(upscaling, 700);
			PrepareLayer(upscaling, 701);
			auto& transaction = upscaling.vrMenuFrameTransaction;
			switch (failure) {
			case 0:
				transaction.renderComplete = false;
				break;
			case 1:
				transaction.drawInterfaceDepth = 1;
				break;
			case 2:
				transaction.capturedOperations = 2;
				break;
			case 3:
				transaction.mapLayerRequired = true;
				break;
			case 4:
				upscaling.vrMenuFinalCompositeLayer->srv = false;
				break;
			case 5:
				upscaling.vrMenuFinalCompositeLayer.reset();
				break;
			case 6:
				transaction.planGeneration = 0;
				break;
			}
			Require(!upscaling.SealVRMenuFrameTransaction(701), "incomplete capture was published");
			Require(upscaling.vrMenuCommittedLayerValid && upscaling.vrMenuCommittedLayerFrame == 700,
				"failed capture discarded the open menu's complete fallback");
			explicitMenu = false;
			upscaling.BeginVRMenuFinalCompositeFrame(702);
			Require(!upscaling.vrMenuCommittedLayerValid && !upscaling.vrMenuDesktopRetainedPairValid,
				"failed capture kept a closed menu's fallback alive");
		}
	}

	void TestMenuReplacementAndNonVR()
	{
		Upscaling upscaling;
		explicitMenu = true;
		PublishLayer(upscaling, 800);
		upscaling.NotifyVRMenuPresentationContextChange("map-to-inventory");
		upscaling.BeginVRMenuFinalCompositeFrame(801);
		Require(!upscaling.vrMenuCommittedLayerValid, "replacement menu inherited the previous layer");
		PublishLayer(upscaling, 801);
		Require(upscaling.vrMenuCommittedLayerGeneration == 2, "replacement menu did not publish");
		globals::game::isVR = false;
		menuQueries = tailQueries = 0;
		upscaling.BeginVRMenuFinalCompositeFrame(802);
		Require(!upscaling.vrMenuCommittedLayerValid && tailQueries == 0,
			"non-VR state acquired VR tail ownership");
		globals::game::isVR = true;
	}

	void TestActivationPromptLifetime()
	{
		Upscaling upscaling;
		explicitMenu = false;
		activationPrompt = true;
		presentationTail = false;
		Require(IsExplicitVRMenuPresentationContextActive(), "activation prompt cannot own a layer");
		Require(!IsKnownGameMenuContextActive() && !IsNonLoadingVRGameMenuPresentationContextActive(),
			"activation prompt entered the full-menu scene policy");
		PublishLayer(upscaling, 900);
		upscaling.vrMenuFrameTransaction.presentationDecisionLatched = true;
		upscaling.vrMenuFrameTransaction.presentationStarted = true;
		activationPrompt = false;
		upscaling.NotifyVRMenuPresentationContextChange("activation-prompt-close");
		upscaling.BeginVRMenuFinalCompositeFrame(900);
		Require(upscaling.vrMenuCommittedLayerValid, "prompt close changed the second eye's layer");
		upscaling.BeginVRMenuFinalCompositeFrame(901);
		Require(!upscaling.vrMenuCommittedLayerValid, "prompt close retained its old layer");
		activationPrompt = true;
		upscaling.NotifyVRMenuPresentationContextChange("activation-prompt-open");
		PublishLayer(upscaling, 902);
		activationPrompt = false;
		upscaling.BeginVRMenuFinalCompositeFrame(903);
		Require(!upscaling.vrMenuCommittedLayerValid, "missed prompt close event retained stale pixels");
		activationPrompt = true;
		PublishLayer(upscaling, 904);
		explicitMenu = true;
		upscaling.NotifyVRMenuPresentationContextChange("inventory-open-over-prompt");
		upscaling.BeginVRMenuFinalCompositeFrame(905);
		Require(!upscaling.vrMenuCommittedLayerValid, "nested menu reused the prompt-only layer");
		PublishLayer(upscaling, 905);
		explicitMenu = false;
		upscaling.NotifyVRMenuPresentationContextChange("inventory-close-over-prompt");
		upscaling.BeginVRMenuFinalCompositeFrame(906);
		Require(!upscaling.vrMenuCommittedLayerValid, "remaining prompt kept the closed inventory layer");
		PublishLayer(upscaling, 906);
		Require(upscaling.vrMenuCommittedLayerFrame == 906, "remaining prompt failed to publish fresh content");
		activationPrompt = false;
	}

	void TestActivationNeuralRequirement()
	{
		Upscaling upscaling;
		explicitMenu = false;
		activationPrompt = true;
		Require(upscaling.RequiresNeuralMenuLayer(1000), "supported prompt transport lost text isolation");
		upscaling.transportPresent = false;
		Require(!upscaling.RequiresNeuralMenuLayer(1000), "unsupported prompt transport blocked neural rendering");
		explicitMenu = true;
		Require(upscaling.RequiresNeuralMenuLayer(1000), "full-menu protection depends on prompt transport");
		explicitMenu = false;
		activationPrompt = false;
		upscaling.vrMenuFrameTransaction.frame = 1000;
		upscaling.vrMenuFrameTransaction.suppressedOperations = 1;
		Require(upscaling.RequiresNeuralMenuLayer(1000), "owned work lost isolation after context close");
		Require(!upscaling.RequiresNeuralMenuLayer(1001), "stale prompt transaction blocked neural rendering");
	}

	void TestCaptureOwnerRevalidation()
	{
		Upscaling upscaling;
		explicitMenu = false;
		activationPrompt = true;
		auto promptDraw = [&]() { return upscaling.CanCaptureBridge(true, false, false, false, true, false, false, 0); };
		auto hudDraw = [&]() { return upscaling.CanCaptureBridge(false, false, false, false, false, false, false, 0); };
		Require(promptDraw(), "live prompt source was rejected");
		Require(!hudDraw(), "prompt authorized a closed full menu's HUD source");
		explicitMenu = true;
		activationPrompt = false;
		Require(!promptDraw(), "unrelated full menu authorized a closed prompt's WORLDUI source");
		Require(hudDraw(), "live full menu lost its HUD source");
		activationPrompt = true;
		Require(!upscaling.CanCaptureBridge(true, true, false, false, false, false, false, 0),
			"prompt authorized a closed Stats source");
		upscaling.NotifyVRMenuPresentationContextChange("close-and-reopen-during-preparation");
		Require(!promptDraw() && !hudDraw(), "context replacement during preparation authorized an old draw");
		explicitMenu = activationPrompt = false;
	}
}

int main()
try {
	Require(AreVRMenuBridgeScopesClosed(), "Empty bridge scopes must be closed");
	g_vrMenuSemanticEpochDepth = 1;
	Require(!AreVRMenuBridgeScopesClosed(), "A semantic epoch must hold the bridge open");
	g_vrMenuSemanticEpochDepth = 0;
	higherCallContext = &higherCallContext;
	Require(!AreVRMenuBridgeScopesClosed(), "A higher-call scope must hold the bridge open");
	higherCallContext = nullptr;
	g_vrMenuBridgeDirectDrawDepth = 1;
	Require(!AreVRMenuBridgeScopesClosed(), "A direct draw must hold the bridge open");
	g_vrMenuBridgeDirectDrawDepth = 0;
	TestDesktopLayerAdmission();
	TestIntermittentDialogueCapture();
	TestDialogueFoveation();
	TestDialogueWorldUIOwners();
	TestDialogueCloseFoveation();
	TestOriginalLoadingFallback();
	TestOwnedFailureStereoAdmission();
	TestCommittedLayerValidation();
	TestCloseFrameRecapture();
	TestStereoCloseBoundary();
	TestPublishedMapCloseOverridesCachedOpen();
	TestInitialMapStatePublication();
	TestMapContextWithoutState();
	TestMissingCloseAndReopen();
	TestOpenMenuFallbackAndOtherInvalidations();
	TestContextQueryBudget();
	TestPlanChangeBetweenEyes();
	TestUnsealedWorkWithoutRetainedLayer();
	TestFailedCaptureRetirement();
	TestMenuReplacementAndNonVR();
	TestActivationPromptLifetime();
	TestActivationNeuralRequirement();
	TestCaptureOwnerRevalidation();
	std::cout << "VR menu layer lifetime: close-frame recapture, stereo close, missing event, reopen, "
				 "intermittent dialogue capture, desktop retirement, open-menu fallback, query budget and plan changes passed\n";
	return 0;
} catch (const std::exception& e) {
	std::cerr << e.what() << '\n';
	return 1;
}
