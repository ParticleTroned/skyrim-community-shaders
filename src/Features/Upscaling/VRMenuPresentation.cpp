#include "Api/AcceptedDrawService.h"
#include "Deferred.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Diagnostics.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/Texture.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRStabilizer.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/FSRHostLifecyclePolicy.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/FramebufferTransaction.h"
#include "Features/Upscaling/VRMenuPointerShader.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR.h"
#include "Features/VR/StabilizerIntegration.h"
#include "GpuPass.h"
#include "Hooks.h"
#include "Menu.h"
#include "RE/B/BarterMenu.h"
#include "RE/D/DialogueMenu.h"
#include "RE/M/MapMenu.h"
#include "RE/R/RaceSexMenu.h"
#include "RE/S/StatsMenu.h"
#include "RE/U/UIMessageQueue.h"
#include "State.h"
#include "Utils/ComIdentity.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/MenuLookup.h"
#include "Utils/OpenCompositeInterop.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <dxgi1_5.h>
#include <exception>
#include <format>
#include <limits>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	enum class VRStartupLoadKind : uint32_t
	{
		Unknown,
		NewGame,
		PostLoadGame
	};
	std::atomic_bool g_vrLoadingMenuOpenFromEvent{ false };
	std::mutex g_vrLoadingMenuGateReconciliationMutex;
	uint64_t g_vrLoadingMenuEdgeGeneration = 0;
	std::atomic_uint64_t g_vrLoadingMenuReconcileCandidateGeneration{ 0 };
	struct VRLoadingMenuReconcileCandidate
	{
		uint64_t generation = 0;
		uint64_t loadingSerial = 0;
		uint32_t baselineCompletedWorldFrame = std::numeric_limits<uint32_t>::max();
		uint32_t firstClosedCompletedWorldFrame = std::numeric_limits<uint32_t>::max();
		bool firstClosedWorldFrameRecorded = false;
		bool physicalOpenObserved = false;
		bool loadCompletionObserved = false;
	};
	VRLoadingMenuReconcileCandidate g_vrLoadingMenuReconcileCandidate{};
	enum class VRMapMenuEventState : uint8_t
	{
		Unknown,
		Closed,
		Open
	};
	std::atomic<VRMapMenuEventState> g_vrMapMenuStateFromEvent{ VRMapMenuEventState::Unknown };
	std::atomic_bool g_vrStatsMenuOpenFromEvent{ false };
	std::atomic_bool g_vrDialogueMenuOpenFromEvent{ false };
	std::atomic_bool g_vrRaceSexMenuOpenFromEvent{ false };
	std::atomic_uint32_t g_vrBarterMenuCloseFrame{ 0 };
	std::atomic_uint32_t g_vrMapMenuCloseFrame{ 0 };
	std::atomic_bool g_vrClosedBarterFastTravelPending{ false };
	std::atomic_bool g_vrLoadingDirectLayerCapturedSinceOpen{ false };
	std::atomic_uint32_t g_vrOrphanBarterMenuReopenGuardEndFrame{ 0 };
	std::atomic_uint32_t g_vrStartupLoadKind{ static_cast<uint32_t>(VRStartupLoadKind::Unknown) };
	std::atomic_uint32_t g_vrStartupRaceSexNameFrame{ 0 };
	std::atomic_uint64_t g_vrRaceSexTraceLastKey{ std::numeric_limits<uint64_t>::max() };
	std::atomic_uint64_t g_vrLoadingTransitionSerial{ 0 };
	std::atomic_bool g_vrLoadingTransitionSerialOpen{ false };
	std::mutex g_vrLoadingTransitionSerialMutex;

	/** Allow synchronous readiness queries to borrow this thread's existing serial lock. */

	// Serialize loading owner changes with the Stabilizer profile handoff.
	std::mutex g_vrStabilizerSyncHandoffMutex;
	// The serial mutex owns these tuples. Frame atomics expose their status.
	std::optional<VRVendorRelatchPolicy::StabilizerSyncOwner> g_vrPendingStabilizerSyncOwner;
	struct VRStabilizerSyncCompletion
	{
		VRVendorRelatchPolicy::StabilizerSyncOwner owner;
		VRVendorRelatchPolicy::StabilizerSyncOutcome outcome;
	};
	std::optional<VRStabilizerSyncCompletion> g_vrStabilizerSyncCompletion;
	// Close-side dirtiness is serialized by perfModeRenderTargetRecreateQueueMutex.
	VRVendorRelatchPolicy::LoadingMenuClose g_vrDeferredPostLoadFSRReset;
	std::atomic_uint64_t g_vrRetainedPostLoadPresentationSerial{ 0 };
	std::atomic_uint32_t g_vrRetainedPostLoadPresentationCloseFrame{ 0 };
	std::atomic_uint32_t g_vrLoadingTransitionSourceCellFormID{ 0 };
	std::atomic_uint32_t g_vrLoadingTransitionDestinationCellFormID{ 0 };
	std::atomic_uint32_t g_vrLoadingTransitionDestinationObservationWorldFrame{ 0 };
	std::atomic_uint32_t g_vrLastResolvedWorldCellFormID{ 0 };
	// A close event is authoritative before Skyrim's UI/state mirrors necessarily
	// drop their open bit. Do not let that trailing level observation manufacture
	// the next LoadingMenu serial; it is cleared only after a physical close has
	// actually been observed (or by the next authoritative open event).
	std::atomic_bool g_vrLoadingTransitionPhysicalClosePending{ false };
	std::atomic_uint32_t g_vrLoadingTransitionCloseFrame{ 0 };
	std::atomic_uint64_t g_vrLoadingTransitionCloseTickMs{ 0 };
	std::atomic_uint32_t g_vrLoadingTransitionTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrStartupRaceSexFirstLoadCloseFrame{ 0 };
	std::atomic_uint32_t g_vrMenuPresentationTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrDialogueCloseTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrLoadingMenuPresentationTailEndFrame{ 0 };
	std::atomic_uint64_t g_vrStableStartupLoadingSerial{ 0 };
	std::atomic_uint32_t g_vrRaceSexMenuPresentationTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrObservedProjectedMenuTailEndFrame{ 0 };
	// Track short menu-bridge tails for exact menu draw suppression.
	std::atomic_uint32_t g_vrMenuBridgeTraceTailEndFrame{ 0 };
	std::atomic_uint32_t g_vrSubmitStageUnderwaterMaskTailEndFrame{ 0 };
	std::atomic_uint64_t g_vrMenuBridgeTraceCachedState{ 0 };
	std::atomic_uint64_t g_neuralMenuQueryEpoch{ 1 };
	uint32_t GetVRPlayerCellFormID()
	{
		const auto* player = RE::PlayerCharacter::GetSingleton();
		const auto* cell = player ? player->GetParentCell() : nullptr;
		return cell ? cell->GetFormID() : 0u;
	}

	void ClearVRFpsStabilizerPendingSyncLocked(Upscaling& a_upscaling)
	{
		g_vrPendingStabilizerSyncOwner.reset();
		a_upscaling.pendingVRFpsStabilizerSyncFrame.store(0, std::memory_order_release);
	}

	void CaptureVRLoadingTransitionSourceCell()
	{
		auto& upscaling = globals::features::upscaling;
		ClearVRFpsStabilizerPendingSyncLocked(upscaling);
		g_vrStabilizerSyncCompletion.reset();
		upscaling.vrFpsStabilizerSyncResolvedFrame.store(0, std::memory_order_release);
		const uint32_t sourceCellFormID =
			VRVendorRelatchPolicy::SelectStabilizerSourceCell(
				g_vrLastResolvedWorldCellFormID.load(std::memory_order_acquire),
				GetVRPlayerCellFormID());
		g_vrLoadingTransitionSourceCellFormID.store(sourceCellFormID, std::memory_order_release);
		g_vrLoadingTransitionDestinationCellFormID.store(0, std::memory_order_release);
		g_vrLoadingTransitionDestinationObservationWorldFrame.store(0, std::memory_order_release);
	}

	void RememberVRResolvedWorldCell()
	{
		const uint32_t currentCellFormID = GetVRPlayerCellFormID();
		if (currentCellFormID != 0)
			g_vrLastResolvedWorldCellFormID.store(currentCellFormID, std::memory_order_release);
	}

	uint64_t EnsureVRLoadingTransitionSerialOpenLocked()
	{
		uint64_t serial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		if (!g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed)) {
			CaptureVRLoadingTransitionSourceCell();
			serial = serial == std::numeric_limits<uint64_t>::max() ?
			             1u :
			             serial + 1u;
			// Publish the new identity before the open bit. A reader which observes
			// open=true with acquire semantics can therefore never bind the previous
			// door's serial.
			g_vrLoadingTransitionSerial.store(serial, std::memory_order_relaxed);
			g_vrLoadingTransitionSerialOpen.store(true, std::memory_order_release);
		}
		return serial;
	}

	uint64_t CaptureAndCloseVRLoadingTransitionSerialLocked()
	{
		const uint64_t serial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		// Publish the close guard before the open bit. A reader which observes
		// open=false must also observe that a trailing physical-open level is not a
		// new LoadingMenu edge.
		g_vrLoadingTransitionPhysicalClosePending.store(true, std::memory_order_relaxed);
		g_vrLoadingTransitionSerialOpen.store(false, std::memory_order_release);
		return serial;
	}

	void CancelVRLoadingMenuCloseReconciliationLocked()
	{
		g_vrLoadingMenuReconcileCandidateGeneration.store(
			0,
			std::memory_order_release);
		g_vrLoadingMenuReconcileCandidate = {};
	}

	uint64_t AdvanceVRLoadingMenuEdgeGenerationLocked()
	{
		CancelVRLoadingMenuCloseReconciliationLocked();
		g_vrLoadingMenuEdgeGeneration =
			g_vrLoadingMenuEdgeGeneration == std::numeric_limits<uint64_t>::max() ?
				1u :
				g_vrLoadingMenuEdgeGeneration + 1u;
		return g_vrLoadingMenuEdgeGeneration;
	}

	void ArmVRLoadingMenuCloseReconciliationLocked(
		uint64_t a_loadingSerial,
		bool a_physicalOpenObserved = false)
	{
		if (g_vrLoadingMenuEdgeGeneration == 0 || a_loadingSerial == 0)
			return;

		auto* state = globals::state;
		auto& candidate = g_vrLoadingMenuReconcileCandidate;
		candidate = {};
		candidate.generation = g_vrLoadingMenuEdgeGeneration;
		candidate.loadingSerial = a_loadingSerial;
		candidate.baselineCompletedWorldFrame = state ?
		                                            state->lastCompletedWorldRenderFrame :
		                                            std::numeric_limits<uint32_t>::max();
		candidate.physicalOpenObserved =
			a_physicalOpenObserved ||
			(state && state->isLoadingMenuOpen);
		// Publish the fast-path token only after the complete gate-owned tuple.
		g_vrLoadingMenuReconcileCandidateGeneration.store(
			candidate.generation,
			std::memory_order_release);
	}

	void MarkVRLoadingMenuLoadCompletionForReconciliation()
	{
		if (g_vrLoadingMenuReconcileCandidateGeneration.load(
				std::memory_order_acquire) == 0) {
			return;
		}

		const std::scoped_lock ownerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		auto& candidate = g_vrLoadingMenuReconcileCandidate;
		if (candidate.generation == 0 ||
			candidate.generation != g_vrLoadingMenuEdgeGeneration ||
			candidate.generation != g_vrLoadingMenuReconcileCandidateGeneration.load(
										std::memory_order_relaxed) ||
			candidate.loadingSerial == 0 ||
			candidate.loadingSerial != g_vrLoadingTransitionSerial.load(
										   std::memory_order_relaxed) ||
			!g_vrLoadingMenuOpenFromEvent.load(std::memory_order_relaxed) ||
			!g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) ||
			candidate.loadCompletionObserved) {
			return;
		}

		candidate.loadCompletionObserved = true;
		candidate.baselineCompletedWorldFrame = globals::state ?
		                                            globals::state->lastCompletedWorldRenderFrame :
		                                            std::numeric_limits<uint32_t>::max();
		candidate.firstClosedCompletedWorldFrame =
			std::numeric_limits<uint32_t>::max();
		candidate.firstClosedWorldFrameRecorded = false;
	}

	constexpr uint32_t kVRMenuBridgeHigherCallsiteRva = 0x1349742u;
	constexpr std::array<uint8_t, 5> kVRMenuBridgeHigherCallExpectedBytes{
		0xE8, 0xC9, 0x03, 0x00, 0x00
	};
	constexpr uint8_t kVRMenuBridgeHigherExpectedFlag = 0u;
	constexpr uint32_t kVRMenuBridgeHigherExpectedMode = 0u;
	constexpr uint8_t kVRMainLoadingMenuBridgeHigherExpectedFlag = 1u;
	constexpr uint32_t kVRMainLoadingMenuBridgeHigherExpectedMode = 516u;
	constexpr uint32_t kVRMenuBridgeDirectDrawCallsiteRva = 0xDBDDF3u;
	constexpr uint32_t kVRMenuBridgeDirectDrawCallerRva = 0xDBDDF9u;
	constexpr std::array<uint8_t, 6> kVRMenuBridgeDirectDrawExpectedBytes{
		0xFF, 0x90, 0xA0, 0x00, 0x00, 0x00
	};
	constexpr uint32_t kVRCellTransitionTailFrames = 4;
	constexpr uint32_t kVRCellTransitionPresentationTailFrames = kVRCellTransitionTailFrames;
	constexpr uint32_t kVRFpsStabilizerIdentitySyncFallbackFrames = 30;
	struct VRMenuBridgeHigherCallContext
	{
		bool active = false;
	};
	thread_local VRMenuBridgeHigherCallContext g_vrMenuBridgeHigherCallContext;
	thread_local uint32_t g_vrMenuBridgeDirectDrawDepth = 0;
	std::atomic_bool g_vrMenuBridgeHigherCallHookInstalled{ false };
	std::atomic_bool g_vrMenuBridgeDirectDrawHookInstalled{ false };

	struct VRMenuSemanticEpochContext
	{
		uint64_t epochId = 0;
		std::uintptr_t accumulatorIdentity = 0;
		uint32_t firstPass = 0;
		uint32_t lastPass = 0;
		uint32_t renderFlags = 0;
		int groupIndex = 0;
		uint32_t renderMode = std::numeric_limits<uint32_t>::max();
		uint32_t capturedOperations = 0;
		bool eligible = false;
		bool displayPassActive = false;
		bool viewportSaved = false;
		ID3D11Texture2D* savedMenuBGTexture = nullptr;
		ID3D11Texture2D* savedMenuBGTextureCopy = nullptr;
		ID3D11RenderTargetView* savedMenuBGRTV = nullptr;
		ID3D11ShaderResourceView* savedMenuBGSRV = nullptr;
		ID3D11ShaderResourceView* savedMenuBGSRVCopy = nullptr;
		ID3D11UnorderedAccessView* savedMenuBGUAV = nullptr;
		REX::W32::D3D11_VIEWPORT savedViewport{};
		std::array<ID3D11DepthStencilView*, 8> savedDepthViews{};
		std::array<ID3D11DepthStencilView*, 8> savedReadOnlyDepthViews{};
	};
	thread_local std::array<VRMenuSemanticEpochContext, 16> g_vrMenuSemanticEpochStack{};
	thread_local uint32_t g_vrMenuSemanticEpochDepth = 0;
	thread_local uint32_t g_vrMenuSemanticEpochOverflowDepth = 0;

	bool IsVRMenuDisplayResolutionPassActive() noexcept
	{
		const uint32_t depth = std::min<uint32_t>(
			g_vrMenuSemanticEpochDepth,
			static_cast<uint32_t>(g_vrMenuSemanticEpochStack.size()));
		for (uint32_t index = 0; index < depth; ++index) {
			if (g_vrMenuSemanticEpochStack[index].displayPassActive)
				return true;
		}
		return false;
	}

	// Keep the retained-record counter bounded without dropping required evidence.
	// Keep this disabled for performance captures: once installed, the high-frequency
	// D3D detours retain call overhead even when the runtime diagnostic state is idle.
	// Enable only for dedicated menu-presentation forensic builds, then rebuild and restart.
	constexpr bool kEnableVRMenuPresentationTraceDiagnostics = false;
	constexpr uint32_t kVRMenuPresentationTraceMaxRecordsPerSession = 300000u;
	constexpr uint32_t kVRMenuPresentationTraceMaxAccumulatorDepth = 16u;
	constexpr uint32_t kVRMenuPresentationTraceMaxObservedDrawContexts = 8u;
	constexpr std::size_t kVRMenuPresentationTraceD3DHookBankCount = 8u;
	constexpr std::size_t kVRMenuPresentationTraceD3DHookMethodCount = 22u;
	constexpr uint32_t kVRMenuPresentationTraceRaceSexPreRollFrames = 180u;
	constexpr uint32_t kVRMenuPresentationTraceUnknownRenderMode = std::numeric_limits<uint32_t>::max();
	struct VRMenuPresentationTraceAccumulatorContext
	{
		uint64_t epochId = 0;
		uint64_t parentEpochId = 0;
		std::uintptr_t accumulatorIdentity = 0;
		uint32_t session = 0;
		uint32_t frame = 0;
		uint32_t menuMask = 0;
		uint32_t renderMode = kVRMenuPresentationTraceUnknownRenderMode;
		uint32_t firstPass = 0;
		uint32_t lastPass = 0;
		uint32_t renderFlags = 0;
		int groupIndex = 0;
		uint32_t totalDraws = 0;
		uint32_t compositionSourceDraws = 0;
		uint32_t menuOutputDraws = 0;
		uint32_t directBridgeDraws = 0;
		uint32_t directBridgeDrawsIssued = 0;
		uint32_t directBridgeDrawsSuppressed = 0;
		uint32_t genericDirectBridgeDraws = 0;
		uint32_t higherCallEntries = 0;
		uint32_t bridgeDecisions = 0;
		uint32_t internalReplayDraws = 0;
		uint32_t unrelatedDraws = 0;
		uint32_t mapDetailedDraws = 0;
		uint32_t mapDetailedUnrelatedDraws = 0;
		uint32_t unrelatedBeforeFirstBridge = 0;
		uint32_t unrelatedBetweenBridges = 0;
		uint32_t unrelatedSinceLastBridge = 0;
		uint32_t destinationProjectedMenu = 0;
		uint32_t destinationHUDMenu = 0;
		uint32_t destinationMenuBG = 0;
		uint32_t destinationVRFramebuffer = 0;
		uint32_t destinationOtherRegistered = 0;
		uint32_t destinationUnregistered = 0;
		std::array<std::uintptr_t, kVRMenuPresentationTraceMaxObservedDrawContexts> drawContextIdentities{};
		std::array<std::uintptr_t, kVRMenuPresentationTraceMaxObservedDrawContexts> drawVtableIdentities{};
		uint32_t drawContextCount = 0;
		bool relevant = false;
		bool higherScopeAtBegin = false;
		bool directScopeAtBegin = false;
		bool d3dHooksInstalledAtBegin = false;
		bool primaryContextCoveredAtBegin = false;
		bool drawContextOverflow = false;
		bool drawHookCoverageChanged = false;
		bool drawHookCoverageFailed = false;
	};
	struct VRMenuPresentationTraceHigherCallContext
	{
		bool active = false;
		bool valuesReadable = false;
		std::uintptr_t wrapperIdentity = 0;
		std::uintptr_t subjectIdentity = 0;
		uint8_t flag = 0;
		uint8_t selector = 0;
		uint32_t mode = 0;
	};
	struct VRMenuPresentationTraceCounters
	{
		std::atomic_uint32_t menuOpens{ 0 };
		std::atomic_uint32_t menuCloses{ 0 };
		std::atomic_uint32_t drawInterfaceBegins{ 0 };
		std::atomic_uint32_t drawInterfaceEnds{ 0 };
		std::atomic_uint32_t compositionDraws{ 0 };
		std::atomic_uint32_t projectedMenuInputs{ 0 };
		std::atomic_uint32_t hudMenuInputs{ 0 };
		std::atomic_uint32_t destinationVRFramebuffer{ 0 };
		std::atomic_uint32_t destinationMenuBG{ 0 };
		std::atomic_uint32_t destinationOtherRegistered{ 0 };
		std::atomic_uint32_t destinationUnregistered{ 0 };
		std::atomic_uint32_t drawsWithHigherCall{ 0 };
		std::atomic_uint32_t drawsWithoutHigherCall{ 0 };
		std::atomic_uint32_t compositionRenderMode24{ 0 };
		std::atomic_uint32_t compositionRenderModeOther{ 0 };
		std::atomic_uint32_t compositionRenderModeUnknown{ 0 };
		std::atomic_uint32_t accumulatorStackOverflows{ 0 };
		std::atomic_uint32_t accumulatorEpochs{ 0 };
		std::atomic_uint32_t accumulatorMode24Epochs{ 0 };
		std::atomic_uint32_t accumulatorRelevantEpochs{ 0 };
		std::atomic_uint32_t accumulatorDraws{ 0 };
		std::atomic_uint32_t accumulatorUnrelatedDraws{ 0 };
		std::atomic_uint32_t accumulatorAuthoritativeUnrelatedDraws{ 0 };
		std::atomic_uint32_t accumulatorHigherCallEntries{ 0 };
		std::atomic_uint32_t accumulatorDirectBridgeDraws{ 0 };
		std::atomic_uint32_t accumulatorDirectBridgeDrawsIssued{ 0 };
		std::atomic_uint32_t accumulatorDirectBridgeDrawsSuppressed{ 0 };
		std::atomic_uint32_t accumulatorGenericDirectBridgeDraws{ 0 };
		std::atomic_uint32_t accumulatorBridgeDecisions{ 0 };
		std::atomic_uint32_t accumulatorAuthoritativeEpochs{ 0 };
		std::atomic_uint32_t accumulatorUncalibratedEpochs{ 0 };
		std::atomic_uint32_t mapDetailedDraws{ 0 };
		std::atomic_uint32_t mapDetailedDrawsInsideAccumulator{ 0 };
		std::atomic_uint32_t mapDetailedDrawsOutsideAccumulator{ 0 };
		std::atomic_uint32_t mapDetailedUnrelatedDraws{ 0 };
		std::atomic_uint32_t mapResourceOperations{ 0 };
		std::atomic_uint32_t compositionDepthBound{ 0 };
		std::atomic_uint32_t compositionDepthEnabled{ 0 };
		std::atomic_uint32_t compositionDepthDisabled{ 0 };
		std::atomic_uint32_t compositionRenderScaleActive{ 0 };
		std::atomic_uint32_t compositionRenderScaleInactive{ 0 };
		std::atomic_uint32_t compositionPresentationUpscalingActive{ 0 };
		std::atomic_uint32_t compositionPresentationUpscalingInactive{ 0 };
		std::atomic_uint32_t producerPasses{ 0 };
		std::atomic_uint32_t producerResources{ 0 };
		std::atomic_uint32_t producerDraws{ 0 };
		std::atomic_uint32_t producerColorClearThenDraw{ 0 };
		std::atomic_uint32_t producerFullReplaceThenDraw{ 0 };
		std::atomic_uint32_t producerIncrementalCandidates{ 0 };
		std::atomic_uint32_t producerWithoutObservedReset{ 0 };
		std::atomic_uint32_t producerOperationsOnly{ 0 };
		std::atomic_uint32_t producerDroppedResources{ 0 };
		std::atomic_uint32_t globalOutputPasses{ 0 };
		std::atomic_uint32_t globalOutputResources{ 0 };
		std::atomic_uint32_t globalOutputDraws{ 0 };
		std::atomic_uint32_t globalOutputInsideDrawInterface{ 0 };
		std::atomic_uint32_t globalOutputOutsideDrawInterface{ 0 };
		std::atomic_uint32_t globalOutputColorClearThenDraw{ 0 };
		std::atomic_uint32_t globalOutputFullReplaceThenDraw{ 0 };
		std::atomic_uint32_t globalOutputIncrementalCandidates{ 0 };
		std::atomic_uint32_t globalOutputWithoutObservedReset{ 0 };
		std::atomic_uint32_t globalOutputOperationsOnly{ 0 };
		std::atomic_uint32_t globalOutputDroppedResources{ 0 };
		std::atomic_uint32_t resourceOperations{ 0 };
		std::atomic_uint32_t generationConsumptions{ 0 };
		std::atomic_uint32_t generationCompleteConsumptions{ 0 };
		std::atomic_uint32_t generationIncompleteConsumptions{ 0 };
		std::atomic_uint32_t generationUnobservedConsumptions{ 0 };
		std::atomic_uint32_t bridgeDecisionRecords{ 0 };
		std::atomic_uint32_t bridgeCandidatesAccepted{ 0 };
		std::atomic_uint32_t bridgeCandidatesRejected{ 0 };
		std::atomic_uint32_t bridgeCaptureAttempts{ 0 };
		std::atomic_uint32_t bridgeDrawsSuppressed{ 0 };
		std::atomic_uint32_t bridgeDrawsKept{ 0 };
		std::atomic_uint32_t finalCompositeAttempts{ 0 };
		std::atomic_uint32_t finalCompositeApplied{ 0 };
		std::atomic_uint32_t finalCompositeRejected{ 0 };
		std::atomic_uint32_t openVRSubmits{ 0 };
		std::atomic_uint32_t openVRSubmitSuccesses{ 0 };
		std::atomic_uint32_t openVRSubmitFailures{ 0 };
	};
	std::atomic_uint32_t g_vrMenuPresentationTraceSession{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceSequence{ 0 };
	std::atomic_uint32_t g_vrMenuPresentationTraceRecordsThisSession{ 0 };
	std::atomic_bool g_vrMenuPresentationTraceSessionCapLogged{ false };
	std::atomic_bool g_vrMenuPresentationTraceFaulted{ false };
	std::atomic_bool g_vrMenuPresentationTraceFaultLogged{ false };
	std::atomic_bool g_vrMenuPresentationTraceDiagnosticsEnabled{ false };
	std::atomic_bool g_vrMenuPresentationTraceD3DHooksInstalled{ false };
	std::atomic_uint32_t g_vrMenuPresentationTraceD3DHookBanksInstalled{ 0 };
	std::atomic_bool g_vrMenuPresentationTraceCreateDeferredContextHookInstalled{ false };
	std::uintptr_t g_vrMenuPresentationTraceCreateDeferredContextTarget = 0;
	std::atomic_uint32_t g_vrMenuPresentationTraceMenuMask{ 0 };
	std::atomic_uint32_t g_vrMenuPresentationTraceObservedMenuMask{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceNextEpochId{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceLastAccumulatorEpochId{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceLastCompositionEpochId{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceLastBridgeEpochId{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceMapDrawOrdinal{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceMapResourceOperationOrdinal{ 0 };
	std::atomic_bool g_vrMenuPresentationTraceRaceSexPreRollPending{ false };
	std::atomic_bool g_vrMenuPresentationTraceRaceSexPreRollActive{ false };
	std::atomic_uint32_t g_vrMenuPresentationTraceRaceSexPreRollEndFrame{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceNextLayerGeneration{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceCurrentLayerGeneration{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceCurrentLayerEpoch{ 0 };
	std::atomic_uint64_t g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch{ 0 };
	std::atomic_uint32_t g_vrMenuPresentationTraceCurrentLayerFrame{ 0 };
	std::atomic_uint32_t g_vrMenuPresentationTraceCurrentLayerOperations{ 0 };
	std::atomic_bool g_vrMenuPresentationTraceCurrentLayerPublished{ false };
	std::mutex g_vrMenuPresentationTraceRecordMutex;
	std::mutex g_vrMenuPresentationTraceSessionMutex;
	std::string g_vrMenuPresentationTraceTriggerMenu;
	uint32_t g_vrMenuPresentationTraceStartFrame = 0;
	uint32_t g_vrMenuPresentationTraceStartMenuMask = 0;
	VRMenuPresentationTraceCounters g_vrMenuPresentationTraceCounters;
	thread_local uint32_t g_vrMenuPresentationTraceDrawInterfaceDepth = 0;
	thread_local uint32_t g_vrMenuPresentationTraceHigherCallDepth = 0;
	thread_local uint32_t g_vrMenuPresentationTraceDirectDrawDepth = 0;
	thread_local uint32_t g_vrMenuPresentationTraceAccumulatorDepth = 0;
	thread_local uint32_t g_vrMenuPresentationTraceUntrackedAccumulatorDepth = 0;
	thread_local std::array<VRMenuPresentationTraceAccumulatorContext, kVRMenuPresentationTraceMaxAccumulatorDepth>
		g_vrMenuPresentationTraceAccumulatorStack{};
	thread_local std::vector<VRMenuPresentationTraceAccumulatorContext>
		g_vrMenuPresentationTraceAccumulatorOverflowStack;
	thread_local VRMenuPresentationTraceHigherCallContext g_vrMenuPresentationTraceHigherCallContext{};

	const VRMenuBridgeHigherCallContext* GetCurrentVRMenuBridgeHigherCallContext();
	VRVendorRelatchPolicy::LoadingMenuClose TryReconcileMissedVRLoadingMenuClose(Upscaling& a_upscaling)
	{
		if (g_vrLoadingMenuReconcileCandidateGeneration.load(
				std::memory_order_acquire) == 0) {
			return {};
		}

		auto* state = globals::state;
		auto* ui = globals::game::ui;
		if (!state || !ui)
			return {};

		const std::scoped_lock handoffLock(g_vrStabilizerSyncHandoffMutex);
		const std::scoped_lock ownerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		auto& candidate = g_vrLoadingMenuReconcileCandidate;
		const uint64_t publishedGeneration =
			g_vrLoadingMenuReconcileCandidateGeneration.load(
				std::memory_order_relaxed);
		if (publishedGeneration == 0 ||
			candidate.generation == 0 ||
			publishedGeneration != candidate.generation) {
			CancelVRLoadingMenuCloseReconciliationLocked();
			return {};
		}
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		const bool stateMirrorOpen = state->isLoadingMenuOpen;
		const bool uiMirrorOpen = ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
		const uint32_t completedWorldFrame =
			state->lastCompletedWorldRenderFrame;
		const bool completedWorldFrameAvailable =
			completedWorldFrame != std::numeric_limits<uint32_t>::max() &&
			state->lastWorldRenderFrame == completedWorldFrame;

		const auto action =
			VRVendorRelatchPolicy::SelectMissedLoadingMenuCloseAction({
				.armed = true,
				.eventOpen = g_vrLoadingMenuOpenFromEvent.load(
					std::memory_order_relaxed),
				.serialOpen = g_vrLoadingTransitionSerialOpen.load(
					std::memory_order_relaxed),
				.stateMirrorAvailable = true,
				.stateMirrorClosed = !stateMirrorOpen,
				.uiMirrorAvailable = true,
				.uiMirrorClosed = !uiMirrorOpen,
				.openGenerationAuthorized =
					candidate.physicalOpenObserved ||
					candidate.loadCompletionObserved ||
					stateMirrorOpen ||
					uiMirrorOpen,
				.completedWorldFrameAvailable = completedWorldFrameAvailable,
				.firstClosedWorldFrameRecorded =
					candidate.firstClosedWorldFrameRecorded,
				.eventGeneration = g_vrLoadingMenuEdgeGeneration,
				.expectedEventGeneration = candidate.generation,
				.loadingSerial = currentLoadingSerial,
				.expectedLoadingSerial = candidate.loadingSerial,
				.completedWorldFrame = completedWorldFrame,
				.armWorldFrame = candidate.baselineCompletedWorldFrame,
				.firstClosedWorldFrame =
					candidate.firstClosedCompletedWorldFrame,
			});
		if (action == VRVendorRelatchPolicy::MissedLoadingMenuCloseAction::Disarm) {
			CancelVRLoadingMenuCloseReconciliationLocked();
			return {};
		}
		if (stateMirrorOpen || uiMirrorOpen) {
			candidate.physicalOpenObserved = true;
			candidate.baselineCompletedWorldFrame = completedWorldFrame;
			candidate.firstClosedCompletedWorldFrame =
				std::numeric_limits<uint32_t>::max();
			candidate.firstClosedWorldFrameRecorded = false;
			return {};
		}

		switch (action) {
		case VRVendorRelatchPolicy::MissedLoadingMenuCloseAction::Disarm:
			return {};
		case VRVendorRelatchPolicy::MissedLoadingMenuCloseAction::ResetClosedWorldFrame:
			candidate.firstClosedCompletedWorldFrame =
				std::numeric_limits<uint32_t>::max();
			candidate.firstClosedWorldFrameRecorded = false;
			return {};
		case VRVendorRelatchPolicy::MissedLoadingMenuCloseAction::RecordFirstClosedWorldFrame:
			candidate.firstClosedCompletedWorldFrame = completedWorldFrame;
			candidate.firstClosedWorldFrameRecorded = true;
			return {};
		case VRVendorRelatchPolicy::MissedLoadingMenuCloseAction::Wait:
			return {};
		case VRVendorRelatchPolicy::MissedLoadingMenuCloseAction::PublishClose:
			break;
		}

		// Re-read both independent mirrors immediately before publication. The gate
		// excludes a newer authoritative event while the serial lock keeps the exact
		// door identity immutable.
		if (state->isLoadingMenuOpen ||
			ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME)) {
			candidate.physicalOpenObserved = true;
			candidate.baselineCompletedWorldFrame = completedWorldFrame;
			candidate.firstClosedCompletedWorldFrame =
				std::numeric_limits<uint32_t>::max();
			candidate.firstClosedWorldFrameRecorded = false;
			return {};
		}

		const uint64_t loadingSerial = candidate.loadingSerial;
		const uint32_t currentFrame = std::max(state->frameCount, 1u);
		(void)CaptureAndCloseVRLoadingTransitionSerialLocked();
		g_vrLoadingTransitionPhysicalClosePending.store(
			false,
			std::memory_order_release);
		g_vrLoadingTransitionCloseFrame.store(currentFrame, std::memory_order_release);
		g_vrLoadingTransitionCloseTickMs.store(
			::GetTickCount64(),
			std::memory_order_release);
		g_vrLoadingTransitionTailEndFrame.store(
			currentFrame + kVRSaveLoadTransitionTailFrames,
			std::memory_order_release);
		AdvanceVRLoadingMenuEdgeGenerationLocked();
		a_upscaling.ReleaseVRVendorWorkGate(
			Upscaling::VRVendorWorkGateSource::LoadingMenu,
			"reconciled missed LoadingMenu close");
		// Publish the unlocked fast-path level last. Any acquire reader which sees
		// closed must also see the closed serial, retired candidate, and released
		// work gate from this exact reconciliation transaction.
		g_vrLoadingMenuOpenFromEvent.store(false, std::memory_order_release);
		return { loadingSerial, currentFrame };
	}
	constexpr uint32_t kVRMenuPresentationTailFrames = 30;
	constexpr uint32_t kVRObservedMenuPresentationTailFrames = 3;
	constexpr std::string_view kSkyrimPresentationMenuNames[] = {
		"Journal Menu",
		"StatsMenu",
		"InventoryMenu",
		"MagicMenu",
		"FavoritesMenu",
		"TweenMenu",
		"Book Menu",
		"ContainerMenu",
		"BarterMenu",
		"GiftMenu",
		"Sleep/Wait Menu",
		"Crafting Menu",
		"Lockpicking Menu",
		"Training Menu",
		"LevelUp Menu",
		RE::DialogueMenu::MENU_NAME,
		"MessageBoxMenu",
		RE::RaceSexMenu::MENU_NAME,
		"Tutorial Menu",
		"Credits Menu",
		"CalibrationOptionMenu",
		"Console",
		// SKSE hosts mod-provided Scaleform menus, including Alternate Perspective, here.
		"CustomMenu",
	};
	constexpr std::string_view kVRActivationPromptMenuName = "WSActivateRollover";

	bool IsVRObservedMenuPresentationSeedRenderTargetTexture(ID3D11Texture2D* a_texture)
	{
		return IsRenderTargetTextureInTargets(a_texture, kVRObservedMenuPresentationSeedTargets);
	}

	bool IsVRObservedMenuPresentationFollowRenderTargetTexture(ID3D11Texture2D* a_texture)
	{
		return IsRenderTargetTextureInTargets(a_texture, kVRObservedMenuPresentationFollowTargets);
	}

	template <class Predicate>
	bool IsCurrentRenderTargetTextureMatch(Predicate&& a_predicate)
	{
		auto context = globals::d3d::context;
		if (!context)
			return false;

		ID3D11RenderTargetView* rtv = nullptr;
		context->OMGetRenderTargets(1, &rtv, nullptr);
		if (!rtv)
			return false;
		auto rtvRelease = ScopeExit([&]() {
			rtv->Release();
		});

		ID3D11Resource* resource = nullptr;
		rtv->GetResource(&resource);
		if (!resource)
			return false;
		auto resourceRelease = ScopeExit([&]() {
			resource->Release();
		});

		ID3D11Texture2D* texture = nullptr;
		if (FAILED(resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) || !texture)
			return false;
		auto textureRelease = ScopeExit([&]() {
			texture->Release();
		});

		return a_predicate(texture);
	}

	bool IsCurrentRenderTargetVRNativeLayoutSubmitProtectedTexture()
	{
		return IsCurrentRenderTargetTextureMatch(IsVRNativeLayoutSubmitProtectedRenderTargetTexture);
	}

	bool IsCurrentRenderTargetVRObservedMenuPresentationSeedTexture()
	{
		return IsCurrentRenderTargetTextureMatch(IsVRObservedMenuPresentationSeedRenderTargetTexture);
	}

	bool IsCurrentRenderTargetVRObservedMenuPresentationFollowTexture()
	{
		return IsCurrentRenderTargetTextureMatch(IsVRObservedMenuPresentationFollowRenderTargetTexture);
	}

	std::string_view GetVRMenuCompositionTargetName(RE::RENDER_TARGETS::RENDER_TARGET a_target)
	{
		// These VR targets alias flat renderer enum values, so magic_enum may
		// otherwise report the flat alias and obscure the bridge evidence.
		if (a_target == RE::RENDER_TARGETS::kPROJECTEDMENU)
			return "kPROJECTEDMENU";
		if (a_target == RE::RENDER_TARGETS::kHUDMENU)
			return "kHUDMENU";
		if (a_target == RE::RENDER_TARGETS::kWORLDUI0)
			return "kWORLDUI0";
		if (a_target == RE::RENDER_TARGETS::kWORLDUI1)
			return "kWORLDUI1";
		const auto name = magic_enum::enum_name(a_target);
		return name.empty() ? std::string_view{ "unknown" } : name;
	}

	struct VRMenuCompositionTargetMatch
	{
		bool matched = false;
		RE::RENDER_TARGETS::RENDER_TARGET target = RE::RENDER_TARGETS::kMENUBG;
		std::string_view name = "unknown";
		uint32_t width = 0;
		uint32_t height = 0;
		uint32_t mipLevels = 0;
		uint32_t arraySize = 0;
		uint32_t samples = 0;
		DXGI_FORMAT format = DXGI_FORMAT_UNKNOWN;
		std::uintptr_t viewIdentity = 0;
		std::uintptr_t resourceIdentity = 0;
		bool usesTextureCopy = false;
	};
	constexpr auto kVRMenuPresentationTraceTargets = std::to_array<RE::RENDER_TARGETS::RENDER_TARGET>({
		RE::RENDER_TARGETS::kVR_FRAMEBUFFER,
		RE::RENDER_TARGETS::kMENUBG,
		RE::RENDER_TARGETS::kLOCAL_MAP,
		RE::RENDER_TARGETS::kLOCAL_MAP_SWAP,
		RE::RENDER_TARGETS::kTEMPORAL_AA_UI_ACCUMULATION_1,
		RE::RENDER_TARGETS::kTEMPORAL_AA_UI_ACCUMULATION_2,
		RE::RENDER_TARGETS::kBOOK_TEXT_0,
		RE::RENDER_TARGETS::kBOOK_TEXT_1,
		RE::RENDER_TARGETS::kBOOK_TEXT_2,
		RE::RENDER_TARGETS::kBOOK_TEXT_3,
		RE::RENDER_TARGETS::kPROJECTEDMENU,
		RE::RENDER_TARGETS::kHUDMENU,
		RE::RENDER_TARGETS::kFADERUI,
		RE::RENDER_TARGETS::kWORLDUI0,
		RE::RENDER_TARGETS::kWORLDUI1,
		RE::RENDER_TARGETS::kWORLDUI2,
		RE::RENDER_TARGETS::kWORLDUI3,
		RE::RENDER_TARGETS::kWORLDUI4,
		RE::RENDER_TARGETS::kWORLDUI5,
		RE::RENDER_TARGETS::kWORLDUI6,
	});

	bool TryResolveVRMenuCompositionResource(ID3D11Resource* a_resource, VRMenuCompositionTargetMatch& a_outMatch)
	{
		auto renderer = globals::game::renderer;
		if (!renderer || !a_resource)
			return false;

		ID3D11Texture2D* texture = nullptr;
		if (FAILED(a_resource->QueryInterface(__uuidof(ID3D11Texture2D), reinterpret_cast<void**>(&texture))) || !texture)
			return false;
		auto textureRelease = ScopeExit([&]() {
			texture->Release();
		});

		const auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		const int targetCount = Util::GetRenderTargetCount();
		for (const auto target : kVRMenuPresentationTraceTargets) {
			const auto targetIndex = static_cast<int>(target);
			if (targetIndex < 0 || targetIndex >= targetCount)
				continue;

			const auto& renderTarget = renderTargets[targetIndex];
			if (REX::W32::AsReal(renderTarget.texture) != texture && REX::W32::AsReal(renderTarget.textureCopy) != texture)
				continue;

			D3D11_TEXTURE2D_DESC desc{};
			texture->GetDesc(&desc);
			a_outMatch.matched = true;
			a_outMatch.target = target;
			a_outMatch.name = GetVRMenuCompositionTargetName(target);
			a_outMatch.width = desc.Width;
			a_outMatch.height = desc.Height;
			a_outMatch.mipLevels = desc.MipLevels;
			a_outMatch.arraySize = desc.ArraySize;
			a_outMatch.samples = desc.SampleDesc.Count;
			a_outMatch.format = desc.Format;
			a_outMatch.resourceIdentity = GetCOMIdentityAddress(a_resource);
			a_outMatch.usesTextureCopy = REX::W32::AsReal(renderTarget.textureCopy) == texture;
			return true;
		}

		return false;
	}

	bool TryResolveVRMenuCompositionView(ID3D11View* a_view, VRMenuCompositionTargetMatch& a_outMatch)
	{
		if (!a_view)
			return false;

		ID3D11Resource* resource = nullptr;
		a_view->GetResource(&resource);
		if (!resource)
			return false;
		auto resourceRelease = ScopeExit([&]() {
			resource->Release();
		});

		if (!TryResolveVRMenuCompositionResource(resource, a_outMatch))
			return false;
		a_outMatch.viewIdentity = GetCOMIdentityAddress(a_view);
		return true;
	}

	const VRMenuBridgeHigherCallContext* GetCurrentVRMenuBridgeHigherCallContext()
	{
		return g_vrMenuBridgeHigherCallContext.active ? &g_vrMenuBridgeHigherCallContext : nullptr;
	}

	bool AreVRMenuBridgeScopesClosed() noexcept
	{
		return g_vrMenuSemanticEpochDepth == 0 &&
		       GetCurrentVRMenuBridgeHigherCallContext() == nullptr &&
		       g_vrMenuBridgeDirectDrawDepth == 0;
	}

	VRMenuPresentationTraceHigherCallContext CaptureVRMenuPresentationTraceHigherCallContext(
		std::uintptr_t a_wrapperIdentity,
		uint8_t a_flag,
		uint32_t a_mode) noexcept
	{
		VRMenuPresentationTraceHigherCallContext context{};
		context.active = true;
		context.wrapperIdentity = a_wrapperIdentity;
		context.flag = a_flag;
		context.mode = a_mode;
		__try {
			context.subjectIdentity = a_wrapperIdentity ?
			                              *reinterpret_cast<const std::uintptr_t*>(a_wrapperIdentity) :
			                              0u;
			context.selector = context.subjectIdentity ?
			                       *reinterpret_cast<const uint8_t*>(context.subjectIdentity + 0x190u) :
			                       0u;
			context.valuesReadable = true;
		} __except (EXCEPTION_EXECUTE_HANDLER) {
			context.subjectIdentity = 0;
			context.selector = 0;
		}
		return context;
	}

	bool TryMakeVRMenuBridgeHigherFilterContext(
		std::uintptr_t a_wrapperIdentity,
		uint8_t a_flag,
		uint32_t a_mode,
		VRMenuBridgeHigherCallContext& a_outContext)
	{
		if (!a_wrapperIdentity)
			return false;

		const bool ordinaryMenuBridge =
			a_flag == kVRMenuBridgeHigherExpectedFlag &&
			a_mode == kVRMenuBridgeHigherExpectedMode;
		// Fast-travel Loading and the post-game MainMenu use the same direct
		// PROJECTEDMENU consumer and stable enclosing signature. Authorize it only
		// while one of those menus is open; the direct hook still requires the exact
		// registered source and kVR_FRAMEBUFFER destination before it can claim or
		// suppress the draw.
		const bool mainOrLoadingMenuBridge =
			a_flag == kVRMainLoadingMenuBridgeHigherExpectedFlag &&
			a_mode == kVRMainLoadingMenuBridgeHigherExpectedMode &&
			IsMainOrLoadingMenuContextActive();
		if (!ordinaryMenuBridge && !mainOrLoadingMenuBridge) {
			return false;
		}

		a_outContext.active = true;
		return true;
	}

	bool IsLoadingMenuContextActive()
	{
		auto state = globals::state;
		auto ui = globals::game::ui;
		return g_vrLoadingMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       (state && state->isLoadingMenuOpen) ||
		       Util::IsMenuOpen<RE::LoadingMenu>(ui);
	}

	bool IsLoadingMenuPhysicallyOpen()
	{
		uint64_t observedSerial = 0;
		bool observedSerialOpen = false;
		{
			const auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
			observedSerial =
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
			observedSerialOpen =
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed);
		}

		auto* state = globals::state;
		auto* ui = globals::game::ui;
		const bool physicallyOpen =
			(state && state->isLoadingMenuOpen) ||
			(ui && ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME));
		if (!physicallyOpen) {
			const auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
			// Do not let a stale physical observation erase the close guard of a
			// newer rapid door epoch. The observation is authoritative only while
			// both the serial and its open/closed state remain unchanged.
			if (g_vrLoadingTransitionSerial.load(std::memory_order_relaxed) == observedSerial &&
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) == observedSerialOpen) {
				g_vrLoadingTransitionPhysicalClosePending.store(
					false,
					std::memory_order_release);
			}
		}
		return physicallyOpen;
	}

	bool IsMapMenuContextActive()
	{
		const auto eventState = g_vrMapMenuStateFromEvent.load(std::memory_order_acquire);
		// A delivered VR close overrides the previous frame's cached open state.
		auto* state = globals::state;
		return eventState == VRMapMenuEventState::Open ||
		       ((eventState != VRMapMenuEventState::Closed || !globals::game::isVR) &&
				   state && state->isMapMenuOpen);
	}

	bool IsNonLoadingVRGameMenuPresentationContextActive()
	{
		auto* ui = globals::game::ui;
		return IsMapMenuContextActive() ||
		       g_vrStatsMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       g_vrDialogueMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       g_vrRaceSexMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       IsMainMenuContextActive() ||
		       IsSkyrimMenuPresentationContextActive(ui);
	}

	bool IsNonLoadingVRMenuPresentationContextActive()
	{
		return IsNonLoadingVRGameMenuPresentationContextActive() ||
		       IsCommunityShadersMenuOpen();
	}

	bool IsLoadingTransitionTailActive(const State* a_state)
	{
		if (!a_state)
			return false;

		const uint32_t endFrame = g_vrLoadingTransitionTailEndFrame.load(std::memory_order_acquire);
		return endFrame != 0 && a_state->frameCount < endFrame;
	}

	bool IsCellTransitionTailActive(const State* a_state, uint32_t a_tailFrames = kVRCellTransitionTailFrames)
	{
		if (!a_state || a_tailFrames == 0)
			return false;

		const uint32_t closeFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		return closeFrame != 0 &&
		       a_state->frameCount >= closeFrame &&
		       a_state->frameCount - closeFrame < a_tailFrames;
	}

	bool IsCellTransitionContextActive(const State* a_state)
	{
		return IsLoadingMenuContextActive() ||
		       IsCellTransitionTailActive(a_state);
	}

	bool IsVRRenderScaleCurrentOrTargetRelevant(const Upscaling& a_upscaling)
	{
		const auto desiredProfile = a_upscaling.GetPendingVRRenderScaleDesiredProfile();
		const uint32_t targetQualityMode = desiredProfile.qualityMode;
		const bool targetRenderScaleMode = desiredProfile.renderScaleModeEnabled;
		const bool targetPerfMode = desiredProfile.perfModeEnabled;
		const bool currentRenderScaleRelevant =
			a_upscaling.IsVRRenderScaleModeLatched() ||
			a_upscaling.perfMode.HasRestartRequiredChange() ||
			(IsRenderScaleQualityMode(a_upscaling.settings.qualityMode) &&
				(ClampToggleUInt(a_upscaling.settings.renderScaleMode) != 0 ||
					ClampToggleUInt(a_upscaling.settings.perfMode) != 0));
		const bool targetRenderScaleRelevant =
			IsRenderScaleQualityMode(targetQualityMode) &&
			(targetRenderScaleMode || targetPerfMode);
		return currentRenderScaleRelevant || targetRenderScaleRelevant;
	}

	bool IsVRRenderScaleTransitionSafetyRelevant(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		if (!globals::game::isVR)
			return false;

		const bool renderScaleLatched = a_upscaling.IsVRRenderScaleModeLatched();
		const bool requestedMethodEligible = IsRenderScaleMethodEligible(a_upscaleMethod);
		const bool runtimeMethodEligible =
			renderScaleLatched &&
			IsRenderScaleMethodEligible(a_upscaling.GetRuntimeUpscaleMethod());
		if (!requestedMethodEligible && !runtimeMethodEligible)
			return false;

		return IsVRRenderScaleCurrentOrTargetRelevant(a_upscaling);
	}

	bool IsVRRenderScaleTransitionSafetyRelevant(const Upscaling& a_upscaling)
	{
		return IsVRRenderScaleTransitionSafetyRelevant(a_upscaling, a_upscaling.GetConfiguredUpscaleMethodForTransition());
	}

	bool ShouldIncludeInactiveVRVendorReset(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		if (!IsVRRenderScaleTransitionSafetyRelevant(a_upscaling, a_upscaleMethod))
			return false;

		return a_upscaling.HasPendingVRRenderScaleTransition() ||
		       a_upscaling.IsVRRelatchQueued() ||
		       a_upscaling.IsPerfModeRenderTargetRecreateInProgress() ||
		       a_upscaling.postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		       a_upscaling.IsVRRenderScaleModeLatched() ||
		       a_upscaling.perfMode.HasRestartRequiredChange();
	}

	bool IsSaveLoadTransitionContextActive(const State* a_state)
	{
		if (!a_state)
			return false;

		// A save keeps the rendered world intact. Only actual world loading and
		// its settle period may suppress the active NR/foveated render path.
		return a_state->pendingPostLoadRuntimeReset || a_state->IsWorldLoadTransitionActive();
	}

	bool IsSaveLoadMutationContextActive(const State* a_state)
	{
		// Resource replacement and settings mutations retain the broader guard,
		// including ordinary saves and their disk-persistence grace period.
		return IsSaveLoadTransitionContextActive(a_state) ||
		       (a_state && a_state->IsSaveLoadSafeModeActive());
	}

	bool IsSaveLoadTransitionContextActive()
	{
		return IsSaveLoadTransitionContextActive(globals::state);
	}

	bool IsVRRenderScalePostLoadResetRelevant(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod)
	{
		return a_upscaling.postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
		       IsVRRenderScaleTransitionSafetyRelevant(a_upscaling, a_upscaleMethod);
	}

	bool IsVRRenderScalePostLoadResetRelevant(const Upscaling& a_upscaling)
	{
		return IsVRRenderScalePostLoadResetRelevant(a_upscaling, a_upscaling.GetConfiguredUpscaleMethodForTransition());
	}

	bool IsUpscalingLoadTransitionContextActive(const Upscaling& a_upscaling, const State* a_state)
	{
		return IsVRRenderScalePostLoadResetRelevant(a_upscaling) ||
		       IsSaveLoadMutationContextActive(a_state);
	}

	bool IsUpscalingLoadTransitionContextActive(const Upscaling& a_upscaling)
	{
		return IsUpscalingLoadTransitionContextActive(a_upscaling, globals::state);
	}

	bool IsVRTransitionPresentationProtectionActive(const Upscaling& a_upscaling, const State* a_state)
	{
		return IsVRRenderScaleTransitionSafetyRelevant(a_upscaling) &&
		       (IsVRRenderScalePostLoadResetRelevant(a_upscaling) ||
				   IsSaveLoadTransitionContextActive(a_state));
	}

	bool HasStableVRStartupDestination()
	{
		const auto serial = g_vrStableStartupLoadingSerial.load(std::memory_order_acquire);
		return serial && serial == g_vrLoadingTransitionSerial.load(std::memory_order_acquire) &&
		       !g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire);
	}

	bool IsVRLoadingPresentationTailActive(const State* a_state)
	{
		const auto retainedCloseFrame = g_vrRetainedPostLoadPresentationCloseFrame.load(std::memory_order_acquire);
		if (retainedCloseFrame != 0 &&
			VRVendorRelatchPolicy::IsRetainedSaveLoadTail(
				g_vrRetainedPostLoadPresentationSerial.load(std::memory_order_relaxed),
				retainedCloseFrame,
				g_vrLoadingTransitionSerial.load(std::memory_order_acquire),
				g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire),
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire))) {
			return false;
		}
		return IsSaveLoadTransitionContextActive(a_state) ?
		           IsLoadingTransitionTailActive(a_state) && !HasStableVRStartupDestination() :
		           IsCellTransitionTailActive(a_state, kVRCellTransitionPresentationTailFrames);
	}

	bool IsVRLoadingPresentationContextActive(const State* a_state)
	{
		return IsLoadingMenuContextActive() ||
		       IsVRLoadingPresentationTailActive(a_state);
	}

	bool HasResolvedVRFpsStabilizerDoorHandoffContext(
		const Upscaling& a_upscaling,
		const State* a_state,
		uint32_t a_closeFrame)
	{
		// A new LoadingMenu open clears the close frame. Once the matching close
		// frame has been resolved and a destination world frame completed, that
		// epoch is authoritative; an aggregate event/tail flag may no longer keep
		// its already-applied profile in presentation stretch.
		return a_upscaling.IsVRFpsStabilizerSyncActive() &&
		       a_state &&
		       a_closeFrame != 0 &&
		       a_state->frameCount >= a_closeFrame &&
		       !IsLoadingMenuPhysicallyOpen() &&
		       HasCompletedVRWorldFrameAfterLatestLoad(a_state) &&
		       a_upscaling.pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) == 0 &&
		       a_upscaling.vrFpsStabilizerSyncResolvedFrame.load(std::memory_order_acquire) == a_closeFrame;
	}

	bool IsVRFpsStabilizerDoorHandoffProfile(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		uint64_t a_transitionEpoch,
		uint32_t a_closeFrame,
		uint64_t a_currentLoadingSerial)
	{
		if (!a_profile.valid || a_profile.transitionEpoch != a_transitionEpoch)
			return false;

		const bool postLoadSyncHandoff =
			a_profile.origin == Upscaling::VRUpscalingTransitionOrigin::PostLoadSync &&
			a_closeFrame != 0 &&
			a_profile.queuedFrame != 0 &&
			a_profile.queuedFrame >= a_closeFrame;
		const bool bufferedAPIHandoff =
			IsCurrentVRFpsStabilizerDoorHandoff(
				a_profile,
				a_currentLoadingSerial);
		return postLoadSyncHandoff || bufferedAPIHandoff;
	}

	bool HasVRFpsStabilizerDoorHandoffTarget(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		uint64_t a_transitionEpoch,
		uint64_t a_currentLoadingSerial)
	{
		if (a_transitionEpoch == 0)
			return false;

		if (a_controller.targetEpoch != a_transitionEpoch)
			return false;

		const uint32_t closeFrame =
			g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		return IsVRFpsStabilizerDoorHandoffProfile(
				   a_controller.requested,
				   a_transitionEpoch,
				   closeFrame,
				   a_currentLoadingSerial) ||
		       IsVRFpsStabilizerDoorHandoffProfile(
				   a_controller.applying,
				   a_transitionEpoch,
				   closeFrame,
				   a_currentLoadingSerial) ||
		       IsVRFpsStabilizerDoorHandoffProfile(
				   a_controller.applied,
				   a_transitionEpoch,
				   closeFrame,
				   a_currentLoadingSerial);
	}

	bool IsCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling& a_upscaling,
		uint64_t a_transitionEpoch)
	{
		const auto* state = globals::state;
		const uint32_t closeFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		if (!HasResolvedVRFpsStabilizerDoorHandoffContext(a_upscaling, state, closeFrame) ||
			a_transitionEpoch == 0) {
			return false;
		}

		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
		const auto controller = a_upscaling.GetVRRenderScaleTransitionSnapshot();
		return HasVRFpsStabilizerDoorHandoffTarget(
			controller,
			a_transitionEpoch,
			currentLoadingSerial);
	}

	bool IsExactCurrentVRFpsStabilizerDoorHandoff(
		const Upscaling& a_upscaling,
		uint64_t a_transitionEpoch)
	{
		const auto* state = globals::state;
		const uint32_t closeFrame =
			g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		if (!HasResolvedVRFpsStabilizerDoorHandoffContext(
				a_upscaling,
				state,
				closeFrame) ||
			a_transitionEpoch == 0) {
			return false;
		}

		const std::scoped_lock loadingOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		const auto controller = a_upscaling.GetVRRenderScaleTransitionSnapshot();
		return HasVRFpsStabilizerDoorHandoffTarget(
			controller,
			a_transitionEpoch,
			currentLoadingSerial);
	}

	bool IsVRFpsStabilizerDoorHandoffPending(const Upscaling& a_upscaling)
	{
		if (!a_upscaling.IsVRFpsStabilizerSyncActive())
			return false;

		// LoadingMenu open begins the handoff. After close, keep the handoff
		// protected before the first destination world frame as well; the regular
		// unresolved-sync predicate deliberately cannot report that interval because
		// the destination profile is not safe to resolve yet.
		const auto* state = globals::state;
		const uint32_t closeFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		const bool resolvedDoorHandoff =
			HasResolvedVRFpsStabilizerDoorHandoffContext(a_upscaling, state, closeFrame);
		if (IsLoadingMenuContextActive() && !resolvedDoorHandoff)
			return true;

		if (HasTerminalVRFpsStabilizerFallbackForCurrentLoad())
			return false;

		if (state && closeFrame != 0 && state->frameCount >= closeFrame && !resolvedDoorHandoff) {
			return true;
		}

		if (HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(a_upscaling))
			return true;

		const auto controller = a_upscaling.GetVRRenderScaleTransitionSnapshot();
		const bool transitionSettled =
			controller.state == Upscaling::VRRenderScaleTransitionState::Idle ||
			controller.state == Upscaling::VRRenderScaleTransitionState::Active;
		return !transitionSettled &&
		       IsCurrentVRFpsStabilizerDoorHandoff(a_upscaling, controller.targetEpoch);
	}

	bool IsVRRenderScaleRelatchSubmitProtectionTailActive(const Upscaling& a_upscaling, const State* a_state)
	{
		if (!globals::game::isVR || !a_state)
			return false;

		if (!IsLoadingTransitionTailActive(a_state))
			return false;

		if (!IsVRRenderScaleTransitionSafetyRelevant(a_upscaling))
			return false;

		return a_upscaling.IsVRRelatchQueued() ||
		       a_upscaling.IsPerfModeRenderTargetRecreateInProgress();
	}

	bool IsVRLoadingSubmitProtectionContextActive(const Upscaling& a_upscaling, const State* a_state)
	{
		if (!globals::game::isVR || !a_state)
			return false;

		// Loading presentation owns only the real LoadingMenu/tail interval. A
		// target-aware Stabilizer handoff can remain pending while its RC94 six-frame
		// relatch delay is paced by DXGI Present. Extending submit suppression across
		// that wait would return success to OpenVR without submitting either eye,
		// freezing the very frame clock required to release the relatch.
		return (IsVRTransitionPresentationProtectionActive(a_upscaling, a_state) &&
				   IsVRLoadingPresentationContextActive(a_state)) ||
		       IsVRRenderScaleRelatchSubmitProtectionTailActive(a_upscaling, a_state);
	}

	bool HasCompletedVRWorldFrameAfterLatestLoad(const State* a_state)
	{
		if (!a_state)
			return false;

		const uint32_t lastCompletedWorldFrame = a_state->lastCompletedWorldRenderFrame;
		if (lastCompletedWorldFrame == std::numeric_limits<uint32_t>::max())
			return false;

		const uint32_t closeFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		if (closeFrame != 0 && lastCompletedWorldFrame <= closeFrame)
			return false;

		return true;
	}

	bool IsExplicitSettingsVRRenderScaleTransitionOrigin(Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		return a_origin == Upscaling::VRUpscalingTransitionOrigin::CSMenu ||
		       a_origin == Upscaling::VRUpscalingTransitionOrigin::VRAPI;
	}

	bool IsVRRenderScaleRelatchSensitiveContextActive(const State* a_state)
	{
		if (!globals::game::isVR || !a_state)
			return false;

		auto* ui = globals::game::ui;
		return IsVRMenuPresentationContextActive() ||
		       IsRaceSexMenuContextActive(ui) ||
		       IsVRRaceSexMenuEventContextActive(a_state) ||
		       IsVRLoadingPresentationContextActive(a_state) ||
		       !HasCompletedVRWorldFrameAfterLatestLoad(a_state);
	}

	bool ShouldDeferExplicitVRRenderScaleRelatch(
		const Upscaling& a_upscaling,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		const State* a_state,
		uint64_t a_transitionEpoch)
	{
		using Origin = Upscaling::VRUpscalingTransitionOrigin;
		const bool bufferedHandoff = a_origin == Origin::VRAPI &&
		                             IsCurrentVRFpsStabilizerDoorHandoff(a_upscaling, a_transitionEpoch);
		if ((a_origin == Origin::CSMenu || a_origin == Origin::PostLoadSync || bufferedHandoff) &&
			a_upscaling.IsVRStartupRenderScaleRequest(a_transitionEpoch) && IsSaveLoadMutationContextActive(a_state))
			return !a_upscaling.CanActivateVRRenderScaleDuringStartupGrace(a_transitionEpoch);

		if (!IsExplicitSettingsVRRenderScaleTransitionOrigin(a_origin))
			return false;
		if (bufferedHandoff) {
			// A resolved door transfer keeps its own cadence but never overrides another menu.
			return IsNonLoadingVRMenuPresentationContextActive() ||
			       IsRaceSexMenuContextActive(globals::game::ui) ||
			       IsVRRaceSexMenuEventContextActive(a_state);
		}
		return IsSaveLoadMutationContextActive(a_state) || IsVRRenderScaleRelatchSensitiveContextActive(a_state);
	}

	VRVendorRelatchPolicy::StabilizerSyncOwner GetVRFpsStabilizerSyncOwnerLocked()
	{
		return {
			{
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed),
				g_vrLoadingTransitionCloseFrame.load(std::memory_order_relaxed),
			},
			g_vrLoadingMenuEdgeGeneration,
		};
	}

	std::optional<VRVendorRelatchPolicy::StabilizerSyncOwner> GetReadyVRFpsStabilizerSyncOwner(const State* a_state)
	{
		if (!a_state)
			return std::nullopt;

		VRVendorRelatchPolicy::StabilizerSyncOwner observed;
		{
			const auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
			if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))
				return std::nullopt;
			observed = GetVRFpsStabilizerSyncOwnerLocked();
		}
		if (IsMainOrLoadingMenuContextActive())
			return std::nullopt;

		const uint32_t currentCellFormID = GetVRPlayerCellFormID();
		const uint32_t worldFrame = a_state->lastCompletedWorldRenderFrame;
		const uint32_t frame = a_state->frameCount;

		auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
		const auto current = GetVRFpsStabilizerSyncOwnerLocked();
		if (!VRVendorRelatchPolicy::MatchesStabilizerSyncDiscovery(
				observed.close, observed.edge, current.close, current.edge,
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))) {
			return std::nullopt;
		}

		const bool hasWorldFrame = worldFrame != std::numeric_limits<uint32_t>::max() && worldFrame <= frame;
		const bool completedWorldFrameAfterClose =
			hasWorldFrame && (observed.close.frame == 0 || worldFrame > observed.close.frame);
		const uint32_t sourceCellFormID =
			g_vrLoadingTransitionSourceCellFormID.load(std::memory_order_relaxed);
		const bool destinationCellChanged =
			sourceCellFormID != 0 &&
			currentCellFormID != 0 &&
			currentCellFormID != sourceCellFormID;

		// A missing frame cannot be a baseline. Returning to a cell requires a fresh observation.
		const uint32_t destination = destinationCellChanged && hasWorldFrame ? currentCellFormID : 0u;
		const uint32_t observedDestination =
			g_vrLoadingTransitionDestinationCellFormID.load(std::memory_order_relaxed);
		const bool observedNewDestination = destination && destination != observedDestination;
		if (destination != observedDestination) {
			g_vrLoadingTransitionDestinationObservationWorldFrame.store(destination ? worldFrame : 0u, std::memory_order_release);
			g_vrLoadingTransitionDestinationCellFormID.store(destination, std::memory_order_release);
		}
		const bool completedWorldFrameAfterDestinationObservation =
			destination && !observedNewDestination &&
			worldFrame > g_vrLoadingTransitionDestinationObservationWorldFrame.load(std::memory_order_relaxed);

		const bool ready = VRVendorRelatchPolicy::IsStabilizerDestinationSyncReady({
			.completedWorldFrameAfterClose = completedWorldFrameAfterClose,
			.sourceCellKnown = sourceCellFormID != 0,
			.currentCellKnown = currentCellFormID != 0,
			.destinationCellChanged = destinationCellChanged,
			.completedWorldFrameAfterDestinationObservation =
				completedWorldFrameAfterDestinationObservation,
			.identityFallbackElapsed =
				globals::game::isVR && observed.close.frame != 0 &&
				frame >= observed.close.frame &&
				frame - observed.close.frame >= kVRFpsStabilizerIdentitySyncFallbackFrames,
		});
		if (serialLock.owns_lock())
			serialLock.unlock();
		if (observedNewDestination) {
			logger::debug(
				"[Upscaling] VR FPS Stabilizer Sync observed destination cell {:08X} after source {:08X}.",
				currentCellFormID,
				sourceCellFormID);
		}
		return ready ? std::optional{ observed } : std::nullopt;
	}

	std::optional<VRVendorRelatchPolicy::StabilizerSyncOutcome> GetVRFpsStabilizerSyncOutcomeLocked(
		VRVendorRelatchPolicy::StabilizerSyncOwner a_owner)
	{
		if (g_vrStabilizerSyncCompletion &&
			VRVendorRelatchPolicy::MatchesStabilizerSyncDiscovery(
				a_owner.close, a_owner.edge,
				g_vrStabilizerSyncCompletion->owner.close, g_vrStabilizerSyncCompletion->owner.edge, false)) {
			return g_vrStabilizerSyncCompletion->outcome;
		}
		return std::nullopt;
	}

	bool HasTerminalVRFpsStabilizerFallbackForCurrentLoad()
	{
		const auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
		if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))
			return false;
		const auto outcome = GetVRFpsStabilizerSyncOutcomeLocked(GetVRFpsStabilizerSyncOwnerLocked());
		return outcome && *outcome != VRVendorRelatchPolicy::StabilizerSyncOutcome::Resolved;
	}

	void QueueVRFpsStabilizerSyncForCurrentLoadIfNeeded(Upscaling& a_upscaling)
	{
		if (!a_upscaling.IsVRFpsStabilizerSyncActive())
			return;

		if (a_upscaling.pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0)
			return;

		if (const auto owner = GetReadyVRFpsStabilizerSyncOwner(globals::state))
			a_upscaling.QueueVRFpsStabilizerLoadSync(owner->close, owner->edge);
	}

	bool HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(const Upscaling& a_upscaling)
	{
		if (!a_upscaling.IsVRFpsStabilizerSyncActive())
			return false;

		if (a_upscaling.pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0)
			return true;

		const auto owner = GetReadyVRFpsStabilizerSyncOwner(globals::state);
		if (!owner)
			return false;
		const auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
		return !GetVRFpsStabilizerSyncOutcomeLocked(*owner);
	}

	bool UsesVRRenderScaleStartupActivationProtection(
		const Upscaling& a_upscaling,
		const State* a_state,
		bool a_activationTarget)
	{
		if (!a_activationTarget || !globals::game::isVR || !a_state)
			return false;

		if (!HasCompletedVRWorldFrameAfterLatestLoad(a_state))
			return true;

		if (HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(a_upscaling))
			return true;

		return a_state->pendingPostLoadRuntimeReset ||
		       a_upscaling.postLoadRuntimeResetPending.load(std::memory_order_acquire);
	}

	bool CanActivateVRRenderScaleRuntime(const Upscaling& a_upscaling)
	{
		const auto* state = globals::state;
		return VRVendorRelatchPolicy::CanPresentRenderScaleRuntime({
			.loaded = a_upscaling.loaded,
			.isVR = globals::game::isVR,
			.establishedPhysicalContract = a_upscaling.IsVRRenderScaleModeLatched(),
			.unresolvedProfileSync = HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(a_upscaling),
			.completedWorldFrame = HasCompletedVRWorldFrameAfterLatestLoad(state),
			.postLoadResetPending =
				(state && state->pendingPostLoadRuntimeReset) ||
				a_upscaling.postLoadRuntimeResetPending.load(std::memory_order_acquire),
			.loadingPresentationActive = IsVRLoadingPresentationContextActive(state),
		});
	}

	bool CanStartVRRenderScaleRuntime(const Upscaling& a_upscaling)
	{
		if (!CanActivateVRRenderScaleRuntime(a_upscaling))
			return false;

		return true;
	}

	bool ShouldBlockVRRenderScaleBootLatchForPendingWork(const Upscaling& a_upscaling)
	{
		if (HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(a_upscaling))
			return true;

		if (a_upscaling.HasPendingVRUpscalingTransition())
			return true;

		if (a_upscaling.IsVRRelatchQueued())
			return true;

		// Native publication clears the queue before stereo proves the full-size
		// contract. Do not recreate a reduced boot latch during that handoff.
		return a_upscaling.HasVRNativeRestoreGuardEpoch() &&
		       a_upscaling.IsVRNativeRestorePresentationGuardActive();
	}

	bool ShouldQueueDeferredVRRenderScaleActivation(const Upscaling& a_upscaling)
	{
		if (!globals::game::isVR)
			return false;

		if (!CanStartVRRenderScaleRuntime(a_upscaling))
			return false;

		if (a_upscaling.IsOpenCompositeUpscalingBlocked())
			return false;

		if (!FSRHostLifecyclePolicy::CanQueueHostActivation(
				a_upscaling.fidelityFX.IsHostFSRStateQuarantined(),
				a_upscaling.GetConfiguredUpscaleMethodForTransition() ==
					Upscaling::UpscaleMethod::kFSR)) {
			return false;
		}

		if (a_upscaling.IsVRRelatchQueued() ||
			a_upscaling.IsPerfModeRenderTargetRecreateInProgress() ||
			a_upscaling.HasPendingVRUpscalingTransition()) {
			return false;
		}

		const auto& boot = a_upscaling.perfMode.GetBootSnapshot();
		if (boot.valid && boot.active)
			return false;

		if (!a_upscaling.GetPerfModeRequested() || !a_upscaling.perfMode.HasKnownHMDSize())
			return false;

		return a_upscaling.perfMode.IsEligible(
			a_upscaling.settings,
			a_upscaling.GetConfiguredUpscaleMethodForTransition());
	}

	bool QueueDeferredVRRenderScaleActivationIfReady(Upscaling& a_upscaling)
	{
		if (a_upscaling.IsVRRelatchQueued())
			return false;

		if (!ShouldQueueDeferredVRRenderScaleActivation(a_upscaling))
			return false;

		a_upscaling.RequestPerfModeRenderTargetRecreate("deferred in-game render-scale activation", Upscaling::VRUpscalingTransitionOrigin::PostLoadSync);
		return true;
	}

	bool IsVRTransitionMaskRepairSafetyContextActive(const State* a_state)
	{
		return IsSaveLoadTransitionContextActive(a_state) &&
		       !globals::features::upscaling.CanResumeOrdinarySavePresentation();
	}

	bool IsVRRenderScalePhysicalMaskHandoffActive(const Upscaling& a_upscaling)
	{
		if (!globals::game::isVR)
			return false;

		// Cover the narrow publish-before-cooldown interval without reordering the
		// established relatch commit sequence.
		if (a_upscaling.IsPerfModeRenderTargetRecreateInProgress())
			return true;

		// A newer request may supersede the controller state immediately after the
		// current physical contract is applied. The vendor-resume token remains the
		// authoritative evidence that presentation is still using the protected
		// cooldown, including rollback and bounds-recovery paths.
		if (a_upscaling.submitStageVendorResumeFrame.load(std::memory_order_acquire) != 0)
			return true;

		const auto transitionState =
			a_upscaling.ReadVRRenderScaleState();
		return transitionState == Upscaling::VRRenderScaleTransitionState::Preparing ||
		       transitionState == Upscaling::VRRenderScaleTransitionState::Applying ||
		       transitionState == Upscaling::VRRenderScaleTransitionState::Stabilizing;
	}

	bool IsVRFixedVendorRuntimeStableForPostLoad(const Upscaling& a_upscaling)
	{
		if (!globals::game::isVR ||
			IsVRRenderScaleCurrentOrTargetRelevant(a_upscaling) ||
			a_upscaling.HasPendingVRUpscalingTransition() ||
			a_upscaling.IsVRRelatchQueued() ||
			a_upscaling.IsPerfModeRenderTargetRecreateInProgress() ||
			a_upscaling.perfMode.HasRestartRequiredChange()) {
			return false;
		}

		const auto configuredMethod = a_upscaling.GetConfiguredUpscaleMethodForTransition();
		if (!IsVendorUpscalingMethod(configuredMethod) ||
			a_upscaling.GetRuntimeUpscaleMethod() != configuredMethod) {
			return false;
		}

		return configuredMethod == Upscaling::UpscaleMethod::kDLSS ?
		           !a_upscaling.pendingDLSSReset.load(std::memory_order_acquire) :
		           !a_upscaling.pendingFSRReset.load(std::memory_order_acquire);
	}

	bool IsVRFixedVendorPostLoadResetNoOp(const Upscaling& a_upscaling)
	{
		return !a_upscaling.IsVRFpsStabilizerSyncActive() &&
		       IsVRFixedVendorRuntimeStableForPostLoad(a_upscaling);
	}

	bool ShouldDeferVRTransitionMaskRepair(const Upscaling& a_upscaling, const State* a_state)
	{
		// Loads retain their full grace; only proven ordinary saves can reuse masks.
		// Initial process loading additionally protects the physical handoff.
		return IsVRTransitionMaskRepairSafetyContextActive(a_state) ||
		       (a_upscaling.IsVRInitialLoadPresentationProtectionActive() &&
				   IsVRRenderScalePhysicalMaskHandoffActive(a_upscaling));
	}

	bool ShouldDeferVRLoadingPresentationMaskRepair(
		const Upscaling& a_upscaling,
		const State* a_state)
	{
		// Protected loading release uses concrete engine/reset and physical handoff
		// activity so the mutation grace cannot hold an already safe compositor frame.
		const bool engineOrResetActivity =
			a_state &&
			(a_state->IsEngineSaveLoadActivityActive() ||
				a_state->pendingPostLoadRuntimeReset);
		return engineOrResetActivity ||
		       (a_upscaling.IsVRInitialLoadPresentationProtectionActive() &&
				   IsVRRenderScalePhysicalMaskHandoffActive(a_upscaling));
	}

	bool ShouldDeferVRProjectedMaskRepair(const Upscaling& a_upscaling, const State* a_state)
	{
		return ShouldDeferVRTransitionMaskRepair(a_upscaling, a_state);
	}

	bool ShouldBypassVRFoveatedVendorDispatchForTransition(const Upscaling& a_upscaling, const State* a_state)
	{
		return (IsSaveLoadTransitionContextActive(a_state) &&
				   !a_upscaling.CanResumeOrdinarySavePresentation()) ||
		       IsVRLoadingSubmitProtectionContextActive(a_upscaling, a_state);
	}

	bool IsMainMenuContextActive()
	{
		auto state = globals::state;
		auto ui = globals::game::ui;
		return (state && state->isMainMenuOpen) ||
		       Util::IsMenuOpen<RE::MainMenu>(ui);
	}

	bool IsMainOrLoadingMenuContextActive()
	{
		return IsMainMenuContextActive() || IsLoadingMenuContextActive();
	}

	bool IsVRNativeVendorDirectMenuPresentationContextActive(const Upscaling& a_upscaling, const State* a_state)
	{
		if (!globals::game::isVR ||
			!IsVendorUpscalingMethod(a_upscaling.GetRuntimeUpscaleMethod()) ||
			a_upscaling.IsVRRenderScaleModeLatched() ||
			!IsRenderScaleQualityMode(a_upscaling.GetRuntimeQualityMode())) {
			return false;
		}

		// Without the Render Scale latch, the engine owns native-sized targets but
		// vendor dynamic resolution can still leave its viewport/scissor contract
		// reduced. Main/Loading projected work is emitted after the vendor resolve,
		// so drawing it with that reduced contract stamps it into the top-left of
		// kVR_FRAMEBUFFER. Keep only these direct-menu phases at 1:1; no resource
		// relatch or target resize is involved.
		const bool directMenuActive =
			(a_state && a_state->IsMainOrLoadingMenuOpen()) ||
			g_vrLoadingMenuOpenFromEvent.load(std::memory_order_acquire) ||
			IsCommunityShadersMenuOpen();
		return directMenuActive || IsVRLoadingPresentationTailActive(a_state);
	}

	bool IsRaceSexMenuContextActive(RE::UI* a_ui)
	{
		return Util::IsMenuOpen<RE::RaceSexMenu>(a_ui);
	}

	bool IsStatsMenuContextActive()
	{
		auto* ui = globals::game::ui;
		return g_vrStatsMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       Util::IsMenuOpen<RE::StatsMenu>(ui);
	}

	bool IsDialogueMenuContextActive()
	{
		auto* ui = globals::game::ui;
		return g_vrDialogueMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       Util::IsMenuOpen<RE::DialogueMenu>(ui);
	}

	bool IsVRActivationPromptContextActive()
	{
		auto* ui = globals::game::ui;
		if (!globals::game::isVR || !ui)
			return false;
		static const RE::BSFixedString menuName{ kVRActivationPromptMenuName };
		return Util::IsMenuOpen(ui, menuName);
	}

	void TrackVRFastTravelInteractionMenuLifecycle(const RE::MenuOpenCloseEvent* a_event)
	{
		if (!a_event || !globals::game::isVR || !globals::state)
			return;

		const uint32_t currentFrame = std::max(globals::state->frameCount, 1u);
		if (a_event->menuName == RE::BarterMenu::MENU_NAME) {
			if (!a_event->opening) {
				g_vrBarterMenuCloseFrame.store(currentFrame, std::memory_order_release);
				return;
			}
			g_vrBarterMenuCloseFrame.store(0, std::memory_order_release);

			const uint32_t guardEndFrame =
				g_vrOrphanBarterMenuReopenGuardEndFrame.exchange(0, std::memory_order_acq_rel);
			if (guardEndFrame == 0 || currentFrame > guardEndFrame)
				return;

			auto* ui = globals::game::ui;
			if (ui && ui->IsMenuOpen("Dialogue Menu"))
				return;

			auto* uiQueue = RE::UIMessageQueue::GetSingleton();
			if (!uiQueue)
				return;

			uiQueue->AddMessage(
				RE::BarterMenu::MENU_NAME.data(),
				RE::UI_MESSAGE_TYPE::kHide,
				nullptr);
			logger::warn(
				"[VRMenuComposite] Queued close for orphaned BarterMenu reopened {} frame(s) after fast-travel Loading.",
				currentFrame - (guardEndFrame - kVROrphanBarterMenuReopenGuardFrames));
			return;
		}

		if (a_event->menuName == RE::MapMenu::MENU_NAME && !a_event->opening) {
			g_vrMapMenuCloseFrame.store(currentFrame, std::memory_order_release);
			return;
		}

		if (a_event->menuName != RE::LoadingMenu::MENU_NAME)
			return;

		if (a_event->opening) {
			const uint32_t barterCloseFrame =
				g_vrBarterMenuCloseFrame.exchange(0, std::memory_order_acq_rel);
			const uint32_t mapCloseFrame =
				g_vrMapMenuCloseFrame.exchange(0, std::memory_order_acq_rel);
			const bool recentMapHandoff =
				mapCloseFrame != 0 &&
				currentFrame >= mapCloseFrame &&
				currentFrame - mapCloseFrame <= kVRFastTravelMenuHandoffFrames;
			const bool recentClosedBarter =
				barterCloseFrame != 0 &&
				mapCloseFrame >= barterCloseFrame &&
				mapCloseFrame - barterCloseFrame <= kVRClosedBarterFastTravelWindowFrames;
			g_vrClosedBarterFastTravelPending.store(
				recentMapHandoff && recentClosedBarter,
				std::memory_order_release);
			g_vrLoadingDirectLayerCapturedSinceOpen.store(false, std::memory_order_release);
			g_vrOrphanBarterMenuReopenGuardEndFrame.store(0, std::memory_order_release);
			return;
		}

		const bool closedBarterFastTravel =
			g_vrClosedBarterFastTravelPending.exchange(false, std::memory_order_acq_rel);
		const bool loadingLayerCaptured =
			g_vrLoadingDirectLayerCapturedSinceOpen.exchange(false, std::memory_order_acq_rel);
		g_vrOrphanBarterMenuReopenGuardEndFrame.store(
			closedBarterFastTravel && loadingLayerCaptured ?
				currentFrame + kVROrphanBarterMenuReopenGuardFrames :
				0u,
			std::memory_order_release);
	}

	bool IsSkyrimMenuPresentationMenuName(std::string_view a_menuName)
	{
		for (const auto menuName : kSkyrimPresentationMenuNames) {
			if (a_menuName == menuName)
				return true;
		}

		return false;
	}

	bool IsVRMenuPresentationTailMenuName(std::string_view a_menuName)
	{
		return IsSkyrimMenuPresentationMenuName(a_menuName) ||
		       a_menuName == RE::MapMenu::MENU_NAME ||
		       a_menuName == RE::MainMenu::MENU_NAME ||
		       a_menuName == RE::LoadingMenu::MENU_NAME;
	}

	bool IsFrameTailActive(const State* a_state, const std::atomic_uint32_t& a_endFrame)
	{
		if (!a_state)
			return false;

		const uint32_t endFrame = a_endFrame.load(std::memory_order_acquire);
		return endFrame != 0 && a_state->frameCount < endFrame;
	}

	uint32_t ExtendFrameTail(std::atomic_uint32_t& a_endFrame, uint32_t a_tailFrames)
	{
		if (!globals::state)
			return 0;

		// Menu events may arrive off the render thread.
		const uint32_t currentFrame = std::max(globals::state->frameCountAtomic.load(std::memory_order_relaxed), 1u);
		const uint32_t tailEndFrame = currentFrame + std::max(a_tailFrames, 1u);
		uint32_t previousEndFrame = a_endFrame.load(std::memory_order_acquire);
		while (previousEndFrame < tailEndFrame &&
			   !a_endFrame.compare_exchange_weak(
				   previousEndFrame,
				   tailEndFrame,
				   std::memory_order_acq_rel,
				   std::memory_order_acquire)) {
		}
		return tailEndFrame;
	}

	bool HasPendingVRLoadingMenuTail(const State* a_state)
	{
		return IsFrameTailActive(a_state, g_vrLoadingMenuPresentationTailEndFrame) && !HasStableVRStartupDestination();
	}

	bool IsVRMenuPresentationTailActive(const State* a_state)
	{
		return globals::game::isVR &&
		       (IsFrameTailActive(a_state, g_vrMenuPresentationTailEndFrame) || HasPendingVRLoadingMenuTail(a_state));
	}

	bool IsVRObservedProjectedMenuTailActive(const State* a_state)
	{
		return globals::game::isVR && IsFrameTailActive(a_state, g_vrObservedProjectedMenuTailEndFrame);
	}

	bool IsVRRaceSexMenuPresentationTailActive(const State* a_state)
	{
		return globals::game::isVR && IsFrameTailActive(a_state, g_vrRaceSexMenuPresentationTailEndFrame);
	}

	bool IsVRRaceSexMenuEventContextActive(const State* a_state)
	{
		return globals::game::isVR &&
		       (g_vrRaceSexMenuOpenFromEvent.load(std::memory_order_acquire) ||
				   IsVRRaceSexMenuPresentationTailActive(a_state));
	}

	VRStartupLoadKind GetVRStartupLoadKind()
	{
		return static_cast<VRStartupLoadKind>(g_vrStartupLoadKind.load(std::memory_order_acquire));
	}

	const char* GetVRStartupLoadKindName(VRStartupLoadKind a_kind)
	{
		switch (a_kind) {
		case VRStartupLoadKind::Unknown:
			return "unknown";
		case VRStartupLoadKind::NewGame:
			return "new-game";
		case VRStartupLoadKind::PostLoadGame:
			return "post-load-game";
		default:
			return "unknown";
		}
	}

	bool IsBeforeFirstCompletedVRWorldFrame(const State* a_state)
	{
		return !a_state ||
		       a_state->lastCompletedWorldRenderFrame == std::numeric_limits<uint32_t>::max();
	}

	const char* GetVRRaceSexStartupTraceGateName(
		bool a_directOpen,
		bool a_eventOpen,
		bool a_tailActive)
	{
		if (a_directOpen || a_eventOpen)
			return "racesex-open";
		if (a_tailActive)
			return "racesex-tail";
		return "inactive";
	}

	void TraceVRRaceSexStartupSignal(const char* a_source, bool a_forceLog)
	{
		if (!globals::game::isVR)
			return;

		const auto* state = globals::state;
		if (!state || !ShouldEmitUpscalingDiagLogs())
			return;

		auto* ui = globals::game::ui;
		const uint32_t frame = state ? std::max(state->frameCount, 1u) : 0u;
		const bool directOpen = IsRaceSexMenuContextActive(ui);
		const bool eventOpen = g_vrRaceSexMenuOpenFromEvent.load(std::memory_order_acquire);
		const bool tailActive = IsVRRaceSexMenuPresentationTailActive(state);
		const bool loadingOpen = IsLoadingMenuContextActive();
		const bool mainOpen = IsMainMenuContextActive();
		const bool observedProjectedTail = IsVRObservedProjectedMenuTailActive(state);
		const bool bridgeTail = IsVRMenuBridgeTraceTailActive(state);
		const auto loadKind = GetVRStartupLoadKind();
		constexpr bool protectionArmed = false;
		const bool renderScaleIntent = HasVRStartupRenderScaleIntent(globals::features::upscaling);
		const bool renderScaleLatched = globals::features::upscaling.IsVRRenderScaleModeLatched();
		const bool perfRequested = globals::features::upscaling.GetPerfModeRequested();
		const bool pendingTransition = globals::features::upscaling.HasPendingVRUpscalingTransition();
		const bool pendingPerfRelatch = globals::features::upscaling.IsVRRelatchQueued();
		const bool completedWorldFrame = HasCompletedVRWorldFrameAfterLatestLoad(state);
		const uint32_t nameFrame = g_vrStartupRaceSexNameFrame.load(std::memory_order_acquire);
		const uint32_t lastWorldFrame = state ? state->lastCompletedWorldRenderFrame : 0u;
		const uint32_t loadingCloseFrame = g_vrLoadingTransitionCloseFrame.load(std::memory_order_acquire);
		const uint32_t firstLoadCloseFrame = g_vrStartupRaceSexFirstLoadCloseFrame.load(std::memory_order_acquire);
		const uint32_t tailEndFrame = g_vrRaceSexMenuPresentationTailEndFrame.load(std::memory_order_acquire);
		const bool startupEligible =
			loadKind == VRStartupLoadKind::NewGame &&
			renderScaleIntent;

		uint64_t key = 0;
		key |= static_cast<uint64_t>(directOpen) << 0;
		key |= static_cast<uint64_t>(eventOpen) << 1;
		key |= static_cast<uint64_t>(tailActive) << 2;
		key |= static_cast<uint64_t>(loadingOpen) << 3;
		key |= static_cast<uint64_t>(mainOpen) << 4;
		key |= static_cast<uint64_t>(observedProjectedTail) << 5;
		key |= static_cast<uint64_t>(bridgeTail) << 6;
		key |= static_cast<uint64_t>(protectionArmed) << 7;
		key |= static_cast<uint64_t>(startupEligible) << 8;
		key |= static_cast<uint64_t>(renderScaleIntent) << 9;
		key |= static_cast<uint64_t>(renderScaleLatched) << 10;
		key |= static_cast<uint64_t>(perfRequested) << 11;
		key |= static_cast<uint64_t>(pendingTransition) << 12;
		key |= static_cast<uint64_t>(pendingPerfRelatch) << 13;
		key |= static_cast<uint64_t>(completedWorldFrame) << 14;
		key |= static_cast<uint64_t>(std::min<uint32_t>(nameFrame, 0xFFFFu)) << 15;
		key |= (static_cast<uint64_t>(static_cast<uint32_t>(loadKind)) & 0x3u) << 31;

		if (!a_forceLog) {
			uint64_t previousKey = g_vrRaceSexTraceLastKey.load(std::memory_order_acquire);
			if (previousKey == key)
				return;
			if (!g_vrRaceSexTraceLastKey.compare_exchange_strong(
					previousKey,
					key,
					std::memory_order_acq_rel,
					std::memory_order_acquire)) {
				return;
			}
		} else {
			g_vrRaceSexTraceLastKey.store(key, std::memory_order_release);
		}

		logger::debug(
			"[VRRenderScale][RaceSexTrace] source={} frame={} directOpen={} eventOpen={} tail={} tailEnd={} loading={} main={} projectedTail={} bridgeTail={} gate={} loadKind={} eligible={} protection={} renderScaleIntent={} latched={} perfRequested={} pendingTransition={} pendingRelatch={} worldComplete={} lastWorldFrame={} loadingCloseFrame={} firstLoadCloseFrame={} nameFrame={} releaseFrame={}",
			a_source ? a_source : "unknown",
			frame,
			BoolText(directOpen),
			BoolText(eventOpen),
			BoolText(tailActive),
			tailEndFrame,
			BoolText(loadingOpen),
			BoolText(mainOpen),
			BoolText(observedProjectedTail),
			BoolText(bridgeTail),
			GetVRRaceSexStartupTraceGateName(directOpen, eventOpen, tailActive),
			GetVRStartupLoadKindName(loadKind),
			BoolText(startupEligible),
			BoolText(protectionArmed),
			BoolText(renderScaleIntent),
			BoolText(renderScaleLatched),
			BoolText(perfRequested),
			BoolText(pendingTransition),
			BoolText(pendingPerfRelatch),
			BoolText(completedWorldFrame),
			lastWorldFrame,
			loadingCloseFrame,
			firstLoadCloseFrame,
			nameFrame,
			0u);
	}

	bool IsVRMenuBridgeTraceTailActive(const State* a_state)
	{
		return globals::game::isVR && IsFrameTailActive(a_state, g_vrMenuBridgeTraceTailEndFrame);
	}

	bool IsVRSubmitStageUnderwaterMaskRefreshRelevant(const State* a_state)
	{
		if (!globals::game::isVR || !a_state)
			return false;

		const uint32_t currentFrame = std::max(a_state->frameCount, 1u);
		uint32_t tailEndFrame = g_vrSubmitStageUnderwaterMaskTailEndFrame.load(std::memory_order_acquire);
		if (tailEndFrame != 0 && currentFrame + kVRSubmitStageUnderwaterMaskTailFrames + 1u < tailEndFrame) {
			g_vrSubmitStageUnderwaterMaskTailEndFrame.store(0, std::memory_order_release);
			tailEndFrame = 0;
		}

		auto* waterSystem = globals::game::waterSystem;
		const bool waterContextActive =
			waterSystem &&
			(waterSystem->playerUnderwater || waterSystem->partiallyUnderwater);
		if (waterContextActive) {
			// ExtendFrameTail includes the current frame; keep the configured tail after water clears.
			ExtendFrameTail(g_vrSubmitStageUnderwaterMaskTailEndFrame, kVRSubmitStageUnderwaterMaskTailFrames + 1u);
			return true;
		}

		return tailEndFrame != 0 && currentFrame < tailEndFrame;
	}

	bool IsVRMenuPresentationContextActive()
	{
		return globals::game::isVR &&
		       (IsKnownGameMenuContextActive() || IsVRMenuPresentationTailActive(globals::state));
	}

	void ExtendVRMenuPresentationTail(uint32_t a_tailFrames, const RE::MenuOpenCloseEvent* a_event = nullptr)
	{
		if (!globals::game::isVR)
			return;

		// Finishing LoadingMenu early must never consume another menu's tail.
		const bool loading = a_event && a_event->menuName == RE::LoadingMenu::MENU_NAME;
		const auto deadline = ExtendFrameTail(loading ? g_vrLoadingMenuPresentationTailEndFrame : g_vrMenuPresentationTailEndFrame, a_tailFrames);
		if (a_event) {
			// Only the most recent menu edge can authorize a return to gameplay after dialogue.
			const bool dialogueClosed = !a_event->opening && a_event->menuName == RE::DialogueMenu::MENU_NAME;
			g_vrDialogueCloseTailEndFrame.store(dialogueClosed ? deadline : 0, std::memory_order_release);
		}
	}

	void ExtendVRRaceSexMenuPresentationTail(uint32_t a_tailFrames = kVRMenuPresentationTailFrames)
	{
		if (!globals::game::isVR || !globals::state)
			return;

		ExtendFrameTail(g_vrRaceSexMenuPresentationTailEndFrame, a_tailFrames);
	}

	void ExtendVRObservedProjectedMenuTail(uint32_t a_tailFrames = kVRObservedMenuPresentationTailFrames)
	{
		if (!globals::game::isVR || !globals::state)
			return;

		ExtendFrameTail(g_vrObservedProjectedMenuTailEndFrame, a_tailFrames);
	}

	void ResetVRMenuBridgeTraceState()
	{
		g_vrMenuBridgeTraceTailEndFrame.store(0, std::memory_order_release);
		g_vrMenuBridgeTraceCachedState.store(0, std::memory_order_relaxed);
	}

	void ResetVRMenuPresentationTrackingState()
	{
		g_vrMenuPresentationTailEndFrame.store(0, std::memory_order_release);
		g_vrDialogueCloseTailEndFrame.store(0, std::memory_order_release);
		g_vrLoadingMenuPresentationTailEndFrame.store(0, std::memory_order_release);
		g_vrMapMenuStateFromEvent.store(VRMapMenuEventState::Unknown, std::memory_order_release);
		g_vrStatsMenuOpenFromEvent.store(false, std::memory_order_release);
		g_vrDialogueMenuOpenFromEvent.store(false, std::memory_order_release);
		g_vrRaceSexMenuOpenFromEvent.store(false, std::memory_order_release);
		g_vrRaceSexMenuPresentationTailEndFrame.store(0, std::memory_order_release);
		g_vrObservedProjectedMenuTailEndFrame.store(0, std::memory_order_release);
		g_neuralMenuQueryEpoch.fetch_add(1, std::memory_order_acq_rel);
		ResetVRMenuBridgeTraceState();
	}

	void ExtendVRMenuBridgeTraceTail(uint32_t a_tailFrames = kVRObservedMenuPresentationTailFrames)
	{
		if (!globals::game::isVR || !globals::state)
			return;

		ExtendFrameTail(g_vrMenuBridgeTraceTailEndFrame, a_tailFrames);
	}

	bool IsSkyrimMenuPresentationContextActive(RE::UI* a_ui, bool a_ignoreDialogue)
	{
		if (!a_ui)
			return false;

		static const auto menuNames = [] {
			std::array<RE::BSFixedString, std::size(kSkyrimPresentationMenuNames)> names;
			for (size_t index = 0; index < names.size(); ++index)
				names[index] = kSkyrimPresentationMenuNames[index];
			return names;
		}();
		for (size_t index = 0; index < menuNames.size(); ++index) {
			if (Util::IsMenuOpen(a_ui, menuNames[index]) &&
				(!a_ignoreDialogue || kSkyrimPresentationMenuNames[index] != RE::DialogueMenu::MENU_NAME))
				return true;
		}

		return false;
	}

	bool IsKnownGameMenuContextActive(bool a_ignoreDialogue)
	{
		auto ui = globals::game::ui;
		return IsMapMenuContextActive() ||
		       g_vrStatsMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       (!a_ignoreDialogue && g_vrDialogueMenuOpenFromEvent.load(std::memory_order_acquire)) ||
		       g_vrRaceSexMenuOpenFromEvent.load(std::memory_order_acquire) ||
		       IsMainMenuContextActive() ||
		       IsLoadingMenuContextActive() ||
		       IsSkyrimMenuPresentationContextActive(ui, a_ignoreDialogue);
	}

	bool IsCommunityShadersMenuOpen()
	{
		auto* menu = globals::menu;
		return menu && menu->initialized && menu->ShouldSwallowInput();
	}

	bool IsNeuralRenderingHardMenuBlocked(
		const Upscaling& a_upscaling,
		const State* a_state)
	{
		if (!globals::game::isVR)
			return false;

		return IsMainMenuContextActive() ||
		       IsVRLoadingPresentationContextActive(a_state) ||
		       IsSaveLoadTransitionContextActive(a_state) ||
		       IsVRLoadingSubmitProtectionContextActive(a_upscaling, a_state);
	}

	bool IsExplicitVRMenuPresentationContextActive()
	{
		// Activation prompts own an overlay while gameplay and its temporal rendering continue.
		return globals::game::isVR &&
		       (IsKnownGameMenuContextActive() || IsVRActivationPromptContextActive());
	}

	uint64_t EncodeVRMenuBridgeTraceState(uint32_t a_frame, bool a_active)
	{
		return (static_cast<uint64_t>(a_frame) << 1) | (a_active ? 1ull : 0ull);
	}

	bool IsVRMenuBridgeTraceContextActive(const State* a_state)
	{
		if (!globals::game::isVR || !a_state)
			return false;

		auto& upscaling = globals::features::upscaling;
		if (!upscaling.IsVRRenderScaleModeActive() || !upscaling.IsPresentationUpscalingActive())
			return false;

		return IsExplicitVRMenuPresentationContextActive() ||
		       IsVRMenuBridgeTraceTailActive(a_state) ||
		       IsVRObservedProjectedMenuTailActive(a_state);
	}

	void RefreshVRMenuBridgeTraceState(const State* a_state)
	{
		if (!a_state || !IsVRMenuPresentationTraceActive()) {
			g_vrMenuBridgeTraceCachedState.store(0, std::memory_order_relaxed);
			return;
		}

		const uint32_t currentFrame = std::max(a_state->frameCount, 1u);
		g_vrMenuBridgeTraceCachedState.store(
			EncodeVRMenuBridgeTraceState(currentFrame, IsVRMenuBridgeTraceContextActive(a_state)),
			std::memory_order_relaxed);
	}

	bool IsGameMenuContextActive()
	{
		return IsKnownGameMenuContextActive();
	}
}

#include "VRMenuTrace.inl"

// Draw hooks consume the trace helpers in this translation unit.
#include "VRMenuHooks.inl"

bool Upscaling::InstallAcceptedDrawD3DHooks(ID3D11DeviceContext* a_context)
{
	if (!globals::game::isVR || !a_context || a_context->GetType() != D3D11_DEVICE_CONTEXT_IMMEDIATE)
		return false;
	std::scoped_lock lock(g_vrMenuPresentationTraceD3DHookInstallMutex);
	const auto* vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
	if (IsVRMenuPresentationTraceD3DHookTargetCovered(VRMenuPresentationTraceD3DHookMethod::DrawIndexed, vtable[12]) &&
		IsVRMenuPresentationTraceD3DHookTargetCovered(VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced, vtable[20]))
		return true;
	if (g_vrMenuPresentationTraceD3DHookBanksUsed >= kVRMenuPresentationTraceD3DHookBankCount)
		return false;
	VRMenuPresentationTraceD3DHookPendingRegistration pending{};
	LONG result = DetourTransactionBegin();
	if (result != NO_ERROR)
		return false;
	result = DetourUpdateThread(GetCurrentThread());
	if (result == NO_ERROR)
		result = QueueVRMenuPresentationTraceD3DHookBank(g_vrMenuPresentationTraceD3DHookBanksUsed, a_context, pending, true);
	if (result != NO_ERROR) {
		DetourTransactionAbort();
		return false;
	}
	if (DetourTransactionCommit() != NO_ERROR)
		return false;
	RecordVRMenuPresentationTraceD3DHookBank(pending);
	return true;
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::InstallVRMenuPresentationTraceD3DHooks(ID3D11DeviceContext* a_context)
{
	if (!kEnableVRMenuPresentationTraceDiagnostics || !globals::game::isVR ||
		!a_context || !ShouldEmitUpscalingDiagLogs())
		return;
	g_vrMenuPresentationTraceDiagnosticsEnabled.store(true, std::memory_order_relaxed);
	const auto armCurrentMenu = []() {
		if (g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire) != 0)
			return;
		const uint32_t menuMask = ReadVRMenuPresentationTraceMenuMask();
		if (menuMask != 0)
			ArmVRMenuPresentationTrace("runtime-debug-enable", menuMask);
	};

	ID3D11Device* device = nullptr;
	a_context->GetDevice(&device);
	auto releaseDevice = ScopeExit([&]() {
		if (device)
			device->Release();
	});
	const auto* deviceVtable =
		device ? *reinterpret_cast<std::uintptr_t**>(device) : nullptr;
	const std::uintptr_t createDeferredContextTarget = deviceVtable ? deviceVtable[27] : 0u;

	std::unique_lock lock(g_vrMenuPresentationTraceD3DHookInstallMutex);
	const bool contextCoverageComplete =
		IsVRMenuPresentationTraceD3DContextHookCoverageCompleteUnlocked(a_context);
	const bool createDeferredContextCoverageComplete =
		createDeferredContextTarget == 0 ||
		(g_vrMenuPresentationTraceCreateDeferredContextHookInstalled.load(std::memory_order_acquire) &&
			g_vrMenuPresentationTraceCreateDeferredContextTarget == createDeferredContextTarget);
	if (contextCoverageComplete && createDeferredContextCoverageComplete) {
		lock.unlock();
		armCurrentMenu();
		return;
	}
	if (g_vrMenuPresentationTraceD3DHookBanksUsed >= kVRMenuPresentationTraceD3DHookBankCount) {
		const auto vtable = reinterpret_cast<std::uintptr_t>(*reinterpret_cast<std::uintptr_t**>(a_context));
		lock.unlock();
		logger::error(
			"[VRMenuTrace] Could not cover D3D11 context=0x{:X} vtable=0x{:X}: all {} hook banks are in use.",
			reinterpret_cast<std::uintptr_t>(a_context),
			vtable,
			kVRMenuPresentationTraceD3DHookBankCount);
		return;
	}

	VRMenuPresentationTraceD3DHookPendingRegistration pending{};
	LONG result = DetourTransactionBegin();
	if (result != NO_ERROR) {
		logger::error("[VRMenuTrace] Could not begin the developer-mode D3D11 hook transaction (error {}).", result);
		return;
	}

	result = DetourUpdateThread(GetCurrentThread());
	if (result == NO_ERROR)
		result = QueueVRMenuPresentationTraceD3DHookBank(
			g_vrMenuPresentationTraceD3DHookBanksUsed,
			a_context,
			pending);
	const bool queueCreateDeferredContextHook =
		result == NO_ERROR &&
		createDeferredContextTarget != 0 &&
		!g_vrMenuPresentationTraceCreateDeferredContextHookInstalled.load(std::memory_order_acquire);
	if (queueCreateDeferredContextHook) {
		VRMenuTraceD3D11CreateDeferredContext::func = createDeferredContextTarget;
		result = DetourAttach(
			reinterpret_cast<PVOID*>(&VRMenuTraceD3D11CreateDeferredContext::func),
			reinterpret_cast<PVOID>(VRMenuTraceD3D11CreateDeferredContext::thunk));
	}

	if (result != NO_ERROR) {
		DetourTransactionAbort();
		logger::error("[VRMenuTrace] Could not install the developer-mode D3D11 hooks (error {}).", result);
		return;
	}

	result = DetourTransactionCommit();
	if (result != NO_ERROR) {
		logger::error("[VRMenuTrace] Could not commit the developer-mode D3D11 hooks (error {}).", result);
		return;
	}

	const std::size_t bank = RecordVRMenuPresentationTraceD3DHookBank(pending);
	if (queueCreateDeferredContextHook) {
		g_vrMenuPresentationTraceCreateDeferredContextTarget = createDeferredContextTarget;
		g_vrMenuPresentationTraceCreateDeferredContextHookInstalled.store(true, std::memory_order_release);
	}
	const bool drawCoverageComplete =
		IsVRMenuPresentationTraceD3DContextDrawCoverageCompleteUnlocked(a_context);
	g_vrMenuPresentationTraceD3DHooksInstalled.store(true, std::memory_order_release);
	g_vrMenuPresentationTraceD3DHookBanksInstalled.store(
		static_cast<uint32_t>(g_vrMenuPresentationTraceD3DHookBanksUsed),
		std::memory_order_release);
	const auto contextIdentity = reinterpret_cast<std::uintptr_t>(a_context);
	const auto vtableIdentity = reinterpret_cast<std::uintptr_t>(*reinterpret_cast<std::uintptr_t**>(a_context));
	lock.unlock();
	logger::debug(
		"[VRMenuTrace] Installed developer-mode D3D11 menu presentation hook bank={} context=0x{:X} vtable=0x{:X} drawCoverageComplete={} createDeferredContextCoverage={} banksUsed={}/{}.",
		bank,
		contextIdentity,
		vtableIdentity,
		drawCoverageComplete,
		g_vrMenuPresentationTraceCreateDeferredContextHookInstalled.load(std::memory_order_acquire),
		bank + 1u,
		kVRMenuPresentationTraceD3DHookBankCount);
	armCurrentMenu();
}
#endif

void Upscaling::DisableVRMenuPresentationTraceDiagnostics() noexcept
{
	const auto clearDiagnosticState = []() noexcept {
		g_vrMenuPresentationTraceDiagnosticsEnabled.store(false, std::memory_order_relaxed);
		g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceObservedMenuMask.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceRaceSexPreRollPending.store(false, std::memory_order_release);
		g_vrMenuPresentationTraceRaceSexPreRollActive.store(false, std::memory_order_release);
		g_vrMenuPresentationTraceRaceSexPreRollEndFrame.store(0, std::memory_order_release);
		g_vrMenuBridgeTraceCachedState.store(0, std::memory_order_relaxed);
	};

	try {
		const uint32_t previousMenuMask =
			g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
		if (previousMenuMask != 0) {
			// State calls this while Debug is still active, allowing the final pass
			// evidence and session summary to be retained before the gate closes.
			FlushVRMenuPresentationTraceProducerPass("developer-mode-disabled");
			FlushVRMenuPresentationTraceGlobalOutputPass("developer-mode-disabled");
			g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
			LogVRMenuPresentationTraceSummary(
				"developer-mode-disabled",
				"LogLevel",
				0);
		}

		clearDiagnosticState();
		ResetVRMenuPresentationTraceGenerations();
		// Drain work that could have raced the first flush after the active gate
		// has closed. These calls clear state without emitting Info-level output.
		FlushVRMenuPresentationTraceProducerPass("developer-mode-disabled-discard");
		FlushVRMenuPresentationTraceGlobalOutputPass("developer-mode-disabled-discard");
	} catch (...) {
		clearDiagnosticState();
	}
}

bool Upscaling::IsVRMenuParallelBridgeDrawInProgress() const noexcept
{
	return vrMenuParallelBridgeDrawInProgress;
}

bool Upscaling::IsVRMenuTransportContractPresent() const
{
	if (!globals::game::isVR ||
		!IsVRRenderScaleModeLatched() ||
		IsOpenCompositeUpscalingBlocked() ||
		IsRenderDocUpscalingBlocked()) {
		return false;
	}

	const auto& plan = runtimeResolutionPlan;
	return plan.owner == ResolutionOwner::VRRenderScaleMode &&
	       plan.finalOutputSize.x > plan.engineRenderSize.x &&
	       plan.finalOutputSize.y > plan.engineRenderSize.y;
}

bool Upscaling::IsVRMenuSemanticAdapterEligible() const
{
	if (!globals::game::isVR || !globals::state || IsSubmitStageDeviceLost() || IsCommunityShadersMenuOpen())
		return false;
	if (vrMenuAdapterPreflightFailureFrame == globals::state->frameCount)
		return false;
	// Consumer paths may use a presentation tail to complete the bounded
	// post-close presentation handoff, but the tail must not authorize a new
	// semantic producer. Successful captures extend that same tail, so admitting
	// tail-only frames here would keep the adapter and render-scale block alive.
	if (!IsExplicitVRMenuPresentationContextActive())
		return false;
	if (!g_vrMenuBridgeHigherCallHookInstalled.load(std::memory_order_acquire) ||
		!g_vrMenuBridgeDirectDrawHookInstalled.load(std::memory_order_acquire)) {
		return false;
	}
	if (HasPendingVRRenderScaleTransition() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire)) {
		return false;
	}

	// Loading may temporarily disable normal presentation work while the reduced
	// resource contract still exists, so logical presentation activity is not an
	// eligibility gate.
	return IsVRMenuTransportContractPresent();
}

bool Upscaling::IsVRMapMenuPresentationActive() const
{
	return globals::game::isVR && IsMapMenuContextActive();
}

bool Upscaling::EnsureVRMapMenuUISupersampling()
{
	if (!globals::game::isVR ||
		!globals::d3d::device ||
		!globals::d3d::context ||
		!globals::game::renderer ||
		!IsVRMapMenuPresentationActive() ||
		!IsVRMenuTransportContractPresent()) {
		return false;
	}

	auto* renderer = globals::game::renderer;
	auto& hudTarget = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kHUDMENU];
	auto& hudDepth = renderer->GetDepthStencilData()
	                     .depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kHUDMENU];
	if (vrMapMenuUISupersamplingActive) {
		return vrMapMenuUISupersampleColor &&
		       REX::W32::AsReal(hudTarget.texture) == vrMapMenuUISupersampleColor->resource.get() &&
		       REX::W32::AsReal(hudDepth.texture) == vrMapMenuUISupersampleDepth.get();
	}

	D3D11_TEXTURE2D_DESC nativeColorDesc{};
	D3D11_TEXTURE2D_DESC nativeDepthDesc{};
	if (!hudTarget.texture ||
		!hudTarget.RTV ||
		!hudTarget.SRV ||
		hudTarget.textureCopy ||
		hudTarget.SRVCopy ||
		hudTarget.UAV ||
		!hudDepth.texture ||
		!TryGetTexture2DDesc(REX::W32::AsReal(hudTarget.texture), nativeColorDesc) ||
		!TryGetTexture2DDesc(REX::W32::AsReal(hudDepth.texture), nativeDepthDesc) ||
		nativeColorDesc.SampleDesc.Count != 1 ||
		nativeDepthDesc.SampleDesc.Count != 1 ||
		nativeColorDesc.ArraySize != 1 ||
		nativeDepthDesc.ArraySize != 1 ||
		nativeDepthDesc.Width != nativeColorDesc.Width ||
		nativeDepthDesc.Height != nativeColorDesc.Height) {
		return false;
	}

	const auto& plan = GetRuntimeResolutionPlan();
	const uint32_t finalEyeWidth = std::max(ClampPositiveDimension(plan.finalOutputSize.x) / 2u, 1u);
	const uint32_t finalHeight = ClampPositiveDimension(plan.finalOutputSize.y);
	const float displayScale = std::max(
		static_cast<float>(finalEyeWidth) / static_cast<float>(nativeColorDesc.Width),
		static_cast<float>(finalHeight) / static_cast<float>(nativeColorDesc.Height));
	// The Map HUD is normally fixed at 2048 square. A 1.5x floor materially
	// improves rasterized marker silhouettes, while the 2x ceiling bounds Map-open
	// fill cost and memory on very high-resolution headsets.
	const float supersampleScale = std::clamp(std::max(displayScale, 1.5f), 1.0f, 2.0f);
	auto scaleDimension = [&](uint32_t a_dimension) {
		const auto scaled = static_cast<uint64_t>(std::ceil(static_cast<double>(a_dimension) * supersampleScale));
		const auto aligned = (scaled + 7ull) & ~7ull;
		return static_cast<uint32_t>(std::min<uint64_t>(
			aligned,
			D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION));
	};
	const uint32_t supersampleWidth = scaleDimension(nativeColorDesc.Width);
	const uint32_t supersampleHeight = scaleDimension(nativeColorDesc.Height);
	if (supersampleWidth <= nativeColorDesc.Width && supersampleHeight <= nativeColorDesc.Height)
		return false;

	try {
		auto colorDesc = nativeColorDesc;
		colorDesc.Width = supersampleWidth;
		colorDesc.Height = supersampleHeight;
		auto supersampleColor = eastl::make_unique<Texture2D>(colorDesc, "VRMapMenuDisplayResolutionUI");

		D3D11_SHADER_RESOURCE_VIEW_DESC colorSRVDesc{};
		REX::W32::AsReal(hudTarget.SRV)->GetDesc(&colorSRVDesc);
		supersampleColor->CreateSRV(colorSRVDesc);
		D3D11_RENDER_TARGET_VIEW_DESC colorRTVDesc{};
		REX::W32::AsReal(hudTarget.RTV)->GetDesc(&colorRTVDesc);
		supersampleColor->CreateRTV(colorRTVDesc);

		auto depthDesc = nativeDepthDesc;
		depthDesc.Width = supersampleWidth;
		depthDesc.Height = supersampleHeight;
		winrt::com_ptr<ID3D11Texture2D> supersampleDepth;
		DX::ThrowIfFailed(globals::d3d::device->CreateTexture2D(
			&depthDesc,
			nullptr,
			supersampleDepth.put()));
		Util::SetResourceName(supersampleDepth.get(), "VRMapMenuDisplayResolutionDepth");

		std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> depthViews{};
		std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> readOnlyDepthViews{};
		auto createDepthView = [&](ID3D11DepthStencilView* a_source, auto& a_destination) {
			if (!a_source)
				return true;
			D3D11_DEPTH_STENCIL_VIEW_DESC viewDesc{};
			a_source->GetDesc(&viewDesc);
			return SUCCEEDED(globals::d3d::device->CreateDepthStencilView(
				supersampleDepth.get(),
				&viewDesc,
				a_destination.put()));
		};
		for (size_t index = 0; index < depthViews.size(); ++index) {
			if (!createDepthView(REX::W32::AsReal(hudDepth.views[index]), depthViews[index]) ||
				!createDepthView(REX::W32::AsReal(hudDepth.readOnlyViews[index]), readOnlyDepthViews[index])) {
				return false;
			}
		}

		winrt::com_ptr<ID3D11ShaderResourceView> depthSRV;
		winrt::com_ptr<ID3D11ShaderResourceView> stencilSRV;
		auto createDepthSRV = [&](ID3D11ShaderResourceView* a_source, auto& a_destination) {
			if (!a_source)
				return true;
			D3D11_SHADER_RESOURCE_VIEW_DESC viewDesc{};
			a_source->GetDesc(&viewDesc);
			return SUCCEEDED(globals::d3d::device->CreateShaderResourceView(
				supersampleDepth.get(),
				&viewDesc,
				a_destination.put()));
		};
		if (!createDepthSRV(REX::W32::AsReal(hudDepth.depthSRV), depthSRV) ||
			!createDepthSRV(REX::W32::AsReal(hudDepth.stencilSRV), stencilSRV)) {
			return false;
		}

		vrMapMenuSavedHUDTexture = REX::W32::AsReal(hudTarget.texture);
		vrMapMenuSavedHUDTextureCopy = REX::W32::AsReal(hudTarget.textureCopy);
		vrMapMenuSavedHUDRTV = REX::W32::AsReal(hudTarget.RTV);
		vrMapMenuSavedHUDSRV = REX::W32::AsReal(hudTarget.SRV);
		vrMapMenuSavedHUDSRVCopy = REX::W32::AsReal(hudTarget.SRVCopy);
		vrMapMenuSavedHUDUAV = REX::W32::AsReal(hudTarget.UAV);
		vrMapMenuSavedHUDDepthTexture = REX::W32::AsReal(hudDepth.texture);
		for (size_t index = 0; index < vrMapMenuSavedHUDDepthViews.size(); ++index) {
			vrMapMenuSavedHUDDepthViews[index] = REX::W32::AsReal(hudDepth.views[index]);
			vrMapMenuSavedHUDReadOnlyDepthViews[index] = REX::W32::AsReal(hudDepth.readOnlyViews[index]);
		}
		vrMapMenuSavedHUDDepthSRV = REX::W32::AsReal(hudDepth.depthSRV);
		vrMapMenuSavedHUDStencilSRV = REX::W32::AsReal(hudDepth.stencilSRV);

		InvalidateVRRenderScaleStereoPresentationPacket(true);
		vrMapMenuUISupersampleColor = std::move(supersampleColor);
		vrMapMenuUISupersampleDepth = std::move(supersampleDepth);
		vrMapMenuUISupersampleDepthViews = std::move(depthViews);
		vrMapMenuUISupersampleReadOnlyDepthViews = std::move(readOnlyDepthViews);
		vrMapMenuUISupersampleDepthSRV = std::move(depthSRV);
		vrMapMenuUISupersampleStencilSRV = std::move(stencilSRV);
		vrMapMenuUINativeWidth = nativeColorDesc.Width;
		vrMapMenuUINativeHeight = nativeColorDesc.Height;
		vrMapMenuUISupersampleWidth = supersampleWidth;
		vrMapMenuUISupersampleHeight = supersampleHeight;

		hudTarget.texture = REX::W32::AsW32(vrMapMenuUISupersampleColor->resource.get());
		hudTarget.textureCopy = nullptr;
		hudTarget.RTV = REX::W32::AsW32(vrMapMenuUISupersampleColor->rtv.get());
		hudTarget.SRV = REX::W32::AsW32(vrMapMenuUISupersampleColor->srv.get());
		hudTarget.SRVCopy = nullptr;
		hudTarget.UAV = nullptr;
		hudDepth.texture = REX::W32::AsW32(vrMapMenuUISupersampleDepth.get());
		for (size_t index = 0; index < vrMapMenuUISupersampleDepthViews.size(); ++index) {
			hudDepth.views[index] = REX::W32::AsW32(vrMapMenuUISupersampleDepthViews[index].get());
			hudDepth.readOnlyViews[index] = REX::W32::AsW32(vrMapMenuUISupersampleReadOnlyDepthViews[index].get());
		}
		hudDepth.depthSRV = REX::W32::AsW32(vrMapMenuUISupersampleDepthSRV.get());
		hudDepth.stencilSRV = REX::W32::AsW32(vrMapMenuUISupersampleStencilSRV.get());
		vrMapMenuUISupersamplingActive = true;

		static constexpr float kTransparent[4] = {};
		globals::d3d::context->ClearRenderTargetView(vrMapMenuUISupersampleColor->rtv.get(), kTransparent);
		for (const auto& view : vrMapMenuUISupersampleDepthViews) {
			if (view) {
				globals::d3d::context->ClearDepthStencilView(
					view.get(),
					D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
					1.0f,
					0);
				break;
			}
		}
		if (globals::game::stateUpdateFlags) {
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
		}
		if (ShouldEmitUpscalingDiagLogs()) {
			logger::debug(
				"[VRMenuComposite] Activated display-resolution Map HUD source. native={}x{} supersampled={}x{} scale={:.3f}",
				vrMapMenuUINativeWidth,
				vrMapMenuUINativeHeight,
				vrMapMenuUISupersampleWidth,
				vrMapMenuUISupersampleHeight,
				supersampleScale);
		}
		return true;
	} catch (const std::exception& e) {
		static bool loggedMapUISupersampleFailure = false;
		LogWarnOnce(loggedMapUISupersampleFailure, "[VRMenuComposite] Map HUD supersampling unavailable", e);
	} catch (...) {
		static bool loggedMapUISupersampleFailure = false;
		LogWarnOnce(loggedMapUISupersampleFailure, "[VRMenuComposite] Map HUD supersampling unavailable");
	}
	return false;
}

void Upscaling::ReleaseVRMapMenuUISupersampling()
{
	if (vrMapMenuUISupersampleColor || vrMapMenuUISupersampleDepth)
		InvalidateVRRenderScaleStereoPresentationPacket(true);
	if (vrMapMenuUISupersamplingActive && globals::game::renderer) {
		auto* renderer = globals::game::renderer;
		auto& hudTarget = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kHUDMENU];
		auto& hudDepth = renderer->GetDepthStencilData()
		                     .depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kHUDMENU];
		if (vrMapMenuUISupersampleColor &&
			REX::W32::AsReal(hudTarget.texture) == vrMapMenuUISupersampleColor->resource.get()) {
			hudTarget.texture = REX::W32::AsW32(vrMapMenuSavedHUDTexture);
			hudTarget.textureCopy = REX::W32::AsW32(vrMapMenuSavedHUDTextureCopy);
			hudTarget.RTV = REX::W32::AsW32(vrMapMenuSavedHUDRTV);
			hudTarget.SRV = REX::W32::AsW32(vrMapMenuSavedHUDSRV);
			hudTarget.SRVCopy = REX::W32::AsW32(vrMapMenuSavedHUDSRVCopy);
			hudTarget.UAV = REX::W32::AsW32(vrMapMenuSavedHUDUAV);
		}
		if (REX::W32::AsReal(hudDepth.texture) == vrMapMenuUISupersampleDepth.get()) {
			hudDepth.texture = REX::W32::AsW32(vrMapMenuSavedHUDDepthTexture);
			for (size_t index = 0; index < vrMapMenuSavedHUDDepthViews.size(); ++index) {
				hudDepth.views[index] = REX::W32::AsW32(vrMapMenuSavedHUDDepthViews[index]);
				hudDepth.readOnlyViews[index] = REX::W32::AsW32(vrMapMenuSavedHUDReadOnlyDepthViews[index]);
			}
			hudDepth.depthSRV = REX::W32::AsW32(vrMapMenuSavedHUDDepthSRV);
			hudDepth.stencilSRV = REX::W32::AsW32(vrMapMenuSavedHUDStencilSRV);
		}
		if (globals::game::stateUpdateFlags) {
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
			globals::game::stateUpdateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
		}
	}

	vrMapMenuUISupersamplingActive = false;
	vrMapMenuUISupersampleColor.reset();
	vrMapMenuUISupersampleDepth = nullptr;
	for (auto& view : vrMapMenuUISupersampleDepthViews)
		view = nullptr;
	for (auto& view : vrMapMenuUISupersampleReadOnlyDepthViews)
		view = nullptr;
	vrMapMenuUISupersampleDepthSRV = nullptr;
	vrMapMenuUISupersampleStencilSRV = nullptr;
	vrMapMenuSavedHUDTexture = nullptr;
	vrMapMenuSavedHUDTextureCopy = nullptr;
	vrMapMenuSavedHUDRTV = nullptr;
	vrMapMenuSavedHUDSRV = nullptr;
	vrMapMenuSavedHUDSRVCopy = nullptr;
	vrMapMenuSavedHUDUAV = nullptr;
	vrMapMenuSavedHUDDepthTexture = nullptr;
	vrMapMenuSavedHUDDepthViews.fill(nullptr);
	vrMapMenuSavedHUDReadOnlyDepthViews.fill(nullptr);
	vrMapMenuSavedHUDDepthSRV = nullptr;
	vrMapMenuSavedHUDStencilSRV = nullptr;
	vrMapMenuUINativeWidth = 0;
	vrMapMenuUINativeHeight = 0;
	vrMapMenuUISupersampleWidth = 0;
	vrMapMenuUISupersampleHeight = 0;
}

bool Upscaling::EnsureVRMenuFullResolutionDepth(uint32_t a_width, uint32_t a_height)
{
	if (!a_width || !a_height || !globals::d3d::device || !globals::game::renderer)
		return false;
	auto& sourceDepth = globals::game::renderer->GetDepthStencilData()
	                        .depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	const auto sourceIdentity = GetCOMIdentityAddress(REX::W32::AsReal(sourceDepth.texture));
	auto matchingViewCompatible = [](ID3D11DepthStencilView* a_source, ID3D11DepthStencilView* a_cached) {
		if (!a_source || !a_cached)
			return a_source == a_cached;

		D3D11_DEPTH_STENCIL_VIEW_DESC sourceDesc{};
		D3D11_DEPTH_STENCIL_VIEW_DESC cachedDesc{};
		a_source->GetDesc(&sourceDesc);
		a_cached->GetDesc(&cachedDesc);
		return sourceDesc.Format == cachedDesc.Format &&
		       cachedDesc.ViewDimension == D3D11_DSV_DIMENSION_TEXTURE2D &&
		       sourceDesc.Flags == cachedDesc.Flags &&
		       cachedDesc.Texture2D.MipSlice == 0;
	};
	bool cachedViewsComplete = true;
	for (size_t index = 0; index < vrMenuFullResolutionDepthViews.size(); ++index) {
		cachedViewsComplete &= matchingViewCompatible(
			REX::W32::AsReal(sourceDepth.views[index]),
			vrMenuFullResolutionDepthViews[index].get());
		cachedViewsComplete &= matchingViewCompatible(
			REX::W32::AsReal(sourceDepth.readOnlyViews[index]),
			vrMenuFullResolutionReadOnlyDepthViews[index].get());
	}
	if (vrMenuFullResolutionDepth && vrMenuFullResolutionDSV &&
		vrMenuFullResolutionDepthWidth == a_width &&
		vrMenuFullResolutionDepthHeight == a_height &&
		vrMenuFullResolutionDepthSourceIdentity == sourceIdentity &&
		cachedViewsComplete) {
		return true;
	}
	if (IsVRMenuDisplayResolutionPassActive()) {
		PoisonVRMenuFrameTransaction("map-depth-contract-changed");
		return false;
	}

	vrMenuFullResolutionDSV = nullptr;
	for (auto& view : vrMenuFullResolutionDepthViews)
		view = nullptr;
	for (auto& view : vrMenuFullResolutionReadOnlyDepthViews)
		view = nullptr;
	vrMenuFullResolutionDepth = nullptr;
	vrMenuFullResolutionDepthWidth = 0;
	vrMenuFullResolutionDepthHeight = 0;
	vrMenuFullResolutionDepthSourceIdentity = 0;
	vrMenuFullResolutionDepthClearedFrame = std::numeric_limits<uint32_t>::max();

	auto* source = sourceDepth.texture;
	if (!source)
		return false;

	D3D11_TEXTURE2D_DESC textureDesc{};
	REX::W32::AsReal(source)->GetDesc(&textureDesc);
	textureDesc.Width = a_width;
	textureDesc.Height = a_height;
	textureDesc.MipLevels = 1;
	textureDesc.ArraySize = 1;
	textureDesc.SampleDesc.Count = 1;
	textureDesc.SampleDesc.Quality = 0;

	winrt::com_ptr<ID3D11Texture2D> depth;
	if (FAILED(globals::d3d::device->CreateTexture2D(&textureDesc, nullptr, depth.put())))
		return false;

	std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> depthViews{};
	std::array<winrt::com_ptr<ID3D11DepthStencilView>, 8> readOnlyDepthViews{};
	auto createMatchingView = [&](ID3D11DepthStencilView* a_sourceView, auto& a_destinationView) {
		if (!a_sourceView)
			return true;
		D3D11_DEPTH_STENCIL_VIEW_DESC viewDesc{};
		a_sourceView->GetDesc(&viewDesc);
		viewDesc.ViewDimension = D3D11_DSV_DIMENSION_TEXTURE2D;
		viewDesc.Texture2D.MipSlice = 0;
		return SUCCEEDED(globals::d3d::device->CreateDepthStencilView(
			depth.get(),
			&viewDesc,
			a_destinationView.put()));
	};
	for (size_t index = 0; index < depthViews.size(); ++index) {
		if (!createMatchingView(REX::W32::AsReal(sourceDepth.views[index]), depthViews[index]) ||
			!createMatchingView(REX::W32::AsReal(sourceDepth.readOnlyViews[index]), readOnlyDepthViews[index])) {
			return false;
		}
	}

	winrt::com_ptr<ID3D11DepthStencilView> clearView;
	for (const auto& view : depthViews) {
		if (view) {
			clearView = view;
			break;
		}
	}
	if (!clearView)
		return false;

	vrMenuFullResolutionDepth = std::move(depth);
	vrMenuFullResolutionDSV = std::move(clearView);
	vrMenuFullResolutionDepthViews = std::move(depthViews);
	vrMenuFullResolutionReadOnlyDepthViews = std::move(readOnlyDepthViews);
	vrMenuFullResolutionDepthWidth = a_width;
	vrMenuFullResolutionDepthHeight = a_height;
	vrMenuFullResolutionDepthSourceIdentity = sourceIdentity;
	return true;
}

bool Upscaling::BeginVRMenuDisplayResolutionPass()
{
	if (g_vrMenuSemanticEpochDepth == 0 || !IsVRMenuSemanticAdapterEligible())
		return false;
	// Skyrim clears the substituted full-resolution Map target to opaque black
	// after our transparent pre-clear. Keep the proven ordinary-menu adapter,
	// but leave Map's complete mixed 3D/UI pass on the engine path until that
	// pass has an explicit alpha-ownership contract.
	static constexpr bool kEnableVRMapDisplayResolutionPass = false;
	if (!IsVRMapMenuPresentationActive() || !kEnableVRMapDisplayResolutionPass)
		return true;
	const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
	BeginVRMenuFinalCompositeFrame(frame);
	vrMenuFrameTransaction.mapLayerRequired = true;
	if (vrMenuFrameTransaction.poisoned)
		return false;
	if (vrMenuFrameTransaction.presentationDecisionLatched) {
		PoisonVRMenuFrameTransaction("map-pass-after-presentation-start");
		return false;
	}
	if (vrMenuFrameTransaction.sealed) {
		PoisonVRMenuFrameTransaction("map-pass-after-seal");
		return false;
	}
	if (!PrewarmVRMenuFinalCompositeResources())
		return false;

	auto& semantic = g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u];
	if (semantic.displayPassActive)
		return true;

	const auto& plan = GetRuntimeResolutionPlan();
	const uint32_t width = ClampPositiveDimension(plan.finalOutputSize.x);
	const uint32_t height = ClampPositiveDimension(plan.finalOutputSize.y);
	auto* renderer = globals::game::renderer;
	auto* shadowState = globals::game::shadowState;
	auto* updateFlags = globals::game::stateUpdateFlags;
	if (!renderer || !shadowState || !updateFlags || !globals::d3d::context)
		return false;
	auto& menuBG = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMENUBG];
	D3D11_TEXTURE2D_DESC menuBGDesc{};
	if (!TryGetTexture2DDesc(REX::W32::AsReal(menuBG.texture), menuBGDesc) ||
		!EnsureVRMenuFullResolutionDepth(width, height) ||
		!EnsureVRMenuFinalCompositeLayer(width, height, menuBGDesc.Format)) {
		return false;
	}

	semantic.savedMenuBGTexture = REX::W32::AsReal(menuBG.texture);
	semantic.savedMenuBGTextureCopy = REX::W32::AsReal(menuBG.textureCopy);
	semantic.savedMenuBGRTV = REX::W32::AsReal(menuBG.RTV);
	semantic.savedMenuBGSRV = REX::W32::AsReal(menuBG.SRV);
	semantic.savedMenuBGSRVCopy = REX::W32::AsReal(menuBG.SRVCopy);
	semantic.savedMenuBGUAV = REX::W32::AsReal(menuBG.UAV);
	menuBG.texture = REX::W32::AsW32(static_cast<ID3D11Texture2D*>(vrMenuFinalCompositeLayer->resource.get()));
	menuBG.textureCopy = nullptr;
	menuBG.RTV = REX::W32::AsW32(vrMenuFinalCompositeLayer->rtv.get());
	menuBG.SRV = REX::W32::AsW32(vrMenuFinalCompositeLayer->srv.get());
	menuBG.SRVCopy = nullptr;
	menuBG.UAV = nullptr;

	auto& mainDepth = renderer->GetDepthStencilData()
	                      .depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
	for (size_t index = 0; index < semantic.savedDepthViews.size(); ++index) {
		semantic.savedDepthViews[index] = REX::W32::AsReal(mainDepth.views[index]);
		semantic.savedReadOnlyDepthViews[index] = REX::W32::AsReal(mainDepth.readOnlyViews[index]);
		if (mainDepth.views[index])
			mainDepth.views[index] = REX::W32::AsW32(vrMenuFullResolutionDepthViews[index].get());
		if (mainDepth.readOnlyViews[index])
			mainDepth.readOnlyViews[index] = REX::W32::AsW32(vrMenuFullResolutionReadOnlyDepthViews[index].get());
	}

	auto& viewport = shadowState->GetVRRuntimeData().viewPort;
	semantic.savedViewport = viewport;
	semantic.viewportSaved = true;
	viewport.topLeftX = 0.0f;
	viewport.topLeftY = 0.0f;
	viewport.width = static_cast<float>(width);
	viewport.height = static_cast<float>(height);
	viewport.minDepth = 0.0f;
	viewport.maxDepth = 1.0f;

	if (vrMenuFinalCompositeLayerClearedFrame != frame) {
		static constexpr float kTransparent[4] = {};
		globals::d3d::context->ClearRenderTargetView(vrMenuFinalCompositeLayer->rtv.get(), kTransparent);
		vrMenuFinalCompositeLayerClearedFrame = frame;
	}
	if (vrMenuFullResolutionDepthClearedFrame != frame) {
		globals::d3d::context->ClearDepthStencilView(
			vrMenuFullResolutionDSV.get(),
			D3D11_CLEAR_DEPTH | D3D11_CLEAR_STENCIL,
			1.0f,
			0);
		vrMenuFullResolutionDepthClearedFrame = frame;
	}

	updateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
	updateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
	semantic.displayPassActive = true;
	++vrMenuFrameTransaction.mapDisplayEpochs;
	return true;
}

void Upscaling::EndVRMenuDisplayResolutionPass()
{
	if (g_vrMenuSemanticEpochDepth == 0)
		return;
	auto& semantic = g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u];
	if (!semantic.displayPassActive)
		return;

	auto* renderer = globals::game::renderer;
	auto* shadowState = globals::game::shadowState;
	auto* updateFlags = globals::game::stateUpdateFlags;
	if (renderer) {
		auto& menuBG = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMENUBG];
		menuBG.texture = REX::W32::AsW32(semantic.savedMenuBGTexture);
		menuBG.textureCopy = REX::W32::AsW32(semantic.savedMenuBGTextureCopy);
		menuBG.RTV = REX::W32::AsW32(semantic.savedMenuBGRTV);
		menuBG.SRV = REX::W32::AsW32(semantic.savedMenuBGSRV);
		menuBG.SRVCopy = REX::W32::AsW32(semantic.savedMenuBGSRVCopy);
		menuBG.UAV = REX::W32::AsW32(semantic.savedMenuBGUAV);
		auto& mainDepth = renderer->GetDepthStencilData()
		                      .depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];
		for (size_t index = 0; index < semantic.savedDepthViews.size(); ++index) {
			mainDepth.views[index] = REX::W32::AsW32(semantic.savedDepthViews[index]);
			mainDepth.readOnlyViews[index] = REX::W32::AsW32(semantic.savedReadOnlyDepthViews[index]);
		}
	}
	if (shadowState && semantic.viewportSaved)
		shadowState->GetVRRuntimeData().viewPort = semantic.savedViewport;
	if (updateFlags) {
		updateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_RENDERTARGET);
		updateFlags->set(RE::BSGraphics::ShaderFlags::DIRTY_VIEWPORT);
	}
	semantic.displayPassActive = false;
}

bool Upscaling::BeginVRMenuSemanticEpoch(
	void* a_accumulator,
	uint32_t a_firstPass,
	uint32_t a_lastPass,
	uint32_t a_renderFlags,
	int a_groupIndex,
	uint32_t a_renderMode)
{
	if (!globals::game::isVR)
		return false;

	if (g_vrMenuSemanticEpochDepth >= g_vrMenuSemanticEpochStack.size()) {
		PoisonVRMenuFrameTransaction("semantic-epoch-stack-overflow");
		++g_vrMenuSemanticEpochOverflowDepth;
		return true;
	}

	VRMenuSemanticEpochContext context{};
	context.epochId = vrMenuNextSemanticEpochId++;
	context.accumulatorIdentity = reinterpret_cast<std::uintptr_t>(a_accumulator);
	context.firstPass = a_firstPass;
	context.lastPass = a_lastPass;
	context.renderFlags = a_renderFlags;
	context.groupIndex = a_groupIndex;
	context.renderMode = a_renderMode;
	const bool menuRenderMode = a_renderMode == 24u;
	if (menuRenderMode && globals::state)
		BeginVRMenuFinalCompositeFrame(globals::state->frameCount);
	// Non-menu accumulators cannot participate in the adapter. Avoid querying
	// resolution, UI, and transport state for every other RenderBatches call.
	const bool adapterEligible = menuRenderMode && IsVRMenuSemanticAdapterEligible();
	const bool postPresentationProducer =
		menuRenderMode &&
		globals::state &&
		vrMenuFrameTransaction.frame == globals::state->frameCount &&
		vrMenuFrameTransaction.presentationDecisionLatched;
	// Only UI consumers at this mode-24 boundary enter the transparent overlay;
	// texture production and mixed depth-producing geometry stay on the engine path.
	context.eligible = menuRenderMode &&
	                   adapterEligible &&
	                   !postPresentationProducer;
	g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth++] = context;
	if (menuRenderMode && adapterEligible && !postPresentationProducer &&
		!BeginVRMenuDisplayResolutionPass()) {
		g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].eligible = false;
		PoisonVRMenuFrameTransaction("display-resolution-pass-unavailable");
	}
	return true;
}

void Upscaling::EndVRMenuSemanticEpoch(
	void* a_accumulator,
	uint32_t a_firstPass,
	uint32_t a_lastPass,
	uint32_t a_renderFlags,
	int a_groupIndex)
{
	if (g_vrMenuSemanticEpochOverflowDepth != 0) {
		--g_vrMenuSemanticEpochOverflowDepth;
		return;
	}
	if (g_vrMenuSemanticEpochDepth == 0)
		return;

	const bool displayPassActive =
		g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].displayPassActive;
	EndVRMenuDisplayResolutionPass();
	auto context = g_vrMenuSemanticEpochStack[--g_vrMenuSemanticEpochDepth];
	const bool argumentsMatch =
		context.accumulatorIdentity == reinterpret_cast<std::uintptr_t>(a_accumulator) &&
		context.firstPass == a_firstPass &&
		context.lastPass == a_lastPass &&
		context.renderFlags == a_renderFlags &&
		context.groupIndex == a_groupIndex;
	if (!argumentsMatch &&
		!vrMenuFrameTransaction.presentationDecisionLatched &&
		(context.capturedOperations != 0 || displayPassActive || vrMenuFrameTransaction.mapLayerRequired))
		PoisonVRMenuFrameTransaction("semantic-epoch-end-mismatch");

	const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
	if ((context.capturedOperations != 0 || displayPassActive) &&
		g_vrMenuSemanticEpochDepth == 0 &&
		vrMenuFrameTransaction.frame == frame &&
		!vrMenuFrameTransaction.presentationDecisionLatched &&
		!vrMenuFrameTransaction.sealed) {
		vrMenuFrameTransaction.renderComplete = true;
	}

	if (context.capturedOperations == 0 && !displayPassActive)
		return;
	if (vrMenuFrameTransaction.epochCount < vrMenuFrameTransaction.epochIds.size())
		vrMenuFrameTransaction.epochIds[vrMenuFrameTransaction.epochCount] = context.epochId;
	if (vrMenuFrameTransaction.epochCount != std::numeric_limits<uint32_t>::max())
		++vrMenuFrameTransaction.epochCount;
}

bool Upscaling::IsVRMenuSemanticBridgeOperationActive() const
{
	if (g_vrMenuSemanticEpochDepth == 0 ||
		g_vrMenuSemanticEpochDepth > g_vrMenuSemanticEpochStack.size()) {
		return false;
	}

	const auto& context = g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u];
	return context.eligible && context.renderMode == 24u &&
	       GetCurrentVRMenuBridgeHigherCallContext() != nullptr &&
	       IsVRMenuSemanticAdapterEligible();
}

void Upscaling::RecordVRMenuSemanticCapture(bool a_suppressed)
{
	if (g_vrMenuSemanticEpochDepth != 0 &&
		g_vrMenuSemanticEpochDepth <= g_vrMenuSemanticEpochStack.size()) {
		++g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].capturedOperations;
	}
	++vrMenuFrameTransaction.capturedOperations;
	if (a_suppressed)
		++vrMenuFrameTransaction.suppressedOperations;
}

bool Upscaling::BeginVRMenuAccumulatorTrace(
	void* a_accumulator,
	uint32_t a_firstPass,
	uint32_t a_lastPass,
	uint32_t a_renderFlags,
	int a_groupIndex)
{
	auto* accumulator = static_cast<RE::BSGraphics::BSShaderAccumulator*>(a_accumulator);
	const uint32_t renderMode = accumulator ?
	                                static_cast<uint32_t>(accumulator->GetRuntimeData().renderMode) :
	                                kVRMenuPresentationTraceUnknownRenderMode;
	auto& upscaling = globals::features::upscaling;
	const bool semanticEpoch = upscaling.BeginVRMenuSemanticEpoch(
		a_accumulator,
		a_firstPass,
		a_lastPass,
		a_renderFlags,
		a_groupIndex,
		renderMode);
	if (!IsVRMenuPresentationTraceActive())
		return semanticEpoch;
	if (g_vrMenuPresentationTraceUntrackedAccumulatorDepth != 0) {
		++g_vrMenuPresentationTraceAccumulatorDepth;
		++g_vrMenuPresentationTraceUntrackedAccumulatorDepth;
		return true;
	}

	VRMenuPresentationTraceAccumulatorContext context{};
	context.epochId = g_vrMenuPresentationTraceNextEpochId.fetch_add(1, std::memory_order_acq_rel) + 1u;
	context.parentEpochId = GetCurrentVRMenuPresentationTraceAccumulatorEpochId();
	context.accumulatorIdentity = reinterpret_cast<std::uintptr_t>(a_accumulator);
	context.session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
	context.frame = GetVRMenuPresentationTraceFrame();
	context.menuMask = g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
	context.renderMode = renderMode;
	context.firstPass = a_firstPass;
	context.lastPass = a_lastPass;
	context.renderFlags = a_renderFlags;
	context.groupIndex = a_groupIndex;
	context.higherScopeAtBegin = g_vrMenuPresentationTraceHigherCallDepth != 0;
	context.directScopeAtBegin = g_vrMenuPresentationTraceDirectDrawDepth != 0;
	context.d3dHooksInstalledAtBegin =
		g_vrMenuPresentationTraceD3DHooksInstalled.load(std::memory_order_acquire);
	context.primaryContextCoveredAtBegin =
		IsVRMenuPresentationTraceD3DContextDrawCoverageComplete(globals::d3d::context);
	context.relevant = renderMode == 24u || g_vrMenuPresentationTraceHigherCallDepth != 0 ||
	                   g_vrMenuPresentationTraceDirectDrawDepth != 0;
	const uint32_t index = g_vrMenuPresentationTraceAccumulatorDepth;
	if (index < kVRMenuPresentationTraceMaxAccumulatorDepth) {
		g_vrMenuPresentationTraceAccumulatorStack[index] = context;
	} else {
		g_vrMenuPresentationTraceCounters.accumulatorStackOverflows.fetch_add(1, std::memory_order_acq_rel);
		try {
			g_vrMenuPresentationTraceAccumulatorOverflowStack.push_back(context);
		} catch (...) {
			ReportVRMenuPresentationTraceFault("while retaining an overflow accumulator epoch");
			++g_vrMenuPresentationTraceAccumulatorDepth;
			++g_vrMenuPresentationTraceUntrackedAccumulatorDepth;
			return true;
		}
	}
	++g_vrMenuPresentationTraceAccumulatorDepth;
	LogVRMenuPresentationTraceLazy(
		"menu-accumulator-begin",
		[&]() { return std::format(
					"epoch={} parentEpoch={} accumulator=0x{:X} arguments(firstPass={},lastPass={},renderFlags=0x{:X},groupIndex={}) renderMode={} depth={} inheritedScope(higher={},direct={}) drawAccounting(hooksInstalled={},primaryContextCovered={}) menus=\"{}\"",
					context.epochId,
					context.parentEpochId,
					context.accumulatorIdentity,
					context.firstPass,
					context.lastPass,
					context.renderFlags,
					context.groupIndex,
					context.renderMode,
					g_vrMenuPresentationTraceAccumulatorDepth,
					context.higherScopeAtBegin,
					context.directScopeAtBegin,
					context.d3dHooksInstalledAtBegin,
					context.primaryContextCoveredAtBegin,
					DescribeVRMenuPresentationTraceMenuMask(context.menuMask)); });
	return true;
}

void Upscaling::EndVRMenuAccumulatorTrace(
	void* a_accumulator,
	uint32_t a_firstPass,
	uint32_t a_lastPass,
	uint32_t a_renderFlags,
	int a_groupIndex)
{
	globals::features::upscaling.EndVRMenuSemanticEpoch(
		a_accumulator,
		a_firstPass,
		a_lastPass,
		a_renderFlags,
		a_groupIndex);
	if (g_vrMenuPresentationTraceUntrackedAccumulatorDepth != 0) {
		--g_vrMenuPresentationTraceUntrackedAccumulatorDepth;
		if (g_vrMenuPresentationTraceAccumulatorDepth != 0)
			--g_vrMenuPresentationTraceAccumulatorDepth;
		return;
	}
	if (g_vrMenuPresentationTraceAccumulatorDepth == 0)
		return;

	auto* current = GetCurrentVRMenuPresentationTraceAccumulatorContext();
	if (!current) {
		--g_vrMenuPresentationTraceAccumulatorDepth;
		return;
	}
	const auto context = *current;
	const bool endArgumentsMatch =
		context.accumulatorIdentity == reinterpret_cast<std::uintptr_t>(a_accumulator) &&
		context.firstPass == a_firstPass && context.lastPass == a_lastPass &&
		context.renderFlags == a_renderFlags && context.groupIndex == a_groupIndex;
	const bool sessionMatch =
		context.session == g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
	const bool directDrawCalibrationMatch =
		context.directBridgeDraws ==
			context.directBridgeDrawsIssued + context.directBridgeDrawsSuppressed &&
		context.directBridgeDrawsIssued == context.genericDirectBridgeDraws &&
		context.directBridgeDrawsSuppressed == context.internalReplayDraws;
	const bool unrelatedDrawAccountingAuthoritative =
		context.directBridgeDraws != 0 &&
		context.bridgeDecisions != 0 &&
		endArgumentsMatch &&
		sessionMatch &&
		context.d3dHooksInstalledAtBegin &&
		context.primaryContextCoveredAtBegin &&
		!context.drawContextOverflow &&
		!context.drawHookCoverageChanged &&
		!context.drawHookCoverageFailed &&
		directDrawCalibrationMatch;
	PublishVRMenuPresentationTraceLayer(
		context.epochId,
		unrelatedDrawAccountingAuthoritative,
		endArgumentsMatch,
		sessionMatch);
	std::string drawContexts;
	for (uint32_t index = 0; index < context.drawContextCount; ++index) {
		if (!drawContexts.empty())
			drawContexts += "; ";
		drawContexts += std::format(
			"{}(context=0x{:X},vtable=0x{:X})",
			index,
			context.drawContextIdentities[index],
			context.drawVtableIdentities[index]);
	}
	if (drawContexts.empty())
		drawContexts = "none";
	const bool overflow = g_vrMenuPresentationTraceAccumulatorDepth > kVRMenuPresentationTraceMaxAccumulatorDepth;
	if (overflow && !g_vrMenuPresentationTraceAccumulatorOverflowStack.empty())
		g_vrMenuPresentationTraceAccumulatorOverflowStack.pop_back();
	--g_vrMenuPresentationTraceAccumulatorDepth;
	CompleteVRMenuPresentationTraceGenerationsForEpoch(context.epochId);

	g_vrMenuPresentationTraceCounters.accumulatorEpochs.fetch_add(1, std::memory_order_acq_rel);
	if (context.renderMode == 24u)
		g_vrMenuPresentationTraceCounters.accumulatorMode24Epochs.fetch_add(1, std::memory_order_acq_rel);
	if (context.relevant)
		g_vrMenuPresentationTraceCounters.accumulatorRelevantEpochs.fetch_add(1, std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorDraws.fetch_add(context.totalDraws, std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorUnrelatedDraws.fetch_add(
		context.unrelatedDraws,
		std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorHigherCallEntries.fetch_add(
		context.higherCallEntries,
		std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDraws.fetch_add(
		context.directBridgeDraws,
		std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDrawsIssued.fetch_add(
		context.directBridgeDrawsIssued,
		std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDrawsSuppressed.fetch_add(
		context.directBridgeDrawsSuppressed,
		std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorGenericDirectBridgeDraws.fetch_add(
		context.genericDirectBridgeDraws,
		std::memory_order_acq_rel);
	g_vrMenuPresentationTraceCounters.accumulatorBridgeDecisions.fetch_add(
		context.bridgeDecisions,
		std::memory_order_acq_rel);
	if (unrelatedDrawAccountingAuthoritative) {
		g_vrMenuPresentationTraceCounters.accumulatorAuthoritativeUnrelatedDraws.fetch_add(
			context.unrelatedDraws,
			std::memory_order_acq_rel);
		g_vrMenuPresentationTraceCounters.accumulatorAuthoritativeEpochs.fetch_add(1, std::memory_order_acq_rel);
	} else if (context.directBridgeDraws != 0) {
		g_vrMenuPresentationTraceCounters.accumulatorUncalibratedEpochs.fetch_add(1, std::memory_order_acq_rel);
	}
	g_vrMenuPresentationTraceLastAccumulatorEpochId.store(context.epochId, std::memory_order_release);

	LogVRMenuPresentationTraceLazy(
		"menu-accumulator-end",
		[&]() { return std::format(
					"epoch={} parentEpoch={} accumulator=0x{:X} arguments(firstPass={},lastPass={},renderFlags=0x{:X},groupIndex={}) endArgumentsMatch={} renderMode={} depth={} relevant={} inheritedScope(higher={},direct={}) draws(total={},compositionSource={},menuOutput={},directBridge={},directIssued={},directSuppressed={},genericDirect={},internalReplay={},unrelated={},unrelatedPlacement(beforeFirstBridge={},betweenBridges={},afterLastBridge={}),mapDetailed(total={},unrelated={})) drawAccounting(authoritative={},calibrationMatch={},sessionMatch={},hooksInstalledAtBegin={},primaryContextCoveredAtBegin={},coverageChanged={},coverageFailed={},contextOverflow={},contexts=[{}]) calls(higherEntries={},bridgeDecisions={}) destination(projected={},hud={},menuBG={},vrFramebuffer={},otherRegistered={},unregistered={}) begin(session={},frame={},menus=\"{}\")",
					context.epochId,
					context.parentEpochId,
					context.accumulatorIdentity,
					context.firstPass,
					context.lastPass,
					context.renderFlags,
					context.groupIndex,
					endArgumentsMatch,
					context.renderMode,
					g_vrMenuPresentationTraceAccumulatorDepth + 1u,
					context.relevant,
					context.higherScopeAtBegin,
					context.directScopeAtBegin,
					context.totalDraws,
					context.compositionSourceDraws,
					context.menuOutputDraws,
					context.directBridgeDraws,
					context.directBridgeDrawsIssued,
					context.directBridgeDrawsSuppressed,
					context.genericDirectBridgeDraws,
					context.internalReplayDraws,
					context.unrelatedDraws,
					context.unrelatedBeforeFirstBridge,
					context.unrelatedBetweenBridges,
					context.unrelatedSinceLastBridge,
					context.mapDetailedDraws,
					context.mapDetailedUnrelatedDraws,
					unrelatedDrawAccountingAuthoritative,
					directDrawCalibrationMatch,
					sessionMatch,
					context.d3dHooksInstalledAtBegin,
					context.primaryContextCoveredAtBegin,
					context.drawHookCoverageChanged,
					context.drawHookCoverageFailed,
					context.drawContextOverflow,
					drawContexts,
					context.higherCallEntries,
					context.bridgeDecisions,
					context.destinationProjectedMenu,
					context.destinationHUDMenu,
					context.destinationMenuBG,
					context.destinationVRFramebuffer,
					context.destinationOtherRegistered,
					context.destinationUnregistered,
					context.session,
					context.frame,
					DescribeVRMenuPresentationTraceMenuMask(context.menuMask)); });
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::TraceVRMenuPresentationOpenVRSubmit(
	const char* a_path,
	vr::EVREye a_eye,
	const vr::Texture_t* a_texture,
	const vr::VRTextureBounds_t* a_bounds,
	vr::EVRSubmitFlags a_flags,
	vr::EVRCompositorError a_result) noexcept
{
	if (!IsVRMenuPresentationTraceActive())
		return;
	FlushVRMenuPresentationTraceGlobalOutputPass("openvr-submit");
	g_vrMenuPresentationTraceCounters.openVRSubmits.fetch_add(1, std::memory_order_acq_rel);
	if (a_result == vr::VRCompositorError_None) {
		g_vrMenuPresentationTraceCounters.openVRSubmitSuccesses.fetch_add(1, std::memory_order_acq_rel);
	} else {
		g_vrMenuPresentationTraceCounters.openVRSubmitFailures.fetch_add(1, std::memory_order_acq_rel);
	}

	LogVRMenuPresentationTraceLazy(
		"openvr-submit",
		[&]() {
			std::string textureDescription = "unavailable";
			if (a_texture && a_texture->handle && a_texture->eType == vr::TextureType_DirectX) {
				textureDescription = DescribeVRMenuPresentationTraceResource(
					static_cast<ID3D11Resource*>(a_texture->handle));
			}
			return std::format(
				"path={} eye={} textureType={} colorSpace={} texture={} bounds={} flags=0x{:X} result={} currentGenerations=[{}] {}",
				a_path && *a_path ? a_path : "unknown",
				a_eye == vr::Eye_Right ? 1u : 0u,
				a_texture ? static_cast<uint32_t>(a_texture->eType) : std::numeric_limits<uint32_t>::max(),
				a_texture ? static_cast<uint32_t>(a_texture->eColorSpace) : std::numeric_limits<uint32_t>::max(),
				textureDescription,
				a_bounds ?
					std::format(
						"[{:.6f},{:.6f},{:.6f},{:.6f}]",
						a_bounds->uMin,
						a_bounds->vMin,
						a_bounds->uMax,
						a_bounds->vMax) :
					"full",
				static_cast<uint32_t>(a_flags),
				static_cast<uint32_t>(a_result),
				DescribeVRMenuPresentationTraceCurrentGenerations(),
				GetVRMenuPresentationTraceScopeDescription());
		});
}
#endif

void Upscaling::BeginVRMenuFinalCompositeFrame(uint32_t a_frame)
{
	ConsumeVRMenuPresentationContextChange(a_frame);
	const bool committedPlanChanged =
		vrMenuCommittedLayerValid &&
		vrMenuCommittedLayerPlanGeneration != GetActiveVRRenderScaleContractGeneration();
	if (committedPlanChanged) {
		InvalidateVRMenuCommittedLayer("plan-generation-changed");
		if (vrMenuFrameTransaction.frame == a_frame && vrMenuFrameTransaction.presentationStarted)
			PoisonVRMenuFrameTransaction("plan-generation-changed-after-presentation-start");
	}
	if (VRVendorRelatchPolicy::ShouldDeferMenuContextInvalidation(
			vrMenuFrameTransaction.frame,
			a_frame,
			vrMenuFrameTransaction.presentationDecisionLatched)) {
		// The first eye owns this transaction's immutable menu-layer decision.
		// Asynchronous context changes remain published for the next render frame.
		return;
	}
	const bool communityShadersMenuOpen = IsCommunityShadersMenuOpen();
	const auto hasUnsealedMenuWork = [&]() {
		return vrMenuFrameTransaction.frame == a_frame &&
		       !vrMenuFrameTransaction.sealed &&
		       (vrMenuFrameTransaction.recognizedOperations != 0 ||
				   vrMenuFrameTransaction.capturedOperations != 0 ||
				   vrMenuFrameTransaction.suppressedOperations != 0 ||
				   vrMenuFrameTransaction.mapDisplayEpochs != 0 ||
				   vrMenuFrameTransaction.presentationStarted);
	};
	if (vrMenuCommittedLayerValid || hasUnsealedMenuWork()) {
		const bool explicitMenuPresentationContextActive = IsExplicitVRMenuPresentationContextActive();
		// A presentation tail protects routing, not ownership of retained pixels.
		if (vrMenuCommittedLayerValid &&
			(!explicitMenuPresentationContextActive || communityShadersMenuOpen)) {
			InvalidateVRMenuCommittedLayer(
				communityShadersMenuOpen ? "community-shaders-menu-open" :
										   "menu-context-ended");
		}
		if (!explicitMenuPresentationContextActive && hasUnsealedMenuWork() &&
			!(globals::game::isVR && IsVRMenuPresentationTailActive(globals::state))) {
			PoisonVRMenuFrameTransaction("menu-context-ended-during-transaction");
		}
	}
	if (communityShadersMenuOpen && vrMenuFrameTransaction.frame == a_frame) {
		const bool transactionOwnsMenuWork =
			vrMenuFrameTransaction.recognizedOperations != 0 ||
			vrMenuFrameTransaction.capturedOperations != 0 ||
			vrMenuFrameTransaction.suppressedOperations != 0 ||
			vrMenuFrameTransaction.mapDisplayEpochs != 0 ||
			vrMenuFrameTransaction.drawInterfaceDepth != 0 ||
			vrMenuFrameTransaction.presentationStarted;
		if (transactionOwnsMenuWork || vrMenuFrameTransaction.sealed) {
			PoisonVRMenuFrameTransaction("community-shaders-menu-open-during-transaction");
		} else {
			vrMenuFrameTransaction.menuLayerRequired = false;
			vrMenuFrameTransaction.mapLayerRequired = false;
		}
	}
	if (vrMenuFinalCompositeFrame == a_frame && vrMenuFrameTransaction.frame == a_frame)
		return;

	if (vrMenuFrameTransaction.frame != std::numeric_limits<uint32_t>::max() &&
		vrMenuFrameTransaction.frame != a_frame &&
		vrMenuFrameTransaction.suppressedOperations != 0 &&
		!vrMenuFrameTransaction.sealed) {
		logger::debug(
			"[VRMenuComposite] Discarded unsealed menu frame transaction. frame={} nextFrame={} operations={}",
			vrMenuFrameTransaction.frame,
			a_frame,
			vrMenuFrameTransaction.suppressedOperations);
	}
	vrMenuFinalCompositeFrame = a_frame;
	vrMenuFinalCompositeLayerDrawCount = 0;
	vrMenuFrameTransaction = {};
	vrMenuFrameTransaction.frame = a_frame;
	vrMenuFrameTransaction.planGeneration = GetActiveVRRenderScaleContractGeneration();
	vrMenuFrameTransaction.drawInterfaceDepth = vrMenuDrawInterfaceDepth;
	// Menu presentation ownership begins only after an exact bridge operation is
	// captured and its original draw is suppressed. Menu presence alone is not
	// ownership: Container/Journal can remain open underneath the CSX menu without
	// producing a bridge in every frame, and their untouched reduced target is the
	// authoritative fallback until CSX actually owns work.
	vrMenuFrameTransaction.menuLayerRequired = false;
	vrMenuFrameTransaction.mapLayerRequired = false;
}

void Upscaling::PoisonVRMenuFrameTransaction(const char* a_reason)
{
	if (vrMenuFrameTransaction.frame == std::numeric_limits<uint32_t>::max())
		return;
	vrMenuFrameTransaction.poisoned = true;
	if (!vrMenuFrameTransaction.failureReason) {
		vrMenuFrameTransaction.failureReason = a_reason ? a_reason : "unknown";
		logger::debug(
			"[VRMenuComposite] Poisoned menu frame transaction. frame={} reason={} recognized={} captured={} suppressed={} epochs={} mapEpochs={} renderComplete={} presentationDecisionLatched={} presentationStarted={} sealed={} drawInterfaceDepth={} semanticDepth={}",
			vrMenuFrameTransaction.frame,
			vrMenuFrameTransaction.failureReason,
			vrMenuFrameTransaction.recognizedOperations,
			vrMenuFrameTransaction.capturedOperations,
			vrMenuFrameTransaction.suppressedOperations,
			vrMenuFrameTransaction.epochCount,
			vrMenuFrameTransaction.mapDisplayEpochs,
			vrMenuFrameTransaction.renderComplete,
			vrMenuFrameTransaction.presentationDecisionLatched,
			vrMenuFrameTransaction.presentationStarted,
			vrMenuFrameTransaction.sealed,
			vrMenuFrameTransaction.drawInterfaceDepth,
			g_vrMenuSemanticEpochDepth);
		LogVRMenuPresentationTraceLazy(
			"frame-transaction-poisoned",
			[&]() {
				return std::format(
					"reason={} transaction(frame={},planGeneration={},recognized={},captured={},suppressed={},epochs={},mapDisplayEpochs={},renderComplete={},presentationDecisionLatched={},presentationStarted={},sealed={},layerRequired={},mapRequired={},mapCaptured={},drawInterfaceDepth={}) {}",
					vrMenuFrameTransaction.failureReason,
					vrMenuFrameTransaction.frame,
					vrMenuFrameTransaction.planGeneration,
					vrMenuFrameTransaction.recognizedOperations,
					vrMenuFrameTransaction.capturedOperations,
					vrMenuFrameTransaction.suppressedOperations,
					vrMenuFrameTransaction.epochCount,
					vrMenuFrameTransaction.mapDisplayEpochs,
					vrMenuFrameTransaction.renderComplete,
					vrMenuFrameTransaction.presentationDecisionLatched,
					vrMenuFrameTransaction.presentationStarted,
					vrMenuFrameTransaction.sealed,
					vrMenuFrameTransaction.menuLayerRequired,
					vrMenuFrameTransaction.mapLayerRequired,
					vrMenuFrameTransaction.mapLayerCapture,
					vrMenuFrameTransaction.drawInterfaceDepth,
					GetVRMenuPresentationTraceScopeDescription());
			});
	}
}

void Upscaling::ResetVRMenuDesktopEyePairState()
{
	vrMenuDesktopPairGeneration = 0;
	vrMenuDesktopPairFrame = std::numeric_limits<uint32_t>::max();
	vrMenuDesktopPairPlanGeneration = 0;
	vrMenuDesktopPairReadyMask = 0;
	vrMenuDesktopPairPendingPresent = false;
	vrMenuDesktopRetainedPairPlanGeneration = 0;
	vrMenuDesktopRetainedPairValid = false;
}

void Upscaling::InvalidateVRMenuCommittedLayer(const char* a_reason)
{
	if (vrMenuCommittedLayerValid && ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRMenuComposite] Invalidated committed menu layer. reason={} generation={} frame={} operations={}",
			a_reason ? a_reason : "unknown",
			vrMenuCommittedLayerGeneration,
			vrMenuCommittedLayerFrame,
			vrMenuCommittedLayerOperationCount);
	}
	vrMenuCommittedLayerValid = false;
	vrMenuCommittedLayerFrame = std::numeric_limits<uint32_t>::max();
	vrMenuCommittedLayerOperationCount = 0;
	vrMenuCommittedLayerPlanGeneration = 0;
	vrMenuCommittedLayerOpaque = false;
	ResetVRMenuDesktopEyePairState();
}

void Upscaling::NotifyVRMenuPresentationContextChange(const char* a_reason)
{
	g_neuralMenuQueryEpoch.fetch_add(1, std::memory_order_acq_rel);
	(void)a_reason;
	vrMenuPresentationContextChangeSequence.fetch_add(
		1,
		std::memory_order_release);
}

void Upscaling::ConsumeVRMenuPresentationContextChange(uint32_t a_frame)
{
	const uint64_t publishedSequence =
		vrMenuPresentationContextChangeSequence.load(
			std::memory_order_acquire);
	if (publishedSequence ==
		vrMenuPresentationContextChangeConsumedSequence) {
		return;
	}
	if (VRVendorRelatchPolicy::ShouldDeferMenuContextInvalidation(
			vrMenuFrameTransaction.frame,
			a_frame,
			vrMenuFrameTransaction.presentationDecisionLatched)) {
		return;
	}

	InvalidateVRMenuCommittedLayer("deferred-menu-context-change");
	if (vrMapMenuUISupersamplingActive &&
		!IsVRMapMenuPresentationActive() &&
		vrMenuDrawInterfaceDepth == 0 &&
		g_vrMenuSemanticEpochDepth == 0 &&
		!vrMenuParallelBridgeDrawInProgress) {
		ReleaseVRMapMenuUISupersampling();
	}
	if (!globals::game::isVR || !globals::state) {
		vrMenuPresentationContextChangeConsumedSequence = publishedSequence;
		return;
	}

	if (vrMenuFrameTransaction.frame != a_frame) {
		vrMenuPresentationContextChangeConsumedSequence = publishedSequence;
		return;
	}

	const bool transactionInFlight =
		!vrMenuFrameTransaction.sealed &&
		(vrMenuFrameTransaction.recognizedOperations != 0 ||
			vrMenuFrameTransaction.capturedOperations != 0 ||
			vrMenuFrameTransaction.suppressedOperations != 0 ||
			vrMenuFrameTransaction.mapDisplayEpochs != 0 ||
			vrMenuFrameTransaction.drawInterfaceDepth != 0);
	if (vrMenuFrameTransaction.presentationStarted)
		PoisonVRMenuFrameTransaction("menu-context-changed-after-presentation-start");
	else if (transactionInFlight)
		PoisonVRMenuFrameTransaction("menu-context-changed-during-transaction");

	// A context change invalidates the in-flight layer contract. The ownership
	// counters remain available to the fail-open submit path, but the replacement
	// context must establish its own exact bridge.
	vrMenuFrameTransaction.menuLayerRequired = false;
	vrMenuFrameTransaction.mapLayerRequired = false;
	vrMenuPresentationContextChangeConsumedSequence = publishedSequence;
}

bool Upscaling::AreVRMenuCaptureScopesClosed() const noexcept
{
	return vrMenuFrameTransaction.drawInterfaceDepth == 0 &&
	       vrMenuDrawInterfaceDepth == 0 &&
	       !vrMenuParallelBridgeDrawInProgress &&
	       AreVRMenuBridgeScopesClosed();
}

bool Upscaling::SealVRMenuFrameTransaction(uint32_t a_frame)
{
	if (vrMenuFrameTransaction.frame != a_frame)
		return vrMenuCommittedLayerValid;
	if (vrMenuFrameTransaction.sealed)
		return vrMenuCommittedLayerValid && vrMenuCommittedLayerFrame == a_frame;
	if (vrMenuFrameTransaction.capturedOperations == 0)
		return vrMenuCommittedLayerValid;
	const uint32_t expectedCapturedOperations =
		vrMenuFrameTransaction.suppressedOperations +
		(vrMenuFrameTransaction.mapLayerCapture ? 1u : 0u);
	const bool operationParityValid =
		vrMenuFrameTransaction.capturedOperations == expectedCapturedOperations &&
		vrMenuFrameTransaction.capturedOperations == vrMenuFrameTransaction.recognizedOperations;
	if (vrMenuFrameTransaction.poisoned ||
		!vrMenuFrameTransaction.renderComplete ||
		!AreVRMenuCaptureScopesClosed() ||
		!operationParityValid ||
		vrMenuFinalCompositeLayerDrawCount != vrMenuFrameTransaction.capturedOperations ||
		(vrMenuFrameTransaction.mapLayerRequired && !vrMenuFrameTransaction.mapLayerCapture) ||
		!vrMenuFinalCompositeLayer ||
		!vrMenuFinalCompositeLayer->srv ||
		!vrMenuCommittedCompositeLayer) {
		PoisonVRMenuFrameTransaction("seal-precondition");
		return false;
	}
	if (vrMenuFrameTransaction.planGeneration != GetActiveVRRenderScaleContractGeneration()) {
		PoisonVRMenuFrameTransaction("plan-generation-changed");
		return false;
	}

	std::swap(vrMenuFinalCompositeLayer, vrMenuCommittedCompositeLayer);
	vrMenuFrameTransaction.sealed = true;
	vrMenuCommittedLayerValid = true;
	vrMenuCommittedLayerFrame = a_frame;
	vrMenuCommittedLayerOperationCount = vrMenuFrameTransaction.capturedOperations;
	vrMenuCommittedLayerPlanGeneration = vrMenuFrameTransaction.planGeneration;
	// Captured bridge operations accumulate premultiplied alpha and must remain
	// overlays over each eye and the existing desktop backbuffer.
	vrMenuCommittedLayerOpaque = false;
	++vrMenuCommittedLayerGeneration;
	return true;
}

bool Upscaling::CanPresentVRMenuCommittedLayer(uint32_t a_frame) const
{
	// Retained pixels are a fallback for owned work, never an overlay over
	// untouched native UI, whose text and world-space projection may have changed.
	return globals::game::isVR &&
	       vrMenuFrameTransaction.frame == a_frame &&
	       vrMenuFrameTransaction.OwnsPresentationWork() &&
	       vrMenuCommittedLayerValid &&
	       vrMenuCommittedCompositeLayer &&
	       vrMenuCommittedCompositeLayer->resource &&
	       vrMenuCommittedCompositeLayer->srv &&
	       vrMenuCommittedLayerOperationCount != 0 &&
	       vrMenuCommittedLayerPlanGeneration == GetActiveVRRenderScaleContractGeneration();
}

bool Upscaling::CanContinueVRDialogueFoveation(bool a_lateMenuCompositeReady) const
{
	using Owner = VRMenuFrameTransaction::WorldUIOwner;
	const auto& transaction = vrMenuFrameTransaction;
	if (transaction.poisoned || transaction.mapLayerRequired || transaction.worldUIOwner == Owner::Unresolved)
		return false;

	const bool dialogue = transaction.worldUIOwner == Owner::Dialogue;
	if ((!dialogue && !IsFrameTailActive(globals::state, g_vrDialogueCloseTailEndFrame)) ||
		HasPendingVRLoadingMenuTail(globals::state))
		return false;

	// A close may leave an empty scene or a fresh activation prompt, never a retained HUD.
	if (transaction.worldUIOwner == Owner::None) {
		if (transaction.menuLayerRequired || transaction.recognizedOperations != 0 ||
			transaction.OwnsPresentationWork() || !AreVRMenuCaptureScopesClosed())
			return false;
	} else if (!transaction.sealed || !a_lateMenuCompositeReady || vrMenuCommittedLayerFrame != transaction.frame) {
		return false;
	}

	auto* ui = globals::game::ui;
	return ui && !ui->GameIsPaused() &&
	       (!dialogue || IsDialogueMenuContextActive()) &&
	       IsVRActivationPromptContextActive() == (transaction.worldUIOwner == Owner::ActivationPrompt) &&
	       !IsKnownGameMenuContextActive(dialogue) &&
	       vrMenuPresentationContextChangeConsumedSequence == vrMenuPresentationContextChangeSequence.load(std::memory_order_acquire);
}

void Upscaling::BeginVRMenuDrawInterface()
{
	if (!globals::game::isVR)
		return;
	const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
	if (vrMenuDrawInterfaceDepth == 0) {
		EnsureRuntimeResolutionStateCurrent();
		const bool mapPresentationActive = IsVRMapMenuPresentationActive();
		const bool adapterEligible = IsVRMenuSemanticAdapterEligible();
		const bool mapUISupersamplingExpected = mapPresentationActive && adapterEligible;
		if (mapUISupersamplingExpected) {
			if (!EnsureVRMapMenuUISupersampling() && vrMapMenuUISupersamplingActive)
				ReleaseVRMapMenuUISupersampling();
		} else if (vrMapMenuUISupersamplingActive) {
			ReleaseVRMapMenuUISupersampling();
		}
		BeginVRMenuFinalCompositeFrame(frame);
		const bool postPresentationProducer =
			vrMenuFrameTransaction.frame == frame &&
			vrMenuFrameTransaction.presentationDecisionLatched;
		const bool transportExpected =
			!postPresentationProducer &&
			!adapterEligible &&
			!mapPresentationActive &&
			IsVRMenuTransportContractPresent() &&
			IsKnownGameMenuContextActive() &&
			!IsLoadingMenuContextActive() &&
			!IsCommunityShadersMenuOpen();
		if (!postPresentationProducer && adapterEligible && !mapPresentationActive) {
			vrMenuFrameTransaction.mapLayerRequired = false;
			const bool directPrewarmDeferred = IsMainOrLoadingMenuContextActive();
			if (!directPrewarmDeferred && !PrewarmVRMenuFinalCompositeResources()) {
				vrMenuFrameTransaction.menuLayerRequired = true;
				PoisonVRMenuFrameTransaction("menu-composite-preflight-failed");
			}
		} else if (!postPresentationProducer && transportExpected) {
			vrMenuFrameTransaction.menuLayerRequired = true;
			PoisonVRMenuFrameTransaction("menu-transport-unavailable");
		}
	}
	++vrMenuDrawInterfaceDepth;
	if (vrMenuFrameTransaction.frame == frame && !vrMenuFrameTransaction.presentationDecisionLatched)
		vrMenuFrameTransaction.drawInterfaceDepth = vrMenuDrawInterfaceDepth;
}

void Upscaling::EndVRMenuDrawInterface()
{
	if (!globals::game::isVR)
		return;
	if (vrMenuDrawInterfaceDepth == 0) {
		if (vrMenuFrameTransaction.suppressedOperations != 0)
			PoisonVRMenuFrameTransaction("draw-interface-depth-underflow");
		return;
	}
	--vrMenuDrawInterfaceDepth;
	auto releaseInactiveMapUISupersampling = ScopeExit([&]() {
		if (vrMenuDrawInterfaceDepth == 0 &&
			vrMapMenuUISupersamplingActive &&
			(!IsVRMapMenuPresentationActive() || !IsVRMenuTransportContractPresent())) {
			ReleaseVRMapMenuUISupersampling();
		}
	});
	const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
	if (vrMenuFrameTransaction.frame != frame)
		return;
	if (vrMenuFrameTransaction.presentationDecisionLatched)
		return;
	vrMenuFrameTransaction.drawInterfaceDepth = vrMenuDrawInterfaceDepth;
	if (vrMenuFrameTransaction.drawInterfaceDepth == 0) {
		if (vrMenuFrameTransaction.mapLayerRequired && !CaptureVRMapMenuLayer(frame))
			PoisonVRMenuFrameTransaction("map-layer-capture-failed");
		vrMenuFrameTransaction.renderComplete = true;
	}
}

bool Upscaling::CaptureVRMapMenuLayer(uint32_t a_frame)
{
	if (vrMenuFrameTransaction.mapLayerCapture)
		return true;
	if (!vrMenuFrameTransaction.mapLayerRequired ||
		vrMenuFrameTransaction.frame != a_frame ||
		vrMenuFrameTransaction.mapDisplayEpochs == 0 ||
		!vrMenuFinalCompositeLayer ||
		!vrMenuFinalCompositeLayer->resource ||
		!vrMenuFinalCompositeLayer->srv ||
		!vrMenuFinalCompositeLayer->rtv) {
		return false;
	}

	const auto& plan = GetRuntimeResolutionPlan();
	const uint32_t finalWidth = ClampPositiveDimension(plan.finalOutputSize.x);
	const uint32_t finalHeight = ClampPositiveDimension(plan.finalOutputSize.y);
	D3D11_TEXTURE2D_DESC layerDesc{};
	if (!TryGetTexture2DDesc(vrMenuFinalCompositeLayer->resource.get(), layerDesc) ||
		layerDesc.Width != finalWidth ||
		layerDesc.Height != finalHeight ||
		layerDesc.SampleDesc.Count != 1) {
		return false;
	}

	vrMenuFrameTransaction.renderComplete = false;
	vrMenuFinalCompositeLayerClearedFrame = a_frame;
	vrMenuFinalCompositeLayerDrawCount = 1;
	vrMenuFrameTransaction.mapLayerCapture = true;
	if (vrMenuFrameTransaction.recognizedOperations != std::numeric_limits<uint32_t>::max())
		++vrMenuFrameTransaction.recognizedOperations;
	RecordVRMenuSemanticCapture(false);
	return true;
}

void Upscaling::StretchVRMapMenuCopyIfNeeded()
{
	if (g_vrMenuSemanticEpochDepth == 0 ||
		g_vrMenuSemanticEpochDepth > g_vrMenuSemanticEpochStack.size() ||
		!g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].displayPassActive ||
		!vrMenuFinalCompositeLayer ||
		!vrMenuFinalCompositeLayer->resource ||
		!globals::d3d::context) {
		return;
	}

	auto* context = globals::d3d::context;
	ID3D11RenderTargetView* currentRTV = nullptr;
	ID3D11DepthStencilView* currentDSV = nullptr;
	context->OMGetRenderTargets(1, &currentRTV, &currentDSV);
	auto releaseTargets = ScopeExit([&]() {
		if (currentRTV)
			currentRTV->Release();
		if (currentDSV)
			currentDSV->Release();
	});
	if (!currentRTV)
		return;

	ID3D11Resource* destinationResource = nullptr;
	currentRTV->GetResource(&destinationResource);
	auto releaseDestination = ScopeExit([&]() {
		if (destinationResource)
			destinationResource->Release();
	});
	if (!destinationResource ||
		GetCOMIdentityAddress(destinationResource) !=
			GetCOMIdentityAddress(vrMenuFinalCompositeLayer->resource.get())) {
		return;
	}

	ID3D11ShaderResourceView* sourceSRV = nullptr;
	context->PSGetShaderResources(0, 1, &sourceSRV);
	auto releaseSource = ScopeExit([&]() {
		if (sourceSRV)
			sourceSRV->Release();
	});
	if (!sourceSRV)
		return;
	ID3D11Resource* sourceResource = nullptr;
	sourceSRV->GetResource(&sourceResource);
	auto releaseSourceResource = ScopeExit([&]() {
		if (sourceResource)
			sourceResource->Release();
	});

	D3D11_TEXTURE2D_DESC sourceDesc{};
	D3D11_TEXTURE2D_DESC destinationDesc{};
	if (!TryGetTexture2DDesc(sourceResource, sourceDesc) ||
		!TryGetTexture2DDesc(destinationResource, destinationDesc) ||
		(sourceDesc.Width >= destinationDesc.Width && sourceDesc.Height >= destinationDesc.Height)) {
		return;
	}

	std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports{};
	UINT viewportCount = static_cast<UINT>(viewports.size());
	context->RSGetViewports(&viewportCount, viewports.data());
	if (viewportCount == 0 ||
		(viewports[0].Width + 1.0f >= static_cast<float>(destinationDesc.Width) &&
			viewports[0].Height + 1.0f >= static_cast<float>(destinationDesc.Height))) {
		return;
	}

	std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors{};
	UINT scissorCount = static_cast<UINT>(scissors.size());
	context->RSGetScissorRects(&scissorCount, scissors.data());
	D3D11_VIEWPORT stretchedViewport = viewports[0];
	stretchedViewport.TopLeftX = 0.0f;
	stretchedViewport.TopLeftY = 0.0f;
	stretchedViewport.Width = static_cast<float>(destinationDesc.Width);
	stretchedViewport.Height = static_cast<float>(destinationDesc.Height);
	D3D11_RECT stretchedScissor{
		0,
		0,
		static_cast<LONG>(destinationDesc.Width),
		static_cast<LONG>(destinationDesc.Height)
	};
	context->RSSetViewports(1, &stretchedViewport);
	context->RSSetScissorRects(1, &stretchedScissor);
	auto restoreRasterState = ScopeExit([&]() {
		context->RSSetViewports(viewportCount, viewports.data());
		context->RSSetScissorRects(scissorCount, scissorCount ? scissors.data() : nullptr);
	});

	vrMenuParallelBridgeDrawInProgress = true;
	auto clearReplayState = ScopeExit([&]() {
		vrMenuParallelBridgeDrawInProgress = false;
	});
	context->DrawIndexed(6, 0, 0);
}

void Upscaling::VRMapMenuCopyRenderHook::thunk(
	void* a_imageSpaceShader,
	RE::BSTriShape* a_shape,
	RE::ImageSpaceEffectParam* a_param)
{
	func(a_imageSpaceShader, a_shape, a_param);
	globals::features::upscaling.StretchVRMapMenuCopyIfNeeded();
}

void Upscaling::VRMapMenuPostDisplayHook::thunk(RE::MapMenu* a_menu)
{
	auto& upscaling = globals::features::upscaling;
	if (!a_menu ||
		!a_menu->uiMovie ||
		!upscaling.vrMapMenuUISupersamplingActive ||
		!upscaling.vrMapMenuUINativeWidth ||
		!upscaling.vrMapMenuUINativeHeight ||
		!upscaling.vrMapMenuUISupersampleWidth ||
		!upscaling.vrMapMenuUISupersampleHeight) {
		func(a_menu);
		return;
	}

	RE::GViewport nativeViewport{};
	a_menu->uiMovie->GetViewport(&nativeViewport);
	if (nativeViewport.bufferWidth <= 0 ||
		nativeViewport.bufferHeight <= 0 ||
		nativeViewport.width <= 0 ||
		nativeViewport.height <= 0) {
		func(a_menu);
		return;
	}
	if (nativeViewport.bufferWidth == static_cast<int32_t>(upscaling.vrMapMenuUISupersampleWidth) &&
		nativeViewport.bufferHeight == static_cast<int32_t>(upscaling.vrMapMenuUISupersampleHeight)) {
		func(a_menu);
		return;
	}

	const float scaleX = static_cast<float>(upscaling.vrMapMenuUISupersampleWidth) /
	                     static_cast<float>(upscaling.vrMapMenuUINativeWidth);
	const float scaleY = static_cast<float>(upscaling.vrMapMenuUISupersampleHeight) /
	                     static_cast<float>(upscaling.vrMapMenuUINativeHeight);
	auto scale = [](int32_t a_value, float a_factor) {
		return static_cast<int32_t>(std::lround(static_cast<double>(a_value) * a_factor));
	};
	RE::GViewport supersampledViewport{ nativeViewport };
	supersampledViewport.bufferWidth = scale(nativeViewport.bufferWidth, scaleX);
	supersampledViewport.bufferHeight = scale(nativeViewport.bufferHeight, scaleY);
	supersampledViewport.left = scale(nativeViewport.left, scaleX);
	supersampledViewport.top = scale(nativeViewport.top, scaleY);
	supersampledViewport.width = scale(nativeViewport.width, scaleX);
	supersampledViewport.height = scale(nativeViewport.height, scaleY);
	supersampledViewport.scissorLeft = scale(nativeViewport.scissorLeft, scaleX);
	supersampledViewport.scissorTop = scale(nativeViewport.scissorTop, scaleY);
	supersampledViewport.scissorWidth = scale(nativeViewport.scissorWidth, scaleX);
	supersampledViewport.scissorHeight = scale(nativeViewport.scissorHeight, scaleY);

	a_menu->uiMovie->SetViewport(supersampledViewport);
	auto restoreViewport = ScopeExit([&]() {
		a_menu->uiMovie->SetViewport(nativeViewport);
	});
	func(a_menu);
}

void Upscaling::ResetVRMenuFinalCompositeLayer()
{
	vrMenuPointerOverlay.Reset();
	ResetVRMenuPointerVertexShaderValidation();
	vrMenuPointerGeometry = nullptr;
	vrMenuPointerPresentationFrame = std::numeric_limits<uint32_t>::max();
	vrMenuPointerPresentationVisible = false;
	vrMenuPointerCaptureFailed = false;
	InvalidateVRRenderScaleStereoPresentationPacket(true);
	ReleaseVRMapMenuUISupersampling();
	// A resource reset can be requested while Map's semantic epoch has replaced
	// the engine-owned targets. Restore them before releasing the replacements.
	while (g_vrMenuSemanticEpochDepth != 0) {
		EndVRMenuDisplayResolutionPass();
		--g_vrMenuSemanticEpochDepth;
	}
	g_vrMenuSemanticEpochOverflowDepth = 0;
	InvalidateVRMenuPresentationTraceLayer(
		"resource-reset",
		globals::state ? globals::state->frameCount : vrMenuFinalCompositeFrame);
	InvalidateVRMenuCommittedLayer("resource-reset");
	vrMenuFinalCompositeLayer.reset();
	vrMenuCommittedCompositeLayer.reset();
	vrMenuFinalCompositeLayerWidth = 0;
	vrMenuFinalCompositeLayerHeight = 0;
	vrMenuFinalCompositeLayerFormat = DXGI_FORMAT_UNKNOWN;
	vrMenuFinalCompositeFrame = std::numeric_limits<uint32_t>::max();
	vrMenuFinalCompositeLayerClearedFrame = std::numeric_limits<uint32_t>::max();
	vrMenuFinalCompositeLayerDrawCount = 0;
	vrMenuFullResolutionDSV = nullptr;
	for (auto& view : vrMenuFullResolutionDepthViews)
		view = nullptr;
	for (auto& view : vrMenuFullResolutionReadOnlyDepthViews)
		view = nullptr;
	vrMenuFullResolutionDepth = nullptr;
	vrMenuFullResolutionDepthWidth = 0;
	vrMenuFullResolutionDepthHeight = 0;
	vrMenuFullResolutionDepthSourceIdentity = 0;
	vrMenuFullResolutionDepthClearedFrame = std::numeric_limits<uint32_t>::max();
	vrMenuParallelBridgeDrawInProgress = false;
	vrMenuDrawInterfaceDepth = 0;
	vrMenuFrameTransaction = {};
	vrMenuAdapterPreflightFailureFrame = std::numeric_limits<uint32_t>::max();
	vrMenuDesktopEyePair[0].reset();
	vrMenuDesktopEyePair[1].reset();
	vrMenuDesktopRetainedEyePair[0].reset();
	vrMenuDesktopRetainedEyePair[1].reset();
}

bool Upscaling::EnsureVRMenuFinalCompositeLayer(uint32_t a_width, uint32_t a_height, DXGI_FORMAT a_format)
{
	auto discardLayers = [&]() {
		const bool hadLayers =
			vrMenuFinalCompositeLayer || vrMenuCommittedCompositeLayer;
		InvalidateVRMenuCommittedLayer("layer-allocation-failed");
		vrMenuFinalCompositeLayer.reset();
		vrMenuCommittedCompositeLayer.reset();
		vrMenuFinalCompositeLayerWidth = 0;
		vrMenuFinalCompositeLayerHeight = 0;
		vrMenuFinalCompositeLayerFormat = DXGI_FORMAT_UNKNOWN;
		vrMenuFinalCompositeLayerClearedFrame = std::numeric_limits<uint32_t>::max();
		vrMenuFinalCompositeLayerDrawCount = 0;
		if (hadLayers)
			InvalidateVRRenderScaleStereoPresentationPacket(true);
	};
	if (!a_width || !a_height || a_format == DXGI_FORMAT_UNKNOWN)
		return false;

	const bool layersCompatible = vrMenuFinalCompositeLayer &&
	                              vrMenuFinalCompositeLayer->resource &&
	                              vrMenuFinalCompositeLayer->srv &&
	                              vrMenuFinalCompositeLayer->rtv &&
	                              vrMenuCommittedCompositeLayer &&
	                              vrMenuCommittedCompositeLayer->resource &&
	                              vrMenuCommittedCompositeLayer->srv &&
	                              vrMenuCommittedCompositeLayer->rtv &&
	                              vrMenuFinalCompositeLayerWidth == a_width &&
	                              vrMenuFinalCompositeLayerHeight == a_height &&
	                              vrMenuFinalCompositeLayerFormat == a_format;
	if (layersCompatible) {
		return true;
	}
	if (vrMenuFrameTransaction.capturedOperations != 0 || IsVRMenuDisplayResolutionPassActive()) {
		PoisonVRMenuFrameTransaction("menu-layer-contract-changed");
		return false;
	}

	try {
		auto stagingLayer = CreateNamedTexture2D(a_width, a_height, a_format, true, false, true, "VRMenuStagingLayer");
		auto committedLayer = CreateNamedTexture2D(a_width, a_height, a_format, true, false, true, "VRMenuCommittedLayer");
		if (!stagingLayer || !stagingLayer->resource || !stagingLayer->srv || !stagingLayer->rtv ||
			!committedLayer || !committedLayer->resource || !committedLayer->srv || !committedLayer->rtv) {
			discardLayers();
			return false;
		}

		InvalidateVRMenuCommittedLayer("layer-reallocated");
		InvalidateVRRenderScaleStereoPresentationPacket(true);
		vrMenuFinalCompositeLayer = std::move(stagingLayer);
		vrMenuCommittedCompositeLayer = std::move(committedLayer);
		vrMenuFinalCompositeLayerWidth = a_width;
		vrMenuFinalCompositeLayerHeight = a_height;
		vrMenuFinalCompositeLayerFormat = a_format;
		vrMenuFinalCompositeLayerClearedFrame = std::numeric_limits<uint32_t>::max();
		return true;
	} catch (const std::exception& e) {
		static bool loggedCreateFailure = false;
		LogWarnOnce(loggedCreateFailure, "[VRMenuComposite] Final menu layer allocation failed", e);
	} catch (...) {
		static bool loggedCreateFailure = false;
		LogWarnOnce(loggedCreateFailure, "[VRMenuComposite] Final menu layer allocation failed");
	}

	discardLayers();
	return false;
}

bool Upscaling::PrewarmVRMenuFinalCompositeResources(DXGI_FORMAT a_layerFormat)
{
	if (!globals::game::isVR ||
		!globals::state ||
		!globals::game::renderer ||
		!globals::d3d::device) {
		return false;
	}

	EnsureRuntimeResolutionStateCurrent();
	if (!IsVRMenuSemanticAdapterEligible())
		return false;

	vrMenuShaders.RequestPreparation();
	if (!vrMenuShaders.Get()) {
		vrMenuAdapterPreflightFailureFrame = globals::state->frameCount;
		return false;
	}

	const auto& plan = GetRuntimeResolutionPlan();
	const uint32_t renderWidth = ClampPositiveDimension(plan.engineRenderSize.x);
	const uint32_t renderHeight = ClampPositiveDimension(plan.engineRenderSize.y);
	const uint32_t finalWidth = ClampPositiveDimension(plan.finalOutputSize.x);
	const uint32_t finalHeight = ClampPositiveDimension(plan.finalOutputSize.y);
	if (!renderWidth || !renderHeight || !finalWidth || !finalHeight ||
		(finalWidth & 1u) != 0 ||
		finalWidth <= renderWidth || finalHeight <= renderHeight) {
		vrMenuAdapterPreflightFailureFrame = globals::state->frameCount;
		return false;
	}

	if (a_layerFormat == DXGI_FORMAT_UNKNOWN) {
		const int menuBgTarget = static_cast<int>(RE::RENDER_TARGETS::kMENUBG);
		if (menuBgTarget < 0 || menuBgTarget >= Util::GetRenderTargetCount()) {
			vrMenuAdapterPreflightFailureFrame = globals::state->frameCount;
			return false;
		}

		const auto& menuBg = globals::game::renderer->GetRuntimeData().renderTargets[menuBgTarget];
		ID3D11Resource* menuBgResource = REX::W32::AsReal(menuBg.texture) ? REX::W32::AsReal(menuBg.texture) : REX::W32::AsReal(menuBg.textureCopy);
		D3D11_TEXTURE2D_DESC menuBgDesc{};
		if (!TryGetTexture2DDesc(menuBgResource, menuBgDesc) ||
			menuBgDesc.SampleDesc.Count != 1 ||
			menuBgDesc.Format == DXGI_FORMAT_UNKNOWN) {
			vrMenuAdapterPreflightFailureFrame = globals::state->frameCount;
			return false;
		}
		a_layerFormat = menuBgDesc.Format;
	}

	const bool layersReady = vrMenuFinalCompositeLayer &&
	                         vrMenuFinalCompositeLayer->resource &&
	                         vrMenuFinalCompositeLayer->srv &&
	                         vrMenuFinalCompositeLayer->rtv &&
	                         vrMenuCommittedCompositeLayer &&
	                         vrMenuCommittedCompositeLayer->resource &&
	                         vrMenuCommittedCompositeLayer->srv &&
	                         vrMenuCommittedCompositeLayer->rtv &&
	                         vrMenuFinalCompositeLayerWidth == finalWidth &&
	                         vrMenuFinalCompositeLayerHeight == finalHeight &&
	                         vrMenuFinalCompositeLayerFormat == a_layerFormat;

	const bool layersAllocated = layersReady ||
	                             EnsureVRMenuFinalCompositeLayer(finalWidth, finalHeight, a_layerFormat);
	const bool immutableResourcesReady =
		vrMenuLayerCompositeCB &&
		vrMenuCaptureDepthDisabledState &&
		vrMenuLayerCaptureBlendState &&
		vrMenuCompositeBlendState &&
		upscaleBlendState &&
		upscaleRasterizerState &&
		globals::deferred &&
		globals::deferred->linearSampler;
	if (!layersAllocated || !immutableResourcesReady) {
		logger::debug(
			"[VRMenuComposite] Resource preflight failed. frame={} format={} layers={} immutable={}",
			globals::state->frameCount,
			static_cast<uint32_t>(a_layerFormat),
			layersAllocated,
			immutableResourcesReady);
		vrMenuAdapterPreflightFailureFrame = globals::state->frameCount;
		return false;
	}

	vrMenuAdapterPreflightFailureFrame = std::numeric_limits<uint32_t>::max();
	return true;
}

bool Upscaling::DrawVRMenuBridgeIntoFinalCompositeLayer(
	ID3D11DeviceContext* a_context,
	DXGI_FORMAT a_format,
	UINT a_indexCount,
	UINT a_instanceCount,
	UINT a_startIndexLocation,
	INT a_baseVertexLocation,
	UINT a_startInstanceLocation,
	uint32_t a_renderWidth,
	uint32_t a_renderHeight,
	uint32_t a_finalWidth,
	uint32_t a_finalHeight)
{
	if (!a_context ||
		!a_indexCount ||
		!a_instanceCount ||
		!a_renderWidth ||
		!a_renderHeight ||
		!a_finalWidth ||
		!a_finalHeight ||
		!vrMenuLayerCaptureBlendState ||
		!vrMenuCaptureDepthDisabledState ||
		!EnsureVRMenuFinalCompositeLayer(a_finalWidth, a_finalHeight, a_format)) {
		return false;
	}

	const auto* state = globals::state;
	const uint32_t frame = state ? state->frameCount : 0;
	static constexpr float kTransparent[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
	if (vrMenuFinalCompositeLayerClearedFrame != frame) {
		a_context->ClearRenderTargetView(vrMenuFinalCompositeLayer->rtv.get(), kTransparent);
		vrMenuFinalCompositeLayerClearedFrame = frame;
		vrMenuFinalCompositeLayerDrawCount = 0;
	}

	std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> previousRTVs{};
	ID3D11DepthStencilView* previousDSV = nullptr;
	ID3D11BlendState* previousBlendState = nullptr;
	FLOAT previousBlendFactor[4] = {};
	UINT previousSampleMask = 0;
	ID3D11DepthStencilState* previousDepthStencilState = nullptr;
	UINT previousStencilRef = 0;
	std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> previousViewports{};
	UINT previousViewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> previousScissors{};
	UINT previousScissorCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;

	a_context->OMGetRenderTargets(static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), &previousDSV);
	a_context->OMGetBlendState(&previousBlendState, previousBlendFactor, &previousSampleMask);
	a_context->OMGetDepthStencilState(&previousDepthStencilState, &previousStencilRef);
	a_context->RSGetViewports(&previousViewportCount, previousViewports.data());
	a_context->RSGetScissorRects(&previousScissorCount, previousScissors.data());

	auto restoreState = ScopeExit([&]() {
		a_context->OMSetRenderTargets(static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), previousDSV);
		a_context->OMSetBlendState(previousBlendState, previousBlendFactor, previousSampleMask);
		a_context->OMSetDepthStencilState(previousDepthStencilState, previousStencilRef);
		a_context->RSSetViewports(previousViewportCount, previousViewportCount ? previousViewports.data() : nullptr);
		a_context->RSSetScissorRects(previousScissorCount, previousScissorCount ? previousScissors.data() : nullptr);

		for (auto* rtv : previousRTVs) {
			if (rtv)
				rtv->Release();
		}
		if (previousDSV)
			previousDSV->Release();
		if (previousBlendState)
			previousBlendState->Release();
		if (previousDepthStencilState)
			previousDepthStencilState->Release();
		vrMenuParallelBridgeDrawInProgress = false;
	});
	if (!previousViewportCount)
		return false;

	const float scaleX = static_cast<float>(a_finalWidth) / static_cast<float>(a_renderWidth);
	const float scaleY = static_cast<float>(a_finalHeight) / static_cast<float>(a_renderHeight);
	auto finalViewports = previousViewports;
	for (UINT index = 0; index < previousViewportCount; ++index) {
		finalViewports[index].TopLeftX *= scaleX;
		finalViewports[index].TopLeftY *= scaleY;
		finalViewports[index].Width *= scaleX;
		finalViewports[index].Height *= scaleY;
	}

	auto finalScissors = previousScissors;
	for (UINT index = 0; index < previousScissorCount; ++index) {
		finalScissors[index].left = static_cast<LONG>(std::lround(static_cast<double>(previousScissors[index].left) * scaleX));
		finalScissors[index].right = static_cast<LONG>(std::lround(static_cast<double>(previousScissors[index].right) * scaleX));
		finalScissors[index].top = static_cast<LONG>(std::lround(static_cast<double>(previousScissors[index].top) * scaleY));
		finalScissors[index].bottom = static_cast<LONG>(std::lround(static_cast<double>(previousScissors[index].bottom) * scaleY));
	}

	ID3D11RenderTargetView* layerRTV = vrMenuFinalCompositeLayer->rtv.get();
	a_context->OMSetRenderTargets(1, &layerRTV, nullptr);
	a_context->OMSetBlendState(vrMenuLayerCaptureBlendState.get(), previousBlendFactor, previousSampleMask);
	a_context->OMSetDepthStencilState(vrMenuCaptureDepthDisabledState.get(), 0);
	a_context->RSSetViewports(previousViewportCount, finalViewports.data());
	a_context->RSSetScissorRects(previousScissorCount, previousScissorCount ? finalScissors.data() : nullptr);

	vrMenuParallelBridgeDrawInProgress = true;
	a_context->DrawIndexedInstanced(a_indexCount, a_instanceCount, a_startIndexLocation, a_baseVertexLocation, a_startInstanceLocation);
	vrMenuParallelBridgeDrawInProgress = false;
	++vrMenuFinalCompositeLayerDrawCount;

	return true;
}

bool Upscaling::TryCaptureAndSuppressVRMenuBridgeDraw(
	ID3D11DeviceContext* a_context,
	UINT a_indexCount,
	UINT a_instanceCount,
	UINT a_startIndexLocation,
	INT a_baseVertexLocation,
	UINT a_startInstanceLocation,
	uint32_t a_callerRva,
	const char** a_decisionReason)
{
	const CSX::Api::SuppressAcceptedDraw suppressAcceptedDraw;
	auto* state = globals::state;
	bool requiredBridgeOperation = false;
	auto decide = [&](const char* a_reason, bool a_result) {
		if (a_decisionReason)
			*a_decisionReason = a_reason;
		if (!a_result && requiredBridgeOperation)
			PoisonVRMenuFrameTransaction(a_reason);
		return a_result;
	};
	if (a_decisionReason)
		*a_decisionReason = "not-evaluated";
	(void)a_callerRva;

	if (!globals::game::isVR)
		return decide("not-vr", false);
	if (!a_context)
		return decide("null-context", false);
	if (vrMenuParallelBridgeDrawInProgress)
		return decide("internal-menu-replay", false);
	if (!state)
		return decide("missing-state", false);

	EnsureRuntimeResolutionStateCurrent();
	const bool semanticBridge = IsVRMenuSemanticBridgeOperationActive();
	// Ordinary menus are authorized only inside the proven mode-24 semantic
	// epoch. Main and Loading are the explicit direct adapters. Derive this once
	// so capture does not repeatedly run the same resolution/UI eligibility test.
	const bool authorizedDirectBridge =
		!semanticBridge &&
		GetCurrentVRMenuBridgeHigherCallContext() != nullptr &&
		IsMainOrLoadingMenuContextActive() &&
		IsVRMenuSemanticAdapterEligible();
	if (!semanticBridge && !authorizedDirectBridge)
		return decide("menu-bridge-context-inactive", false);
	bool statsWorldUIEligible = false;
	bool mapWorldUIEligible = false;
	bool dialogueWorldUIEligible = false;
	bool activationWorldUIEligible = false;
	bool menuWorldUIBridge = false;
	const bool loadingDirectBridge = authorizedDirectBridge && IsLoadingMenuContextActive();
	const bool mainMenuDirectBridge =
		authorizedDirectBridge && !loadingDirectBridge && IsMainMenuContextActive();
	BeginVRMenuFinalCompositeFrame(state->frameCount);
	if (vrMenuFrameTransaction.presentationDecisionLatched)
		return decide("post-presentation-source-producer", false);
	if (vrMenuFrameTransaction.sealed)
		return decide("post-seal-source-producer", false);
	if (vrMenuFrameTransaction.poisoned)
		return decide("transaction-already-poisoned", false);
	const uint64_t contextChangeSequence = vrMenuPresentationContextChangeConsumedSequence;
	VRMenuCompositionTargetMatch destination{};
	VRMenuCompositionTargetMatch menuSourceMatch{};
	winrt::com_ptr<ID3D11ShaderResourceView> originalMenuSource;
	{
		constexpr uint32_t menuSourceSlot = 0;
		a_context->PSGetShaderResources(menuSourceSlot, 1, originalMenuSource.put());
		if (!TryResolveVRMenuCompositionView(originalMenuSource.get(), menuSourceMatch))
			return decide("menu-source-not-found", false);
		const bool knownMenuSource =
			std::find(
				kVRKnownGameMenuFinalCompositeTargets.begin(),
				kVRKnownGameMenuFinalCompositeTargets.end(),
				menuSourceMatch.target) != kVRKnownGameMenuFinalCompositeTargets.end();
		const bool worldUISource =
			std::find(
				kVRMenuWorldUIFinalCompositeTargets.begin(),
				kVRMenuWorldUIFinalCompositeTargets.end(),
				menuSourceMatch.target) != kVRMenuWorldUIFinalCompositeTargets.end();
		if (semanticBridge && worldUISource) {
			// Query menu ownership only for an actual WORLDUI candidate. Ordinary
			// projected/HUD operations retain the existing Info-level fast path.
			statsWorldUIEligible = IsStatsMenuContextActive();
			mapWorldUIEligible = IsVRMapMenuPresentationActive();
			dialogueWorldUIEligible = IsDialogueMenuContextActive();
			activationWorldUIEligible = IsVRActivationPromptContextActive();
		}
		menuWorldUIBridge =
			worldUISource &&
			(statsWorldUIEligible || mapWorldUIEligible || dialogueWorldUIEligible || activationWorldUIEligible);
		if (!knownMenuSource && !menuWorldUIBridge)
			return decide("menu-source-not-found", false);
		if (!worldUISource && !IsKnownGameMenuContextActive())
			return decide("activation-prompt-source-not-world-ui", false);

		ID3D11RenderTargetView* rtv = nullptr;
		ID3D11DepthStencilView* dsv = nullptr;
		a_context->OMGetRenderTargets(1, &rtv, menuWorldUIBridge ? &dsv : nullptr);
		auto rtvRelease = ScopeExit([&]() {
			if (rtv)
				rtv->Release();
			if (dsv)
				dsv->Release();
		});
		if (!rtv)
			return decide("missing-render-target", false);

		if (!TryResolveVRMenuCompositionView(rtv, destination))
			return decide("destination-unregistered", false);
		const auto expectedDestination = authorizedDirectBridge ?
		                                     RE::RENDER_TARGETS::kVR_FRAMEBUFFER :
		                                     RE::RENDER_TARGETS::kMENUBG;
		if (destination.target != expectedDestination)
			return decide("destination-target-mismatch", false);

		if (menuWorldUIBridge && dsv) {
			// Suppression must preserve depth/stencil writes consumed by later geometry.
			ID3D11DepthStencilState* depthState = nullptr;
			UINT stencilReference = 0;
			a_context->OMGetDepthStencilState(&depthState, &stencilReference);
			(void)stencilReference;
			auto depthStateRelease = ScopeExit([&]() {
				if (depthState)
					depthState->Release();
			});
			D3D11_DEPTH_STENCIL_DESC depthDesc{};
			if (!depthState) {
				depthDesc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
			} else {
				depthState->GetDesc(&depthDesc);
			}
			if (depthDesc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO ||
				(depthDesc.StencilEnable && depthDesc.StencilWriteMask != 0)) {
				// Native depth-writing text can coexist with a successfully isolated draw.
				vrMenuFrameTransaction.worldUIOwner = VRMenuFrameTransaction::WorldUIOwner::Unresolved;
				const char* reason = "stats-world-ui-depth-stencil-write";
				if (mapWorldUIEligible)
					reason = "map-world-ui-depth-stencil-write";
				else if (dialogueWorldUIEligible)
					reason = "dialogue-world-ui-depth-stencil-write";
				else if (activationWorldUIEligible)
					reason = "activation-world-ui-depth-stencil-write";
				return decide(reason, false);
			}
		}
	}

	// Higher/direct nesting is intentionally broad. The transaction owns this
	// operation only after both bound views prove the exact registered bridge;
	// unrelated out-of-epoch draws must never poison the menu frame.
	vrMenuFrameTransaction.menuLayerRequired = true;
	requiredBridgeOperation = true;
	vrMenuFrameTransaction.renderComplete = false;
	if (vrMenuFrameTransaction.recognizedOperations != std::numeric_limits<uint32_t>::max())
		++vrMenuFrameTransaction.recognizedOperations;
	if (!semanticBridge && !authorizedDirectBridge)
		return decide("bridge-operation-outside-semantic-epoch", false);
	if (!globals::d3d::context ||
		GetCOMIdentityAddress(a_context) != GetCOMIdentityAddress(globals::d3d::context)) {
		return decide("unsupported-device-context", false);
	}

	const auto& plan = GetRuntimeResolutionPlan();
	const uint32_t renderWidth = ClampPositiveDimension(plan.engineRenderSize.x);
	const uint32_t renderHeight = ClampPositiveDimension(plan.engineRenderSize.y);
	const uint32_t finalWidth = ClampPositiveDimension(plan.finalOutputSize.x);
	const uint32_t finalHeight = ClampPositiveDimension(plan.finalOutputSize.y);
	if (!renderWidth || !renderHeight || !finalWidth || !finalHeight ||
		finalWidth <= renderWidth || finalHeight <= renderHeight) {
		return decide("invalid-resolution-plan", false);
	}
	const bool destinationSizeValid =
		(destination.width == renderWidth && destination.height == renderHeight) ||
		(destination.width == finalWidth && destination.height == finalHeight);
	if (!destinationSizeValid)
		return decide("destination-size-mismatch", false);
	if (destination.samples != 1)
		return decide("destination-msaa", false);
	if (menuSourceMatch.samples != 1)
		return decide("menu-source-msaa", false);
	if (!PrewarmVRMenuFinalCompositeResources(destination.format))
		return decide("menu-composite-preflight-failed", false);
	if (!EnsureVRMenuFinalCompositeLayer(finalWidth, finalHeight, destination.format) ||
		!vrMenuFinalCompositeLayer) {
		return decide("destination-resource-preflight-failed", false);
	}

	// PostDisplay normally removes temporal jitter before MenuManager draws the
	// interface. Reassert that contract at the exact owned bridge boundary so a
	// later menu/mod camera update cannot put Halton projection offsets back into
	// a layer that is composited after the vendor temporal resolve. This is a
	// state correction only; it adds no draw, texture, history, or texture sample.
	auto* graphicsState = globals::game::graphicsState;
	if (!graphicsState)
		return decide("missing-menu-projection-state", false);
	PrepareFullResolutionPostProcessing(graphicsState, true);
	if (jitter.x != 0.0f ||
		jitter.y != 0.0f ||
		graphicsState->projectionPosScaleX != 0.0f ||
		graphicsState->projectionPosScaleY != 0.0f) {
		return decide("menu-projection-dejitter-failed", false);
	}
	// Revalidate the original source owner after preparation. A different open
	// menu cannot authorize this draw, even if its close event was missed.
	const bool sourceMenuContextActive = menuWorldUIBridge ?
	                                         ((statsWorldUIEligible && IsStatsMenuContextActive()) ||
												 (mapWorldUIEligible && IsVRMapMenuPresentationActive()) ||
												 (dialogueWorldUIEligible && IsDialogueMenuContextActive()) ||
												 (activationWorldUIEligible && IsVRActivationPromptContextActive())) :
	                                     loadingDirectBridge  ? IsLoadingMenuContextActive() :
	                                     mainMenuDirectBridge ? IsMainMenuContextActive() :
	                                                            IsKnownGameMenuContextActive();
	if (!sourceMenuContextActive ||
		contextChangeSequence != vrMenuPresentationContextChangeSequence.load(std::memory_order_acquire))
		return decide("menu-context-ended-before-capture", false);

	// Gameplay prompts must not arm menu tails that suspend scene rendering policies.
	if (IsKnownGameMenuContextActive()) {
		if (!menuWorldUIBridge)
			ExtendVRObservedProjectedMenuTail(kVRObservedMenuPresentationTailFrames);
		ExtendVRMenuPresentationTail(kVRObservedMenuPresentationTailFrames);
	}
	ExtendVRMenuBridgeTraceTail(kVRObservedMenuPresentationTailFrames);

	// Keep the producer's texture view and sampler together so replay preserves
	// the native menu's LOD selection and alpha coverage.
	const bool liveLayerDrawn = DrawVRMenuBridgeIntoFinalCompositeLayer(
		a_context,
		destination.format,
		a_indexCount,
		a_instanceCount,
		a_startIndexLocation,
		a_baseVertexLocation,
		a_startInstanceLocation,
		destination.width,
		destination.height,
		finalWidth,
		finalHeight);
	if (!liveLayerDrawn)
		return decide("final-layer-draw-failed", false);
	RecordVRMenuPresentationTraceLayerStage(
		*this,
		menuSourceMatch,
		destination,
		plan,
		state->frameCount);

	RecordVRMenuSemanticCapture(true);
	if (menuWorldUIBridge)
		vrMenuFrameTransaction.RecordWorldUIOwner(dialogueWorldUIEligible, activationWorldUIEligible, statsWorldUIEligible || mapWorldUIEligible);
	if (loadingDirectBridge)
		g_vrLoadingDirectLayerCapturedSinceOpen.store(true, std::memory_order_release);
	if (!semanticBridge && vrMenuDrawInterfaceDepth == 0)
		vrMenuFrameTransaction.renderComplete = true;
	const char* successReason = "direct-layer-captured-original-suppressed";
	if (menuWorldUIBridge) {
		successReason = "stats-world-ui-layer-captured-original-suppressed";
		if (mapWorldUIEligible)
			successReason = "map-world-ui-layer-captured-original-suppressed";
		else if (dialogueWorldUIEligible)
			successReason = "dialogue-world-ui-layer-captured-original-suppressed";
		else if (activationWorldUIEligible)
			successReason = "activation-world-ui-layer-captured-original-suppressed";
	} else if (semanticBridge) {
		successReason = "semantic-layer-captured-original-suppressed";
	} else if (loadingDirectBridge) {
		successReason = "loading-direct-layer-captured-original-suppressed";
	} else if (mainMenuDirectBridge) {
		successReason = "main-menu-direct-layer-captured-original-suppressed";
	}
	return decide(successReason, true);
}

bool Upscaling::CaptureVRMenuPointerOverlay(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_instanceCount,
	UINT a_startIndex, INT a_baseVertex, UINT a_startInstance, bool a_instanced)
{
	const uint32_t frame = globals::state ? globals::state->frameCount : 0;
	const uint32_t generation = GetActiveVRRenderScaleContractGeneration();
	auto reject = [&]() {
		vrMenuPointerOverlay.Invalidate(frame, generation);
		return false;
	};
	// Once either eye is presented, both eyes must consume the same pointer image.
	if (!globals::state || vrMenuPointerCaptureFailed)
		return reject();
	if (vrMenuFrameTransaction.frame == frame && vrMenuFrameTransaction.presentationDecisionLatched) {
		return false;
	}
	try {
		if (!ValidateVRMenuPointerVertexShader(a_context)) {
			vrMenuPointerOverlay.Invalidate(frame, generation);
			return false;
		}
		vrMenuShaders.RequestPreparation();
		auto* pixelShader = vrMenuShaders.Get().pointerOverlay.get();
		if (!pixelShader || !vrMenuShaders.Get().pointerComposite)
			return reject();
		const auto& plan = GetRuntimeResolutionPlan();
		const uint32_t renderWidth = ClampPositiveDimension(plan.engineRenderSize.x);
		const uint32_t renderHeight = ClampPositiveDimension(plan.engineRenderSize.y);
		const uint32_t displayWidth = ClampPositiveDimension(plan.finalOutputSize.x);
		const uint32_t displayHeight = ClampPositiveDimension(plan.finalOutputSize.y);
		if (!renderWidth || !renderHeight || (displayWidth & 1u))
			return reject();
		CS_GPU_PASS("Upscaling::VRMenuPointerCapture");
		CSX::Api::SuppressAcceptedDraw suppressAcceptedDraw;
		vrMenuParallelBridgeDrawInProgress = true;
		auto restoreReplay = ScopeExit([&]() { vrMenuParallelBridgeDrawInProgress = false; });
		const float offsetX = jitter.x * static_cast<float>(displayWidth) / renderWidth;
		const float offsetY = jitter.y * static_cast<float>(displayHeight) / renderHeight;
		const bool captured = vrMenuPointerOverlay.Capture(a_context, pixelShader,
			{ a_indexCount, a_instanceCount, a_startIndex, a_baseVertex, a_startInstance, a_instanced },
			renderWidth, renderHeight, displayWidth, displayHeight, frame, generation,
			offsetX, offsetY, nullptr);
		return captured;
	} catch (const std::exception& e) {
		vrMenuPointerCaptureFailed = true;
		static bool loggedFailure = false;
		LogWarnOnce(loggedFailure, "[VRMenuPointer] Overlay capture unavailable", e);
		return reject();
	} catch (...) {
		vrMenuPointerCaptureFailed = true;
		static bool loggedFailure = false;
		LogWarnOnce(loggedFailure, "[VRMenuPointer] Overlay capture unavailable");
		return reject();
	}
}

namespace
{
	bool IsVRMenuPointerBranchValid(const RE::NiAVObject* a_pointer, const RE::NiAVObject* a_playerWorld, bool a_requireVisible)
	{
		if (!a_playerWorld)
			return false;
		// Map presents the pointer independently of hidden world ancestors.
		// The pointer's own branch must reach its owning root.
		for (uint32_t depth = 0; a_pointer && depth < 128; ++depth, a_pointer = a_pointer->parent) {
			if (a_requireVisible && a_pointer->GetAppCulled())
				return false;
			if (a_pointer == a_playerWorld)
				return true;
		}
		return false;
	}
}

bool Upscaling::TryCaptureVRMenuPointerDraw(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_instanceCount,
	UINT a_startIndexLocation, INT a_baseVertexLocation, UINT a_startInstanceLocation, bool a_instanced)
{
	if (!globals::game::isVR || !globals::state || !a_context || a_context != globals::d3d::context ||
		!a_indexCount || !a_instanceCount)
		return false;
	auto& upscaling = globals::features::upscaling;
	if (upscaling.vrMenuParallelBridgeDrawInProgress)
		return false;
	const auto* geometry = CSX::Api::GetCurrentAcceptedDrawGeometry();
	if (!geometry)
		return false;
	auto* player = RE::PlayerCharacter::GetSingleton();
	auto* nodes = player ? player->GetVRNodeData() : nullptr;
	// Only the engine-owned object qualifies; similarly named mod geometry does not.
	if (!nodes || nodes->UIPointerGeo.get() != geometry ||
		!upscaling.IsVRRenderScaleModeLatched() || !IsExplicitVRMenuPresentationContextActive())
		return false;
	const uint32_t frame = globals::state->frameCount;
	if (upscaling.vrMenuPointerPresentationFrame == frame)
		return false;
	if (!IsVRMenuPointerBranchValid(nodes->UIPointerGeo.get(), nodes->PlayerWorldNode.get(), true)) {
		upscaling.vrMenuPointerOverlay.Invalidate(frame, upscaling.GetActiveVRRenderScaleContractGeneration());
		return false;
	}
	const bool captured = upscaling.CaptureVRMenuPointerOverlay(a_context, a_indexCount, a_instanceCount,
		a_startIndexLocation, a_baseVertexLocation, a_startInstanceLocation, a_instanced);
	if (captured)
		upscaling.vrMenuPointerGeometry = geometry;
	return captured;
}

ID3D11ShaderResourceView* Upscaling::GetCurrentVRMenuPointerOverlay(uint32_t a_frame)
{
	auto* layer = vrMenuPointerOverlay.GetLayer(a_frame, GetActiveVRRenderScaleContractGeneration());
	if (vrMenuPointerPresentationFrame == a_frame)
		return vrMenuPointerPresentationVisible ? layer : nullptr;
	vrMenuPointerPresentationFrame = a_frame;
	vrMenuPointerPresentationVisible = false;
	if (!layer)
		return nullptr;
	if (!globals::game::isVR || !IsVRRenderScaleModeLatched() || !IsExplicitVRMenuPresentationContextActive())
		return nullptr;
	auto* player = RE::PlayerCharacter::GetSingleton();
	auto* nodes = player ? player->GetVRNodeData() : nullptr;
	if (!nodes || nodes->UIPointerGeo.get() != vrMenuPointerGeometry ||
		globals::features::vr.ShouldSuppressNativeMenuPointer(nodes->UIPointerGeo.get()))
		return nullptr;
	// Native pointer hiding is draw-scoped; the current-frame capture owns visibility.
	vrMenuPointerPresentationVisible = IsVRMenuPointerBranchValid(nodes->UIPointerGeo.get(), nodes->PlayerWorldNode.get(), false);
	return vrMenuPointerPresentationVisible ? layer : nullptr;
}

bool Upscaling::ShouldTraceVRMenuBridgeDrawOperation(const char** a_decisionReason)
{
	auto decide = [&](const char* a_reason, bool a_result) {
		if (a_decisionReason)
			*a_decisionReason = a_reason;
		return a_result;
	};
	if (a_decisionReason)
		*a_decisionReason = "not-evaluated";

	auto* state = globals::state;
	if (!globals::game::isVR)
		return decide("not-vr", false);
	if (!state)
		return decide("missing-state", false);

	// The semantic stack already contains the eligibility decision made at the
	// mode-24 boundary. Use it as the production fast path so ordinary menu
	// frames do not run resolution/UI validation for every broad higher call.
	const bool semanticScopeEligible =
		g_vrMenuSemanticEpochDepth != 0 &&
		g_vrMenuSemanticEpochDepth <= g_vrMenuSemanticEpochStack.size() &&
		g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].eligible &&
		g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].renderMode == 24u;
	if (semanticScopeEligible)
		return decide("semantic-epoch-active", true);

	// Main and Loading use the explicit direct adapter outside mode 24. All
	// other broad monitoring is diagnostic-only and therefore cannot burden an
	// Info-level game session.
	if (IsMainOrLoadingMenuContextActive()) {
		globals::features::upscaling.EnsureRuntimeResolutionStateCurrent();
		const bool directAdapterActive = globals::features::upscaling.IsVRMenuSemanticAdapterEligible();
		return decide(
			directAdapterActive ? "direct-adapter-active" : "direct-adapter-inactive",
			directAdapterActive);
	}
	if (!IsVRMenuPresentationTraceActive())
		return decide("outside-production-bridge-scope", false);

	globals::features::upscaling.EnsureRuntimeResolutionStateCurrent();
	if (globals::features::upscaling.IsVRMenuSemanticAdapterEligible())
		return decide("semantic-adapter-active", true);

	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	const uint64_t cachedState = g_vrMenuBridgeTraceCachedState.load(std::memory_order_relaxed);
	if ((cachedState >> 1) != currentFrame ||
		((cachedState & 1ull) == 0 &&
			(IsVRMenuBridgeTraceTailActive(state) || IsVRObservedProjectedMenuTailActive(state)))) {
		RefreshVRMenuBridgeTraceState(state);
	}

	const bool active = g_vrMenuBridgeTraceCachedState.load(std::memory_order_relaxed) ==
	                    EncodeVRMenuBridgeTraceState(currentFrame, true);
	return decide(active ? "active" : "inactive", active);
}

bool Upscaling::ShouldTraceVRMenuBridgeDirectDrawCandidate(
	UINT a_indexCount,
	UINT a_instanceCount,
	UINT a_startIndexLocation,
	INT a_baseVertexLocation,
	UINT a_startInstanceLocation,
	const char** a_decisionReason)
{
	(void)a_indexCount;
	(void)a_instanceCount;
	(void)a_startIndexLocation;
	(void)a_baseVertexLocation;
	(void)a_startInstanceLocation;
	auto decide = [&](const char* a_reason, bool a_result) {
		if (a_decisionReason)
			*a_decisionReason = a_reason;
		return a_result;
	};
	if (a_decisionReason)
		*a_decisionReason = "not-evaluated";

	if (!globals::game::isVR)
		return decide("not-vr", false);
	if (!g_vrMenuBridgeHigherCallHookInstalled.load(std::memory_order_relaxed))
		return decide("higher-hook-not-installed", false);
	if (GetCurrentVRMenuBridgeHigherCallContext() == nullptr)
		return decide("higher-filter-context-inactive", false);
	const bool semanticScopeEligible =
		g_vrMenuSemanticEpochDepth != 0 &&
		g_vrMenuSemanticEpochDepth <= g_vrMenuSemanticEpochStack.size() &&
		g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].eligible &&
		g_vrMenuSemanticEpochStack[g_vrMenuSemanticEpochDepth - 1u].renderMode == 24u;
	if (!semanticScopeEligible &&
		!IsMainOrLoadingMenuContextActive()) {
		return decide("outside-authorized-bridge-scope", false);
	}

	return decide("accepted-higher-direct-candidate", true);
}

bool Upscaling::TraceVRMenuBridgeDrawOperation(
	ID3D11DeviceContext* a_context,
	UINT a_indexCount,
	UINT a_instanceCount,
	UINT a_startIndexLocation,
	INT a_baseVertexLocation,
	UINT a_startInstanceLocation,
	uint32_t a_callerRva,
	const char** a_decisionReason)
{
	auto& upscaling = globals::features::upscaling;
	const bool captured = upscaling.TryCaptureAndSuppressVRMenuBridgeDraw(
		a_context,
		a_indexCount,
		a_instanceCount,
		a_startIndexLocation,
		a_baseVertexLocation,
		a_startInstanceLocation,
		a_callerRva,
		a_decisionReason);
	return captured;
}

namespace
{
	void LogVRMenuPresentationTraceBridgeDecision(
		ID3D11DeviceContext* a_context,
		UINT a_indexCount,
		UINT a_instanceCount,
		UINT a_startIndexLocation,
		INT a_baseVertexLocation,
		UINT a_startInstanceLocation,
		uint32_t a_callerRva,
		bool a_candidateAccepted,
		const char* a_candidateReason,
		bool a_bridgeOperationActive,
		const char* a_bridgeOperationReason,
		bool a_captureAttempted,
		bool a_drawSuppressed,
		const char* a_captureReason) noexcept
	{
		try {
			if (!a_context || !IsVRMenuPresentationTraceActive())
				return;

			std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> psSRVs{};
			a_context->PSGetShaderResources(0, static_cast<UINT>(psSRVs.size()), psSRVs.data());
			auto releaseViews = ScopeExit([&]() {
				for (auto* srv : psSRVs) {
					if (srv)
						srv->Release();
				}
			});

			std::string sources;
			for (uint32_t slot = 0; slot < psSRVs.size(); ++slot) {
				VRMenuCompositionTargetMatch source{};
				if (!TryResolveVRMenuCompositionView(psSRVs[slot], source) ||
					(!IsVRMenuPresentationTraceCompositionSource(source) &&
						!IsVRMenuWorldUITraceSource(source))) {
					continue;
				}
				if (!sources.empty())
					sources += "; ";
				const auto generation = GetVRMenuPresentationTraceGeneration(source);
				sources += std::format(
					"{}:{} view=0x{:X} resource=0x{:X} size={}x{} samples={} format={} copy={} {}",
					slot,
					source.name,
					source.viewIdentity,
					source.resourceIdentity,
					source.width,
					source.height,
					source.samples,
					static_cast<uint32_t>(source.format),
					source.usesTextureCopy,
					DescribeVRMenuPresentationTraceGeneration(generation));
			}
			if (sources.empty())
				return;

			RecordVRMenuPresentationTraceAccumulatorBridgeDecision();
			g_vrMenuPresentationTraceLastBridgeEpochId.store(
				GetCurrentVRMenuPresentationTraceAccumulatorEpochId(),
				std::memory_order_release);
			const auto rawHigherCall = g_vrMenuPresentationTraceHigherCallContext;
			const bool filteredHigherCallActive = GetCurrentVRMenuBridgeHigherCallContext() != nullptr;
			const auto outputs = DescribeVRMenuPresentationTraceDrawOutputs(a_context);
			const auto pipelineState = DescribeVRMenuPresentationTraceBridgePipelineState(a_context);
			ID3D11VertexShader* vertexShader = nullptr;
			ID3D11PixelShader* pixelShader = nullptr;
			a_context->VSGetShader(&vertexShader, nullptr, nullptr);
			a_context->PSGetShader(&pixelShader, nullptr, nullptr);
			auto releaseShaders = ScopeExit([&]() {
				if (vertexShader)
					vertexShader->Release();
				if (pixelShader)
					pixelShader->Release();
			});
			const uint32_t engineVS = globals::game::currentVertexShader && *globals::game::currentVertexShader ?
			                              (*globals::game::currentVertexShader)->id :
			                              0u;
			const uint32_t enginePS = globals::game::currentPixelShader && *globals::game::currentPixelShader ?
			                              (*globals::game::currentPixelShader)->id :
			                              0u;
			const auto contextIdentity = reinterpret_cast<std::uintptr_t>(a_context);
			const auto* contextVtable = *reinterpret_cast<std::uintptr_t**>(a_context);
			const auto vtableIdentity = reinterpret_cast<std::uintptr_t>(contextVtable);
			const auto drawTarget = contextVtable ? contextVtable[20] : 0u;
			const bool drawCoverageComplete =
				IsVRMenuPresentationTraceD3DContextDrawCoverageComplete(a_context);
			const auto& upscaling = globals::features::upscaling;
			const auto& runtimePlan = upscaling.GetRuntimeResolutionPlan();
			g_vrMenuPresentationTraceCounters.bridgeDecisionRecords.fetch_add(1, std::memory_order_acq_rel);
			if (a_candidateAccepted) {
				g_vrMenuPresentationTraceCounters.bridgeCandidatesAccepted.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.bridgeCandidatesRejected.fetch_add(1, std::memory_order_acq_rel);
			}
			if (a_captureAttempted)
				g_vrMenuPresentationTraceCounters.bridgeCaptureAttempts.fetch_add(1, std::memory_order_acq_rel);
			if (a_drawSuppressed) {
				g_vrMenuPresentationTraceCounters.bridgeDrawsSuppressed.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.bridgeDrawsKept.fetch_add(1, std::memory_order_acq_rel);
			}

			LogVRMenuPresentationTraceLazy(
				"bridge-decision",
				[&]() { return std::format(
							"result={} candidate(accepted={},reason={}) operation(active={},reason={}) capture(attempted={},reason={}) callerRva=0x{:X} arguments=(indexCountPerInstance={},instanceCount={},startIndex={},baseVertex={},startInstance={}) d3dContext(pointer=0x{:X},vtable=0x{:X},drawTarget=0x{:X},type={},drawCoverageComplete={}) sources=[{}] destination={} shaders(d3dVS=0x{:X},d3dPS=0x{:X},engineVS={},enginePS={}) pipeline=({}) higher(rawActive={},readable={},wrapper=0x{:X},subject=0x{:X},flag={},mode={},selector={},filteredActive={},hookInstalled={}) transaction(epoch={},layerGeneration={},firstLayerEpoch={},lastLayerOperationEpoch={},layerFrame={},operations={},published={},runtimePlan(contractGeneration={},method={},owner={},outputTarget={},quality={},render={}x{},final={}x{})) {}",
							a_drawSuppressed ? "suppressed" : "kept-original",
							a_candidateAccepted,
							a_candidateReason ? a_candidateReason : "unavailable",
							a_bridgeOperationActive,
							a_bridgeOperationReason ? a_bridgeOperationReason : "unavailable",
							a_captureAttempted,
							a_captureReason ? a_captureReason : "not-attempted",
							a_callerRva,
							a_indexCount,
							a_instanceCount,
							a_startIndexLocation,
							a_baseVertexLocation,
							a_startInstanceLocation,
							contextIdentity,
							vtableIdentity,
							drawTarget,
							static_cast<uint32_t>(a_context->GetType()),
							drawCoverageComplete,
							sources,
							outputs.text,
							GetCOMIdentityAddress(vertexShader),
							GetCOMIdentityAddress(pixelShader),
							engineVS,
							enginePS,
							pipelineState,
							rawHigherCall.active,
							rawHigherCall.valuesReadable,
							rawHigherCall.wrapperIdentity,
							rawHigherCall.subjectIdentity,
							static_cast<uint32_t>(rawHigherCall.flag),
							rawHigherCall.mode,
							static_cast<uint32_t>(rawHigherCall.selector),
							filteredHigherCallActive,
							g_vrMenuBridgeHigherCallHookInstalled.load(std::memory_order_acquire),
							GetCurrentVRMenuPresentationTraceAccumulatorEpochId(),
							g_vrMenuPresentationTraceCurrentLayerGeneration.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerEpoch.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerOperations.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerPublished.load(std::memory_order_acquire),
							upscaling.GetActiveVRRenderScaleContractGeneration(),
							static_cast<uint32_t>(runtimePlan.upscaleMethod),
							static_cast<uint32_t>(runtimePlan.owner),
							static_cast<uint32_t>(runtimePlan.outputTarget),
							runtimePlan.qualityMode,
							ClampPositiveDimension(runtimePlan.engineRenderSize.x),
							ClampPositiveDimension(runtimePlan.engineRenderSize.y),
							ClampPositiveDimension(runtimePlan.finalOutputSize.x),
							ClampPositiveDimension(runtimePlan.finalOutputSize.y),
							GetVRMenuPresentationTraceScopeDescription()); });
		} catch (const std::exception& e) {
			InvalidateVRMenuPresentationTraceAccumulatorDrawAccounting();
			ReportVRMenuPresentationTraceFault("while tracing a bridge decision", e.what());
		} catch (...) {
			InvalidateVRMenuPresentationTraceAccumulatorDrawAccounting();
			ReportVRMenuPresentationTraceFault("while tracing a bridge decision");
		}
	}
}

bool Upscaling::ApplyKnownGameMenuFinalComposite(uint32_t a_eyeIndex, Texture2D& a_outputTexture, uint32_t a_eyeWidth, uint32_t a_eyeHeight, uint32_t a_frame)
{
	auto traceResult = [&](std::string_view a_result, std::string_view a_reason) {
		if (IsVRMenuPresentationTraceActive()) {
			g_vrMenuPresentationTraceCounters.finalCompositeAttempts.fetch_add(1, std::memory_order_acq_rel);
			if (a_result == "applied") {
				g_vrMenuPresentationTraceCounters.finalCompositeApplied.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.finalCompositeRejected.fetch_add(1, std::memory_order_acq_rel);
			}
		}
		LogVRMenuPresentationTraceLazy(
			"final-composite",
			[&]() { return std::format(
						"result={} reason={} eye={} requestedFrame={} transaction(frame={},planGeneration={},captured={},suppressed={},epochs={},mapDisplayEpochs={},renderComplete={},sealed={},poisoned={},layerRequired={},mapRequired={},mapCaptured={},failure={}) layer(generation={},planGeneration={},frame={},operations={},size={}x{},format={},valid={}) output(size={}x{},resource={},rtv={}) context(known={},csMenu={},saveLoad={}) {}",
						a_result,
						a_reason,
						a_eyeIndex,
						a_frame,
						vrMenuFrameTransaction.frame,
						vrMenuFrameTransaction.planGeneration,
						vrMenuFrameTransaction.capturedOperations,
						vrMenuFrameTransaction.suppressedOperations,
						vrMenuFrameTransaction.epochCount,
						vrMenuFrameTransaction.mapDisplayEpochs,
						vrMenuFrameTransaction.renderComplete,
						vrMenuFrameTransaction.sealed,
						vrMenuFrameTransaction.poisoned,
						vrMenuFrameTransaction.menuLayerRequired,
						vrMenuFrameTransaction.mapLayerRequired,
						vrMenuFrameTransaction.mapLayerCapture,
						vrMenuFrameTransaction.failureReason ? vrMenuFrameTransaction.failureReason : "none",
						vrMenuCommittedLayerGeneration,
						vrMenuCommittedLayerPlanGeneration,
						vrMenuCommittedLayerFrame,
						vrMenuCommittedLayerOperationCount,
						vrMenuFinalCompositeLayerWidth,
						vrMenuFinalCompositeLayerHeight,
						static_cast<uint32_t>(vrMenuFinalCompositeLayerFormat),
						vrMenuCommittedLayerValid,
						a_eyeWidth,
						a_eyeHeight,
						static_cast<bool>(a_outputTexture.resource),
						static_cast<bool>(a_outputTexture.rtv),
						IsKnownGameMenuContextActive(),
						IsCommunityShadersMenuOpen(),
						IsSaveLoadTransitionContextActive(),
						GetVRMenuPresentationTraceScopeDescription()); });
	};

	if (vrMenuFrameTransaction.frame == a_frame &&
		vrMenuFrameTransaction.capturedOperations != 0 &&
		!SealVRMenuFrameTransaction(a_frame)) {
		traceResult("rejected", "transaction-not-sealable");
		return false;
	}

	if (!CanPresentVRMenuCommittedLayer(a_frame) ||
		a_eyeIndex >= 2 ||
		!a_eyeWidth ||
		!a_eyeHeight ||
		!a_outputTexture.resource ||
		!a_outputTexture.rtv ||
		a_outputTexture.desc.Width != a_eyeWidth ||
		a_outputTexture.desc.Height != a_eyeHeight) {
		traceResult("rejected", "base-precondition-failed");
		return false;
	}
	const bool presentationTransactionLocked =
		vrMenuFrameTransaction.frame == a_frame &&
		vrMenuFrameTransaction.presentationDecisionLatched;
	const bool effectiveCommunityShadersMenuOpen =
		presentationTransactionLocked ?
			vrMenuFrameTransaction.presentationCommunityShadersMenuOpen :
			IsCommunityShadersMenuOpen();
	if (effectiveCommunityShadersMenuOpen) {
		traceResult("rejected", "menu-context-policy-blocked");
		return false;
	}

	auto* context = globals::d3d::context;
	auto* deferred = globals::deferred;
	auto* compositeBlendState = vrMenuCommittedLayerOpaque ? upscaleBlendState.get() : vrMenuCompositeBlendState.get();
	if (!context || !deferred || !deferred->linearSampler || !upscaleRasterizerState || !compositeBlendState || !vrMenuLayerCompositeCB) {
		traceResult("rejected", "missing-compositor-resource");
		return false;
	}

	auto* pixelShader = GetVRMenuLayerCompositePS();
	if (!pixelShader) {
		traceResult("rejected", "pixel-shader-unavailable");
		return false;
	}

	auto* pointerLayer = GetCurrentVRMenuPointerOverlay(a_frame);
	if (pointerLayer)
		pixelShader = vrMenuShaders.Get().pointerComposite.get();
	VRMenuPointerOverlay::CompositeBinding pointerBinding(context, pointerLayer);

	ID3D11VertexShader* previousVS = nullptr;
	ID3D11PixelShader* previousPS = nullptr;
	ID3D11HullShader* previousHS = nullptr;
	ID3D11DomainShader* previousDS = nullptr;
	ID3D11GeometryShader* previousGS = nullptr;
	ID3D11ShaderResourceView* previousSRV = nullptr;
	ID3D11SamplerState* previousSampler = nullptr;
	ID3D11Buffer* previousPSCB0 = nullptr;
	std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> previousRTVs{};
	ID3D11DepthStencilView* previousDSV = nullptr;
	ID3D11BlendState* previousBlendState = nullptr;
	FLOAT previousBlendFactor[4] = {};
	UINT previousSampleMask = 0;
	ID3D11DepthStencilState* previousDepthStencilState = nullptr;
	UINT previousStencilRef = 0;
	ID3D11RasterizerState* previousRasterizerState = nullptr;
	std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> previousViewports{};
	UINT previousViewportCount = D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE;
	D3D11_PRIMITIVE_TOPOLOGY previousTopology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
	ID3D11InputLayout* previousInputLayout = nullptr;

	context->VSGetShader(&previousVS, nullptr, nullptr);
	context->PSGetShader(&previousPS, nullptr, nullptr);
	context->HSGetShader(&previousHS, nullptr, nullptr);
	context->DSGetShader(&previousDS, nullptr, nullptr);
	context->GSGetShader(&previousGS, nullptr, nullptr);
	context->PSGetShaderResources(0, 1, &previousSRV);
	context->PSGetSamplers(0, 1, &previousSampler);
	context->PSGetConstantBuffers(0, 1, &previousPSCB0);
	context->OMGetRenderTargets(static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), &previousDSV);
	context->OMGetBlendState(&previousBlendState, previousBlendFactor, &previousSampleMask);
	context->OMGetDepthStencilState(&previousDepthStencilState, &previousStencilRef);
	context->RSGetState(&previousRasterizerState);
	context->RSGetViewports(&previousViewportCount, previousViewports.data());
	context->IAGetPrimitiveTopology(&previousTopology);
	context->IAGetInputLayout(&previousInputLayout);

	auto restorePipelineState = [&]() {
		ID3D11ShaderResourceView* nullSRV = nullptr;
		ID3D11SamplerState* nullSampler = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
		context->PSSetSamplers(0, 1, &nullSampler);

		context->VSSetShader(previousVS, nullptr, 0);
		context->PSSetShader(previousPS, nullptr, 0);
		context->HSSetShader(previousHS, nullptr, 0);
		context->DSSetShader(previousDS, nullptr, 0);
		context->GSSetShader(previousGS, nullptr, 0);
		context->PSSetShaderResources(0, 1, &previousSRV);
		context->PSSetSamplers(0, 1, &previousSampler);
		context->PSSetConstantBuffers(0, 1, &previousPSCB0);
		context->OMSetRenderTargets(static_cast<UINT>(previousRTVs.size()), previousRTVs.data(), previousDSV);
		context->OMSetBlendState(previousBlendState, previousBlendFactor, previousSampleMask);
		context->OMSetDepthStencilState(previousDepthStencilState, previousStencilRef);
		context->RSSetState(previousRasterizerState);
		context->RSSetViewports(previousViewportCount, previousViewportCount ? previousViewports.data() : nullptr);
		context->IASetPrimitiveTopology(previousTopology);
		context->IASetInputLayout(previousInputLayout);

		if (previousVS)
			previousVS->Release();
		if (previousPS)
			previousPS->Release();
		if (previousHS)
			previousHS->Release();
		if (previousDS)
			previousDS->Release();
		if (previousGS)
			previousGS->Release();
		if (previousSRV)
			previousSRV->Release();
		if (previousSampler)
			previousSampler->Release();
		if (previousPSCB0)
			previousPSCB0->Release();
		for (auto* rtv : previousRTVs) {
			if (rtv)
				rtv->Release();
		}
		if (previousDSV)
			previousDSV->Release();
		if (previousBlendState)
			previousBlendState->Release();
		if (previousDepthStencilState)
			previousDepthStencilState->Release();
		if (previousRasterizerState)
			previousRasterizerState->Release();
		if (previousInputLayout)
			previousInputLayout->Release();
	};
	auto restoreState = ScopeExit(restorePipelineState);

	try {
		D3D11_TEXTURE2D_DESC layerDesc{};
		if (!TryGetTexture2DDesc(vrMenuCommittedCompositeLayer->resource.get(), layerDesc) ||
			layerDesc.Width != vrMenuFinalCompositeLayerWidth ||
			layerDesc.Height != vrMenuFinalCompositeLayerHeight ||
			layerDesc.Width != a_eyeWidth * 2u ||
			layerDesc.Height != a_eyeHeight) {
			traceResult("rejected", "layer-or-eye-dimension-mismatch");
			return false;
		}

		VRMenuLayerCompositeCB compositeData{};
		compositeData.sourceScale = { 0.5f, 1.0f };
		compositeData.sourceOffset = { a_eyeIndex == 0 ? 0.0f : 0.5f, 0.0f };
		vrMenuLayerCompositeCB->Update(compositeData);
		auto* compositeBuffer = vrMenuLayerCompositeCB->CB();
		auto* vertexShader = vrMenuShaders.Get().vertex.get();
		if (!compositeBuffer || !vertexShader) {
			traceResult("rejected", "vertex-shader-or-constant-buffer-unavailable");
			return false;
		}

		ID3D11RenderTargetView* targetRTV = a_outputTexture.rtv.get();
		ID3D11SamplerState* sampler = deferred->linearSampler;
		ID3D11Buffer* constantBuffer = compositeBuffer;
		D3D11_VIEWPORT viewport{};
		viewport.TopLeftX = 0.0f;
		viewport.TopLeftY = 0.0f;
		viewport.Width = static_cast<float>(a_eyeWidth);
		viewport.Height = static_cast<float>(a_eyeHeight);
		viewport.MinDepth = 0.0f;
		viewport.MaxDepth = 1.0f;
		const float blendFactor[4] = {};

		context->OMSetRenderTargets(1, &targetRTV, nullptr);
		context->OMSetBlendState(compositeBlendState, blendFactor, 0xFFFFFFFF);
		context->OMSetDepthStencilState(nullptr, 0);
		context->RSSetState(upscaleRasterizerState.get());
		context->RSSetViewports(1, &viewport);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->VSSetShader(vertexShader, nullptr, 0);
		context->HSSetShader(nullptr, nullptr, 0);
		context->DSSetShader(nullptr, nullptr, 0);
		context->GSSetShader(nullptr, nullptr, 0);
		context->PSSetShader(pixelShader, nullptr, 0);
		context->PSSetSamplers(0, 1, &sampler);
		context->PSSetConstantBuffers(0, 1, &constantBuffer);

		ID3D11ShaderResourceView* sourceSRV = vrMenuCommittedCompositeLayer->srv.get();
		context->PSSetShaderResources(0, 1, &sourceSRV);
		context->Draw(3, 0);
		ID3D11ShaderResourceView* nullSRV = nullptr;
		context->PSSetShaderResources(0, 1, &nullSRV);
	} catch (const std::exception& e) {
		static bool loggedCompositeFailure = false;
		LogWarnOnce(loggedCompositeFailure, "[VRMenuComposite] Final menu composite failed", e);
		if (MarkSubmitStageDeviceLostIfNeeded(e, "VR menu final composite")) {
			traceResult("failed", "draw-device-lost");
			return false;
		}
		traceResult("failed", "draw-exception");
		return false;
	} catch (...) {
		static bool loggedCompositeFailure = false;
		LogWarnOnce(loggedCompositeFailure, "[VRMenuComposite] Final menu composite failed");
		if (MarkSubmitStageDeviceLostIfDeviceRemoved("VR menu final composite")) {
			traceResult("failed", "draw-device-removed");
			return false;
		}
		traceResult("failed", "draw-unknown-exception");
		return false;
	}

	restorePipelineState();
	restoreState.Release();
	traceResult("applied", "success");
	LogVRMenuPresentationTraceLazy(
		"menu-layer-lifecycle",
		[&]() { return std::format(
					"action=consume result=applied eye={} requestedFrame={} layerGeneration={} firstEpoch={} lastOperationEpoch={} commitFrame={} ageFrames={} operations={} published={} {}",
					a_eyeIndex,
					a_frame,
					g_vrMenuPresentationTraceCurrentLayerGeneration.load(std::memory_order_acquire),
					g_vrMenuPresentationTraceCurrentLayerEpoch.load(std::memory_order_acquire),
					g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.load(std::memory_order_acquire),
					g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire),
					a_frame >= g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire) ?
						a_frame - g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire) :
						0u,
					g_vrMenuPresentationTraceCurrentLayerOperations.load(std::memory_order_acquire),
					g_vrMenuPresentationTraceCurrentLayerPublished.load(std::memory_order_acquire),
					GetVRMenuPresentationTraceScopeDescription()); });
	return true;
}

void Upscaling::CompleteVRLoadingMenuCloseOutsideLocks(
	VRVendorRelatchPolicy::LoadingMenuClose a_close)
{
	NotifyVRPostLoadCompositorLoadingMenuClosed(a_close.serial, a_close.frame);
	{
		const std::scoped_lock queueLock(perfModeRenderTargetRecreateQueueMutex);
		const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
		if (!a_close.Matches(
				g_vrLoadingTransitionSerial.load(std::memory_order_relaxed),
				g_vrLoadingTransitionCloseFrame.load(std::memory_order_relaxed),
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))) {
			return;
		}
		const bool alreadyRetained = VRVendorRelatchPolicy::IsRetainedSaveLoadTail(
			g_vrRetainedPostLoadPresentationSerial.load(std::memory_order_relaxed),
			g_vrRetainedPostLoadPresentationCloseFrame.load(std::memory_order_relaxed),
			a_close.serial, a_close.frame, false);
		if (!alreadyRetained) {
			const bool canDeferReset =
				postLoadRuntimeResetPending.load(std::memory_order_acquire) &&
				GetConfiguredUpscaleMethodForTransition() == UpscaleMethod::kFSR &&
				IsVRPostLoadCompositorHoldOwnedByLoadingSerial(a_close.serial) &&
				static_cast<VRPostLoadCompositorHoldRoute>(
					vrPostLoadCompositorHoldRoute.load(std::memory_order_acquire)) ==
					VRPostLoadCompositorHoldRoute::InGameLoad;
			if (canDeferReset)
				g_vrDeferredPostLoadFSRReset = a_close;
			else
				QueueVendorRuntimeResetAfterLoadingMenu(*this);
		}
	}
	if (globals::state && IsSaveLoadTransitionContextActive(globals::state))
		QueueVRFpsStabilizerLoadSync(a_close);
	if (globals::state &&
		GetVRStartupLoadKind() == VRStartupLoadKind::NewGame &&
		!g_vrRaceSexMenuOpenFromEvent.load(std::memory_order_acquire)) {
		StartVRMenuPresentationTraceRaceSexPreRoll(
			std::max(globals::state->frameCount, 1u));
	}
}

RE::BSEventNotifyControl Upscaling::MenuOpenCloseEventHandler::ProcessEvent(
	const RE::MenuOpenCloseEvent* a_event, RE::BSTEventSource<RE::MenuOpenCloseEvent>*)
{
	TrackVRFastTravelInteractionMenuLifecycle(a_event);

	if (a_event && a_event->opening && a_event->menuName == RE::RaceSexMenu::MENU_NAME) {
		g_vrMenuPresentationTraceRaceSexPreRollPending.store(false, std::memory_order_release);
		StopVRMenuPresentationTraceRaceSexPreRoll("racesex-open");
	}

	const bool traceDiagnostics = kEnableVRMenuPresentationTraceDiagnostics &&
	                              a_event && globals::game::isVR &&
	                              (ShouldEmitUpscalingDiagLogs() ||
									  g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire) != 0);
	const uint32_t traceMenuBit = traceDiagnostics ? GetVRMenuPresentationTraceMenuBit(a_event->menuName.c_str()) : 0;
	if (traceMenuBit != 0) {
		const uint32_t previousMenuMask = g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
		if (a_event->opening) {
			const uint32_t newMenuMask = previousMenuMask | traceMenuBit;
			if (previousMenuMask != 0) {
				FlushVRMenuPresentationTraceProducerPass("interrupted-by-menu-open");
				FlushVRMenuPresentationTraceGlobalOutputPass("interrupted-by-menu-open");
				g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
				LogVRMenuPresentationTraceSummary(
					"rearmed-on-menu-open",
					a_event->menuName.c_str(),
					previousMenuMask);
			}
			ArmVRMenuPresentationTrace(a_event->menuName.c_str(), newMenuMask);
			g_vrMenuPresentationTraceCounters.menuOpens.fetch_add(1, std::memory_order_acq_rel);
			LogVRMenuPresentationTraceLazy(
				"menu-event",
				[&]() { return std::format(
							"menu=\"{}\" opening=true presentationBit=0x{:X} menus=\"{}\" layer(generation={},firstEpoch={},lastOperationEpoch={},frame={},operations={},published={}) {}",
							a_event->menuName.c_str(),
							traceMenuBit,
							DescribeVRMenuPresentationTraceMenuMask(newMenuMask),
							g_vrMenuPresentationTraceCurrentLayerGeneration.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerEpoch.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerOperations.load(std::memory_order_acquire),
							g_vrMenuPresentationTraceCurrentLayerPublished.load(std::memory_order_acquire),
							GetVRMenuPresentationTraceScopeDescription()); });
		} else {
			const uint32_t newMenuMask = previousMenuMask & ~traceMenuBit;
			if (previousMenuMask != 0) {
				FlushVRMenuPresentationTraceProducerPass("interrupted-by-menu-close");
				FlushVRMenuPresentationTraceGlobalOutputPass("interrupted-by-menu-close");
				g_vrMenuPresentationTraceCounters.menuCloses.fetch_add(1, std::memory_order_acq_rel);
				LogVRMenuPresentationTraceLazy(
					"menu-event",
					[&]() { return std::format(
								"menu=\"{}\" opening=false presentationBit=0x{:X} menus=\"{}\" layer(generation={},firstEpoch={},lastOperationEpoch={},frame={},operations={},published={}) {}",
								a_event->menuName.c_str(),
								traceMenuBit,
								DescribeVRMenuPresentationTraceMenuMask(newMenuMask),
								g_vrMenuPresentationTraceCurrentLayerGeneration.load(std::memory_order_acquire),
								g_vrMenuPresentationTraceCurrentLayerEpoch.load(std::memory_order_acquire),
								g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.load(std::memory_order_acquire),
								g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire),
								g_vrMenuPresentationTraceCurrentLayerOperations.load(std::memory_order_acquire),
								g_vrMenuPresentationTraceCurrentLayerPublished.load(std::memory_order_acquire),
								GetVRMenuPresentationTraceScopeDescription()); });
				g_vrMenuPresentationTraceMenuMask.store(newMenuMask, std::memory_order_release);
				LogVRMenuPresentationTraceSummary(
					"menu-close",
					a_event->menuName.c_str(),
					newMenuMask);
				if (newMenuMask != 0)
					ArmVRMenuPresentationTrace("continuation-after-close", newMenuMask);
			} else {
				g_vrMenuPresentationTraceMenuMask.store(newMenuMask, std::memory_order_release);
			}
		}
	}

	if (a_event && a_event->menuName == RE::RaceSexMenu::MENU_NAME) {
		g_vrRaceSexMenuOpenFromEvent.store(a_event->opening, std::memory_order_release);
		ExtendVRRaceSexMenuPresentationTail(
			a_event->opening ? kVRMenuPresentationTailFrames : kVRRaceSexPostClosePresentationTailFrames);
		TraceVRRaceSexStartupSignal(a_event->opening ? "menu-event-open" : "menu-event-close", true);
	}

	if (a_event && a_event->menuName == RE::MapMenu::MENU_NAME) {
		g_vrMapMenuStateFromEvent.store(
			a_event->opening ? VRMapMenuEventState::Open : VRMapMenuEventState::Closed,
			std::memory_order_release);
	}
	if (a_event && a_event->menuName == "StatsMenu")
		g_vrStatsMenuOpenFromEvent.store(a_event->opening, std::memory_order_release);
	if (a_event && a_event->menuName == RE::DialogueMenu::MENU_NAME)
		g_vrDialogueMenuOpenFromEvent.store(a_event->opening, std::memory_order_release);
	if (a_event && a_event->menuName == RE::MainMenu::MENU_NAME && a_event->opening) {
		if (IsBeforeFirstCompletedVRWorldFrame(globals::state))
			globals::features::upscaling.vrStartupMainMenuObserved.store(true, std::memory_order_release);
		globals::features::upscaling.ArmVRVendorWorkGate(
			VRVendorWorkGateSource::MainMenu,
			"MainMenu open");
	}

	if (a_event && a_event->menuName == RE::LoadingMenu::MENU_NAME) {
		auto& upscaling = globals::features::upscaling;
		uint64_t loadingSerial = 0;
		uint32_t closeFrame = 0;
		bool ownsClose = false;
		{
			const std::scoped_lock handoffLock(g_vrStabilizerSyncHandoffMutex);
			// Publish the menu edge and its serial as one transaction. Release this
			// gate before any compositor/controller call which may acquire the
			// recreate queue; recovery cleanup can then take queue+gate+serial with
			// std::lock without a gate->queue inversion.
			const std::scoped_lock loadingOwnerLock(
				g_vrLoadingMenuGateReconciliationMutex,
				g_vrLoadingTransitionSerialMutex);
			ownsClose = !a_event->opening &&
			            g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed);
			if (a_event->opening || ownsClose)
				AdvanceVRLoadingMenuEdgeGenerationLocked();
			loadingSerial = a_event->opening ?
			                    EnsureVRLoadingTransitionSerialOpenLocked() :
			                    CaptureAndCloseVRLoadingTransitionSerialLocked();
			if (a_event->opening) {
				g_vrLoadingTransitionPhysicalClosePending.store(
					false,
					std::memory_order_release);
				g_vrLoadingTransitionCloseFrame.store(0, std::memory_order_release);
				g_vrLoadingTransitionCloseTickMs.store(0, std::memory_order_release);
				g_vrLoadingTransitionTailEndFrame.store(0, std::memory_order_release);
				ArmVRLoadingMenuCloseReconciliationLocked(loadingSerial);
				ClearVRFpsStabilizerPendingSyncLocked(upscaling);
				upscaling.ArmVRVendorWorkGate(
					VRVendorWorkGateSource::LoadingMenu,
					"LoadingMenu open");
			} else if (ownsClose && globals::state) {
				closeFrame = std::max(globals::state->frameCount, 1u);
				g_vrLoadingTransitionCloseFrame.store(
					closeFrame,
					std::memory_order_release);
				g_vrLoadingTransitionCloseTickMs.store(
					::GetTickCount64(),
					std::memory_order_release);
				g_vrLoadingTransitionTailEndFrame.store(
					closeFrame + kVRSaveLoadTransitionTailFrames,
					std::memory_order_release);
				if (IsBeforeFirstCompletedVRWorldFrame(globals::state)) {
					g_vrStartupRaceSexFirstLoadCloseFrame.store(
						closeFrame,
						std::memory_order_release);
				}
			}
			if (!a_event->opening) {
				upscaling.ReleaseVRVendorWorkGate(
					VRVendorWorkGateSource::LoadingMenu,
					"LoadingMenu close");
			}
			// The event level is the lock-free publication point for the complete
			// serial/generation/work-gate transaction above. Publish it last for both
			// edges so an acquire reader cannot observe a partially opened or closed
			// LoadingMenu owner.
			g_vrLoadingMenuOpenFromEvent.store(
				a_event->opening,
				std::memory_order_release);
		}
		if (a_event->opening) {
			upscaling.NotifyVRPostLoadCompositorLoadingMenuOpened(loadingSerial);
			// A deferred cleanup owner can survive after its presentation becomes
			// stable. Supersede it before the next LoadingMenu can inherit it; this is
			// bookkeeping-only and deliberately performs no renderer or D3D work from
			// the menu event.
			upscaling.AbandonDeferredVRRenderScalePostLoadRecovery(0, "LoadingMenu open");
			if (globals::state &&
				!IsBeforeFirstCompletedVRWorldFrame(globals::state) &&
				(upscaling.IsVRInitialLoadPresentationProtectionActive() ||
					upscaling.IsVRPostLoadCompositorHoldActive()) &&
				!upscaling.IsVRPostLoadCompositorHoldOwnedByLoadingSerial(
					loadingSerial)) {
				// A hold armed by SKSE PreLoadGame owns exactly one LoadingMenu
				// serial. A different serial is a door, travel, or newer load and
				// must remain under the established transition controller.
				upscaling.ResetVRPostLoadCompositorHold();
			}
			ResetVRMenuPresentationTrackingState();
		} else if (ownsClose) {
			upscaling.CompleteVRLoadingMenuCloseOutsideLocks({ loadingSerial, closeFrame });
		}
	}

	if (a_event && IsVRMenuPresentationTailMenuName(a_event->menuName)) {
		ExtendVRMenuPresentationTail(kVRMenuPresentationTailFrames, a_event);
		ExtendVRMenuBridgeTraceTail();
		globals::features::upscaling.NotifyVRMenuPresentationContextChange(
			a_event->opening ? "menu-open" : "menu-close");
	} else if (a_event && globals::game::isVR && a_event->menuName == kVRActivationPromptMenuName) {
		ExtendVRMenuBridgeTraceTail();
		globals::features::upscaling.NotifyVRMenuPresentationContextChange(
			a_event->opening ? "activation-prompt-open" : "activation-prompt-close");
	}
	return RE::BSEventNotifyControl::kContinue;
}

bool Upscaling::MenuOpenCloseEventHandler::Register()
{
	static MenuOpenCloseEventHandler singleton;
	static std::atomic<bool> registered{ false };

	if (registered.load(std::memory_order_acquire))
		return true;

	auto ui = globals::game::ui;
	if (!ui) {
		logger::error("[Upscaling] UI event source not found; DLSS history reset-on-load disabled");
		return false;
	}

	auto eventSource = ui->GetEventSource<RE::MenuOpenCloseEvent>();
	if (!eventSource) {
		logger::error("[Upscaling] MenuOpenCloseEvent source not found; DLSS history reset-on-load disabled");
		return false;
	}
	// Subscribe before reconciling the current UI state. Sampling first leaves a
	// close-event window in which LoadingMenu ownership can be acquired without
	// any matching release, permanently blocking ordinary vendor lifecycle work.
	eventSource->AddEventSink(&singleton);

	const bool raceSexMenuOpen = ui->IsMenuOpen(RE::RaceSexMenu::MENU_NAME);
	if (ui->IsMenuOpen(RE::MainMenu::MENU_NAME)) {
		if (IsBeforeFirstCompletedVRWorldFrame(globals::state))
			globals::features::upscaling.vrStartupMainMenuObserved.store(true, std::memory_order_release);
		globals::features::upscaling.ArmVRVendorWorkGate(
			VRVendorWorkGateSource::MainMenu,
			"MainMenu already open at event registration");
	}
	{
		const std::scoped_lock handoffLock(g_vrStabilizerSyncHandoffMutex);
		// Registering first prevents a permanently missed event; serializing the
		// subsequent level reconciliation with the event callback prevents the
		// reverse race where a stale query clears a newly opened LoadingMenu owner.
		const std::scoped_lock loadingOwnerLock(
			g_vrLoadingMenuGateReconciliationMutex,
			g_vrLoadingTransitionSerialMutex);
		const bool loadingMenuOpen = ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME);
		AdvanceVRLoadingMenuEdgeGenerationLocked();
		if (loadingMenuOpen) {
			const uint64_t reconciledLoadingSerial =
				EnsureVRLoadingTransitionSerialOpenLocked();
			g_vrLoadingTransitionPhysicalClosePending.store(
				false,
				std::memory_order_release);
			g_vrLoadingTransitionCloseFrame.store(0, std::memory_order_release);
			g_vrLoadingTransitionCloseTickMs.store(0, std::memory_order_release);
			g_vrLoadingTransitionTailEndFrame.store(0, std::memory_order_release);
			ArmVRLoadingMenuCloseReconciliationLocked(
				reconciledLoadingSerial,
				true);
			globals::features::upscaling.ArmVRVendorWorkGate(
				VRVendorWorkGateSource::LoadingMenu,
				"LoadingMenu already open at event registration");
		} else {
			if (g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))
				(void)CaptureAndCloseVRLoadingTransitionSerialLocked();
			g_vrLoadingTransitionPhysicalClosePending.store(
				false,
				std::memory_order_release);
			globals::features::upscaling.ReleaseVRVendorWorkGate(
				VRVendorWorkGateSource::LoadingMenu,
				"LoadingMenu physically closed at event registration");
		}
		// Match the event callback's publication contract: the lock-free level is
		// visible only after its serial, reconciliation tuple, and work gate agree.
		g_vrLoadingMenuOpenFromEvent.store(
			loadingMenuOpen,
			std::memory_order_release);
	}
	const auto initialMapState = ui->IsMenuOpen(RE::MapMenu::MENU_NAME) ?
	                                 VRMapMenuEventState::Open :
	                                 VRMapMenuEventState::Closed;
	// Registration must not overwrite an event delivered while sampling the UI.
	auto unknownMapState = VRMapMenuEventState::Unknown;
	g_vrMapMenuStateFromEvent.compare_exchange_strong(
		unknownMapState, initialMapState, std::memory_order_acq_rel);
	g_vrStatsMenuOpenFromEvent.store(ui->IsMenuOpen("StatsMenu"), std::memory_order_release);
	g_vrDialogueMenuOpenFromEvent.store(ui->IsMenuOpen(RE::DialogueMenu::MENU_NAME), std::memory_order_release);
	g_vrRaceSexMenuOpenFromEvent.store(raceSexMenuOpen, std::memory_order_release);
	if (kEnableVRMenuPresentationTraceDiagnostics &&
		globals::game::isVR && ShouldEmitUpscalingDiagLogs()) {
		const uint32_t initialMenuMask = ReadVRMenuPresentationTraceMenuMask();
		if (initialMenuMask != 0 &&
			g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire) == 0) {
			ArmVRMenuPresentationTrace("event-registration", initialMenuMask);
		}
	}
	if (raceSexMenuOpen) {
		ExtendVRRaceSexMenuPresentationTail();
	}
	TraceVRRaceSexStartupSignal("menu-event-register", true);
	registered.store(true, std::memory_order_release);
	logger::info("[Upscaling] Registered MenuOpenCloseEventHandler for DLSS history reset-on-load");
	return true;
}

bool Upscaling::IsVRStartupRenderScaleRequest(uint64_t a_epoch) const noexcept
{
	return a_epoch && a_epoch == vrStartupRenderScaleActivationEpoch.load(std::memory_order_acquire);
}

uint64_t Upscaling::GetVRStartupActivationBudgetMs(uint64_t a_transitionEpoch) const noexcept
{
	if (!IsVRStartupRenderScaleRequest(a_transitionEpoch) ||
		!IsVRInitialLoadPresentationProtectionActive() ||
		!vrPostLoadCompositorHoldLoadingMenuClosed.load(std::memory_order_acquire) ||
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire) ||
		!IsVRPostLoadCompositorHoldOwnedByLoadingSerial(g_vrLoadingTransitionSerial.load(std::memory_order_acquire)))
		return 0;

	const auto start = vrPostLoadCompositorHoldStartTickMs.load(std::memory_order_acquire);
	const auto now = ::GetTickCount64();
	const auto deadline = GetVRPostLoadCompositorHoldHardDeadlineMilliseconds(VRPostLoadCompositorHoldRoute::MainMenuLoad);
	if (start == 0 || VRVendorRelatchPolicy::HasElapsedMonotonicDeadline(start, now, deadline))
		return 0;
	return deadline - (now - start);
}

bool Upscaling::IsVRStartupWorldReady(uint64_t a_epoch, uint64_t a_loadingSerial) const
{
	const auto* state = globals::state;
	if (!a_epoch || !a_loadingSerial || !state || state->pendingPostLoadRuntimeReset ||
		!state->IsWorldLoadTransitionActive() || !state->IsSaveLoadSafeModeActive())
		return false;

	// An overlapping ordinary save can extend persistence beyond the world-load grace.
	const auto endFrame = state->worldLoadTransitionEndFrame.load(std::memory_order_acquire);
	if (!endFrame || state->saveLoadSafeModeEndFrame.load(std::memory_order_acquire) != endFrame ||
		IsLoadingMenuContextActive() || IsLoadingMenuPhysicallyOpen() ||
		IsNonLoadingVRMenuPresentationContextActive() || IsFrameTailActive(state, g_vrMenuPresentationTailEndFrame) ||
		IsRaceSexMenuContextActive(globals::game::ui) || IsVRRaceSexMenuEventContextActive(state) ||
		IsSubmitStageDeviceLost() || !state->IsEngineSaveLoadKnownIdle() ||
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0)
		return false;

	// Configure runs before the next world draw. Submit must still prove both eyes of the current frame.
	const auto completed = state->lastCompletedWorldRenderFrame;
	if (completed == std::numeric_limits<uint32_t>::max() || completed > state->frameCount ||
		state->frameCount - completed > 1 ||
		(state->lastWorldRenderFrame != completed && state->lastWorldRenderFrame != state->frameCount) ||
		!IsVRRenderScaleTransitionEpochCurrent(a_epoch))
		return false;

	const bool sync = IsVRFpsStabilizerSyncActive();
	const auto serialLock = ScopedVRLoadingSerialReadOwner::LockForQuery();
	const auto owner = GetVRFpsStabilizerSyncOwnerLocked();
	return owner.close.serial == a_loadingSerial && owner.close.frame != 0 && completed > owner.close.frame &&
	       !g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed) &&
	       (!sync || GetVRFpsStabilizerSyncOutcomeLocked(owner).has_value());
}

bool Upscaling::IsVRStartupActivationSafe(uint64_t a_epoch) const
{
	const auto serial = vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_acquire);
	return GetVRStartupActivationBudgetMs(a_epoch) && IsVRStartupWorldReady(a_epoch, serial) &&
	       IsVRPostLoadCompositorHoldOwnedByLoadingSerial(serial) &&
	       IsVRStartupRenderScaleRequest(a_epoch);
}

bool Upscaling::CanContinueVRStartupSubmitMasks() const
{
	const auto* state = globals::state;
	if (!state || !state->IsWorldLoadTransitionActive() || IsVRInitialLoadPresentationProtectionActive() ||
		IsVRPostLoadCompositorHoldActive() || submitStageVendorResumeFrame.load(std::memory_order_acquire) ||
		state->lastWorldRenderFrame != state->frameCount || state->lastCompletedWorldRenderFrame != state->frameCount ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) || IsVRRelatchQueued() ||
		IsPerfModeRenderTargetRecreateInProgress() || ReadVRRenderScaleState() != VRRenderScaleTransitionState::Active)
		return false;

	const auto& boot = perfMode.GetBootSnapshot();
	if (!boot.generation || boot.generation != vrIntermediateTextureGeneration ||
		!boot.submitStageVendorAllowed || !IsVRRenderScaleModeLatched() || HasPendingVRVendorRuntimeReset(*this, boot.method))
		return false;

	ReleasedStartupMask released;
	{
		const std::scoped_lock lock(vrPostLoadCompositorHoldMutex);
		released = vrReleasedStartupMask;
	}
	return released.generation == boot.generation && !HasPendingVRUpscalingTransition() &&
	       IsVRStartupWorldReady(released.transitionEpoch, released.loadingSerial);
}

void Upscaling::ObserveVRStartupDestination()
{
	const auto* state = globals::state;
	if (!IsLoadingTransitionTailActive(state))
		return;

	const auto epoch = vrStartupRenderScaleActivationEpoch.load(std::memory_order_acquire);
	const auto serial = g_vrLoadingTransitionSerial.load(std::memory_order_acquire);
	if (!IsVRStartupActivationSafe(epoch)) {
		vrStartupDestination = {};
		g_vrStableStartupLoadingSerial.store(0, std::memory_order_release);
		return;
	}
	const auto cell = GetVRPlayerCellFormID();
	const auto frame = state->lastCompletedWorldRenderFrame;
	// Repeated Configure calls may share a frame. A different cell or profile must prove stability again.
	if (vrStartupDestination.epoch == epoch && vrStartupDestination.cell == cell && vrStartupDestination.frame == frame)
		return;
	const bool stable = vrStartupDestination.Observe(epoch, cell, frame) &&
	                    GetVRStartupActivationBudgetMs(epoch) && IsVRPostLoadCompositorHoldOwnedByLoadingSerial(serial);
	g_vrStableStartupLoadingSerial.store(stable ? serial : 0, std::memory_order_release);
}

bool Upscaling::CanActivateVRRenderScaleDuringStartupGrace(uint64_t a_transitionEpoch) const
{
	const auto epoch = vrStartupRenderScaleActivationEpoch.load(std::memory_order_acquire);
	return epoch != 0 && (!a_transitionEpoch || a_transitionEpoch == epoch) &&
	       !IsVRLoadingPresentationTailActive(globals::state) && IsVRStartupActivationSafe(epoch);
}

void Upscaling::NotifyGamePreLoadStarted(bool a_initialProcessSaveLoad)
{
	if (!globals::game::isVR || IsOpenCompositeUpscalingBlocked())
		return;

	g_vrRetainedPostLoadPresentationCloseFrame.store(0, std::memory_order_release);
	const auto configuredMethod = GetConfiguredUpscaleMethodForTransition();
	const bool awaitingStabilizerSync =
		!IsVendorUpscalingMethod(configuredMethod) &&
		IsVRFpsStabilizerSyncActive();
	if (!IsVendorUpscalingMethod(configuredMethod) &&
		!awaitingStabilizerSync) {
		ResetVRPostLoadCompositorHold();
		return;
	}

	const auto route = ResolveVRPostLoadCompositorHoldRoute(
		a_initialProcessSaveLoad);
	const uint64_t loadingSerial =
		g_vrLoadingTransitionSerialOpen.load(std::memory_order_acquire) ?
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire) :
			0;
	ArmVRPostLoadCompositorHold(
		awaitingStabilizerSync,
		true,
		route,
		loadingSerial);
}

void Upscaling::NotifyGameLoadStarted(
	bool a_newGame,
	bool a_initialProcessSaveLoad)
{
	// The SKSE post-load callback that arms postLoadRuntimeResetPending arrives
	// after the destination begins drawing. Gate ordinary vendor work from the
	// earlier load-start signal so a transient provider cannot be created and
	// immediately torn down by the eventual recovery relatch.
	ArmVRVendorWorkGate(
		VRVendorWorkGateSource::GameLoadNotification,
		a_newGame ? "SKSE new-game notification" : "SKSE post-load notification");
	StopVRMenuPresentationTraceRaceSexPreRoll("game-load-started");
	g_vrMenuPresentationTraceRaceSexPreRollPending.store(
		kEnableVRMenuPresentationTraceDiagnostics && a_newGame,
		std::memory_order_release);
	g_vrMenuPresentationTraceRaceSexPreRollActive.store(false, std::memory_order_release);
	g_vrMenuPresentationTraceRaceSexPreRollEndFrame.store(0, std::memory_order_release);
	LogVRMenuPresentationTraceLazy(
		"menu-generation-reset",
		[&]() { return std::format(
					"reason=game-load-started newGame={} previousGenerations=[{}] {}",
					a_newGame,
					DescribeVRMenuPresentationTraceCurrentGenerations(),
					GetVRMenuPresentationTraceScopeDescription()); });
	ResetVRMenuPresentationTraceGenerations();
	g_vrStartupLoadKind.store(
		static_cast<uint32_t>(a_newGame ? VRStartupLoadKind::NewGame : VRStartupLoadKind::PostLoadGame),
		std::memory_order_release);
	// Authorize missed-close repair only for the exact still-open edge. The first
	// notification resets the two-frame evidence baseline; duplicate SKSE messages
	// cannot renew it.
	MarkVRLoadingMenuLoadCompletionForReconciliation();
	g_vrStartupRaceSexNameFrame.store(0, std::memory_order_release);
	g_vrStartupRaceSexFirstLoadCloseFrame.store(0, std::memory_order_release);
	g_vrRaceSexTraceLastKey.store(std::numeric_limits<uint64_t>::max(), std::memory_order_release);
	if (a_newGame) {
		ResetVRPostLoadCompositorHold();
	} else if (
		!IsVRInitialLoadPresentationProtectionActive() &&
		!IsVRPostLoadCompositorHoldActive()) {
		// PreLoadGame normally owns arming so presentation is protected before
		// the destination can draw. Retain a post-load fallback for runtimes which
		// omit or reorder that message; its deadline window begins on the first
		// eligible post-menu submit and is never renewed.
		const auto configuredMethod = GetConfiguredUpscaleMethodForTransition();
		const bool awaitingStabilizerSync =
			!IsVendorUpscalingMethod(configuredMethod) &&
			IsVRFpsStabilizerSyncActive();
		const auto route = ResolveVRPostLoadCompositorHoldRoute(
			a_initialProcessSaveLoad);
		ArmVRPostLoadCompositorHold(
			awaitingStabilizerSync,
			true,
			route,
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire));
	}
	if (!a_newGame &&
		!IsLoadingMenuContextActive() &&
		IsVRInitialLoadPresentationProtectionActive()) {
		// The close event normally starts the immutable deadline window. Some
		// SKSE/UI orderings publish PostLoadGame after the destination begins
		// drawing but without a matching close callback, so confirm that same
		// serial here.
		NotifyVRPostLoadCompositorLoadingMenuClosed(
			g_vrLoadingTransitionSerial.load(std::memory_order_acquire));
	}
	if (a_initialProcessSaveLoad && !a_newGame && globals::game::isVR) {
		// Bind the saved request and cover together. Neither a later edit nor a new hold may inherit it.
		const std::scoped_lock lock(vrPostLoadCompositorHoldMutex, pendingVRRenderScaleRequestMutex);
		vrInitialSaveLoadHold = IsVRInitialLoadPresentationProtectionActive() &&
		                        static_cast<VRPostLoadCompositorHoldRoute>(vrPostLoadCompositorHoldRoute.load(std::memory_order_relaxed)) ==
		                            VRPostLoadCompositorHoldRoute::MainMenuLoad;
		const auto& profile = pendingVRRenderScaleRequest;
		if (vrInitialSaveLoadHold && profile && profile->pending && !profile->directMenuEdit &&
			profile->origin == VRUpscalingTransitionOrigin::CSMenu &&
			IsVRRenderScaleDesiredProfileActive(*profile, profile->method)) {
			vrStartupRenderScaleActivationEpoch.store(profile->transitionEpoch, std::memory_order_release);
		}
	}
	TraceVRRaceSexStartupSignal(a_newGame ? "notify-new-game" : "notify-post-load", true);
	if (a_newGame && ShouldEmitUpscalingDiagLogs())
		logger::debug(
			"[VRRenderScale] New-game startup diagnostics initialized (initialIntent={}).",
			BoolText(HasVRStartupRenderScaleIntent(*this)));
}

void Upscaling::RaceSexMenu_ChangeName::thunk(RE::RaceSexMenu* a_this, const char* a_name)
{
	func(a_this, a_name);
	g_vrStartupRaceSexNameFrame.store(
		globals::state ? std::max(globals::state->frameCount, 1u) : 0u,
		std::memory_order_release);
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRRenderScale][RaceSexTrace] source=change-name-hook frame={} hasName={}",
			globals::state ? std::max(globals::state->frameCount, 1u) : 0u,
			BoolText(a_name && *a_name));
	}
	TraceVRRaceSexStartupSignal("change-name-hook", true);
}

RE::UI_MESSAGE_RESULTS Upscaling::FaderMenuProcessMessageHook::thunk(
	RE::FaderMenu* a_menu,
	RE::UIMessage& a_message)
{
	globals::features::upscaling.ObserveVRFaderMessage(a_message);
	return func(a_menu, a_message);
}

void Upscaling::FaderMenuAdvanceMovieHook::thunk(
	RE::FaderMenu* a_menu,
	float a_interval,
	uint32_t a_currentTime)
{
	bool freezeAdvance = false;
	const uint32_t effectiveCurrentTime =
		globals::features::upscaling.ResolveVRLoadingFadeCurrentTime(
			a_currentTime,
			freezeAdvance);
	// FaderMenu uses both the interval and the absolute Scaleform CurrentTime.
	// Freeze both, then subtract the held duration from later absolute timestamps
	// so resuming cannot jump to the middle or end of the original fade curve.
	func(
		a_menu,
		freezeAdvance ? 0.0f : a_interval,
		effectiveCurrentTime);
}

struct VRMenuBridgeHigherCallHook
{
	static std::uintptr_t thunk(std::uintptr_t a_wrapperIdentity, uint8_t a_flag, uint32_t a_mode)
	{
		const auto invokeProduction = [&]() -> std::uintptr_t {
			VRMenuBridgeHigherCallContext nextContext{};
			VRMenuBridgeHigherCallContext filterContext{};
			if (TryMakeVRMenuBridgeHigherFilterContext(
					a_wrapperIdentity,
					a_flag,
					a_mode,
					filterContext) &&
				Upscaling::ShouldTraceVRMenuBridgeDrawOperation()) {
				nextContext = filterContext;
			}

			const auto previousContext = g_vrMenuBridgeHigherCallContext;
			if (previousContext.active == nextContext.active)
				return func(a_wrapperIdentity, a_flag, a_mode);

			g_vrMenuBridgeHigherCallContext = nextContext;
			auto restoreContext = ScopeExit([&]() {
				g_vrMenuBridgeHigherCallContext = previousContext;
			});
			return func(a_wrapperIdentity, a_flag, a_mode);
		};

		const bool presentationTrace = IsVRMenuPresentationTraceActive();
		if (!presentationTrace)
			return invokeProduction();

		const auto previousPresentationTraceContext = g_vrMenuPresentationTraceHigherCallContext;
		++g_vrMenuPresentationTraceHigherCallDepth;
		RecordVRMenuPresentationTraceAccumulatorHigherCall();
		g_vrMenuPresentationTraceHigherCallContext =
			CaptureVRMenuPresentationTraceHigherCallContext(a_wrapperIdentity, a_flag, a_mode);
		auto finishPresentationTrace = ScopeExit([&]() {
			g_vrMenuPresentationTraceHigherCallContext = previousPresentationTraceContext;
			if (g_vrMenuPresentationTraceHigherCallDepth != 0)
				--g_vrMenuPresentationTraceHigherCallDepth;
		});
		return invokeProduction();
	}

	static inline REL::Relocation<decltype(thunk)> func;
};

bool TryInstallVRMenuBridgeHigherCallHook()
{
	if (!globals::game::isVR)
		return true;

	static bool attempted = false;
	static bool installed = false;
	if (attempted)
		return installed;

	attempted = true;
	const auto callsite = REL::Offset(kVRMenuBridgeHigherCallsiteRva).address();
	if (std::memcmp(
			reinterpret_cast<const void*>(callsite),
			kVRMenuBridgeHigherCallExpectedBytes.data(),
			kVRMenuBridgeHigherCallExpectedBytes.size()) != 0) {
		logger::warn("[Upscaling] VR menu bridge higher call hook signature mismatch; menu bridge capture disabled.");
		g_vrMenuBridgeHigherCallHookInstalled.store(false, std::memory_order_release);
		return false;
	}

	stl::write_thunk_call<VRMenuBridgeHigherCallHook>(callsite);
	g_vrMenuBridgeHigherCallHookInstalled.store(true, std::memory_order_release);
	installed = true;
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRMenuTrace] Installed higher menu bridge hook at RVA 0x{:X}.",
			kVRMenuBridgeHigherCallsiteRva);
	}
	return true;
}

struct VRMenuBridgeDirectDrawHook
{
	static void thunk(
		ID3D11DeviceContext* a_context,
		UINT a_indexCount,
		UINT a_instanceCount,
		UINT a_startIndexLocation,
		INT a_baseVertexLocation,
		UINT a_startInstanceLocation)
	{
		const bool presentationTrace = IsVRMenuPresentationTraceActive();
		if (!presentationTrace && GetCurrentVRMenuBridgeHigherCallContext() == nullptr) {
			a_context->DrawIndexedInstanced(
				a_indexCount,
				a_instanceCount,
				a_startIndexLocation,
				a_baseVertexLocation,
				a_startInstanceLocation);
			return;
		}

		++g_vrMenuBridgeDirectDrawDepth;
		auto finishProductionScope = ScopeExit([&]() {
			if (g_vrMenuBridgeDirectDrawDepth != 0)
				--g_vrMenuBridgeDirectDrawDepth;
		});
		if (presentationTrace)
			++g_vrMenuPresentationTraceDirectDrawDepth;
		auto finishPresentationTrace = ScopeExit([&]() {
			if (presentationTrace && g_vrMenuPresentationTraceDirectDrawDepth != 0)
				--g_vrMenuPresentationTraceDirectDrawDepth;
		});
		if (presentationTrace) {
			const bool coverageAtEntry =
				IsVRMenuPresentationTraceD3DContextDrawCoverageComplete(a_context);
#ifdef DEVBENCH_BRIDGE_ENABLED
			Upscaling::InstallVRMenuPresentationTraceD3DHooks(a_context);
#endif
			const bool coverageAfterInstall =
				IsVRMenuPresentationTraceD3DContextDrawCoverageComplete(a_context);
			RecordVRMenuPresentationTraceAccumulatorDirectBridgeDraw(
				a_context,
				coverageAtEntry,
				coverageAfterInstall);
		}

		const char* candidateReason = "not-evaluated";
		const bool bridgeCandidate = Upscaling::ShouldTraceVRMenuBridgeDirectDrawCandidate(
			a_indexCount,
			a_instanceCount,
			a_startIndexLocation,
			a_baseVertexLocation,
			a_startInstanceLocation,
			&candidateReason);
		const char* bridgeOperationReason = bridgeCandidate ? "not-evaluated" : "candidate-inactive";
		const bool bridgeOperationActive =
			bridgeCandidate && Upscaling::ShouldTraceVRMenuBridgeDrawOperation(&bridgeOperationReason);
		const char* captureReason = "not-attempted";
		const bool captureAttempted = bridgeCandidate && bridgeOperationActive;
		const bool drawSuppressed = captureAttempted &&
		                            Upscaling::TraceVRMenuBridgeDrawOperation(
										a_context,
										a_indexCount,
										a_instanceCount,
										a_startIndexLocation,
										a_baseVertexLocation,
										a_startInstanceLocation,
										kVRMenuBridgeDirectDrawCallerRva,
										&captureReason);
		if (presentationTrace) {
			LogVRMenuPresentationTraceBridgeDecision(
				a_context,
				a_indexCount,
				a_instanceCount,
				a_startIndexLocation,
				a_baseVertexLocation,
				a_startInstanceLocation,
				kVRMenuBridgeDirectDrawCallerRva,
				bridgeCandidate,
				candidateReason,
				bridgeOperationActive,
				bridgeOperationReason,
				captureAttempted,
				drawSuppressed,
				captureReason);
		}
		if (presentationTrace)
			RecordVRMenuPresentationTraceAccumulatorDirectBridgeDrawOutcome(drawSuppressed);

		if (drawSuppressed) {
			return;
		}

		a_context->DrawIndexedInstanced(
			a_indexCount,
			a_instanceCount,
			a_startIndexLocation,
			a_baseVertexLocation,
			a_startInstanceLocation);
	}
};

bool TryInstallVRMenuBridgeDirectDrawHook()
{
	if (!globals::game::isVR)
		return true;

	static bool attempted = false;
	static bool installed = false;
	if (attempted)
		return installed;

	attempted = true;
	const auto callsite = REL::Offset(kVRMenuBridgeDirectDrawCallsiteRva).address();
	if (std::memcmp(
			reinterpret_cast<const void*>(callsite),
			kVRMenuBridgeDirectDrawExpectedBytes.data(),
			kVRMenuBridgeDirectDrawExpectedBytes.size()) != 0) {
		logger::warn("[Upscaling] VR menu bridge direct draw hook signature mismatch; menu bridge capture disabled.");
		g_vrMenuBridgeDirectDrawHookInstalled.store(false, std::memory_order_release);
		return false;
	}

	SKSE::GetTrampoline().write_call<6>(callsite, VRMenuBridgeDirectDrawHook::thunk);
	g_vrMenuBridgeDirectDrawHookInstalled.store(true, std::memory_order_release);
	installed = true;
	if (ShouldEmitUpscalingDiagLogs()) {
		logger::debug(
			"[VRMenuTrace] Installed direct menu bridge draw hook at RVA 0x{:X} (caller RVA 0x{:X}).",
			kVRMenuBridgeDirectDrawCallsiteRva,
			kVRMenuBridgeDirectDrawCallerRva);
	}
	return true;
}

uint32_t Upscaling::GetVRUpscalingApplyBlockReasonsForAPI() const
{
	if (!globals::game::isVR)
		return 0;

	const auto* state = globals::state;
	uint32_t reasons = 0;
	const bool raceSexMenuActive =
		IsRaceSexMenuContextActive(globals::game::ui) ||
		g_vrRaceSexMenuOpenFromEvent.load(std::memory_order_acquire);
	const bool raceSexStartupTailActive = IsVRRaceSexMenuPresentationTailActive(state);
	const bool worldFrameReady = HasCompletedVRWorldFrameAfterLatestLoad(state);
	const bool loadTransitionActive =
		IsLoadingMenuContextActive() ||
		IsVRLoadingPresentationContextActive(state) ||
		IsSaveLoadMutationContextActive(state) ||
		!worldFrameReady ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire);
	const bool terminalFSRReset =
		pendingFSRReset.load(std::memory_order_acquire) &&
		(fidelityFX.IsHostFSRStateQuarantined() ||
			IsSameTerminalFSRResourceRequest(*this));
	const bool relatchPending =
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		pendingDLSSReset.load(std::memory_order_acquire) ||
		(pendingFSRReset.load(std::memory_order_acquire) && !terminalFSRReset);
	const bool transitionPending =
		HasPendingVRUpscalingTransition() ||
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) != 0 ||
		HasUnresolvedVRFpsStabilizerSyncForCurrentLoad(*this);

	if (IsOpenCompositeUpscalingBlocked()) {
		reasons |= kVRUpscalingApplyBlockOpenComposite;
	}

	if (IsVRStartupNativeFallbackRestartRequired()) {
		reasons |= kVRUpscalingApplyBlockStartupNativeFallback;
	}

	if (raceSexMenuActive) {
		reasons |= kVRUpscalingApplyBlockRaceSexMenu;
	}

	if (raceSexStartupTailActive) {
		reasons |= kVRUpscalingApplyBlockRaceSexStartupTail;
	}

	if (loadTransitionActive) {
		reasons |= kVRUpscalingApplyBlockLoadingMenu;
	}

	if (relatchPending) {
		reasons |= kVRUpscalingApplyBlockRelatchPending;
	}

	if (transitionPending) {
		reasons |= kVRUpscalingApplyBlockTransitionPending;
	}

	return reasons;
}

uint64_t Upscaling::CanBufferVRFpsStabilizerAPITransitionProfile(uint32_t a_blockReasons)
{
	if (!globals::game::isVR ||
		!IsVRFpsStabilizerSyncActive()) {
		return 0;
	}

	constexpr uint32_t unbufferableBlockers =
		kVRUpscalingApplyBlockOpenComposite |
		kVRUpscalingApplyBlockRaceSexMenu |
		kVRUpscalingApplyBlockRaceSexStartupTail;
	if ((a_blockReasons & unbufferableBlockers) != 0)
		return 0;

	const auto* state = globals::state;
	// Initial process/save load reconciliation retains the stricter startup
	// ownership path. This exception exists only after a world has already been
	// presented and Skyrim physically owns LoadingMenu for an in-game handoff.
	if (!state ||
		IsBeforeFirstCompletedVRWorldFrame(state) ||
		IsVRInitialLoadPresentationProtectionActive()) {
		return 0;
	}

	const uint32_t currentFrame = std::max(state->frameCount, 1u);
	const uint64_t currentTickMs = ::GetTickCount64();
	{
		std::scoped_lock admissionLock(
			g_vrLoadingTransitionSerialMutex,
			vrFpsStabilizerAPIProfileAdmissionMutex);
		const uint64_t currentLoadingSerial =
			g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
		if (vrFpsStabilizerAPIProfileAdmissionFrame != 0) {
			if (vrFpsStabilizerAPIProfileAdmissionSerial != 0 &&
				vrFpsStabilizerAPIProfileAdmissionSerial == currentLoadingSerial &&
				currentFrame >= vrFpsStabilizerAPIProfileAdmissionFrame &&
				currentFrame - vrFpsStabilizerAPIProfileAdmissionFrame <= 1u &&
				vrFpsStabilizerAPIProfileAdmissionTickMs != 0 &&
				currentTickMs >= vrFpsStabilizerAPIProfileAdmissionTickMs &&
				currentTickMs - vrFpsStabilizerAPIProfileAdmissionTickMs <=
					kVRFpsStabilizerAPIAdmissionMaxMilliseconds) {
				// LoadingMenu close can legitimately add relatch-pending between the
				// preflight and the synchronous atomic setter. The already-issued,
				// same-door token remains authoritative for that one-frame race; the
				// renderer mutation is still deferred by the immutable request path.
				return vrFpsStabilizerAPIProfileAdmissionSerial;
			}
			vrFpsStabilizerAPIProfileAdmissionFrame = 0;
			vrFpsStabilizerAPIProfileAdmissionSerial = 0;
			vrFpsStabilizerAPIProfileAdmissionTickMs = 0;
		}
	}

	constexpr uint32_t softDoorHandoffBlockers =
		kVRUpscalingApplyBlockLoadingMenu |
		kVRUpscalingApplyBlockTransitionPending;
	if ((a_blockReasons & ~softDoorHandoffBlockers) != 0)
		return 0;

	if (!IsVRFpsStabilizerDoorHandoffPending(*this))
		return 0;

	if (!IsLoadingMenuPhysicallyOpen())
		return 0;

	// Serial selection and token publication are one transaction. Neither an
	// event-driven open/close nor another API caller can change the door identity
	// between these operations.
	const std::scoped_lock handoffLock(g_vrStabilizerSyncHandoffMutex);
	std::scoped_lock admissionLock(
		g_vrLoadingTransitionSerialMutex,
		vrFpsStabilizerAPIProfileAdmissionMutex);
	uint64_t loadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	if (!g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed)) {
		if (g_vrLoadingTransitionPhysicalClosePending.load(std::memory_order_acquire)) {
			// The close event has fired but Skyrim's physical menu mirrors still
			// report open. This is the old door's trailing level, not a new edge.
			return 0;
		}
		// Support the opposite listener order: Stabilizer may query before CSX
		// receives the real LoadingMenu open event. A physically observed close
		// must have occurred since the previous event before this can manufacture
		// an edge, preventing a post-close lag from opening a phantom serial.
		// The player pointer may already expose the destination in this ordering;
		// prefer the last fully resolved cell as the source identity.
		CaptureVRLoadingTransitionSourceCell();
		loadingSerial = loadingSerial == std::numeric_limits<uint64_t>::max() ?
		                    1u :
		                    loadingSerial + 1u;
		g_vrLoadingTransitionSerial.store(loadingSerial, std::memory_order_relaxed);
		g_vrLoadingTransitionSerialOpen.store(true, std::memory_order_release);
	}
	if (loadingSerial == 0)
		return 0;

	// The preflight and atomic setter are synchronous in current Stabilizer
	// builds, but keep one frame/one second of tolerance for the close event and
	// carry this exact serial through immutable request publication.
	vrFpsStabilizerAPIProfileAdmissionFrame = currentFrame;
	vrFpsStabilizerAPIProfileAdmissionSerial = loadingSerial;
	vrFpsStabilizerAPIProfileAdmissionTickMs = currentTickMs;
	return loadingSerial;
}

bool Upscaling::ConsumeVRFpsStabilizerAPITransitionProfileAdmission(
	uint64_t a_loadingSerial)
{
	if (a_loadingSerial == 0 || !globals::state)
		return false;

	const uint32_t currentFrame = std::max(globals::state->frameCount, 1u);
	const uint64_t currentTickMs = ::GetTickCount64();
	std::scoped_lock admissionLock(
		g_vrLoadingTransitionSerialMutex,
		vrFpsStabilizerAPIProfileAdmissionMutex);
	const uint64_t currentLoadingSerial =
		g_vrLoadingTransitionSerial.load(std::memory_order_relaxed);
	const bool valid =
		vrFpsStabilizerAPIProfileAdmissionSerial == a_loadingSerial &&
		a_loadingSerial == currentLoadingSerial &&
		vrFpsStabilizerAPIProfileAdmissionFrame != 0 &&
		currentFrame >= vrFpsStabilizerAPIProfileAdmissionFrame &&
		currentFrame - vrFpsStabilizerAPIProfileAdmissionFrame <= 1u &&
		vrFpsStabilizerAPIProfileAdmissionTickMs != 0 &&
		currentTickMs >= vrFpsStabilizerAPIProfileAdmissionTickMs &&
		currentTickMs - vrFpsStabilizerAPIProfileAdmissionTickMs <=
			kVRFpsStabilizerAPIAdmissionMaxMilliseconds;
	if (vrFpsStabilizerAPIProfileAdmissionSerial == a_loadingSerial) {
		vrFpsStabilizerAPIProfileAdmissionFrame = 0;
		vrFpsStabilizerAPIProfileAdmissionSerial = 0;
		vrFpsStabilizerAPIProfileAdmissionTickMs = 0;
	}
	return valid;
}

void Upscaling::ClearVRFpsStabilizerAPITransitionProfileAdmission(
	uint64_t a_expectedLoadingSerial)
{
	if (a_expectedLoadingSerial == 0)
		return;

	std::scoped_lock admissionLock(vrFpsStabilizerAPIProfileAdmissionMutex);
	if (vrFpsStabilizerAPIProfileAdmissionSerial != a_expectedLoadingSerial) {
		return;
	}
	vrFpsStabilizerAPIProfileAdmissionFrame = 0;
	vrFpsStabilizerAPIProfileAdmissionSerial = 0;
	vrFpsStabilizerAPIProfileAdmissionTickMs = 0;
}

void Upscaling::ClearAllVRFpsStabilizerAPITransitionProfileAdmissions()
{
	std::scoped_lock admissionLock(vrFpsStabilizerAPIProfileAdmissionMutex);
	vrFpsStabilizerAPIProfileAdmissionFrame = 0;
	vrFpsStabilizerAPIProfileAdmissionSerial = 0;
	vrFpsStabilizerAPIProfileAdmissionTickMs = 0;
}

bool Upscaling::IsVRFpsStabilizerAPITransitionProfileAllowed(
	UpscaleMethod a_targetMethod,
	bool a_renderScaleModeEnabled,
	uint32_t a_qualityMode,
	uint32_t a_dlssPreset,
	uint64_t a_bufferedStabilizerDoorHandoffSerial) const
{
	if (!IsNeuralRenderingUpscalingProfileAllowed(a_targetMethod, a_qualityMode, a_renderScaleModeEnabled))
		return false;
	if (!IsVRFpsStabilizerSyncActive())
		return true;

	const auto& profiles = GetVRFpsStabilizerSessionConfig();
	const bool currentInterior = Util::IsInterior();
	const auto& currentProfile = currentInterior ? profiles.interior : profiles.exterior;
	const auto& oppositeProfile = currentInterior ? profiles.exterior : profiles.interior;
	const auto requestedRenderScale = VRRenderScaleModePolicy::Resolve(
		IsRenderScaleMethodEligible(a_targetMethod),
		IsRenderScaleQualityMode(a_qualityMode), a_renderScaleModeEnabled);
	const auto matchesProfile = [&](const VRFpsStabilizerProfile& a_profile) {
		if (!a_profile.HasAnyUpscalingSetting())
			return false;
		const auto target = ResolveVRFpsStabilizerTransitionTarget(*this, a_profile);
		return MatchesVRFpsStabilizerTransitionTarget(
			a_targetMethod,
			requestedRenderScale.enabled,
			a_qualityMode,
			a_dlssPreset,
			target);
	};

	if (a_bufferedStabilizerDoorHandoffSerial != 0) {
		// Either cell profile can be the destination during the owned handoff.
		// PostLoadSync corrects stale requests before renderer mutation.
		if (!currentProfile.HasAnyUpscalingSetting() && !oppositeProfile.HasAnyUpscalingSetting())
			return true;
		return matchesProfile(currentProfile) || matchesProfile(oppositeProfile);
	}

	// Live reloads and delayed retries can target the cell the player already
	// occupies. The caller's safety gate still owns renderer admission.
	if (matchesProfile(currentProfile))
		return true;
	if (!oppositeProfile.HasAnyUpscalingSetting())
		return true;
	return matchesProfile(oppositeProfile);
}

bool Upscaling::IsVRUpscalingTransitionProfileNoOp(
	UpscaleMethod a_targetMethod,
	bool a_renderScaleModeEnabled,
	uint32_t a_qualityMode,
	uint32_t a_dlssPreset) const
{
	if (!globals::game::isVR)
		return false;

	const uint32_t qualityMode = std::min(a_qualityMode, kQualityModeMaxIndex);
	const auto targetRenderScale = VRRenderScaleModePolicy::Resolve(
		IsRenderScaleMethodEligible(a_targetMethod),
		IsRenderScaleQualityMode(qualityMode), a_renderScaleModeEnabled);
	const bool targetRenderScaleMode = targetRenderScale.enabled;
	const bool settingsMatch =
		GetConfiguredUpscaleMethodForTransition() == a_targetMethod &&
		GetEffectiveUpscalingQualityMode() == qualityMode &&
		GetVRRenderScaleModePreference() == targetRenderScale.preference &&
		IsRenderScaleModeRequested() == targetRenderScaleMode &&
		GetPerfModeRequested() == targetRenderScaleMode &&
		(a_targetMethod != UpscaleMethod::kDLSS ||
			GetEffectiveDLSSPreset() == ClampDLSSPresetUInt(a_dlssPreset));
	if (!settingsMatch)
		return false;

	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const bool controllerSettled =
		controller.state == VRRenderScaleTransitionState::Idle ||
		controller.state == VRRenderScaleTransitionState::Active;
	if (!controllerSettled ||
		HasPendingVRUpscalingTransition() ||
		pendingPerfModeRenderTargetRecreate.load(std::memory_order_acquire) ||
		perfModeRenderTargetRecreateInProgress.load(std::memory_order_acquire) ||
		postLoadRuntimeResetPending.load(std::memory_order_acquire) ||
		HasPendingVRVendorRuntimeReset(*this, a_targetMethod) ||
		perfMode.HasRestartRequiredChange() ||
		IsVRRenderScaleModeLatched() != targetRenderScaleMode) {
		return false;
	}

	return !targetRenderScaleMode ||
	       IsVRRenderScalePhysicalContractConverged(a_targetMethod, qualityMode);
}

void Upscaling::QueueVRFpsStabilizerLoadSync(
	VRVendorRelatchPolicy::LoadingMenuClose a_close, std::optional<uint64_t> a_discoveryEdge)
{
	const bool syncActive = IsVRFpsStabilizerSyncActive();
	std::unique_lock holdLock(vrPostLoadCompositorHoldMutex, std::defer_lock);
	// Inactive sync can retire the hold, whose lock order is hold -> serial.
	if (!syncActive)
		holdLock.lock();
	std::unique_lock serialLock(g_vrLoadingTransitionSerialMutex);
	const auto current = GetVRFpsStabilizerSyncOwnerLocked();
	const bool loadingOpen = g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed);
	const uint32_t frame = std::max(a_close.frame, 1u);
	if (a_discoveryEdge) {
		if (!VRVendorRelatchPolicy::MatchesStabilizerSyncDiscovery(
				a_close, *a_discoveryEdge, current.close, current.edge, loadingOpen)) {
			return;
		}
	} else if (!a_close.Matches(current.close.serial, current.close.frame, loadingOpen)) {
		return;
	}

	if (syncActive &&
		(GetVRFpsStabilizerSyncOutcomeLocked(current) ||
			(g_vrPendingStabilizerSyncOwner &&
				VRVendorRelatchPolicy::MatchesStabilizerSyncDiscovery(
					g_vrPendingStabilizerSyncOwner->close, g_vrPendingStabilizerSyncOwner->edge,
					current.close, current.edge, false)))) {
		return;
	}

	if (!syncActive) {
		ClearVRFpsStabilizerPendingSyncLocked(*this);
		if (vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_relaxed) == current.close.serial) {
			vrPostLoadCompositorHoldAwaitingSyncEpoch.store(0, std::memory_order_release);
			if (IsVRInitialLoadPresentationProtectionActive() &&
				!IsVRPostLoadCompositorHoldActive()) {
				ResetVRPostLoadPresentationProtectionLocked();
			}
		}
		return;
	}

	g_vrPendingStabilizerSyncOwner = current;
	pendingVRFpsStabilizerSyncFrame.store(frame, std::memory_order_release);
	serialLock.unlock();
	logger::debug("[Upscaling] VR FPS Stabilizer Sync queued after save-load menu close at frame {}.", frame);
}

void Upscaling::ApplyPendingVRFpsStabilizerLoadSync()
{
	if (pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire) == 0)
		return;

	std::optional<VRVendorRelatchPolicy::StabilizerSyncOwner> queued;
	{
		const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
		queued = g_vrPendingStabilizerSyncOwner;
		if (!queued)
			return;
		const auto current = GetVRFpsStabilizerSyncOwnerLocked();
		if (!VRVendorRelatchPolicy::MatchesStabilizerSyncDiscovery(
				queued->close, queued->edge, current.close, current.edge,
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))) {
			ClearVRFpsStabilizerPendingSyncLocked(*this);
			return;
		}
	}

	const bool syncActive = IsVRFpsStabilizerSyncActive();
	const auto ready = syncActive ? GetReadyVRFpsStabilizerSyncOwner(globals::state) : queued;
	if (!ready)
		return;

	// The handoff also owns profile application, which can acquire the serial
	// and hold mutexes internally. The initial claim keeps their hold -> serial order.
	const std::scoped_lock handoffLock(g_vrStabilizerSyncHandoffMutex);
	uint64_t postLoadCompositorHoldSyncEpoch = 0;
	{
		const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
		const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
		if (!g_vrPendingStabilizerSyncOwner ||
			!VRVendorRelatchPolicy::CanClaimStabilizerSync(
				*queued, *ready, *g_vrPendingStabilizerSyncOwner, GetVRFpsStabilizerSyncOwnerLocked(),
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))) {
			return;
		}

		const bool ownsHold =
			vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_relaxed) == queued->close.serial;
		if (!syncActive) {
			ClearVRFpsStabilizerPendingSyncLocked(*this);
			if (ownsHold) {
				vrPostLoadCompositorHoldAwaitingSyncEpoch.store(0, std::memory_order_release);
				if (IsVRInitialLoadPresentationProtectionActive() &&
					!IsVRPostLoadCompositorHoldActive()) {
					ResetVRPostLoadPresentationProtectionLocked();
				}
			}
			return;
		}

		// Keep the exact request pending while its profile handoff is in progress.
		const uint64_t awaiting =
			vrPostLoadCompositorHoldAwaitingSyncEpoch.load(std::memory_order_relaxed);
		if (ownsHold && IsVRInitialLoadPresentationProtectionActive() &&
			awaiting == vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed)) {
			postLoadCompositorHoldSyncEpoch = awaiting;
		}
	}

	using VRVendorRelatchPolicy::StabilizerSyncOutcome;
	const auto finishSync = [&](StabilizerSyncOutcome a_outcome, uint64_t a_publishedEpoch = 0) {
		uint64_t activationEpoch = 0;
		if (a_outcome == StabilizerSyncOutcome::Resolved) {
			const std::scoped_lock requestLock(pendingVRRenderScaleRequestMutex);
			const auto& profile = pendingVRRenderScaleRequest;
			if (profile && IsVRRenderScaleDesiredProfileActive(*profile, profile->method) &&
				((profile->origin == VRUpscalingTransitionOrigin::PostLoadSync && profile->transitionEpoch == a_publishedEpoch) ||
					(IsBufferedVRFpsStabilizerDoorHandoff(*profile) && profile->stabilizerDoorHandoffSerial == queued->close.serial))) {
				activationEpoch = profile->transitionEpoch;
			}
		}

		const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
		const std::scoped_lock serialLock(g_vrLoadingTransitionSerialMutex);
		const auto current = GetVRFpsStabilizerSyncOwnerLocked();
		if (!VRVendorRelatchPolicy::MatchesStabilizerSyncDiscovery(
				queued->close, queued->edge, current.close, current.edge,
				g_vrLoadingTransitionSerialOpen.load(std::memory_order_relaxed))) {
			return false;
		}
		if (g_vrPendingStabilizerSyncOwner) {
			if (!VRVendorRelatchPolicy::CanClaimStabilizerSync(
					*queued, *ready, *g_vrPendingStabilizerSyncOwner, current, false)) {
				return false;
			}
		} else if (a_outcome != StabilizerSyncOutcome::Refused) {
			// A blocker may have already discarded the slot while rejecting.
			return false;
		}

		// Transfer early admission only after the destination and current loading edge agree.
		if (activationEpoch && vrInitialSaveLoadHold && IsVRPostLoadCompositorHoldOwnedByLoadingSerial(queued->close.serial))
			vrStartupRenderScaleActivationEpoch.store(activationEpoch, std::memory_order_release);
		g_vrStabilizerSyncCompletion = VRStabilizerSyncCompletion{ *queued, a_outcome };
		if (a_outcome == StabilizerSyncOutcome::Resolved)
			vrFpsStabilizerSyncResolvedFrame.store(std::max(queued->close.frame, 1u), std::memory_order_release);
		ClearVRFpsStabilizerPendingSyncLocked(*this);
		if (postLoadCompositorHoldSyncEpoch != 0 &&
			postLoadCompositorHoldSyncEpoch == vrPostLoadCompositorHoldAwaitingSyncEpoch.load(std::memory_order_relaxed) &&
			postLoadCompositorHoldSyncEpoch == vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed) &&
			queued->close.serial == vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_relaxed)) {
			// On refusal the normal hold policy may now fall back without an
			// awaiting-sync keepalive. Only successful sync arms a new hold.
			vrPostLoadCompositorHoldAwaitingSyncEpoch.store(0, std::memory_order_release);
		} else {
			postLoadCompositorHoldSyncEpoch = 0;
		}
		return true;
	};

	const auto retireHoldIfOwned = [&]() {
		if (postLoadCompositorHoldSyncEpoch == 0)
			return;
		const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
		if (postLoadCompositorHoldSyncEpoch == vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed) &&
			queued->close.serial == vrPostLoadCompositorHoldLoadingSerial.load(std::memory_order_relaxed)) {
			ResetVRPostLoadPresentationProtectionLocked();
		}
	};
	const auto& profiles = GetVRFpsStabilizerSessionConfig();
	const bool loadedInterior = Util::IsInterior();
	const auto& profile = loadedInterior ? profiles.interior : profiles.exterior;
	const char* profileName = loadedInterior ? "Interior" : "Exterior";
	if (!profile.HasAnyUpscalingSetting()) {
		if (finishSync(VRVendorRelatchPolicy::SelectStabilizerSyncOutcome(false, false, false)))
			retireHoldIfOwned();
		logger::warn("[Upscaling] VR FPS Stabilizer Sync found no {} upscaling profile in {}.", profileName, profiles.path.string());
		return;
	}

	const auto currentMethod = GetConfiguredUpscaleMethodForTransition();
	const auto target = ResolveVRFpsStabilizerTransitionTarget(*this, profile);

	// API profile admission compares executable modes. The local load sync
	// additionally reconciles the preference retained while native AA is active.
	const auto matchesProfile = [&]() {
		const bool settingsProfileMatches =
			GetVRRenderScaleModePreference() == target.renderScaleModePreference &&
			MatchesVRFpsStabilizerTransitionTarget(
				GetConfiguredUpscaleMethodForTransition(),
				IsRenderScaleModeRequested(),
				GetEffectiveUpscalingQualityMode(),
				GetEffectiveDLSSPreset(),
				target);
		const bool controllerProfileMatches = HasCurrentVRRenderScaleControllerTarget(
			GetVRRenderScaleTransitionSnapshot(),
			target.method,
			target.renderScaleMode,
			target.qualityMode,
			target.dlssPreset,
			std::nullopt);
		return !VRVendorRelatchPolicy::ShouldPublishStabilizerDestinationProfile(
			settingsProfileMatches,
			controllerProfileMatches);
	};
	const auto armPostLoadCompositorHoldIfEligible = [&]() {
		if (postLoadCompositorHoldSyncEpoch == 0)
			return;
		if (!IsVendorUpscalingMethod(target.method)) {
			retireHoldIfOwned();
		} else {
			ArmVRPostLoadCompositorHold(
				false, false, VRPostLoadCompositorHoldRoute::None,
				queued->close.serial, postLoadCompositorHoldSyncEpoch);
		}
	};

	if (matchesProfile()) {
		if (!finishSync(StabilizerSyncOutcome::Resolved))
			return;
		RememberVRResolvedWorldCell();
		armPostLoadCompositorHoldIfEligible();
		logger::debug(
			"[Upscaling] VR FPS Stabilizer Sync: {} profile already matched after save-load (method={}, quality={}, dlssProfile={}, renderScale={}).",
			profileName,
			magic_enum::enum_name(target.method),
			target.qualityMode,
			target.dlssPreset,
			BoolText(target.renderScaleModePreference));
		return;
	}

	logger::debug(
		"[Upscaling] VR FPS Stabilizer Sync applying {} profile from {}: method {} -> {}, quality {} -> {}, dlssProfile {} -> {}, renderScale {} -> {}.",
		profileName,
		profiles.path.string(),
		magic_enum::enum_name(currentMethod),
		magic_enum::enum_name(target.method),
		GetEffectiveUpscalingQualityMode(),
		target.qualityMode,
		GetEffectiveDLSSPreset(),
		target.dlssPreset,
		BoolText(GetVRRenderScaleModePreference()),
		BoolText(target.renderScaleModePreference));
	const auto result = ApplyCSMenuUpscalingTransition(
		target.method,
		target.renderScaleModePreference,
		target.qualityMode,
		target.dlssPreset,
		"VR FPS Stabilizer save-load sync",
		VRUpscalingTransitionOrigin::PostLoadSync);
	const bool acceptedHandoff =
		result.disposition == UpscalingTransitionApplyDisposition::AppliedSynchronously ||
		((result.disposition == UpscalingTransitionApplyDisposition::Queued ||
			 result.disposition == UpscalingTransitionApplyDisposition::Deferred ||
			 result.disposition == UpscalingTransitionApplyDisposition::Coalesced) &&
			result.requestID != 0 && result.transitionEpoch != 0);
	const auto outcome = VRVendorRelatchPolicy::SelectStabilizerSyncOutcome(
		true, result.disposition == UpscalingTransitionApplyDisposition::NoChange && matchesProfile(), acceptedHandoff);
	if (!finishSync(outcome, result.transitionEpoch))
		return;
	if (outcome == StabilizerSyncOutcome::Refused) {
		logger::warn(
			"[Upscaling] VR FPS Stabilizer Sync could not apply {} profile for loading serial {}: {} ({}).",
			profileName,
			queued->close.serial,
			magic_enum::enum_name(result.disposition),
			magic_enum::enum_name(result.rejection));
		return;
	}
	RememberVRResolvedWorldCell();
	armPostLoadCompositorHoldIfEligible();
}

void Upscaling::MenuManagerDrawInterfaceStartHook::thunk(int64_t a1)
{
	auto& upscaling = globals::features::upscaling;
	upscaling.PostDisplay();
	// VR interface texture production is not the headset scene-output boundary.
	if (!globals::game::isVR)
		upscaling.ApplyMainFinalLdrNeuralStereo();
	upscaling.BeginVRMenuDrawInterface();
	const bool presentationTrace = IsVRMenuPresentationTraceActive();
	const uint32_t presentationTraceSession = presentationTrace ?
	                                              g_vrMenuPresentationTraceSession.load(std::memory_order_acquire) :
	                                              0u;
	const bool producerTrace = presentationTrace && g_vrMenuPresentationTraceDrawInterfaceDepth == 0;
	if (presentationTrace) {
		++g_vrMenuPresentationTraceDrawInterfaceDepth;
		if (producerTrace) {
			BeginVRMenuPresentationTraceProducerPass(
				presentationTraceSession,
				g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire));
		}
		g_vrMenuPresentationTraceCounters.drawInterfaceBegins.fetch_add(1, std::memory_order_acq_rel);
		LogVRMenuPresentationTraceLazy(
			"draw-interface-begin",
			[&]() {
				const uint32_t menuMask = g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
				return std::format(
					"argument=0x{:X} menus=\"{}\" {} {}",
					a1,
					DescribeVRMenuPresentationTraceMenuMask(menuMask),
					GetVRMenuPresentationTraceScopeDescription(),
					DescribeVRMenuPresentationTraceOutputs(globals::d3d::context));
			});
	}
	{
		auto finishPresentationTrace = ScopeExit([&]() {
			if (!presentationTrace)
				return;
			if (producerTrace)
				FlushVRMenuPresentationTraceProducerPass("draw-interface-end");
			if (IsVRMenuPresentationTraceActive() &&
				g_vrMenuPresentationTraceSession.load(std::memory_order_acquire) == presentationTraceSession) {
				g_vrMenuPresentationTraceCounters.drawInterfaceEnds.fetch_add(1, std::memory_order_acq_rel);
				LogVRMenuPresentationTraceLazy(
					"draw-interface-end",
					[&]() {
						const uint32_t menuMask = g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
						return std::format(
							"argument=0x{:X} menus=\"{}\" {} {}",
							a1,
							DescribeVRMenuPresentationTraceMenuMask(menuMask),
							GetVRMenuPresentationTraceScopeDescription(),
							DescribeVRMenuPresentationTraceOutputs(globals::d3d::context));
					});
			}
			if (g_vrMenuPresentationTraceDrawInterfaceDepth != 0)
				--g_vrMenuPresentationTraceDrawInterfaceDepth;
		});
		auto finishProductionMenuPass = ScopeExit([&]() {
			upscaling.EndVRMenuDrawInterface();
		});
		func(a1);
	}
	if (globals::game::isVR && upscaling.IsVRRenderScaleModeLatched() && IsKnownGameMenuContextActive()) {
		const bool observedProjectedMenu = IsCurrentRenderTargetVRObservedMenuPresentationSeedTexture();
		if (observedProjectedMenu) {
			ExtendVRObservedProjectedMenuTail();
			ExtendVRMenuPresentationTail(kVRObservedMenuPresentationTailFrames);
			ExtendVRMenuBridgeTraceTail(kVRObservedMenuPresentationTailFrames);
		} else if (IsVRObservedProjectedMenuTailActive(globals::state) &&
				   IsCurrentRenderTargetVRObservedMenuPresentationFollowTexture()) {
			ExtendVRMenuPresentationTail(kVRObservedMenuPresentationTailFrames);
			ExtendVRMenuBridgeTraceTail(kVRObservedMenuPresentationTailFrames);
		}
	}
}
