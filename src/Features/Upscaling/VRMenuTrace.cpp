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
#include "Features/Upscaling/Detail/VRMenuTrace.h"
#include "Features/Upscaling/Detail/VRMenuComposition.h"
#include "Features/Upscaling/VRMenuNames.h"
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
	namespace
	{
		// Keep the retained-record counter bounded without dropping required evidence.
		// Keep this disabled for performance captures: once installed, the high-frequency
		// D3D detours retain call overhead even when the runtime diagnostic state is idle.
		// Enable only for dedicated menu-presentation forensic builds, then rebuild and restart.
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

		struct VRMenuBridgeHigherCallContext
		{
			bool active = false;
		};
		thread_local VRMenuBridgeHigherCallContext g_vrMenuBridgeHigherCallContext;
		thread_local uint32_t g_vrMenuBridgeDirectDrawDepth = 0;
		std::atomic_bool g_vrMenuBridgeHigherCallHookInstalled{ false };
		std::atomic_bool g_vrMenuBridgeDirectDrawHookInstalled{ false };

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

	}
	const VRMenuBridgeHigherCallContext* GetCurrentVRMenuBridgeHigherCallContext()
	{
		return g_vrMenuBridgeHigherCallContext.active ? &g_vrMenuBridgeHigherCallContext : nullptr;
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

	struct VRMenuPresentationTraceResourceInfo
	{
		std::uintptr_t identity = 0;
		int renderTargetIndex = -1;
		int depthStencilIndex = -1;
		bool textureCopy = false;
		D3D11_TEXTURE2D_DESC desc{};
		bool hasTextureDesc = false;
	};

	VRMenuPresentationTraceResourceInfo ResolveVRMenuPresentationTraceResource(ID3D11Resource* a_resource)
	{
		VRMenuPresentationTraceResourceInfo info{};
		if (!a_resource)
			return info;

		info.identity = GetCOMIdentityAddress(a_resource);
		info.hasTextureDesc = TryGetTexture2DDesc(a_resource, info.desc);
		auto* renderer = globals::game::renderer;
		if (!renderer)
			return info;

		winrt::com_ptr<ID3D11Texture2D> texture;
		if (FAILED(a_resource->QueryInterface(IID_PPV_ARGS(texture.put()))) || !texture)
			return info;

		const auto& renderTargets = renderer->GetRuntimeData().renderTargets;
		for (int targetIndex = 0; targetIndex < Util::GetRenderTargetCount(); ++targetIndex) {
			const auto& target = renderTargets[targetIndex];
			if (REX::W32::AsReal(target.texture) == texture.get() || REX::W32::AsReal(target.textureCopy) == texture.get()) {
				info.renderTargetIndex = targetIndex;
				info.textureCopy = REX::W32::AsReal(target.textureCopy) == texture.get();
				return info;
			}
		}

		const auto& depthStencils = renderer->GetDepthStencilData().depthStencils;
		for (int depthIndex = 0; depthIndex < Util::GetDepthStencilCount(); ++depthIndex) {
			if (REX::W32::AsReal(depthStencils[depthIndex].texture) == texture.get()) {
				info.depthStencilIndex = depthIndex;
				return info;
			}
		}

		return info;
	}

	std::string GetVRMenuPresentationTraceRenderTargetName(int a_targetIndex)
	{
		if (globals::game::isVR && a_targetIndex == RE::RENDER_TARGETS::kVR_FRAMEBUFFER)
			return "kVR_FRAMEBUFFER";

		const auto name = magic_enum::enum_name(static_cast<RE::RENDER_TARGETS::RENDER_TARGET>(a_targetIndex));
		return name.empty() ? std::format("rt#{}", a_targetIndex) : std::string(name);
	}

	std::string GetVRMenuPresentationTraceDepthTargetName(int a_depthIndex)
	{
		const auto name = magic_enum::enum_name(
			static_cast<RE::RENDER_TARGETS_DEPTHSTENCIL::RENDER_TARGET_DEPTHSTENCIL>(a_depthIndex));
		return name.empty() ? std::format("depth#{}", a_depthIndex) : std::string(name);
	}

	uint32_t GetVRMenuPresentationTraceFrame()
	{
		const auto* state = globals::state;
		return state ? std::max(state->frameCount, 1u) : 0u;
	}

	static_assert(std::size(kSkyrimPresentationMenuNames) + 5u <= 32u);
	constexpr uint32_t kVRMenuPresentationTraceMapBit = 1u << std::size(kSkyrimPresentationMenuNames);
	constexpr uint32_t kVRMenuPresentationTraceMainBit = kVRMenuPresentationTraceMapBit << 1u;
	constexpr uint32_t kVRMenuPresentationTraceLoadingBit = kVRMenuPresentationTraceMainBit << 1u;
	constexpr uint32_t kVRMenuPresentationTraceRaceSexPreRollBit = kVRMenuPresentationTraceLoadingBit << 1u;
	constexpr uint32_t kVRMenuPresentationTraceActivationPromptBit = kVRMenuPresentationTraceRaceSexPreRollBit << 1u;

	uint32_t GetVRMenuPresentationTraceMenuBit(std::string_view a_menuName)
	{
		for (uint32_t index = 0; index < std::size(kSkyrimPresentationMenuNames); ++index) {
			if (a_menuName == kSkyrimPresentationMenuNames[index])
				return 1u << index;
		}

		if (a_menuName == RE::MapMenu::MENU_NAME)
			return kVRMenuPresentationTraceMapBit;
		if (a_menuName == RE::MainMenu::MENU_NAME)
			return kVRMenuPresentationTraceMainBit;
		if (a_menuName == RE::LoadingMenu::MENU_NAME)
			return kVRMenuPresentationTraceLoadingBit;
		if (a_menuName == kVRActivationPromptMenuName)
			return kVRMenuPresentationTraceActivationPromptBit;
		return 0;
	}

	uint32_t ReadVRMenuPresentationTraceMenuMask()
	{
		uint32_t mask = 0;
		auto* ui = globals::game::ui;
		if (ui) {
			for (uint32_t index = 0; index < std::size(kSkyrimPresentationMenuNames); ++index) {
				if (ui->IsMenuOpen(kSkyrimPresentationMenuNames[index]))
					mask |= 1u << index;
			}
			if (ui->IsMenuOpen(RE::MapMenu::MENU_NAME))
				mask |= kVRMenuPresentationTraceMapBit;
			if (ui->IsMenuOpen(RE::MainMenu::MENU_NAME))
				mask |= kVRMenuPresentationTraceMainBit;
			if (ui->IsMenuOpen(RE::LoadingMenu::MENU_NAME))
				mask |= kVRMenuPresentationTraceLoadingBit;
		}

		const auto* state = globals::state;
		if (IsMapMenuContextActive()) {
			mask |= kVRMenuPresentationTraceMapBit;
		}
		if (state && state->isMainMenuOpen)
			mask |= kVRMenuPresentationTraceMainBit;
		if ((state && state->isLoadingMenuOpen) ||
			IsVRLoadingMenuEventOpen()) {
			mask |= kVRMenuPresentationTraceLoadingBit;
		}
		if (IsVRRaceSexMenuEventOpen())
			mask |= GetVRMenuPresentationTraceMenuBit(RE::RaceSexMenu::MENU_NAME);
		if (g_vrMenuPresentationTraceRaceSexPreRollActive.load(std::memory_order_acquire))
			mask |= kVRMenuPresentationTraceRaceSexPreRollBit;
		if (IsVRActivationPromptContextActive())
			mask |= kVRMenuPresentationTraceActivationPromptBit;
		return mask;
	}

	std::string DescribeVRMenuPresentationTraceMenuMask(uint32_t a_mask)
	{
		std::string description;
		auto append = [&](std::string_view a_name) {
			if (!description.empty())
				description += '|';
			description += a_name;
		};
		for (uint32_t index = 0; index < std::size(kSkyrimPresentationMenuNames); ++index) {
			if ((a_mask & (1u << index)) != 0)
				append(kSkyrimPresentationMenuNames[index]);
		}
		if ((a_mask & kVRMenuPresentationTraceMapBit) != 0)
			append(RE::MapMenu::MENU_NAME);
		if ((a_mask & kVRMenuPresentationTraceMainBit) != 0)
			append(RE::MainMenu::MENU_NAME);
		if ((a_mask & kVRMenuPresentationTraceLoadingBit) != 0)
			append(RE::LoadingMenu::MENU_NAME);
		if ((a_mask & kVRMenuPresentationTraceRaceSexPreRollBit) != 0)
			append("RaceSexPreRoll");
		if ((a_mask & kVRMenuPresentationTraceActivationPromptBit) != 0)
			append(kVRActivationPromptMenuName);
		return description.empty() ? "none" : description;
	}

	bool IsVRMenuPresentationTraceActiveImpl()
	{
#ifdef DEVBENCH_BRIDGE_ENABLED
		if (!kEnableVRMenuPresentationTraceDiagnostics ||
			!globals::game::isVR ||
			!g_vrMenuPresentationTraceDiagnosticsEnabled.load(std::memory_order_relaxed)) {
			return false;
		}

		return g_vrMenuPresentationTraceSession.load(std::memory_order_acquire) != 0 &&
		       g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire) != 0;
#else
		return false;
#endif
	}

	bool IsVRMenuPresentationTraceMapActive()
	{
		return IsVRMenuPresentationTraceActive() &&
		       (g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire) &
				   kVRMenuPresentationTraceMapBit) != 0;
	}

	void FlushVRMenuPresentationTraceLog() noexcept
	{
		try {
			if (const auto log = spdlog::default_logger())
				log->flush();
		} catch (...) {
		}
	}

	void ResetVRMenuPresentationTraceCounters()
	{
		auto reset = [](std::atomic_uint32_t& a_counter) {
			a_counter.store(0, std::memory_order_release);
		};
		reset(g_vrMenuPresentationTraceCounters.menuOpens);
		reset(g_vrMenuPresentationTraceCounters.menuCloses);
		reset(g_vrMenuPresentationTraceCounters.drawInterfaceBegins);
		reset(g_vrMenuPresentationTraceCounters.drawInterfaceEnds);
		reset(g_vrMenuPresentationTraceCounters.compositionDraws);
		reset(g_vrMenuPresentationTraceCounters.projectedMenuInputs);
		reset(g_vrMenuPresentationTraceCounters.hudMenuInputs);
		reset(g_vrMenuPresentationTraceCounters.destinationVRFramebuffer);
		reset(g_vrMenuPresentationTraceCounters.destinationMenuBG);
		reset(g_vrMenuPresentationTraceCounters.destinationOtherRegistered);
		reset(g_vrMenuPresentationTraceCounters.destinationUnregistered);
		reset(g_vrMenuPresentationTraceCounters.drawsWithHigherCall);
		reset(g_vrMenuPresentationTraceCounters.drawsWithoutHigherCall);
		reset(g_vrMenuPresentationTraceCounters.compositionRenderMode24);
		reset(g_vrMenuPresentationTraceCounters.compositionRenderModeOther);
		reset(g_vrMenuPresentationTraceCounters.compositionRenderModeUnknown);
		reset(g_vrMenuPresentationTraceCounters.accumulatorStackOverflows);
		reset(g_vrMenuPresentationTraceCounters.accumulatorEpochs);
		reset(g_vrMenuPresentationTraceCounters.accumulatorMode24Epochs);
		reset(g_vrMenuPresentationTraceCounters.accumulatorRelevantEpochs);
		reset(g_vrMenuPresentationTraceCounters.accumulatorDraws);
		reset(g_vrMenuPresentationTraceCounters.accumulatorUnrelatedDraws);
		reset(g_vrMenuPresentationTraceCounters.accumulatorAuthoritativeUnrelatedDraws);
		reset(g_vrMenuPresentationTraceCounters.accumulatorHigherCallEntries);
		reset(g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDraws);
		reset(g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDrawsIssued);
		reset(g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDrawsSuppressed);
		reset(g_vrMenuPresentationTraceCounters.accumulatorGenericDirectBridgeDraws);
		reset(g_vrMenuPresentationTraceCounters.accumulatorBridgeDecisions);
		reset(g_vrMenuPresentationTraceCounters.accumulatorAuthoritativeEpochs);
		reset(g_vrMenuPresentationTraceCounters.accumulatorUncalibratedEpochs);
		reset(g_vrMenuPresentationTraceCounters.mapDetailedDraws);
		reset(g_vrMenuPresentationTraceCounters.mapDetailedDrawsInsideAccumulator);
		reset(g_vrMenuPresentationTraceCounters.mapDetailedDrawsOutsideAccumulator);
		reset(g_vrMenuPresentationTraceCounters.mapDetailedUnrelatedDraws);
		reset(g_vrMenuPresentationTraceCounters.mapResourceOperations);
		reset(g_vrMenuPresentationTraceCounters.compositionDepthBound);
		reset(g_vrMenuPresentationTraceCounters.compositionDepthEnabled);
		reset(g_vrMenuPresentationTraceCounters.compositionDepthDisabled);
		reset(g_vrMenuPresentationTraceCounters.compositionRenderScaleActive);
		reset(g_vrMenuPresentationTraceCounters.compositionRenderScaleInactive);
		reset(g_vrMenuPresentationTraceCounters.compositionPresentationUpscalingActive);
		reset(g_vrMenuPresentationTraceCounters.compositionPresentationUpscalingInactive);
		reset(g_vrMenuPresentationTraceCounters.producerPasses);
		reset(g_vrMenuPresentationTraceCounters.producerResources);
		reset(g_vrMenuPresentationTraceCounters.producerDraws);
		reset(g_vrMenuPresentationTraceCounters.producerColorClearThenDraw);
		reset(g_vrMenuPresentationTraceCounters.producerFullReplaceThenDraw);
		reset(g_vrMenuPresentationTraceCounters.producerIncrementalCandidates);
		reset(g_vrMenuPresentationTraceCounters.producerWithoutObservedReset);
		reset(g_vrMenuPresentationTraceCounters.producerOperationsOnly);
		reset(g_vrMenuPresentationTraceCounters.producerDroppedResources);
		reset(g_vrMenuPresentationTraceCounters.globalOutputPasses);
		reset(g_vrMenuPresentationTraceCounters.globalOutputResources);
		reset(g_vrMenuPresentationTraceCounters.globalOutputDraws);
		reset(g_vrMenuPresentationTraceCounters.globalOutputInsideDrawInterface);
		reset(g_vrMenuPresentationTraceCounters.globalOutputOutsideDrawInterface);
		reset(g_vrMenuPresentationTraceCounters.globalOutputColorClearThenDraw);
		reset(g_vrMenuPresentationTraceCounters.globalOutputFullReplaceThenDraw);
		reset(g_vrMenuPresentationTraceCounters.globalOutputIncrementalCandidates);
		reset(g_vrMenuPresentationTraceCounters.globalOutputWithoutObservedReset);
		reset(g_vrMenuPresentationTraceCounters.globalOutputOperationsOnly);
		reset(g_vrMenuPresentationTraceCounters.globalOutputDroppedResources);
		reset(g_vrMenuPresentationTraceCounters.resourceOperations);
		reset(g_vrMenuPresentationTraceCounters.generationConsumptions);
		reset(g_vrMenuPresentationTraceCounters.generationCompleteConsumptions);
		reset(g_vrMenuPresentationTraceCounters.generationIncompleteConsumptions);
		reset(g_vrMenuPresentationTraceCounters.generationUnobservedConsumptions);
		reset(g_vrMenuPresentationTraceCounters.bridgeDecisionRecords);
		reset(g_vrMenuPresentationTraceCounters.bridgeCandidatesAccepted);
		reset(g_vrMenuPresentationTraceCounters.bridgeCandidatesRejected);
		reset(g_vrMenuPresentationTraceCounters.bridgeCaptureAttempts);
		reset(g_vrMenuPresentationTraceCounters.bridgeDrawsSuppressed);
		reset(g_vrMenuPresentationTraceCounters.bridgeDrawsKept);
		reset(g_vrMenuPresentationTraceCounters.finalCompositeAttempts);
		reset(g_vrMenuPresentationTraceCounters.finalCompositeApplied);
		reset(g_vrMenuPresentationTraceCounters.finalCompositeRejected);
		reset(g_vrMenuPresentationTraceCounters.openVRSubmits);
		reset(g_vrMenuPresentationTraceCounters.openVRSubmitSuccesses);
		reset(g_vrMenuPresentationTraceCounters.openVRSubmitFailures);
	}

	void LogVRMenuPresentationTraceSummary(
		std::string_view a_reason,
		std::string_view a_menuName,
		uint32_t a_endMenuMask) noexcept
	{
		try {
			const uint32_t session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
			if (session == 0)
				return;

			std::string triggerMenu;
			uint32_t startFrame = 0;
			uint32_t startMenuMask = 0;
			{
				std::scoped_lock lock(g_vrMenuPresentationTraceSessionMutex);
				triggerMenu = g_vrMenuPresentationTraceTriggerMenu;
				startFrame = g_vrMenuPresentationTraceStartFrame;
				startMenuMask = g_vrMenuPresentationTraceStartMenuMask;
			}

			const uint32_t endFrame = GetVRMenuPresentationTraceFrame();
			const uint32_t observedMenuMask =
				g_vrMenuPresentationTraceObservedMenuMask.load(std::memory_order_acquire);
			const uint64_t sequence = g_vrMenuPresentationTraceSequence.fetch_add(1, std::memory_order_acq_rel) + 1u;
			logger::debug(
				"[VRMenuTrace] session={} seq={} frame={} event=session-summary reason={} menu=\"{}\" trigger=\"{}\" frames={} menus(start=\"{}\",end=\"{}\",observed=\"{}\") targets(map={},main={},loading={},raceSex={},raceSexPreRoll={}) records={} lifecycle(open={},close={},drawInterface={}/{}) composition(draws={},inputs(projected={},hud={}),higher={}/{},renderMode(24={},other={},unknown={}),accumulatorOverflow={},depth(bound={},enabled={},disabled={}),runtime(renderScaleActive={},renderScaleInactive={},presentationUpscalingActive={},presentationUpscalingInactive={}),destinationVRFramebuffer={},destinationMenuBG={},destinationOtherRegistered={},destinationUnregistered={}) producer(passes={},resources={},draws={},updateModel(clearThenDraw={},fullReplaceThenDraw={},incrementalCandidate={},withoutObservedReset={},operationsOnly={}),droppedResources={}) globalOutput(passes={},resources={},draws={},scope(insideDrawInterface={},outsideDrawInterface={}),updateModel(clearThenDraw={},fullReplaceThenDraw={},incrementalCandidate={},withoutObservedReset={},operationsOnly={}),droppedResources={}) operations={} bridge(decisions={},candidate(accepted={},rejected={}),capture(attempts={},suppressed={},kept={})) finalComposite(attempts={},applied={},rejected={}) openVRSubmit(total={},success={},failure={}) diagnostics(d3dHooksInstalled={},d3dHookBanks={},createDeferredContextHook={},recordCapReached={},requiredRecordsContinued=true,perRecordFlush=false,hadFault={})",
				session,
				sequence,
				endFrame,
				a_reason,
				a_menuName,
				triggerMenu,
				endFrame >= startFrame ? endFrame - startFrame + 1u : 0u,
				DescribeVRMenuPresentationTraceMenuMask(startMenuMask),
				DescribeVRMenuPresentationTraceMenuMask(a_endMenuMask),
				DescribeVRMenuPresentationTraceMenuMask(observedMenuMask),
				(observedMenuMask & kVRMenuPresentationTraceMapBit) != 0,
				(observedMenuMask & kVRMenuPresentationTraceMainBit) != 0,
				(observedMenuMask & kVRMenuPresentationTraceLoadingBit) != 0,
				(observedMenuMask & GetVRMenuPresentationTraceMenuBit(RE::RaceSexMenu::MENU_NAME)) != 0,
				(observedMenuMask & kVRMenuPresentationTraceRaceSexPreRollBit) != 0,
				g_vrMenuPresentationTraceRecordsThisSession.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.menuOpens.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.menuCloses.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.drawInterfaceBegins.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.drawInterfaceEnds.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.projectedMenuInputs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.hudMenuInputs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.drawsWithHigherCall.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.drawsWithoutHigherCall.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionRenderMode24.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionRenderModeOther.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionRenderModeUnknown.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorStackOverflows.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionDepthBound.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionDepthEnabled.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionDepthDisabled.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionRenderScaleActive.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionRenderScaleInactive.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionPresentationUpscalingActive.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.compositionPresentationUpscalingInactive.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.destinationVRFramebuffer.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.destinationMenuBG.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.destinationOtherRegistered.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.destinationUnregistered.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerPasses.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerResources.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerColorClearThenDraw.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerFullReplaceThenDraw.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerIncrementalCandidates.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerWithoutObservedReset.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerOperationsOnly.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.producerDroppedResources.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputPasses.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputResources.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputInsideDrawInterface.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputOutsideDrawInterface.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputColorClearThenDraw.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputFullReplaceThenDraw.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputIncrementalCandidates.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputWithoutObservedReset.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputOperationsOnly.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.globalOutputDroppedResources.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.resourceOperations.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.bridgeDecisionRecords.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.bridgeCandidatesAccepted.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.bridgeCandidatesRejected.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.bridgeCaptureAttempts.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.bridgeDrawsSuppressed.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.bridgeDrawsKept.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.finalCompositeAttempts.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.finalCompositeApplied.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.finalCompositeRejected.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.openVRSubmits.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.openVRSubmitSuccesses.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.openVRSubmitFailures.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceD3DHooksInstalled.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceD3DHookBanksInstalled.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCreateDeferredContextHookInstalled.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceSessionCapLogged.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceFaulted.load(std::memory_order_acquire));
			const uint64_t epochSummarySequence =
				g_vrMenuPresentationTraceSequence.fetch_add(1, std::memory_order_acq_rel) + 1u;
			logger::debug(
				"[VRMenuTrace] session={} seq={} frame={} event=session-epoch-summary accumulator(epochs={},mode24={},relevant={},draws={},unrelated(observed={},authoritative={}),higherEntries={},directBridgeDraws={},directIssued={},directSuppressed={},genericDirect={},bridgeDecisions={},accounting(authoritative={},uncalibrated={}),overflow={}) generation(consumptions={},complete={},incomplete={},unobserved={}) correlation(lastAccumulatorEpoch={},lastCompositionEpoch={},lastBridgeEpoch={})",
				session,
				epochSummarySequence,
				endFrame,
				g_vrMenuPresentationTraceCounters.accumulatorEpochs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorMode24Epochs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorRelevantEpochs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorUnrelatedDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorAuthoritativeUnrelatedDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorHigherCallEntries.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDrawsIssued.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorDirectBridgeDrawsSuppressed.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorGenericDirectBridgeDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorBridgeDecisions.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorAuthoritativeEpochs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorUncalibratedEpochs.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.accumulatorStackOverflows.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.generationConsumptions.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.generationCompleteConsumptions.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.generationIncompleteConsumptions.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.generationUnobservedConsumptions.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceLastAccumulatorEpochId.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceLastCompositionEpochId.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceLastBridgeEpochId.load(std::memory_order_acquire));
			const uint64_t mapSummarySequence =
				g_vrMenuPresentationTraceSequence.fetch_add(1, std::memory_order_acq_rel) + 1u;
			logger::debug(
				"[VRMenuTrace] session={} seq={} frame={} event=session-map-summary detailedDraws(total={},insideAccumulator={},outsideAccumulator={},unrelated={}) resourceOperations={} lastOrdinals(draw={},resourceOperation={})",
				session,
				mapSummarySequence,
				endFrame,
				g_vrMenuPresentationTraceCounters.mapDetailedDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.mapDetailedDrawsInsideAccumulator.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.mapDetailedDrawsOutsideAccumulator.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.mapDetailedUnrelatedDraws.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceCounters.mapResourceOperations.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceMapDrawOrdinal.load(std::memory_order_acquire),
				g_vrMenuPresentationTraceMapResourceOperationOrdinal.load(std::memory_order_acquire));
			FlushVRMenuPresentationTraceLog();
		} catch (...) {
		}
	}

	void BeginVRMenuPresentationTraceProducerPass(uint32_t a_session, uint32_t a_menuMask);
	void FlushVRMenuPresentationTraceProducerPass(std::string_view a_reason);
	void FlushVRMenuPresentationTraceGlobalOutputPass(std::string_view a_reason);
	void ResetVRMenuPresentationTraceGenerations();
	std::string GetVRMenuPresentationTraceScopeDescription();

	void ArmVRMenuPresentationTrace(std::string_view a_triggerMenu, uint32_t a_menuMask)
	{
		if (!kEnableVRMenuPresentationTraceDiagnostics || !globals::game::isVR || a_menuMask == 0)
			return;
		if (!ShouldEmitUpscalingDiagLogs()) {
			FlushVRMenuPresentationTraceProducerPass("developer-mode-disabled");
			FlushVRMenuPresentationTraceGlobalOutputPass("developer-mode-disabled");
			g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
			g_vrMenuPresentationTraceDiagnosticsEnabled.store(false, std::memory_order_relaxed);
			return;
		}
		g_vrMenuPresentationTraceDiagnosticsEnabled.store(true, std::memory_order_relaxed);

		FlushVRMenuPresentationTraceProducerPass("session-rearm");
		FlushVRMenuPresentationTraceGlobalOutputPass("session-rearm");
		g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
		uint32_t session = 0;
		uint64_t sequence = 0;
		const uint32_t frame = GetVRMenuPresentationTraceFrame();
		{
			std::scoped_lock recordLock(g_vrMenuPresentationTraceRecordMutex);
			session = g_vrMenuPresentationTraceSession.fetch_add(1, std::memory_order_acq_rel) + 1u;
			g_vrMenuPresentationTraceRecordsThisSession.store(1, std::memory_order_release);
			g_vrMenuPresentationTraceSessionCapLogged.store(false, std::memory_order_release);
			g_vrMenuPresentationTraceFaulted.store(false, std::memory_order_release);
			g_vrMenuPresentationTraceFaultLogged.store(false, std::memory_order_release);
			sequence = g_vrMenuPresentationTraceSequence.fetch_add(1, std::memory_order_acq_rel) + 1u;
		}
		ResetVRMenuPresentationTraceCounters();
		g_vrMenuPresentationTraceMapDrawOrdinal.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceMapResourceOperationOrdinal.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceLastAccumulatorEpochId.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceLastCompositionEpochId.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceLastBridgeEpochId.store(0, std::memory_order_release);
		g_vrMenuPresentationTraceObservedMenuMask.store(a_menuMask, std::memory_order_release);
		{
			std::scoped_lock sessionLock(g_vrMenuPresentationTraceSessionMutex);
			g_vrMenuPresentationTraceTriggerMenu = a_triggerMenu;
			g_vrMenuPresentationTraceStartFrame = frame;
			g_vrMenuPresentationTraceStartMenuMask = a_menuMask;
		}
		logger::debug(
			"[VRMenuTrace] session={} seq={} frame={} event=session-begin trigger=\"{}\" menus=\"{}\" d3dHooksInstalled={} d3dHookBanks={} createDeferredContextHook={} recordCap={} capBehavior=counter-only requiredRecordsContinue=true perRecordFlush=false globalOutputFlush=session-boundary outsideDrawRecords=complete accumulatorEpochRecords=complete allDrawEpochAccounting=self-calibrating generationCorrelation=enabled generationHistory=preserved-across-session bridgePipelineState=complete mapDetailedStream=relevant-plus-1-in-256-unrelated-and-all-resource-operations commandListCorrelation=enabled",
			session,
			sequence,
			frame,
			a_triggerMenu,
			DescribeVRMenuPresentationTraceMenuMask(a_menuMask),
			g_vrMenuPresentationTraceD3DHooksInstalled.load(std::memory_order_acquire),
			g_vrMenuPresentationTraceD3DHookBanksInstalled.load(std::memory_order_acquire),
			g_vrMenuPresentationTraceCreateDeferredContextHookInstalled.load(std::memory_order_acquire),
			kVRMenuPresentationTraceMaxRecordsPerSession);
		FlushVRMenuPresentationTraceLog();
		g_vrMenuPresentationTraceMenuMask.store(a_menuMask, std::memory_order_release);
		if (g_vrMenuPresentationTraceDrawInterfaceDepth != 0)
			BeginVRMenuPresentationTraceProducerPass(session, a_menuMask);
	}

	void StopVRMenuPresentationTraceRaceSexPreRoll(std::string_view a_reason)
	{
		const bool wasActive =
			g_vrMenuPresentationTraceRaceSexPreRollActive.exchange(false, std::memory_order_acq_rel);
		g_vrMenuPresentationTraceRaceSexPreRollEndFrame.store(0, std::memory_order_release);
		if (!wasActive)
			return;

		const uint32_t previousMenuMask =
			g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
		if ((previousMenuMask & kVRMenuPresentationTraceRaceSexPreRollBit) == 0)
			return;
		const uint32_t newMenuMask = previousMenuMask & ~kVRMenuPresentationTraceRaceSexPreRollBit;
		FlushVRMenuPresentationTraceProducerPass("racesex-preroll-stop");
		FlushVRMenuPresentationTraceGlobalOutputPass("racesex-preroll-stop");
		LogVRMenuPresentationTraceLazy(
			"menu-event",
			[&]() { return std::format(
						"menu=\"RaceSexPreRoll\" opening=false reason={} presentationBit=0x{:X} menus=\"{}\" {}",
						a_reason,
						kVRMenuPresentationTraceRaceSexPreRollBit,
						DescribeVRMenuPresentationTraceMenuMask(newMenuMask),
						GetVRMenuPresentationTraceScopeDescription()); });
		g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
		LogVRMenuPresentationTraceSummary(
			"racesex-preroll-stop",
			a_reason,
			newMenuMask);
		if (newMenuMask != 0)
			ArmVRMenuPresentationTrace("continuation-after-racesex-preroll", newMenuMask);
	}

	void StartVRMenuPresentationTraceRaceSexPreRoll(uint32_t a_frame)
	{
		if (!kEnableVRMenuPresentationTraceDiagnostics || !globals::game::isVR ||
			!ShouldEmitUpscalingDiagLogs() ||
			!g_vrMenuPresentationTraceRaceSexPreRollPending.exchange(false, std::memory_order_acq_rel)) {
			return;
		}

		const uint32_t endFrame = a_frame + kVRMenuPresentationTraceRaceSexPreRollFrames;
		g_vrMenuPresentationTraceRaceSexPreRollEndFrame.store(endFrame, std::memory_order_release);
		g_vrMenuPresentationTraceRaceSexPreRollActive.store(true, std::memory_order_release);
		const uint32_t previousMenuMask =
			g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
		const uint32_t newMenuMask = previousMenuMask | kVRMenuPresentationTraceRaceSexPreRollBit;
		if (previousMenuMask != 0) {
			FlushVRMenuPresentationTraceProducerPass("racesex-preroll-start");
			FlushVRMenuPresentationTraceGlobalOutputPass("racesex-preroll-start");
			g_vrMenuPresentationTraceMenuMask.store(0, std::memory_order_release);
			LogVRMenuPresentationTraceSummary(
				"racesex-preroll-start",
				"RaceSexPreRoll",
				previousMenuMask);
		}
		ArmVRMenuPresentationTrace("racesex-preroll", newMenuMask);
		LogVRMenuPresentationTraceLazy(
			"menu-event",
			[&]() { return std::format(
						"menu=\"RaceSexPreRoll\" opening=true presentationBit=0x{:X} startFrame={} endFrame={} menus=\"{}\" {}",
						kVRMenuPresentationTraceRaceSexPreRollBit,
						a_frame,
						endFrame,
						DescribeVRMenuPresentationTraceMenuMask(newMenuMask),
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	void ServiceVRMenuPresentationTraceRaceSexPreRoll()
	{
		if (!kEnableVRMenuPresentationTraceDiagnostics || !ShouldEmitUpscalingDiagLogs())
			return;

		if (!g_vrMenuPresentationTraceRaceSexPreRollActive.load(std::memory_order_acquire)) {
			if (g_vrMenuPresentationTraceRaceSexPreRollPending.load(std::memory_order_acquire) &&
				IsVRNewGameStartupLoad() &&
				GetVRLoadingState().CloseFrame() != 0 &&
				!IsVRRaceSexMenuEventOpen()) {
				StartVRMenuPresentationTraceRaceSexPreRoll(GetVRMenuPresentationTraceFrame());
			}
			return;
		}
		const uint32_t frame = GetVRMenuPresentationTraceFrame();
		const uint32_t endFrame =
			g_vrMenuPresentationTraceRaceSexPreRollEndFrame.load(std::memory_order_acquire);
		if (endFrame != 0 && frame >= endFrame)
			StopVRMenuPresentationTraceRaceSexPreRoll("expired-before-racesex-open");
	}

	bool IsVRMenuPresentationTraceEventRetained(std::string_view a_event)
	{
		return a_event == "menu-event" ||
		       a_event == "draw-interface-begin" ||
		       a_event == "draw-interface-end" ||
		       a_event == "menu-accumulator-begin" ||
		       a_event == "menu-accumulator-end" ||
		       a_event == "menu-producer-pass" ||
		       a_event == "menu-output-pass" ||
		       a_event == "menu-output-sample" ||
		       a_event == "menu-output-draw" ||
		       a_event == "menu-resource-operation" ||
		       a_event == "menu-generation-reset" ||
		       a_event == "map-draw" ||
		       a_event == "map-resource-operation" ||
		       a_event == "menu-layer-lifecycle" ||
		       a_event == "menu-composition-draw" ||
		       a_event == "bridge-decision" ||
		       a_event == "final-composite" ||
		       a_event == "openvr-submit";
	}

	void ReportVRMenuPresentationTraceFault(const char* a_context, const char* a_detail = nullptr) noexcept
	{
		g_vrMenuPresentationTraceFaulted.store(true, std::memory_order_release);
		if (g_vrMenuPresentationTraceFaultLogged.exchange(true, std::memory_order_acq_rel))
			return;

		try {
			if (a_detail) {
				logger::error(
					"[VRMenuTrace] A diagnostic record failed {}; tracing will continue so later required evidence is retained: {}",
					a_context,
					a_detail);
			} else {
				logger::error(
					"[VRMenuTrace] A diagnostic record failed {}; tracing will continue so later required evidence is retained.",
					a_context);
			}
		} catch (...) {
		}
	}

	bool TryBeginVRMenuPresentationTraceRecord(
		uint32_t& a_outSession,
		uint32_t& a_outFrame,
		uint64_t& a_outSequence)
	{
		if (!IsVRMenuPresentationTraceActive())
			return false;

		bool logSessionCap = false;
		{
			std::scoped_lock lock(g_vrMenuPresentationTraceRecordMutex);
			a_outSession = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
			a_outFrame = GetVRMenuPresentationTraceFrame();
			g_vrMenuPresentationTraceObservedMenuMask.fetch_or(
				g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire),
				std::memory_order_acq_rel);

			const uint32_t sessionRecords =
				g_vrMenuPresentationTraceRecordsThisSession.load(std::memory_order_acquire);
			if (sessionRecords >= kVRMenuPresentationTraceMaxRecordsPerSession) {
				logSessionCap = !g_vrMenuPresentationTraceSessionCapLogged.exchange(true, std::memory_order_acq_rel);
			}

			if (sessionRecords < kVRMenuPresentationTraceMaxRecordsPerSession)
				g_vrMenuPresentationTraceRecordsThisSession.store(sessionRecords + 1u, std::memory_order_release);
			a_outSequence = g_vrMenuPresentationTraceSequence.fetch_add(1, std::memory_order_acq_rel) + 1u;
		}

		if (logSessionCap) {
			logger::debug(
				"[VRMenuTrace] session={} record-cap={} reached; the retained-record counter is saturated but no required lifecycle, pass, operation, or consumer records will be dropped",
				a_outSession,
				kVRMenuPresentationTraceMaxRecordsPerSession);
		}
		return true;
	}
	void WriteVRMenuPresentationTrace(
		std::string_view a_event,
		void* a_context,
		std::string (*a_buildDetails)(void*)) noexcept
	{
		// Most production paths retain their diagnostic call sites after Debug is
		// disabled. Reject them before scanning event names or building details.
		if (!IsVRMenuPresentationTraceActive() || !IsVRMenuPresentationTraceEventRetained(a_event))
			return;

		try {
			uint32_t session = 0;
			uint32_t frame = 0;
			uint64_t sequence = 0;
			if (!TryBeginVRMenuPresentationTraceRecord(session, frame, sequence))
				return;

			logger::debug(
				"[VRMenuTrace] session={} seq={} frame={} event={} {}",
				session,
				sequence,
				frame,
				a_event,
				a_buildDetails(a_context));
		} catch (const std::exception& e) {
			ReportVRMenuPresentationTraceFault("after an exception", e.what());
		} catch (...) {
			ReportVRMenuPresentationTraceFault("after an unknown exception");
		}
	}

	VRMenuPresentationTraceAccumulatorContext* GetCurrentVRMenuPresentationTraceAccumulatorContext()
	{
		if (g_vrMenuPresentationTraceAccumulatorDepth == 0 ||
			g_vrMenuPresentationTraceUntrackedAccumulatorDepth != 0) {
			return nullptr;
		}
		if (g_vrMenuPresentationTraceAccumulatorDepth > kVRMenuPresentationTraceMaxAccumulatorDepth) {
			return g_vrMenuPresentationTraceAccumulatorOverflowStack.empty() ?
			           nullptr :
			           &g_vrMenuPresentationTraceAccumulatorOverflowStack.back();
		}

		return &g_vrMenuPresentationTraceAccumulatorStack[g_vrMenuPresentationTraceAccumulatorDepth - 1u];
	}

	uint32_t GetCurrentVRMenuPresentationTraceAccumulatorMode()
	{
		const auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext();
		return context ? context->renderMode : kVRMenuPresentationTraceUnknownRenderMode;
	}

	uint64_t GetCurrentVRMenuPresentationTraceAccumulatorEpochId()
	{
		const auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext();
		return context ? context->epochId : 0u;
	}

	void RecordVRMenuPresentationTraceAccumulatorHigherCall()
	{
		if (auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext()) {
			context->relevant = true;
			++context->higherCallEntries;
		}
	}

	void RecordVRMenuPresentationTraceAccumulatorBridgeDecision()
	{
		if (auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext()) {
			context->relevant = true;
			if (context->bridgeDecisions != 0) {
				context->unrelatedBetweenBridges += context->unrelatedSinceLastBridge;
				context->unrelatedSinceLastBridge = 0;
			}
			++context->bridgeDecisions;
		}
	}

	void TrackVRMenuPresentationTraceAccumulatorDrawContext(
		VRMenuPresentationTraceAccumulatorContext& a_context,
		ID3D11DeviceContext* a_d3dContext)
	{
		if (!a_d3dContext)
			return;

		const auto contextIdentity = reinterpret_cast<std::uintptr_t>(a_d3dContext);
		const auto vtableIdentity = reinterpret_cast<std::uintptr_t>(
			*reinterpret_cast<std::uintptr_t**>(a_d3dContext));
		for (uint32_t index = 0; index < a_context.drawContextCount; ++index) {
			if (a_context.drawContextIdentities[index] == contextIdentity &&
				a_context.drawVtableIdentities[index] == vtableIdentity) {
				return;
			}
		}

		if (a_context.drawContextCount >= a_context.drawContextIdentities.size()) {
			a_context.drawContextOverflow = true;
			return;
		}

		const uint32_t index = a_context.drawContextCount++;
		a_context.drawContextIdentities[index] = contextIdentity;
		a_context.drawVtableIdentities[index] = vtableIdentity;
	}

	void RecordVRMenuPresentationTraceAccumulatorDirectBridgeDraw(
		ID3D11DeviceContext* a_context,
		bool a_coverageAtEntry,
		bool a_coverageAfterInstall)
	{
		if (auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext()) {
			context->relevant = true;
			++context->directBridgeDraws;
			TrackVRMenuPresentationTraceAccumulatorDrawContext(*context, a_context);
			context->drawHookCoverageChanged = context->drawHookCoverageChanged ||
			                                   (!a_coverageAtEntry && a_coverageAfterInstall);
			context->drawHookCoverageFailed = context->drawHookCoverageFailed || !a_coverageAfterInstall;
		}
	}

	void RecordVRMenuPresentationTraceAccumulatorDirectBridgeDrawOutcome(bool a_suppressed)
	{
		if (auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext()) {
			if (a_suppressed) {
				++context->directBridgeDrawsSuppressed;
			} else {
				++context->directBridgeDrawsIssued;
			}
		}
	}

	void InvalidateVRMenuPresentationTraceAccumulatorDrawAccounting()
	{
		if (auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext())
			context->drawHookCoverageFailed = true;
	}

	std::string GetVRMenuPresentationTraceScopeDescription()
	{
		const auto* state = globals::state;
		return std::format(
			"scope(drawInterface={},higher={},direct={},accumulator={},epoch={},renderMode={}) correlation(lastAccumulatorEpoch={},lastCompositionEpoch={},lastBridgeEpoch={}) context(menuMask=0x{:X},main={},loading={},map={},raceSexEvent={},renderScaleActive={},presentationUpscaling={})",
			g_vrMenuPresentationTraceDrawInterfaceDepth,
			g_vrMenuPresentationTraceHigherCallDepth,
			g_vrMenuPresentationTraceDirectDrawDepth,
			g_vrMenuPresentationTraceAccumulatorDepth,
			GetCurrentVRMenuPresentationTraceAccumulatorEpochId(),
			GetCurrentVRMenuPresentationTraceAccumulatorMode(),
			g_vrMenuPresentationTraceLastAccumulatorEpochId.load(std::memory_order_acquire),
			g_vrMenuPresentationTraceLastCompositionEpochId.load(std::memory_order_acquire),
			g_vrMenuPresentationTraceLastBridgeEpochId.load(std::memory_order_acquire),
			g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire),
			state && state->isMainMenuOpen,
			(state && state->isLoadingMenuOpen) ||
				IsVRLoadingMenuEventOpen(),
			IsMapMenuContextActive(),
			IsVRRaceSexMenuEventOpen(),
			globals::features::upscaling.IsVRRenderScaleModeActive(),
			globals::features::upscaling.IsPresentationUpscalingActive());
	}

	std::string DescribeVRMenuPresentationTraceResource(ID3D11Resource* a_resource)
	{
		if (!a_resource)
			return "null";

		const auto info = ResolveVRMenuPresentationTraceResource(a_resource);
		std::string owner = "unregistered";
		if (info.renderTargetIndex >= 0) {
			owner = std::format(
				"rt={}({}){}",
				GetVRMenuPresentationTraceRenderTargetName(info.renderTargetIndex),
				info.renderTargetIndex,
				info.textureCopy ? ".copy" : "");
		} else if (info.depthStencilIndex >= 0) {
			owner = std::format(
				"ds={}({})",
				GetVRMenuPresentationTraceDepthTargetName(info.depthStencilIndex),
				info.depthStencilIndex);
		}

		if (!info.hasTextureDesc) {
			return std::format(
				"{} id=0x{:X}",
				owner,
				info.identity);
		}

		return std::format(
			"{} id=0x{:X} size={}x{} array={} mips={} samples={} format={}",
			owner,
			info.identity,
			info.desc.Width,
			info.desc.Height,
			info.desc.ArraySize,
			info.desc.MipLevels,
			info.desc.SampleDesc.Count,
			static_cast<uint32_t>(info.desc.Format));
	}

	std::string DescribeVRMenuPresentationTraceView(ID3D11View* a_view)
	{
		if (!a_view)
			return "null";

		ID3D11Resource* resource = nullptr;
		a_view->GetResource(&resource);
		auto releaseResource = ScopeExit([&]() {
			if (resource)
				resource->Release();
		});
		return std::format(
			"view=0x{:X} {}",
			GetCOMIdentityAddress(a_view),
			DescribeVRMenuPresentationTraceResource(resource));
	}

	std::string DescribeVRMenuPresentationTraceOutputs(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return "outputs=null-context";

		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};
		ID3D11DepthStencilView* dsv = nullptr;
		a_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
		auto releaseViews = ScopeExit([&]() {
			for (auto* rtv : rtvs) {
				if (rtv)
					rtv->Release();
			}
			if (dsv)
				dsv->Release();
		});

		std::string description = "rtvs=[";
		bool first = true;
		for (uint32_t slot = 0; slot < rtvs.size(); ++slot) {
			if (!rtvs[slot])
				continue;
			if (!first)
				description += "; ";
			description += std::format("{}:{}", slot, DescribeVRMenuPresentationTraceView(rtvs[slot]));
			first = false;
		}
		description += std::format("] dsv={}", DescribeVRMenuPresentationTraceView(dsv));
		return description;
	}

	// Mirror PSSet updates for normal filtered tracing. Candidate accumulator
	// epochs refresh all slots per draw so unrelated-draw counts cannot inherit
	// stale source bindings.
	struct VRMenuPresentationTracePSBindingCache
	{
		ID3D11DeviceContext* context = nullptr;
		uint32_t session = 0;
		uint32_t sourceCount = 0;
		bool initialized = false;
		std::array<VRMenuCompositionTargetMatch, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> sources{};
	};
	static thread_local VRMenuPresentationTracePSBindingCache g_vrMenuPresentationTracePSBindingCache{};

	bool IsVRMenuPresentationTraceCompositionSource(const VRMenuCompositionTargetMatch& a_match)
	{
		if (!a_match.matched)
			return false;
		return a_match.target == RE::RENDER_TARGETS::kPROJECTEDMENU ||
		       a_match.target == RE::RENDER_TARGETS::kHUDMENU;
	}

	bool IsVRMenuWorldUITraceSource(const VRMenuCompositionTargetMatch& a_match)
	{
		if (!a_match.matched)
			return false;
		return a_match.target == RE::RENDER_TARGETS::kWORLDUI0 ||
		       a_match.target == RE::RENDER_TARGETS::kWORLDUI1;
	}

	VRMenuCompositionTargetMatch ResolveVRMenuPresentationTraceCompositionSource(ID3D11ShaderResourceView* a_view)
	{
		VRMenuCompositionTargetMatch match{};
		if (!TryResolveVRMenuCompositionView(a_view, match) || !IsVRMenuPresentationTraceCompositionSource(match))
			return {};
		return match;
	}

	void RefreshVRMenuPresentationTracePSBindingCache(ID3D11DeviceContext* a_context)
	{
		auto& cache = g_vrMenuPresentationTracePSBindingCache;
		cache = {};
		if (!a_context)
			return;

		cache.context = a_context;
		cache.session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
		a_context->PSGetShaderResources(0, static_cast<UINT>(views.size()), views.data());
		for (uint32_t slot = 0; slot < views.size(); ++slot) {
			cache.sources[slot] = ResolveVRMenuPresentationTraceCompositionSource(views[slot]);
			if (IsVRMenuPresentationTraceCompositionSource(cache.sources[slot]))
				++cache.sourceCount;
			if (views[slot])
				views[slot]->Release();
		}
		cache.initialized = true;
	}

	void TrackVRMenuPresentationTracePSBindings(
		ID3D11DeviceContext* a_context,
		UINT a_startSlot,
		UINT a_viewCount,
		ID3D11ShaderResourceView* const* a_views) noexcept
	{
		try {
			if (!IsVRMenuPresentationTraceActive())
				return;

			auto& cache = g_vrMenuPresentationTracePSBindingCache;
			const uint32_t session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
			if (!cache.initialized || cache.context != a_context || cache.session != session)
				return;
			if (a_startSlot >= cache.sources.size())
				return;

			const uint32_t trackedViewCount = std::min<uint32_t>(
				a_viewCount,
				static_cast<uint32_t>(cache.sources.size()) - a_startSlot);
			const uint32_t endSlot = a_startSlot + trackedViewCount;
			for (uint32_t slot = a_startSlot; slot < endSlot; ++slot) {
				const uint32_t viewIndex = slot - a_startSlot;
				const bool hadSource = IsVRMenuPresentationTraceCompositionSource(cache.sources[slot]);
				cache.sources[slot] = ResolveVRMenuPresentationTraceCompositionSource(
					a_views ? a_views[viewIndex] : nullptr);
				const bool hasSource = IsVRMenuPresentationTraceCompositionSource(cache.sources[slot]);
				if (hasSource && !hadSource) {
					++cache.sourceCount;
				} else if (hadSource && !hasSource && cache.sourceCount != 0) {
					--cache.sourceCount;
				}
			}
		} catch (const std::exception& e) {
			ReportVRMenuPresentationTraceFault("while tracking PS bindings", e.what());
		} catch (...) {
			ReportVRMenuPresentationTraceFault("while tracking PS bindings");
		}
	}

	struct VRMenuPresentationTraceDepthStateDescription
	{
		std::string text;
		bool enabled = false;
		bool writes = false;
		bool stencil = false;
	};

	VRMenuPresentationTraceDepthStateDescription DescribeVRMenuPresentationTraceDepthState(
		ID3D11DeviceContext* a_context,
		bool a_includeText = true)
	{
		VRMenuPresentationTraceDepthStateDescription result{};
		if (!a_context) {
			result.text = "depth=null-context";
			return result;
		}

		ID3D11DepthStencilState* state = nullptr;
		UINT stencilRef = 0;
		a_context->OMGetDepthStencilState(&state, &stencilRef);
		auto releaseState = ScopeExit([&]() {
			if (state)
				state->Release();
		});

		D3D11_DEPTH_STENCIL_DESC desc{};
		desc.DepthEnable = TRUE;
		desc.DepthWriteMask = D3D11_DEPTH_WRITE_MASK_ALL;
		desc.DepthFunc = D3D11_COMPARISON_LESS;
		desc.StencilEnable = FALSE;
		desc.StencilReadMask = static_cast<UINT8>(D3D11_DEFAULT_STENCIL_READ_MASK);
		desc.StencilWriteMask = static_cast<UINT8>(D3D11_DEFAULT_STENCIL_WRITE_MASK);
		desc.FrontFace = {
			D3D11_STENCIL_OP_KEEP,
			D3D11_STENCIL_OP_KEEP,
			D3D11_STENCIL_OP_KEEP,
			D3D11_COMPARISON_ALWAYS,
		};
		desc.BackFace = desc.FrontFace;
		if (state)
			state->GetDesc(&desc);

		result.enabled = desc.DepthEnable != FALSE;
		result.writes = result.enabled && desc.DepthWriteMask != D3D11_DEPTH_WRITE_MASK_ZERO;
		result.stencil = desc.StencilEnable != FALSE;
		if (a_includeText) {
			result.text = std::format(
				"depth(state=0x{:X},default={},enabled={},writeMask={},func={},stencil(enabled={},readMask={},writeMask={},ref={},front(fail={},depthFail={},pass={},func={}),back(fail={},depthFail={},pass={},func={})))",
				GetCOMIdentityAddress(state),
				state == nullptr,
				result.enabled,
				static_cast<uint32_t>(desc.DepthWriteMask),
				static_cast<uint32_t>(desc.DepthFunc),
				result.stencil,
				static_cast<uint32_t>(desc.StencilReadMask),
				static_cast<uint32_t>(desc.StencilWriteMask),
				stencilRef,
				static_cast<uint32_t>(desc.FrontFace.StencilFailOp),
				static_cast<uint32_t>(desc.FrontFace.StencilDepthFailOp),
				static_cast<uint32_t>(desc.FrontFace.StencilPassOp),
				static_cast<uint32_t>(desc.FrontFace.StencilFunc),
				static_cast<uint32_t>(desc.BackFace.StencilFailOp),
				static_cast<uint32_t>(desc.BackFace.StencilDepthFailOp),
				static_cast<uint32_t>(desc.BackFace.StencilPassOp),
				static_cast<uint32_t>(desc.BackFace.StencilFunc));
		}
		return result;
	}

	std::string DescribeVRMenuPresentationTraceBridgePipelineState(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return "pipeline=null-context";

		ID3D11BlendState* blendState = nullptr;
		std::array<FLOAT, 4> blendFactor{};
		UINT sampleMask = 0;
		a_context->OMGetBlendState(&blendState, blendFactor.data(), &sampleMask);
		auto releaseBlendState = ScopeExit([&]() {
			if (blendState)
				blendState->Release();
		});
		D3D11_BLEND_DESC blendDesc{};
		for (auto& target : blendDesc.RenderTarget) {
			target.BlendEnable = FALSE;
			target.SrcBlend = D3D11_BLEND_ONE;
			target.DestBlend = D3D11_BLEND_ZERO;
			target.BlendOp = D3D11_BLEND_OP_ADD;
			target.SrcBlendAlpha = D3D11_BLEND_ONE;
			target.DestBlendAlpha = D3D11_BLEND_ZERO;
			target.BlendOpAlpha = D3D11_BLEND_OP_ADD;
			target.RenderTargetWriteMask = static_cast<UINT8>(D3D11_COLOR_WRITE_ENABLE_ALL);
		}
		if (blendState)
			blendState->GetDesc(&blendDesc);

		std::string blendTargets;
		for (uint32_t index = 0; index < D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT; ++index) {
			if (!blendTargets.empty())
				blendTargets += ';';
			const auto& target = blendDesc.RenderTarget[index];
			blendTargets += std::format(
				"{}(enabled={},src={},dst={},op={},srcAlpha={},dstAlpha={},opAlpha={},writeMask=0x{:X})",
				index,
				target.BlendEnable != FALSE,
				static_cast<uint32_t>(target.SrcBlend),
				static_cast<uint32_t>(target.DestBlend),
				static_cast<uint32_t>(target.BlendOp),
				static_cast<uint32_t>(target.SrcBlendAlpha),
				static_cast<uint32_t>(target.DestBlendAlpha),
				static_cast<uint32_t>(target.BlendOpAlpha),
				static_cast<uint32_t>(target.RenderTargetWriteMask));
		}

		ID3D11RasterizerState* rasterizerState = nullptr;
		a_context->RSGetState(&rasterizerState);
		auto releaseRasterizerState = ScopeExit([&]() {
			if (rasterizerState)
				rasterizerState->Release();
		});
		D3D11_RASTERIZER_DESC rasterizerDesc{};
		rasterizerDesc.FillMode = D3D11_FILL_SOLID;
		rasterizerDesc.CullMode = D3D11_CULL_BACK;
		rasterizerDesc.DepthClipEnable = TRUE;
		if (rasterizerState)
			rasterizerState->GetDesc(&rasterizerDesc);

		std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports{};
		UINT viewportCount = static_cast<UINT>(viewports.size());
		a_context->RSGetViewports(&viewportCount, viewports.data());
		std::string viewportText;
		for (uint32_t index = 0; index < viewportCount; ++index) {
			if (!viewportText.empty())
				viewportText += ';';
			const auto& viewport = viewports[index];
			viewportText += std::format(
				"{}({:.3f},{:.3f},{:.3f},{:.3f},{:.6f},{:.6f})",
				index,
				viewport.TopLeftX,
				viewport.TopLeftY,
				viewport.Width,
				viewport.Height,
				viewport.MinDepth,
				viewport.MaxDepth);
		}

		std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors{};
		UINT scissorCount = static_cast<UINT>(scissors.size());
		a_context->RSGetScissorRects(&scissorCount, scissors.data());
		std::string scissorText;
		for (uint32_t index = 0; index < scissorCount; ++index) {
			if (!scissorText.empty())
				scissorText += ';';
			const auto& scissor = scissors[index];
			scissorText += std::format(
				"{}({},{},{},{})",
				index,
				scissor.left,
				scissor.top,
				scissor.right,
				scissor.bottom);
		}

		D3D11_PRIMITIVE_TOPOLOGY topology = D3D11_PRIMITIVE_TOPOLOGY_UNDEFINED;
		a_context->IAGetPrimitiveTopology(&topology);
		std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> uavs{};
		a_context->OMGetRenderTargetsAndUnorderedAccessViews(
			0,
			nullptr,
			nullptr,
			0,
			static_cast<UINT>(uavs.size()),
			uavs.data());
		auto releaseUAVs = ScopeExit([&]() {
			for (auto* uav : uavs) {
				if (uav)
					uav->Release();
			}
		});
		std::string uavText;
		for (uint32_t index = 0; index < uavs.size(); ++index) {
			if (!uavs[index])
				continue;
			if (!uavText.empty())
				uavText += ';';
			uavText += std::format("{}:{}", index, DescribeVRMenuPresentationTraceView(uavs[index]));
		}
		std::array<ID3D11UnorderedAccessView*, D3D11_PS_CS_UAV_REGISTER_COUNT> computeUAVs{};
		a_context->CSGetUnorderedAccessViews(
			0,
			static_cast<UINT>(computeUAVs.size()),
			computeUAVs.data());
		auto releaseComputeUAVs = ScopeExit([&]() {
			for (auto* uav : computeUAVs) {
				if (uav)
					uav->Release();
			}
		});
		std::string computeUAVText;
		for (uint32_t index = 0; index < computeUAVs.size(); ++index) {
			if (!computeUAVs[index])
				continue;
			if (!computeUAVText.empty())
				computeUAVText += ';';
			computeUAVText += std::format(
				"{}:{}",
				index,
				DescribeVRMenuPresentationTraceView(computeUAVs[index]));
		}

		return std::format(
			"blend(state=0x{:X},default={},alphaToCoverage={},independent={},factor=[{:.6f},{:.6f},{:.6f},{:.6f}],sampleMask=0x{:X},targets=[{}]) rasterizer(state=0x{:X},default={},fill={},cull={},frontCCW={},depthBias={},depthBiasClamp={:.6f},slopeScaledDepthBias={:.6f},depthClip={},scissor={},multisample={},antialiasedLine={}) topology={} viewports(count={},values=[{}]) scissors(count={},values=[{}]) uavs(om=[{}],compute=[{}]) {}",
			GetCOMIdentityAddress(blendState),
			blendState == nullptr,
			blendDesc.AlphaToCoverageEnable != FALSE,
			blendDesc.IndependentBlendEnable != FALSE,
			blendFactor[0],
			blendFactor[1],
			blendFactor[2],
			blendFactor[3],
			sampleMask,
			blendTargets,
			GetCOMIdentityAddress(rasterizerState),
			rasterizerState == nullptr,
			static_cast<uint32_t>(rasterizerDesc.FillMode),
			static_cast<uint32_t>(rasterizerDesc.CullMode),
			rasterizerDesc.FrontCounterClockwise != FALSE,
			rasterizerDesc.DepthBias,
			rasterizerDesc.DepthBiasClamp,
			rasterizerDesc.SlopeScaledDepthBias,
			rasterizerDesc.DepthClipEnable != FALSE,
			rasterizerDesc.ScissorEnable != FALSE,
			rasterizerDesc.MultisampleEnable != FALSE,
			rasterizerDesc.AntialiasedLineEnable != FALSE,
			static_cast<uint32_t>(topology),
			viewportCount,
			viewportText,
			scissorCount,
			scissorText,
			uavText.empty() ? "none" : uavText,
			computeUAVText.empty() ? "none" : computeUAVText,
			DescribeVRMenuPresentationTraceDepthState(a_context).text);
	}

	std::string DescribeVRMenuPresentationTraceDrawPipelineIdentity(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return "drawPipeline=null-context";

		ID3D11InputLayout* inputLayout = nullptr;
		ID3D11Buffer* indexBuffer = nullptr;
		DXGI_FORMAT indexFormat = DXGI_FORMAT_UNKNOWN;
		UINT indexOffset = 0;
		a_context->IAGetInputLayout(&inputLayout);
		a_context->IAGetIndexBuffer(&indexBuffer, &indexFormat, &indexOffset);
		auto releaseIA = ScopeExit([&]() {
			if (inputLayout)
				inputLayout->Release();
			if (indexBuffer)
				indexBuffer->Release();
		});

		std::array<ID3D11Buffer*, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> vertexBuffers{};
		std::array<UINT, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> strides{};
		std::array<UINT, D3D11_IA_VERTEX_INPUT_RESOURCE_SLOT_COUNT> offsets{};
		a_context->IAGetVertexBuffers(
			0,
			static_cast<UINT>(vertexBuffers.size()),
			vertexBuffers.data(),
			strides.data(),
			offsets.data());
		auto releaseVertexBuffers = ScopeExit([&]() {
			for (auto* buffer : vertexBuffers) {
				if (buffer)
					buffer->Release();
			}
		});
		std::string vertexBufferText;
		for (uint32_t slot = 0; slot < vertexBuffers.size(); ++slot) {
			if (!vertexBuffers[slot])
				continue;
			if (!vertexBufferText.empty())
				vertexBufferText += ';';
			vertexBufferText += std::format(
				"{}(buffer=0x{:X},stride={},offset={})",
				slot,
				GetCOMIdentityAddress(vertexBuffers[slot]),
				strides[slot],
				offsets[slot]);
		}

		ID3D11VertexShader* vs = nullptr;
		ID3D11HullShader* hs = nullptr;
		ID3D11DomainShader* ds = nullptr;
		ID3D11GeometryShader* gs = nullptr;
		ID3D11PixelShader* ps = nullptr;
		ID3D11ComputeShader* cs = nullptr;
		a_context->VSGetShader(&vs, nullptr, nullptr);
		a_context->HSGetShader(&hs, nullptr, nullptr);
		a_context->DSGetShader(&ds, nullptr, nullptr);
		a_context->GSGetShader(&gs, nullptr, nullptr);
		a_context->PSGetShader(&ps, nullptr, nullptr);
		a_context->CSGetShader(&cs, nullptr, nullptr);
		auto releaseShaders = ScopeExit([&]() {
			if (vs)
				vs->Release();
			if (hs)
				hs->Release();
			if (ds)
				ds->Release();
			if (gs)
				gs->Release();
			if (ps)
				ps->Release();
			if (cs)
				cs->Release();
		});

		std::array<ID3D11Buffer*, D3D11_SO_BUFFER_SLOT_COUNT> streamOutputBuffers{};
		a_context->SOGetTargets(
			static_cast<UINT>(streamOutputBuffers.size()),
			streamOutputBuffers.data());
		auto releaseStreamOutputBuffers = ScopeExit([&]() {
			for (auto* buffer : streamOutputBuffers) {
				if (buffer)
					buffer->Release();
			}
		});
		std::string streamOutputText;
		for (uint32_t slot = 0; slot < streamOutputBuffers.size(); ++slot) {
			if (!streamOutputBuffers[slot])
				continue;
			if (!streamOutputText.empty())
				streamOutputText += ';';
			streamOutputText += std::format(
				"{}:0x{:X}",
				slot,
				GetCOMIdentityAddress(streamOutputBuffers[slot]));
		}

		return std::format(
			"context(identity=0x{:X},vtable=0x{:X},type={}) shaders(vs=0x{:X},hs=0x{:X},ds=0x{:X},gs=0x{:X},ps=0x{:X},cs=0x{:X},engineVS={},enginePS={}) ia(layout=0x{:X},index(buffer=0x{:X},format={},offset={}),vertexBuffers=[{}]) streamOutput=[{}]",
			reinterpret_cast<std::uintptr_t>(a_context),
			reinterpret_cast<std::uintptr_t>(*reinterpret_cast<std::uintptr_t**>(a_context)),
			static_cast<uint32_t>(a_context->GetType()),
			GetCOMIdentityAddress(vs),
			GetCOMIdentityAddress(hs),
			GetCOMIdentityAddress(ds),
			GetCOMIdentityAddress(gs),
			GetCOMIdentityAddress(ps),
			GetCOMIdentityAddress(cs),
			globals::game::currentVertexShader && *globals::game::currentVertexShader ?
				(*globals::game::currentVertexShader)->id :
				0u,
			globals::game::currentPixelShader && *globals::game::currentPixelShader ?
				(*globals::game::currentPixelShader)->id :
				0u,
			GetCOMIdentityAddress(inputLayout),
			GetCOMIdentityAddress(indexBuffer),
			static_cast<uint32_t>(indexFormat),
			indexOffset,
			vertexBufferText.empty() ? "none" : vertexBufferText,
			streamOutputText.empty() ? "none" : streamOutputText);
	}

	std::string DescribeVRMenuPresentationTracePixelShaderInputs(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return "none";

		std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
		a_context->PSGetShaderResources(0, static_cast<UINT>(views.size()), views.data());
		auto releaseViews = ScopeExit([&]() {
			for (auto* view : views) {
				if (view)
					view->Release();
			}
		});
		std::string text;
		for (uint32_t slot = 0; slot < views.size(); ++slot) {
			if (!views[slot])
				continue;
			if (!text.empty())
				text += "; ";
			text += std::format("{}:{}", slot, DescribeVRMenuPresentationTraceView(views[slot]));
		}
		return text.empty() ? "none" : text;
	}

	std::string DescribeVRMenuPresentationTraceComputeShaderInputs(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return "none";

		std::array<ID3D11ShaderResourceView*, D3D11_COMMONSHADER_INPUT_RESOURCE_SLOT_COUNT> views{};
		a_context->CSGetShaderResources(0, static_cast<UINT>(views.size()), views.data());
		auto releaseViews = ScopeExit([&]() {
			for (auto* view : views) {
				if (view)
					view->Release();
			}
		});
		std::string text;
		for (uint32_t slot = 0; slot < views.size(); ++slot) {
			if (!views[slot])
				continue;
			if (!text.empty())
				text += "; ";
			text += std::format("{}:{}", slot, DescribeVRMenuPresentationTraceView(views[slot]));
		}
		return text.empty() ? "none" : text;
	}

	struct VRMenuPresentationTraceCoverage
	{
		bool fullViewport = false;
		bool partialViewport = false;
		bool scissorEnabled = false;
		bool fullScissor = false;
		bool partialScissor = false;
	};

	VRMenuPresentationTraceCoverage GetVRMenuPresentationTraceCoverage(
		ID3D11DeviceContext* a_context,
		uint32_t a_width,
		uint32_t a_height)
	{
		VRMenuPresentationTraceCoverage result{};
		if (!a_context || a_width == 0 || a_height == 0)
			return result;

		std::array<D3D11_VIEWPORT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> viewports{};
		UINT viewportCount = static_cast<UINT>(viewports.size());
		a_context->RSGetViewports(&viewportCount, viewports.data());
		for (uint32_t index = 0; index < viewportCount; ++index) {
			const auto& viewport = viewports[index];
			if (viewport.TopLeftX <= 0.0f && viewport.TopLeftY <= 0.0f &&
				viewport.TopLeftX + viewport.Width >= static_cast<float>(a_width) &&
				viewport.TopLeftY + viewport.Height >= static_cast<float>(a_height)) {
				result.fullViewport = true;
			}
		}
		result.partialViewport = !result.fullViewport;

		ID3D11RasterizerState* rasterizerState = nullptr;
		a_context->RSGetState(&rasterizerState);
		auto releaseRasterizerState = ScopeExit([&]() {
			if (rasterizerState)
				rasterizerState->Release();
		});
		if (rasterizerState) {
			D3D11_RASTERIZER_DESC desc{};
			rasterizerState->GetDesc(&desc);
			result.scissorEnabled = desc.ScissorEnable != FALSE;
		}
		if (!result.scissorEnabled) {
			result.fullScissor = true;
			return result;
		}

		std::array<D3D11_RECT, D3D11_VIEWPORT_AND_SCISSORRECT_OBJECT_COUNT_PER_PIPELINE> scissors{};
		UINT scissorCount = static_cast<UINT>(scissors.size());
		a_context->RSGetScissorRects(&scissorCount, scissors.data());
		for (uint32_t index = 0; index < scissorCount; ++index) {
			const auto& scissor = scissors[index];
			if (scissor.left <= 0 && scissor.top <= 0 &&
				scissor.right >= static_cast<LONG>(a_width) &&
				scissor.bottom >= static_cast<LONG>(a_height)) {
				result.fullScissor = true;
			}
		}
		result.partialScissor = !result.fullScissor;
		return result;
	}

	// Every tracked target may expose a primary and copy texture; retain headroom
	// for resources replaced during a DrawInterface call.
	constexpr uint32_t kVRMenuPresentationTraceMaxPassResources =
		static_cast<uint32_t>(kVRMenuPresentationTraceTargets.size()) * 2u + 16u;
	constexpr uint32_t kVRMenuPresentationTraceMaxGenerationResources = 32u;
	constexpr uint64_t kVRMenuPresentationTraceHashOffset = 14695981039346656037ull;
	constexpr uint64_t kVRMenuPresentationTraceHashPrime = 1099511628211ull;
	enum class VRMenuPresentationTraceGenerationBoundary : uint8_t
	{
		Unknown,
		FirstDraw,
		ColorClear,
		FullCopy,
		PartialCopy,
		FullResolve,
		PartialResolve,
		FullUpdate,
		PartialUpdate,
		AccumulatorEnd,
		DrawInterfaceEnd,
		FrameAdvance,
		OpenVRSubmit,
		MenuClose,
		SessionRearm,
	};

	std::string_view DescribeVRMenuPresentationTraceGenerationBoundary(
		VRMenuPresentationTraceGenerationBoundary a_boundary)
	{
		switch (a_boundary) {
		case VRMenuPresentationTraceGenerationBoundary::FirstDraw:
			return "first-draw";
		case VRMenuPresentationTraceGenerationBoundary::ColorClear:
			return "color-clear";
		case VRMenuPresentationTraceGenerationBoundary::FullCopy:
			return "full-copy";
		case VRMenuPresentationTraceGenerationBoundary::PartialCopy:
			return "partial-copy";
		case VRMenuPresentationTraceGenerationBoundary::FullResolve:
			return "full-resolve";
		case VRMenuPresentationTraceGenerationBoundary::PartialResolve:
			return "partial-resolve";
		case VRMenuPresentationTraceGenerationBoundary::FullUpdate:
			return "full-update";
		case VRMenuPresentationTraceGenerationBoundary::PartialUpdate:
			return "partial-update";
		case VRMenuPresentationTraceGenerationBoundary::AccumulatorEnd:
			return "accumulator-end";
		case VRMenuPresentationTraceGenerationBoundary::DrawInterfaceEnd:
			return "draw-interface-end";
		case VRMenuPresentationTraceGenerationBoundary::FrameAdvance:
			return "frame-advance";
		case VRMenuPresentationTraceGenerationBoundary::OpenVRSubmit:
			return "openvr-submit";
		case VRMenuPresentationTraceGenerationBoundary::MenuClose:
			return "menu-close";
		case VRMenuPresentationTraceGenerationBoundary::SessionRearm:
			return "session-rearm";
		default:
			return "unknown";
		}
	}

	struct VRMenuPresentationTraceGenerationSnapshot
	{
		bool found = false;
		uint32_t session = 0;
		uint32_t beginFrame = 0;
		uint32_t lastWriteFrame = 0;
		RE::RENDER_TARGETS::RENDER_TARGET target = RE::RENDER_TARGETS::kPROJECTEDMENU;
		std::uintptr_t resourceIdentity = 0;
		uint64_t generation = 0;
		uint64_t firstWriteSequence = 0;
		uint64_t lastWriteSequence = 0;
		uint64_t beginEpoch = 0;
		uint64_t lastWriterEpoch = 0;
		uint32_t draws = 0;
		uint32_t operations = 0;
		bool complete = false;
		VRMenuPresentationTraceGenerationBoundary beginBoundary =
			VRMenuPresentationTraceGenerationBoundary::Unknown;
		VRMenuPresentationTraceGenerationBoundary completionBoundary =
			VRMenuPresentationTraceGenerationBoundary::Unknown;
	};

	using VRMenuPresentationTraceGenerationState = VRMenuPresentationTraceGenerationSnapshot;

	static std::mutex g_vrMenuPresentationTraceGenerationMutex;
	static std::array<VRMenuPresentationTraceGenerationState, kVRMenuPresentationTraceMaxGenerationResources>
		g_vrMenuPresentationTraceGenerationStates{};
	static std::atomic_uint64_t g_vrMenuPresentationTraceNextGeneration{ 0 };
	static std::atomic_uint64_t g_vrMenuPresentationTraceNextGenerationWrite{ 0 };

	bool IsVRMenuPresentationTraceGenerationResource(const VRMenuCompositionTargetMatch& a_match)
	{
		return a_match.matched && a_match.resourceIdentity != 0 &&
		       (a_match.target == RE::RENDER_TARGETS::kPROJECTEDMENU ||
				   a_match.target == RE::RENDER_TARGETS::kHUDMENU);
	}

	VRMenuPresentationTraceGenerationState* FindVRMenuPresentationTraceGenerationStateLocked(
		const VRMenuCompositionTargetMatch& a_match,
		bool a_add)
	{
		VRMenuPresentationTraceGenerationState* freeState = nullptr;
		VRMenuPresentationTraceGenerationState* recyclableState = nullptr;
		for (auto& state : g_vrMenuPresentationTraceGenerationStates) {
			if (state.found && state.resourceIdentity == a_match.resourceIdentity && state.target == a_match.target)
				return &state;
			if (!state.found && !freeState)
				freeState = &state;
			if (state.found &&
				(!recyclableState || state.lastWriteSequence < recyclableState->lastWriteSequence)) {
				recyclableState = &state;
			}
		}
		if (!a_add)
			return nullptr;
		if (!freeState)
			freeState = recyclableState;
		if (!freeState)
			return nullptr;
		*freeState = {};
		freeState->found = true;
		freeState->target = a_match.target;
		freeState->resourceIdentity = a_match.resourceIdentity;
		return freeState;
	}

	VRMenuPresentationTraceGenerationSnapshot RecordVRMenuPresentationTraceGenerationWrite(
		const VRMenuCompositionTargetMatch& a_match,
		VRMenuPresentationTraceGenerationBoundary a_boundary,
		bool a_forceNewGeneration,
		bool a_draw)
	{
		if (!IsVRMenuPresentationTraceGenerationResource(a_match))
			return {};

		std::scoped_lock lock(g_vrMenuPresentationTraceGenerationMutex);
		auto* state = FindVRMenuPresentationTraceGenerationStateLocked(a_match, true);
		if (!state)
			return {};
		const uint32_t session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		const uint32_t frame = GetVRMenuPresentationTraceFrame();
		const bool beginGeneration = a_forceNewGeneration || state->generation == 0 ||
		                             state->session != session || state->complete || state->lastWriteFrame != frame;
		if (beginGeneration) {
			const auto target = state->target;
			const auto identity = state->resourceIdentity;
			*state = {};
			state->found = true;
			state->target = target;
			state->resourceIdentity = identity;
			state->session = session;
			state->beginFrame = frame;
			state->generation =
				g_vrMenuPresentationTraceNextGeneration.fetch_add(1, std::memory_order_acq_rel) + 1u;
			state->beginEpoch = GetCurrentVRMenuPresentationTraceAccumulatorEpochId();
			state->beginBoundary = a_boundary;
		}
		const uint64_t writeSequence =
			g_vrMenuPresentationTraceNextGenerationWrite.fetch_add(1, std::memory_order_acq_rel) + 1u;
		if (state->firstWriteSequence == 0)
			state->firstWriteSequence = writeSequence;
		state->lastWriteSequence = writeSequence;
		state->lastWriteFrame = frame;
		state->lastWriterEpoch = GetCurrentVRMenuPresentationTraceAccumulatorEpochId();
		state->draws += a_draw ? 1u : 0u;
		state->operations += a_draw ? 0u : 1u;
		return *state;
	}

	VRMenuPresentationTraceGenerationSnapshot GetVRMenuPresentationTraceGeneration(
		const VRMenuCompositionTargetMatch& a_match)
	{
		if (!IsVRMenuPresentationTraceGenerationResource(a_match))
			return {};
		std::scoped_lock lock(g_vrMenuPresentationTraceGenerationMutex);
		const auto* state = FindVRMenuPresentationTraceGenerationStateLocked(a_match, false);
		return state ? *state : VRMenuPresentationTraceGenerationSnapshot{};
	}

	void CompleteVRMenuPresentationTraceGeneration(
		const VRMenuCompositionTargetMatch& a_match,
		uint64_t a_generation,
		VRMenuPresentationTraceGenerationBoundary a_boundary)
	{
		if (!IsVRMenuPresentationTraceGenerationResource(a_match) || a_generation == 0)
			return;
		std::scoped_lock lock(g_vrMenuPresentationTraceGenerationMutex);
		auto* state = FindVRMenuPresentationTraceGenerationStateLocked(a_match, false);
		if (state && state->generation == a_generation) {
			state->complete = true;
			state->completionBoundary = a_boundary;
		}
	}

	void CompleteVRMenuPresentationTraceGenerationsForEpoch(uint64_t a_epoch)
	{
		if (a_epoch == 0)
			return;
		std::scoped_lock lock(g_vrMenuPresentationTraceGenerationMutex);
		for (auto& state : g_vrMenuPresentationTraceGenerationStates) {
			if (!state.found || state.complete || state.lastWriterEpoch != a_epoch)
				continue;
			state.complete = true;
			state.completionBoundary = VRMenuPresentationTraceGenerationBoundary::AccumulatorEnd;
		}
	}

	void ResetVRMenuPresentationTraceGenerations()
	{
		std::scoped_lock lock(g_vrMenuPresentationTraceGenerationMutex);
		g_vrMenuPresentationTraceGenerationStates = {};
	}

	std::string DescribeVRMenuPresentationTraceGeneration(
		const VRMenuPresentationTraceGenerationSnapshot& a_generation)
	{
		if (!a_generation.found)
			return "generation=unobserved";
		return std::format(
			"generation={} complete={} begin={} completion={} session={} frame(begin={},lastWrite={}) writeSequence(first={},last={}) epoch(begin={},lastWriter={}) writes(draws={},operations={})",
			a_generation.generation,
			a_generation.complete,
			DescribeVRMenuPresentationTraceGenerationBoundary(a_generation.beginBoundary),
			DescribeVRMenuPresentationTraceGenerationBoundary(a_generation.completionBoundary),
			a_generation.session,
			a_generation.beginFrame,
			a_generation.lastWriteFrame,
			a_generation.firstWriteSequence,
			a_generation.lastWriteSequence,
			a_generation.beginEpoch,
			a_generation.lastWriterEpoch,
			a_generation.draws,
			a_generation.operations);
	}

	std::string DescribeVRMenuPresentationTraceCurrentGenerations()
	{
		std::scoped_lock lock(g_vrMenuPresentationTraceGenerationMutex);
		std::string result;
		const uint32_t session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		for (const auto& state : g_vrMenuPresentationTraceGenerationStates) {
			if (!state.found || state.session != session)
				continue;
			if (!result.empty())
				result += "; ";
			result += std::format(
				"target={} id=0x{:X} {}",
				state.target == RE::RENDER_TARGETS::kPROJECTEDMENU ? "PROJECTEDMENU" : "HUDMENU",
				state.resourceIdentity,
				DescribeVRMenuPresentationTraceGeneration(state));
		}
		return result.empty() ? "none" : result;
	}

	struct VRMenuPresentationTracePassResource
	{
		VRMenuCompositionTargetMatch resource{};
		uint32_t draws = 0;
		uint32_t clearColor = 0;
		uint32_t fullColorClear = 0;
		uint32_t clearDepth = 0;
		uint32_t copyIn = 0;
		uint32_t copyOut = 0;
		uint32_t fullCopyIn = 0;
		uint32_t partialCopyIn = 0;
		uint32_t resolveIn = 0;
		uint32_t resolveOut = 0;
		uint32_t updates = 0;
		uint32_t fullUpdates = 0;
		uint32_t partialUpdates = 0;
		uint32_t fullViewportDraws = 0;
		uint32_t partialViewportDraws = 0;
		uint32_t scissorEnabledDraws = 0;
		uint32_t fullScissorDraws = 0;
		uint32_t partialScissorDraws = 0;
		uint32_t renderMode24Draws = 0;
		uint32_t renderModeOtherDraws = 0;
		uint32_t renderModeUnknownDraws = 0;
		uint32_t depthBoundDraws = 0;
		uint32_t depthEnabledDraws = 0;
		uint32_t depthDisabledDraws = 0;
		uint32_t depthWriteDraws = 0;
		uint32_t stencilDraws = 0;
		uint32_t insideDrawInterfaceDraws = 0;
		uint32_t outsideDrawInterfaceDraws = 0;
		uint32_t higherCallDraws = 0;
		uint32_t directCallDraws = 0;
		uint32_t renderScaleActiveDraws = 0;
		uint32_t renderScaleInactiveDraws = 0;
		uint32_t presentationUpscalingActiveDraws = 0;
		uint32_t presentationUpscalingInactiveDraws = 0;
		uint32_t firstDrawOrder = std::numeric_limits<uint32_t>::max();
		uint32_t firstColorClearOrder = std::numeric_limits<uint32_t>::max();
		uint32_t firstFullReplaceOrder = std::numeric_limits<uint32_t>::max();
		uint64_t drawSignature = kVRMenuPresentationTraceHashOffset;
		uint64_t firstGeneration = 0;
		uint64_t lastGeneration = 0;
		uint64_t firstWriterEpoch = 0;
		uint64_t lastWriterEpoch = 0;
		uint64_t firstObservedEpoch = 0;
		uint64_t lastObservedEpoch = 0;
		bool hasObservedEpoch = false;
		std::string firstDrawOperation;
		std::string firstDrawArguments;
		std::string lastDrawOperation;
		std::string lastDrawArguments;
		std::uintptr_t firstD3DVertexShader = 0;
		std::uintptr_t firstD3DPixelShader = 0;
		std::uintptr_t lastD3DVertexShader = 0;
		std::uintptr_t lastD3DPixelShader = 0;
		uint32_t firstEngineVertexShader = 0;
		uint32_t firstEnginePixelShader = 0;
		uint32_t lastEngineVertexShader = 0;
		uint32_t lastEnginePixelShader = 0;
		VRMenuPresentationTraceHigherCallContext firstHigherCall{};
		VRMenuPresentationTraceHigherCallContext lastHigherCall{};
	};

	struct VRMenuPresentationTraceProducerPass
	{
		bool active = false;
		uint32_t session = 0;
		uint32_t frame = 0;
		uint32_t menuMask = 0;
		uint32_t operationOrder = 0;
		uint32_t totalDrawCalls = 0;
		uint32_t resourceCount = 0;
		uint32_t droppedResources = 0;
		std::array<VRMenuPresentationTracePassResource, kVRMenuPresentationTraceMaxPassResources> resources{};
	};
	static thread_local VRMenuPresentationTraceProducerPass g_vrMenuPresentationTraceProducerPass{};
	static std::mutex g_vrMenuPresentationTraceGlobalOutputMutex;
	static VRMenuPresentationTraceProducerPass g_vrMenuPresentationTraceGlobalOutputPass{};

	void AttachVRMenuPresentationTraceGeneration(
		VRMenuPresentationTracePassResource& a_resource,
		const VRMenuPresentationTraceGenerationSnapshot& a_generation)
	{
		if (!a_generation.found)
			return;
		if (a_resource.firstGeneration == 0) {
			a_resource.firstGeneration = a_generation.generation;
			a_resource.firstWriterEpoch = a_generation.lastWriterEpoch;
		}
		a_resource.lastGeneration = a_generation.generation;
		a_resource.lastWriterEpoch = a_generation.lastWriterEpoch;
	}

	void AttachVRMenuPresentationTraceEpoch(VRMenuPresentationTracePassResource& a_resource)
	{
		const uint64_t epoch = GetCurrentVRMenuPresentationTraceAccumulatorEpochId();
		if (!a_resource.hasObservedEpoch) {
			a_resource.firstObservedEpoch = epoch;
			a_resource.hasObservedEpoch = true;
		}
		a_resource.lastObservedEpoch = epoch;
	}

	VRMenuPresentationTraceGenerationBoundary GetVRMenuPresentationTraceCompletionBoundary(
		std::string_view a_reason)
	{
		if (a_reason == "draw-interface-end")
			return VRMenuPresentationTraceGenerationBoundary::DrawInterfaceEnd;
		if (a_reason == "frame-advance")
			return VRMenuPresentationTraceGenerationBoundary::FrameAdvance;
		if (a_reason == "openvr-submit")
			return VRMenuPresentationTraceGenerationBoundary::OpenVRSubmit;
		if (a_reason == "session-rearm")
			return VRMenuPresentationTraceGenerationBoundary::SessionRearm;
		if (a_reason.find("menu-close") != std::string_view::npos)
			return VRMenuPresentationTraceGenerationBoundary::MenuClose;
		return VRMenuPresentationTraceGenerationBoundary::Unknown;
	}

	void CompleteVRMenuPresentationTracePassGenerations(
		const VRMenuPresentationTraceProducerPass& a_pass,
		std::string_view a_reason)
	{
		const auto boundary = GetVRMenuPresentationTraceCompletionBoundary(a_reason);
		for (uint32_t index = 0; index < a_pass.resourceCount; ++index) {
			const auto& resource = a_pass.resources[index];
			CompleteVRMenuPresentationTraceGeneration(
				resource.resource,
				resource.lastGeneration,
				boundary);
		}
	}

	void HashVRMenuPresentationTraceValue(uint64_t& a_hash, std::string_view a_value)
	{
		for (const unsigned char character : a_value) {
			a_hash ^= character;
			a_hash *= kVRMenuPresentationTraceHashPrime;
		}
	}

	VRMenuPresentationTracePassResource* FindOrAddVRMenuPresentationTracePassResource(
		VRMenuPresentationTraceProducerPass& a_pass,
		const VRMenuCompositionTargetMatch& a_match)
	{
		if (!a_pass.active || !a_match.matched || a_match.resourceIdentity == 0)
			return nullptr;

		for (uint32_t index = 0; index < a_pass.resourceCount; ++index) {
			if (a_pass.resources[index].resource.resourceIdentity == a_match.resourceIdentity) {
				if (a_match.viewIdentity != 0)
					a_pass.resources[index].resource.viewIdentity = a_match.viewIdentity;
				return &a_pass.resources[index];
			}
		}
		if (a_pass.resourceCount >= a_pass.resources.size()) {
			++a_pass.droppedResources;
			return nullptr;
		}

		auto& resource = a_pass.resources[a_pass.resourceCount++];
		resource = {};
		resource.resource = a_match;
		resource.drawSignature = kVRMenuPresentationTraceHashOffset;
		return &resource;
	}

	VRMenuPresentationTracePassResource* FindOrAddVRMenuPresentationTracePassResource(
		const VRMenuCompositionTargetMatch& a_match)
	{
		return FindOrAddVRMenuPresentationTracePassResource(g_vrMenuPresentationTraceProducerPass, a_match);
	}

	void BeginVRMenuPresentationTraceProducerPass(uint32_t a_session, uint32_t a_menuMask)
	{
		g_vrMenuPresentationTraceProducerPass = {};
		auto& pass = g_vrMenuPresentationTraceProducerPass;
		pass.active = true;
		pass.session = a_session;
		pass.frame = GetVRMenuPresentationTraceFrame();
		pass.menuMask = a_menuMask;
	}

	void RecordVRMenuPresentationTraceProducerDraw(
		ID3D11DeviceContext* a_context,
		std::string_view a_operation,
		std::string_view a_arguments)
	{
		auto& pass = g_vrMenuPresentationTraceProducerPass;
		if (!pass.active || !a_context ||
			pass.session != g_vrMenuPresentationTraceSession.load(std::memory_order_acquire)) {
			return;
		}

		++pass.totalDrawCalls;
		const uint32_t operationOrder = ++pass.operationOrder;

		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};
		ID3D11DepthStencilView* dsv = nullptr;
		a_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
		auto releaseViews = ScopeExit([&]() {
			for (auto* rtv : rtvs) {
				if (rtv)
					rtv->Release();
			}
			if (dsv)
				dsv->Release();
		});

		std::array<VRMenuCompositionTargetMatch, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> matches{};
		bool hasTrackedOutput = false;
		for (uint32_t index = 0; index < rtvs.size(); ++index) {
			hasTrackedOutput |= TryResolveVRMenuCompositionView(rtvs[index], matches[index]);
		}
		if (!hasTrackedOutput)
			return;

		const uint32_t renderMode = GetCurrentVRMenuPresentationTraceAccumulatorMode();
		const auto depth = DescribeVRMenuPresentationTraceDepthState(a_context, false);
		const uint32_t engineVS = globals::game::currentVertexShader && *globals::game::currentVertexShader ?
		                              (*globals::game::currentVertexShader)->id :
		                              0u;
		const uint32_t enginePS = globals::game::currentPixelShader && *globals::game::currentPixelShader ?
		                              (*globals::game::currentPixelShader)->id :
		                              0u;
		const auto& upscaling = globals::features::upscaling;
		const bool renderScaleActive = upscaling.IsVRRenderScaleModeActive();
		const bool presentationUpscalingActive = upscaling.IsPresentationUpscalingActive();

		for (const auto& match : matches) {
			if (!match.matched)
				continue;
			auto* resource = FindOrAddVRMenuPresentationTracePassResource(match);
			if (!resource)
				continue;

			AttachVRMenuPresentationTraceEpoch(*resource);
			++resource->draws;
			AttachVRMenuPresentationTraceGeneration(
				*resource,
				GetVRMenuPresentationTraceGeneration(match));
			resource->firstDrawOrder = std::min(resource->firstDrawOrder, operationOrder);
			const auto coverage = GetVRMenuPresentationTraceCoverage(a_context, match.width, match.height);
			resource->fullViewportDraws += coverage.fullViewport ? 1u : 0u;
			resource->partialViewportDraws += coverage.partialViewport ? 1u : 0u;
			resource->scissorEnabledDraws += coverage.scissorEnabled ? 1u : 0u;
			resource->fullScissorDraws += coverage.fullScissor ? 1u : 0u;
			resource->partialScissorDraws += coverage.partialScissor ? 1u : 0u;
			if (renderMode == 24u) {
				++resource->renderMode24Draws;
			} else if (renderMode == kVRMenuPresentationTraceUnknownRenderMode) {
				++resource->renderModeUnknownDraws;
			} else {
				++resource->renderModeOtherDraws;
			}
			resource->depthBoundDraws += dsv ? 1u : 0u;
			resource->depthEnabledDraws += depth.enabled ? 1u : 0u;
			resource->depthDisabledDraws += depth.enabled ? 0u : 1u;
			resource->depthWriteDraws += depth.writes ? 1u : 0u;
			resource->stencilDraws += depth.stencil ? 1u : 0u;
			resource->insideDrawInterfaceDraws += g_vrMenuPresentationTraceDrawInterfaceDepth != 0 ? 1u : 0u;
			resource->outsideDrawInterfaceDraws += g_vrMenuPresentationTraceDrawInterfaceDepth == 0 ? 1u : 0u;
			resource->higherCallDraws += g_vrMenuPresentationTraceHigherCallDepth != 0 ? 1u : 0u;
			resource->directCallDraws += g_vrMenuPresentationTraceDirectDrawDepth != 0 ? 1u : 0u;
			resource->renderScaleActiveDraws += renderScaleActive ? 1u : 0u;
			resource->renderScaleInactiveDraws += renderScaleActive ? 0u : 1u;
			resource->presentationUpscalingActiveDraws += presentationUpscalingActive ? 1u : 0u;
			resource->presentationUpscalingInactiveDraws += presentationUpscalingActive ? 0u : 1u;
			HashVRMenuPresentationTraceValue(resource->drawSignature, a_operation);
			HashVRMenuPresentationTraceValue(resource->drawSignature, a_arguments);
			resource->drawSignature ^= engineVS;
			resource->drawSignature *= kVRMenuPresentationTraceHashPrime;
			resource->drawSignature ^= enginePS;
			resource->drawSignature *= kVRMenuPresentationTraceHashPrime;
		}
	}

	void FlushVRMenuPresentationTraceProducerPass(std::string_view a_reason)
	{
		auto& pass = g_vrMenuPresentationTraceProducerPass;
		if (!pass.active)
			return;
		const auto passSnapshot = pass;
		pass = {};

		if (!IsVRMenuPresentationTraceActive() ||
			passSnapshot.session != g_vrMenuPresentationTraceSession.load(std::memory_order_acquire)) {
			return;
		}
		CompleteVRMenuPresentationTracePassGenerations(passSnapshot, a_reason);

		g_vrMenuPresentationTraceCounters.producerPasses.fetch_add(1, std::memory_order_acq_rel);
		g_vrMenuPresentationTraceCounters.producerResources.fetch_add(passSnapshot.resourceCount, std::memory_order_acq_rel);
		g_vrMenuPresentationTraceCounters.producerDroppedResources.fetch_add(
			passSnapshot.droppedResources,
			std::memory_order_acq_rel);
		if (passSnapshot.resourceCount == 0) {
			LogVRMenuPresentationTraceLazy(
				"menu-producer-pass",
				[&]() { return std::format(
							"reason={} passFrame={} result=no-tracked-output totalDrawCalls={} droppedResources={} menus=\"{}\" {}",
							a_reason,
							passSnapshot.frame,
							passSnapshot.totalDrawCalls,
							passSnapshot.droppedResources,
							DescribeVRMenuPresentationTraceMenuMask(passSnapshot.menuMask),
							GetVRMenuPresentationTraceScopeDescription()); });
			return;
		}

		for (uint32_t index = 0; index < passSnapshot.resourceCount; ++index) {
			const auto& resource = passSnapshot.resources[index];
			const auto generation = GetVRMenuPresentationTraceGeneration(resource.resource);
			const bool colorClearBeforeDraw = resource.draws != 0 &&
			                                  resource.firstColorClearOrder < resource.firstDrawOrder;
			const bool fullReplaceBeforeDraw = resource.draws != 0 &&
			                                   resource.firstFullReplaceOrder < resource.firstDrawOrder;
			const bool partialEvidence = resource.partialCopyIn != 0 || resource.partialUpdates != 0 ||
			                             resource.partialViewportDraws != 0 || resource.partialScissorDraws != 0;
			const std::string_view updateModel = resource.draws == 0 ?
			                                         "operations-only" :
			                                     colorClearBeforeDraw ?
			                                         "color-clear-then-redraw" :
			                                     fullReplaceBeforeDraw ?
			                                         "full-replace-then-draw" :
			                                     partialEvidence ?
			                                         "incremental-update-candidate" :
			                                         "redraw-without-observed-reset";
			g_vrMenuPresentationTraceCounters.producerDraws.fetch_add(resource.draws, std::memory_order_acq_rel);
			if (resource.draws == 0) {
				g_vrMenuPresentationTraceCounters.producerOperationsOnly.fetch_add(1, std::memory_order_acq_rel);
			} else if (colorClearBeforeDraw) {
				g_vrMenuPresentationTraceCounters.producerColorClearThenDraw.fetch_add(1, std::memory_order_acq_rel);
			} else if (fullReplaceBeforeDraw) {
				g_vrMenuPresentationTraceCounters.producerFullReplaceThenDraw.fetch_add(1, std::memory_order_acq_rel);
			} else if (partialEvidence) {
				g_vrMenuPresentationTraceCounters.producerIncrementalCandidates.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.producerWithoutObservedReset.fetch_add(1, std::memory_order_acq_rel);
			}

			LogVRMenuPresentationTraceLazy(
				"menu-producer-pass",
				[&]() { return std::format(
							"reason={} passFrame={} resource={} view=0x{:X} id=0x{:X} size={}x{} mips={} array={} samples={} format={} copy={} updateModel={} colorClearBeforeDraw={} fullReplaceBeforeDraw={} order(firstDraw={},firstColorClear={},firstFullReplace={}) draws={} drawSignature=0x{:X} epochs(observed={},first={},last={}) generation(first={},last={},firstWriterEpoch={},lastWriterEpoch={},current=({})) coverage(fullViewport={},partialViewport={},scissorEnabled={},fullScissor={},partialScissor={}) operations(clearColor={},fullColorClear={},clearDepth={},copyIn={},fullCopyIn={},partialCopyIn={},copyOut={},resolveIn={},resolveOut={},updates={},fullUpdates={},partialUpdates={}) accumulator(renderMode24={},other={},unknown={}) runtime(renderScaleActive={},renderScaleInactive={},presentationUpscalingActive={},presentationUpscalingInactive={}) depth(bound={},enabled={},disabled={},writes={},stencil={}) totalDrawCalls={} droppedResources={} menus=\"{}\" {}",
							a_reason,
							passSnapshot.frame,
							resource.resource.name,
							resource.resource.viewIdentity,
							resource.resource.resourceIdentity,
							resource.resource.width,
							resource.resource.height,
							resource.resource.mipLevels,
							resource.resource.arraySize,
							resource.resource.samples,
							static_cast<uint32_t>(resource.resource.format),
							resource.resource.usesTextureCopy,
							updateModel,
							colorClearBeforeDraw,
							fullReplaceBeforeDraw,
							resource.firstDrawOrder,
							resource.firstColorClearOrder,
							resource.firstFullReplaceOrder,
							resource.draws,
							resource.drawSignature,
							resource.hasObservedEpoch,
							resource.firstObservedEpoch,
							resource.lastObservedEpoch,
							resource.firstGeneration,
							resource.lastGeneration,
							resource.firstWriterEpoch,
							resource.lastWriterEpoch,
							DescribeVRMenuPresentationTraceGeneration(generation),
							resource.fullViewportDraws,
							resource.partialViewportDraws,
							resource.scissorEnabledDraws,
							resource.fullScissorDraws,
							resource.partialScissorDraws,
							resource.clearColor,
							resource.fullColorClear,
							resource.clearDepth,
							resource.copyIn,
							resource.fullCopyIn,
							resource.partialCopyIn,
							resource.copyOut,
							resource.resolveIn,
							resource.resolveOut,
							resource.updates,
							resource.fullUpdates,
							resource.partialUpdates,
							resource.renderMode24Draws,
							resource.renderModeOtherDraws,
							resource.renderModeUnknownDraws,
							resource.renderScaleActiveDraws,
							resource.renderScaleInactiveDraws,
							resource.presentationUpscalingActiveDraws,
							resource.presentationUpscalingInactiveDraws,
							resource.depthBoundDraws,
							resource.depthEnabledDraws,
							resource.depthDisabledDraws,
							resource.depthWriteDraws,
							resource.stencilDraws,
							passSnapshot.totalDrawCalls,
							passSnapshot.droppedResources,
							DescribeVRMenuPresentationTraceMenuMask(passSnapshot.menuMask),
							GetVRMenuPresentationTraceScopeDescription()); });
		}
	}

	bool IsVRMenuPresentationTraceGlobalOutput(const VRMenuCompositionTargetMatch& a_match)
	{
		return a_match.matched &&
		       (a_match.target == RE::RENDER_TARGETS::kPROJECTEDMENU ||
				   a_match.target == RE::RENDER_TARGETS::kHUDMENU);
	}

	void EmitVRMenuPresentationTraceGlobalOutputPass(
		const VRMenuPresentationTraceProducerPass& a_pass,
		std::string_view a_reason)
	{
		if (!a_pass.active || a_pass.resourceCount == 0 ||
			!IsVRMenuPresentationTraceActive() ||
			a_pass.session != g_vrMenuPresentationTraceSession.load(std::memory_order_acquire)) {
			return;
		}
		CompleteVRMenuPresentationTracePassGenerations(a_pass, a_reason);

		g_vrMenuPresentationTraceCounters.globalOutputPasses.fetch_add(1, std::memory_order_acq_rel);
		g_vrMenuPresentationTraceCounters.globalOutputResources.fetch_add(
			a_pass.resourceCount,
			std::memory_order_acq_rel);
		g_vrMenuPresentationTraceCounters.globalOutputDroppedResources.fetch_add(
			a_pass.droppedResources,
			std::memory_order_acq_rel);

		for (uint32_t index = 0; index < a_pass.resourceCount; ++index) {
			const auto& resource = a_pass.resources[index];
			const auto generation = GetVRMenuPresentationTraceGeneration(resource.resource);
			const bool colorClearBeforeDraw = resource.draws != 0 &&
			                                  resource.firstColorClearOrder < resource.firstDrawOrder;
			const bool fullReplaceBeforeDraw = resource.draws != 0 &&
			                                   resource.firstFullReplaceOrder < resource.firstDrawOrder;
			const bool partialEvidence = resource.partialCopyIn != 0 || resource.partialUpdates != 0 ||
			                             resource.partialViewportDraws != 0 || resource.partialScissorDraws != 0;
			const std::string_view updateModel = resource.draws == 0 ?
			                                         "operations-only" :
			                                     colorClearBeforeDraw ?
			                                         "color-clear-then-redraw" :
			                                     fullReplaceBeforeDraw ?
			                                         "full-replace-then-draw" :
			                                     partialEvidence ?
			                                         "incremental-update-candidate" :
			                                         "redraw-without-observed-reset";

			g_vrMenuPresentationTraceCounters.globalOutputDraws.fetch_add(resource.draws, std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.globalOutputInsideDrawInterface.fetch_add(
				resource.insideDrawInterfaceDraws,
				std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.globalOutputOutsideDrawInterface.fetch_add(
				resource.outsideDrawInterfaceDraws,
				std::memory_order_acq_rel);
			if (resource.draws == 0) {
				g_vrMenuPresentationTraceCounters.globalOutputOperationsOnly.fetch_add(1, std::memory_order_acq_rel);
			} else if (colorClearBeforeDraw) {
				g_vrMenuPresentationTraceCounters.globalOutputColorClearThenDraw.fetch_add(1, std::memory_order_acq_rel);
			} else if (fullReplaceBeforeDraw) {
				g_vrMenuPresentationTraceCounters.globalOutputFullReplaceThenDraw.fetch_add(1, std::memory_order_acq_rel);
			} else if (partialEvidence) {
				g_vrMenuPresentationTraceCounters.globalOutputIncrementalCandidates.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.globalOutputWithoutObservedReset.fetch_add(1, std::memory_order_acq_rel);
			}

			LogVRMenuPresentationTraceLazy(
				"menu-output-pass",
				[&]() { return std::format(
							"reason={} passFrame={} resource={} view=0x{:X} id=0x{:X} size={}x{} mips={} array={} samples={} format={} copy={} updateModel={} colorClearBeforeDraw={} fullReplaceBeforeDraw={} order(firstDraw={},firstColorClear={},firstFullReplace={}) draws={} drawSignature=0x{:X} epochs(observed={},first={},last={}) generation(first={},last={},firstWriterEpoch={},lastWriterEpoch={},current=({})) scope(drawInterfaceInside={},drawInterfaceOutside={},higher={},direct={}) runtime(renderScaleActive={},renderScaleInactive={},presentationUpscalingActive={},presentationUpscalingInactive={}) coverage(fullViewport={},partialViewport={},scissorEnabled={},fullScissor={},partialScissor={}) operations(clearColor={},fullColorClear={},clearDepth={},copyIn={},fullCopyIn={},partialCopyIn={},copyOut={},resolveIn={},resolveOut={},updates={},fullUpdates={},partialUpdates={}) accumulator(renderMode24={},other={},unknown={}) depth(bound={},enabled={},disabled={},writes={},stencil={}) totalTrackedOutputDrawCalls={} droppedResources={} menus=\"{}\" {}",
							a_reason,
							a_pass.frame,
							resource.resource.name,
							resource.resource.viewIdentity,
							resource.resource.resourceIdentity,
							resource.resource.width,
							resource.resource.height,
							resource.resource.mipLevels,
							resource.resource.arraySize,
							resource.resource.samples,
							static_cast<uint32_t>(resource.resource.format),
							resource.resource.usesTextureCopy,
							updateModel,
							colorClearBeforeDraw,
							fullReplaceBeforeDraw,
							resource.firstDrawOrder,
							resource.firstColorClearOrder,
							resource.firstFullReplaceOrder,
							resource.draws,
							resource.drawSignature,
							resource.hasObservedEpoch,
							resource.firstObservedEpoch,
							resource.lastObservedEpoch,
							resource.firstGeneration,
							resource.lastGeneration,
							resource.firstWriterEpoch,
							resource.lastWriterEpoch,
							DescribeVRMenuPresentationTraceGeneration(generation),
							resource.insideDrawInterfaceDraws,
							resource.outsideDrawInterfaceDraws,
							resource.higherCallDraws,
							resource.directCallDraws,
							resource.renderScaleActiveDraws,
							resource.renderScaleInactiveDraws,
							resource.presentationUpscalingActiveDraws,
							resource.presentationUpscalingInactiveDraws,
							resource.fullViewportDraws,
							resource.partialViewportDraws,
							resource.scissorEnabledDraws,
							resource.fullScissorDraws,
							resource.partialScissorDraws,
							resource.clearColor,
							resource.fullColorClear,
							resource.clearDepth,
							resource.copyIn,
							resource.fullCopyIn,
							resource.partialCopyIn,
							resource.copyOut,
							resource.resolveIn,
							resource.resolveOut,
							resource.updates,
							resource.fullUpdates,
							resource.partialUpdates,
							resource.renderMode24Draws,
							resource.renderModeOtherDraws,
							resource.renderModeUnknownDraws,
							resource.depthBoundDraws,
							resource.depthEnabledDraws,
							resource.depthDisabledDraws,
							resource.depthWriteDraws,
							resource.stencilDraws,
							a_pass.totalDrawCalls,
							a_pass.droppedResources,
							DescribeVRMenuPresentationTraceMenuMask(a_pass.menuMask),
							GetVRMenuPresentationTraceScopeDescription()); });
			if (resource.draws != 0) {
				LogVRMenuPresentationTraceLazy(
					"menu-output-sample",
					[&]() { return std::format(
								"passFrame={} resource={} id=0x{:X} first(operation={},arguments=({}),shaders(d3dVS=0x{:X},d3dPS=0x{:X},engineVS={},enginePS={}),higher(active={},readable={},wrapper=0x{:X},subject=0x{:X},flag={},mode={},selector={})) last(operation={},arguments=({}),shaders(d3dVS=0x{:X},d3dPS=0x{:X},engineVS={},enginePS={}),higher(active={},readable={},wrapper=0x{:X},subject=0x{:X},flag={},mode={},selector={})) menus=\"{}\" {}",
								a_pass.frame,
								resource.resource.name,
								resource.resource.resourceIdentity,
								resource.firstDrawOperation,
								resource.firstDrawArguments,
								resource.firstD3DVertexShader,
								resource.firstD3DPixelShader,
								resource.firstEngineVertexShader,
								resource.firstEnginePixelShader,
								resource.firstHigherCall.active,
								resource.firstHigherCall.valuesReadable,
								resource.firstHigherCall.wrapperIdentity,
								resource.firstHigherCall.subjectIdentity,
								static_cast<uint32_t>(resource.firstHigherCall.flag),
								resource.firstHigherCall.mode,
								static_cast<uint32_t>(resource.firstHigherCall.selector),
								resource.lastDrawOperation,
								resource.lastDrawArguments,
								resource.lastD3DVertexShader,
								resource.lastD3DPixelShader,
								resource.lastEngineVertexShader,
								resource.lastEnginePixelShader,
								resource.lastHigherCall.active,
								resource.lastHigherCall.valuesReadable,
								resource.lastHigherCall.wrapperIdentity,
								resource.lastHigherCall.subjectIdentity,
								static_cast<uint32_t>(resource.lastHigherCall.flag),
								resource.lastHigherCall.mode,
								static_cast<uint32_t>(resource.lastHigherCall.selector),
								DescribeVRMenuPresentationTraceMenuMask(a_pass.menuMask),
								GetVRMenuPresentationTraceScopeDescription()); });
			}
		}
	}

	template <class Callback>
	void UpdateVRMenuPresentationTraceGlobalOutputPass(Callback&& a_callback)
	{
		if (!IsVRMenuPresentationTraceActive())
			return;

		const uint32_t session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		const uint32_t frame = GetVRMenuPresentationTraceFrame();
		const uint32_t menuMask = g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
		VRMenuPresentationTraceProducerPass previousPass{};
		bool emitPreviousPass = false;
		{
			std::scoped_lock lock(g_vrMenuPresentationTraceGlobalOutputMutex);
			auto& pass = g_vrMenuPresentationTraceGlobalOutputPass;
			if (pass.active && (pass.session != session || pass.frame != frame)) {
				previousPass = pass;
				pass = {};
				emitPreviousPass = true;
			}
			if (!pass.active) {
				pass.active = true;
				pass.session = session;
				pass.frame = frame;
				pass.menuMask = menuMask;
			} else {
				pass.menuMask |= menuMask;
			}
			a_callback(pass);
		}
		if (emitPreviousPass)
			EmitVRMenuPresentationTraceGlobalOutputPass(previousPass, "frame-advance");
	}

	void FlushVRMenuPresentationTraceGlobalOutputPass(std::string_view a_reason)
	{
		VRMenuPresentationTraceProducerPass passSnapshot{};
		{
			std::scoped_lock lock(g_vrMenuPresentationTraceGlobalOutputMutex);
			if (!g_vrMenuPresentationTraceGlobalOutputPass.active)
				return;
			passSnapshot = g_vrMenuPresentationTraceGlobalOutputPass;
			g_vrMenuPresentationTraceGlobalOutputPass = {};
		}
		EmitVRMenuPresentationTraceGlobalOutputPass(passSnapshot, a_reason);
	}

	bool HasVRMenuPresentationTraceGlobalOutput(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return false;
		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};
		a_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), nullptr);
		auto releaseViews = ScopeExit([&]() {
			for (auto* rtv : rtvs) {
				if (rtv)
					rtv->Release();
			}
		});
		for (auto* rtv : rtvs) {
			VRMenuCompositionTargetMatch match{};
			if (TryResolveVRMenuCompositionView(rtv, match) && IsVRMenuPresentationTraceGlobalOutput(match))
				return true;
		}
		return false;
	}

	void RecordVRMenuPresentationTraceGlobalOutputDraw(
		ID3D11DeviceContext* a_context,
		std::string_view a_operation,
		std::string_view a_arguments)
	{
		if (!a_context || !IsVRMenuPresentationTraceActive())
			return;

		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};
		ID3D11DepthStencilView* dsv = nullptr;
		a_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
		auto releaseViews = ScopeExit([&]() {
			for (auto* rtv : rtvs) {
				if (rtv)
					rtv->Release();
			}
			if (dsv)
				dsv->Release();
		});

		std::array<VRMenuCompositionTargetMatch, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> matches{};
		bool hasTrackedOutput = false;
		for (uint32_t index = 0; index < rtvs.size(); ++index) {
			if (TryResolveVRMenuCompositionView(rtvs[index], matches[index]) &&
				IsVRMenuPresentationTraceGlobalOutput(matches[index])) {
				hasTrackedOutput = true;
			}
		}
		if (!hasTrackedOutput)
			return;

		const uint32_t renderMode = GetCurrentVRMenuPresentationTraceAccumulatorMode();
		const auto depth = DescribeVRMenuPresentationTraceDepthState(a_context, false);
		const uint32_t engineVS = globals::game::currentVertexShader && *globals::game::currentVertexShader ?
		                              (*globals::game::currentVertexShader)->id :
		                              0u;
		const uint32_t enginePS = globals::game::currentPixelShader && *globals::game::currentPixelShader ?
		                              (*globals::game::currentPixelShader)->id :
		                              0u;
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
		const std::uintptr_t d3dVertexShader = GetCOMIdentityAddress(vertexShader);
		const std::uintptr_t d3dPixelShader = GetCOMIdentityAddress(pixelShader);
		const auto higherCallContext = g_vrMenuPresentationTraceHigherCallContext;
		const bool insideDrawInterface = g_vrMenuPresentationTraceDrawInterfaceDepth != 0;
		const bool higherCall = g_vrMenuPresentationTraceHigherCallDepth != 0;
		const bool directCall = g_vrMenuPresentationTraceDirectDrawDepth != 0;
		const auto& upscaling = globals::features::upscaling;
		const bool renderScaleActive = upscaling.IsVRRenderScaleModeActive();
		const bool presentationUpscalingActive = upscaling.IsPresentationUpscalingActive();
		std::array<std::uintptr_t, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> writtenResources{};
		uint32_t writtenResourceCount = 0;
		for (const auto& match : matches) {
			if (!IsVRMenuPresentationTraceGlobalOutput(match) ||
				std::find(
					writtenResources.begin(),
					writtenResources.begin() + writtenResourceCount,
					match.resourceIdentity) != writtenResources.begin() + writtenResourceCount) {
				continue;
			}
			writtenResources[writtenResourceCount++] = match.resourceIdentity;
			RecordVRMenuPresentationTraceGenerationWrite(
				match,
				VRMenuPresentationTraceGenerationBoundary::FirstDraw,
				false,
				true);
		}

		UpdateVRMenuPresentationTraceGlobalOutputPass([&](VRMenuPresentationTraceProducerPass& a_pass) {
			++a_pass.totalDrawCalls;
			const uint32_t operationOrder = ++a_pass.operationOrder;
			for (const auto& match : matches) {
				if (!IsVRMenuPresentationTraceGlobalOutput(match))
					continue;
				auto* resource = FindOrAddVRMenuPresentationTracePassResource(a_pass, match);
				if (!resource)
					continue;

				AttachVRMenuPresentationTraceEpoch(*resource);
				const bool firstDraw = resource->draws == 0;
				++resource->draws;
				AttachVRMenuPresentationTraceGeneration(
					*resource,
					GetVRMenuPresentationTraceGeneration(match));
				resource->firstDrawOrder = std::min(resource->firstDrawOrder, operationOrder);
				if (firstDraw) {
					resource->firstDrawOperation = a_operation;
					resource->firstDrawArguments = a_arguments;
					resource->firstD3DVertexShader = d3dVertexShader;
					resource->firstD3DPixelShader = d3dPixelShader;
					resource->firstEngineVertexShader = engineVS;
					resource->firstEnginePixelShader = enginePS;
					resource->firstHigherCall = higherCallContext;
				}
				resource->lastDrawOperation = a_operation;
				resource->lastDrawArguments = a_arguments;
				resource->lastD3DVertexShader = d3dVertexShader;
				resource->lastD3DPixelShader = d3dPixelShader;
				resource->lastEngineVertexShader = engineVS;
				resource->lastEnginePixelShader = enginePS;
				resource->lastHigherCall = higherCallContext;
				const auto coverage = GetVRMenuPresentationTraceCoverage(a_context, match.width, match.height);
				resource->fullViewportDraws += coverage.fullViewport ? 1u : 0u;
				resource->partialViewportDraws += coverage.partialViewport ? 1u : 0u;
				resource->scissorEnabledDraws += coverage.scissorEnabled ? 1u : 0u;
				resource->fullScissorDraws += coverage.fullScissor ? 1u : 0u;
				resource->partialScissorDraws += coverage.partialScissor ? 1u : 0u;
				if (renderMode == 24u) {
					++resource->renderMode24Draws;
				} else if (renderMode == kVRMenuPresentationTraceUnknownRenderMode) {
					++resource->renderModeUnknownDraws;
				} else {
					++resource->renderModeOtherDraws;
				}
				resource->depthBoundDraws += dsv ? 1u : 0u;
				resource->depthEnabledDraws += depth.enabled ? 1u : 0u;
				resource->depthDisabledDraws += depth.enabled ? 0u : 1u;
				resource->depthWriteDraws += depth.writes ? 1u : 0u;
				resource->stencilDraws += depth.stencil ? 1u : 0u;
				resource->insideDrawInterfaceDraws += insideDrawInterface ? 1u : 0u;
				resource->outsideDrawInterfaceDraws += insideDrawInterface ? 0u : 1u;
				resource->higherCallDraws += higherCall ? 1u : 0u;
				resource->directCallDraws += directCall ? 1u : 0u;
				resource->renderScaleActiveDraws += renderScaleActive ? 1u : 0u;
				resource->renderScaleInactiveDraws += renderScaleActive ? 0u : 1u;
				resource->presentationUpscalingActiveDraws += presentationUpscalingActive ? 1u : 0u;
				resource->presentationUpscalingInactiveDraws += presentationUpscalingActive ? 0u : 1u;
				HashVRMenuPresentationTraceValue(resource->drawSignature, a_operation);
				HashVRMenuPresentationTraceValue(resource->drawSignature, a_arguments);
				resource->drawSignature ^= engineVS;
				resource->drawSignature *= kVRMenuPresentationTraceHashPrime;
				resource->drawSignature ^= enginePS;
				resource->drawSignature *= kVRMenuPresentationTraceHashPrime;
			}
		});

		if (!insideDrawInterface) {
			for (const auto& match : matches) {
				if (!IsVRMenuPresentationTraceGlobalOutput(match))
					continue;
				const auto coverage = GetVRMenuPresentationTraceCoverage(a_context, match.width, match.height);
				const auto generation = GetVRMenuPresentationTraceGeneration(match);
				LogVRMenuPresentationTraceLazy(
					"menu-output-draw",
					[&]() { return std::format(
								"operation={} arguments=({}) destination={} view=0x{:X} id=0x{:X} size={}x{} mips={} array={} samples={} format={} copy={} {} shaders(d3dVS=0x{:X},d3dPS=0x{:X},engineVS={},enginePS={}) coverage(fullViewport={},partialViewport={},scissorEnabled={},fullScissor={},partialScissor={}) accumulator(renderMode={}) depth(bound={},enabled={},writes={},stencil={}) higher(active={},readable={},wrapper=0x{:X},subject=0x{:X},flag={},mode={},selector={}) {}",
								a_operation,
								a_arguments,
								match.name,
								match.viewIdentity,
								match.resourceIdentity,
								match.width,
								match.height,
								match.mipLevels,
								match.arraySize,
								match.samples,
								static_cast<uint32_t>(match.format),
								match.usesTextureCopy,
								DescribeVRMenuPresentationTraceGeneration(generation),
								d3dVertexShader,
								d3dPixelShader,
								engineVS,
								enginePS,
								coverage.fullViewport,
								coverage.partialViewport,
								coverage.scissorEnabled,
								coverage.fullScissor,
								coverage.partialScissor,
								renderMode,
								dsv != nullptr,
								depth.enabled,
								depth.writes,
								depth.stencil,
								higherCallContext.active,
								higherCallContext.valuesReadable,
								higherCallContext.wrapperIdentity,
								higherCallContext.subjectIdentity,
								static_cast<uint32_t>(higherCallContext.flag),
								higherCallContext.mode,
								static_cast<uint32_t>(higherCallContext.selector),
								GetVRMenuPresentationTraceScopeDescription()); });
			}
		}
	}

	void RecordVRMenuPresentationTraceMapResourceOperation(
		ID3D11DeviceContext* a_context,
		std::string_view a_operation,
		std::string a_destination,
		std::string a_source,
		std::string a_details)
	{
		if (!IsVRMenuPresentationTraceMapActive())
			return;

		const uint64_t ordinal =
			g_vrMenuPresentationTraceMapResourceOperationOrdinal.fetch_add(
				1,
				std::memory_order_acq_rel) +
			1u;
		g_vrMenuPresentationTraceCounters.mapResourceOperations.fetch_add(1, std::memory_order_acq_rel);
		const auto* accumulator = GetCurrentVRMenuPresentationTraceAccumulatorContext();
		LogVRMenuPresentationTraceLazy(
			"map-resource-operation",
			[&]() { return std::format(
						"ordinal={} operation={} destination={} source={} details=({}) accumulator(epoch={},parentEpoch={},depth={},renderMode={}) context(identity=0x{:X},vtable=0x{:X},type={}) csInputs=[{}] {} {} {}",
						ordinal,
						a_operation,
						a_destination,
						a_source,
						a_details,
						accumulator ? accumulator->epochId : 0u,
						accumulator ? accumulator->parentEpochId : 0u,
						g_vrMenuPresentationTraceAccumulatorDepth,
						accumulator ? accumulator->renderMode : kVRMenuPresentationTraceUnknownRenderMode,
						reinterpret_cast<std::uintptr_t>(a_context),
						a_context ?
							reinterpret_cast<std::uintptr_t>(*reinterpret_cast<std::uintptr_t**>(a_context)) :
							0u,
						a_context ? static_cast<uint32_t>(a_context->GetType()) : 0u,
						DescribeVRMenuPresentationTraceComputeShaderInputs(a_context),
						DescribeVRMenuPresentationTraceDrawPipelineIdentity(a_context),
						DescribeVRMenuPresentationTraceBridgePipelineState(a_context),
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	void RecordVRMenuPresentationTraceColorClear(
		ID3D11DeviceContext* a_context,
		ID3D11RenderTargetView* a_rtv,
		const FLOAT a_color[4])
	{
		if (IsVRMenuPresentationTraceMapActive()) {
			RecordVRMenuPresentationTraceMapResourceOperation(
				a_context,
				"ClearRenderTargetView",
				DescribeVRMenuPresentationTraceView(a_rtv),
				"none",
				std::format(
					"color=[{:.6f},{:.6f},{:.6f},{:.6f}]",
					a_color ? a_color[0] : 0.0f,
					a_color ? a_color[1] : 0.0f,
					a_color ? a_color[2] : 0.0f,
					a_color ? a_color[3] : 0.0f));
		}
		VRMenuCompositionTargetMatch match{};
		if (!IsVRMenuPresentationTraceActive() || !TryResolveVRMenuCompositionView(a_rtv, match))
			return;

		auto& pass = g_vrMenuPresentationTraceProducerPass;
		const bool passActive = pass.active &&
		                        pass.session == g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		const uint32_t operationOrder = passActive ? ++pass.operationOrder : 0u;
		const bool fullResource = match.mipLevels == 1 && match.arraySize == 1;
		const auto generation = RecordVRMenuPresentationTraceGenerationWrite(
			match,
			VRMenuPresentationTraceGenerationBoundary::ColorClear,
			true,
			false);
		bool globalPassActive = false;
		uint32_t globalPassFrame = 0;
		uint32_t globalOperationOrder = 0;
		if (passActive) {
			if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(match)) {
				AttachVRMenuPresentationTraceEpoch(*resource);
				AttachVRMenuPresentationTraceGeneration(*resource, generation);
				++resource->clearColor;
				resource->fullColorClear += fullResource ? 1u : 0u;
				if (fullResource)
					resource->firstColorClearOrder = std::min(resource->firstColorClearOrder, operationOrder);
			}
		}
		if (IsVRMenuPresentationTraceGlobalOutput(match)) {
			UpdateVRMenuPresentationTraceGlobalOutputPass([&](VRMenuPresentationTraceProducerPass& a_pass) {
				globalPassActive = true;
				globalPassFrame = a_pass.frame;
				globalOperationOrder = ++a_pass.operationOrder;
				if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(a_pass, match)) {
					AttachVRMenuPresentationTraceEpoch(*resource);
					AttachVRMenuPresentationTraceGeneration(*resource, generation);
					++resource->clearColor;
					resource->fullColorClear += fullResource ? 1u : 0u;
					if (fullResource) {
						resource->firstColorClearOrder =
							std::min(resource->firstColorClearOrder, globalOperationOrder);
					}
				}
			});
		}

		g_vrMenuPresentationTraceCounters.resourceOperations.fetch_add(1, std::memory_order_acq_rel);
		LogVRMenuPresentationTraceLazy(
			"menu-resource-operation",
			[&]() { return std::format(
						"operation=ClearRenderTargetView fullResource={} target={} {} color=[{:.6f},{:.6f},{:.6f},{:.6f}] producerPass(active={},frame={},order={}) globalOutputPass(active={},frame={},order={}) {}",
						fullResource,
						DescribeVRMenuPresentationTraceView(a_rtv),
						DescribeVRMenuPresentationTraceGeneration(generation),
						a_color ? a_color[0] : 0.0f,
						a_color ? a_color[1] : 0.0f,
						a_color ? a_color[2] : 0.0f,
						a_color ? a_color[3] : 0.0f,
						passActive,
						passActive ? pass.frame : 0u,
						operationOrder,
						globalPassActive,
						globalPassFrame,
						globalOperationOrder,
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	void RecordVRMenuPresentationTraceDepthClear(
		ID3D11DeviceContext* a_context,
		ID3D11DepthStencilView* a_dsv,
		UINT a_clearFlags,
		FLOAT a_depth,
		UINT8 a_stencil)
	{
		if (IsVRMenuPresentationTraceMapActive()) {
			RecordVRMenuPresentationTraceMapResourceOperation(
				a_context,
				"ClearDepthStencilView",
				DescribeVRMenuPresentationTraceView(a_dsv),
				"none",
				std::format(
					"flags=0x{:X},depth={:.6f},stencil={}",
					a_clearFlags,
					a_depth,
					static_cast<uint32_t>(a_stencil)));
		}
		if (!IsVRMenuPresentationTraceActive() || !a_context || !a_dsv)
			return;

		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};
		a_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), nullptr);
		auto releaseViews = ScopeExit([&]() {
			for (auto* rtv : rtvs) {
				if (rtv)
					rtv->Release();
			}
		});

		std::string targets;
		std::array<VRMenuCompositionTargetMatch, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> matches{};
		uint32_t matchedTargets = 0;
		auto& pass = g_vrMenuPresentationTraceProducerPass;
		const bool passActive = pass.active &&
		                        pass.session == g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		const uint32_t operationOrder = passActive ? ++pass.operationOrder : 0u;
		bool globalPassActive = false;
		uint32_t globalPassFrame = 0;
		uint32_t globalOperationOrder = 0;
		for (uint32_t index = 0; index < rtvs.size(); ++index) {
			if (!TryResolveVRMenuCompositionView(rtvs[index], matches[index]))
				continue;
			const auto& match = matches[index];
			if (!targets.empty())
				targets += '|';
			targets.append(match.name);
			++matchedTargets;
			if (passActive) {
				if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(match)) {
					AttachVRMenuPresentationTraceEpoch(*resource);
					++resource->clearDepth;
				}
			}
		}
		if (matchedTargets == 0)
			return;
		if (std::any_of(matches.begin(), matches.end(), IsVRMenuPresentationTraceGlobalOutput)) {
			UpdateVRMenuPresentationTraceGlobalOutputPass([&](VRMenuPresentationTraceProducerPass& a_pass) {
				globalPassActive = true;
				globalPassFrame = a_pass.frame;
				globalOperationOrder = ++a_pass.operationOrder;
				for (const auto& match : matches) {
					if (!IsVRMenuPresentationTraceGlobalOutput(match))
						continue;
					if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(a_pass, match)) {
						AttachVRMenuPresentationTraceEpoch(*resource);
						++resource->clearDepth;
					}
				}
			});
		}

		g_vrMenuPresentationTraceCounters.resourceOperations.fetch_add(1, std::memory_order_acq_rel);
		LogVRMenuPresentationTraceLazy(
			"menu-resource-operation",
			[&]() { return std::format(
						"operation=ClearDepthStencilView targets=[{}] target={} flags=0x{:X} depth={:.6f} stencil={} producerPass(active={},frame={},order={}) globalOutputPass(active={},frame={},order={}) {}",
						targets,
						DescribeVRMenuPresentationTraceView(a_dsv),
						a_clearFlags,
						a_depth,
						static_cast<uint32_t>(a_stencil),
						passActive,
						passActive ? pass.frame : 0u,
						operationOrder,
						globalPassActive,
						globalPassFrame,
						globalOperationOrder,
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	enum class VRMenuPresentationTraceResourceOperation : uint8_t
	{
		Copy,
		Resolve,
		Update,
	};

	VRMenuPresentationTraceGenerationBoundary GetVRMenuPresentationTraceTransferBoundary(
		VRMenuPresentationTraceResourceOperation a_operation,
		bool a_fullResource)
	{
		switch (a_operation) {
		case VRMenuPresentationTraceResourceOperation::Copy:
			return a_fullResource ? VRMenuPresentationTraceGenerationBoundary::FullCopy :
			                        VRMenuPresentationTraceGenerationBoundary::PartialCopy;
		case VRMenuPresentationTraceResourceOperation::Resolve:
			return a_fullResource ? VRMenuPresentationTraceGenerationBoundary::FullResolve :
			                        VRMenuPresentationTraceGenerationBoundary::PartialResolve;
		case VRMenuPresentationTraceResourceOperation::Update:
			return a_fullResource ? VRMenuPresentationTraceGenerationBoundary::FullUpdate :
			                        VRMenuPresentationTraceGenerationBoundary::PartialUpdate;
		default:
			return VRMenuPresentationTraceGenerationBoundary::Unknown;
		}
	}

	void RecordVRMenuPresentationTraceResourceTransfer(
		ID3D11DeviceContext* a_context,
		std::string_view a_operation,
		VRMenuPresentationTraceResourceOperation a_operationType,
		ID3D11Resource* a_destination,
		ID3D11Resource* a_source,
		bool a_fullResource,
		std::string_view a_details)
	{
		if (IsVRMenuPresentationTraceMapActive()) {
			RecordVRMenuPresentationTraceMapResourceOperation(
				a_context,
				a_operation,
				DescribeVRMenuPresentationTraceResource(a_destination),
				DescribeVRMenuPresentationTraceResource(a_source),
				std::format("fullResource={},{}", a_fullResource, a_details));
		}
		if (!IsVRMenuPresentationTraceActive())
			return;

		VRMenuCompositionTargetMatch destinationMatch{};
		VRMenuCompositionTargetMatch sourceMatch{};
		const bool destinationRelevant = TryResolveVRMenuCompositionResource(a_destination, destinationMatch);
		const bool sourceRelevant = TryResolveVRMenuCompositionResource(a_source, sourceMatch);
		if (!destinationRelevant && !sourceRelevant)
			return;
		VRMenuPresentationTraceGenerationSnapshot destinationGeneration{};
		if (destinationRelevant) {
			destinationGeneration = RecordVRMenuPresentationTraceGenerationWrite(
				destinationMatch,
				GetVRMenuPresentationTraceTransferBoundary(a_operationType, a_fullResource),
				a_fullResource,
				false);
		}

		auto& pass = g_vrMenuPresentationTraceProducerPass;
		const bool passActive = pass.active &&
		                        pass.session == g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
		const uint32_t operationOrder = passActive ? ++pass.operationOrder : 0u;
		if (passActive && destinationRelevant) {
			if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(destinationMatch)) {
				AttachVRMenuPresentationTraceEpoch(*resource);
				AttachVRMenuPresentationTraceGeneration(*resource, destinationGeneration);
				switch (a_operationType) {
				case VRMenuPresentationTraceResourceOperation::Copy:
					++resource->copyIn;
					resource->fullCopyIn += a_fullResource ? 1u : 0u;
					resource->partialCopyIn += a_fullResource ? 0u : 1u;
					break;
				case VRMenuPresentationTraceResourceOperation::Resolve:
					++resource->resolveIn;
					break;
				case VRMenuPresentationTraceResourceOperation::Update:
					++resource->updates;
					resource->fullUpdates += a_fullResource ? 1u : 0u;
					resource->partialUpdates += a_fullResource ? 0u : 1u;
					break;
				}
				if (a_fullResource)
					resource->firstFullReplaceOrder = std::min(resource->firstFullReplaceOrder, operationOrder);
			}
		}
		if (passActive && sourceRelevant) {
			if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(sourceMatch)) {
				AttachVRMenuPresentationTraceEpoch(*resource);
				if (a_operationType == VRMenuPresentationTraceResourceOperation::Resolve)
					++resource->resolveOut;
				else if (a_operationType == VRMenuPresentationTraceResourceOperation::Copy)
					++resource->copyOut;
			}
		}
		const bool globalDestinationRelevant =
			destinationRelevant && IsVRMenuPresentationTraceGlobalOutput(destinationMatch);
		const bool globalSourceRelevant = sourceRelevant && IsVRMenuPresentationTraceGlobalOutput(sourceMatch);
		bool globalPassActive = false;
		uint32_t globalPassFrame = 0;
		uint32_t globalOperationOrder = 0;
		if (globalDestinationRelevant || globalSourceRelevant) {
			UpdateVRMenuPresentationTraceGlobalOutputPass([&](VRMenuPresentationTraceProducerPass& a_pass) {
				globalPassActive = true;
				globalPassFrame = a_pass.frame;
				globalOperationOrder = ++a_pass.operationOrder;
				if (globalDestinationRelevant) {
					if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(a_pass, destinationMatch)) {
						AttachVRMenuPresentationTraceEpoch(*resource);
						AttachVRMenuPresentationTraceGeneration(*resource, destinationGeneration);
						switch (a_operationType) {
						case VRMenuPresentationTraceResourceOperation::Copy:
							++resource->copyIn;
							resource->fullCopyIn += a_fullResource ? 1u : 0u;
							resource->partialCopyIn += a_fullResource ? 0u : 1u;
							break;
						case VRMenuPresentationTraceResourceOperation::Resolve:
							++resource->resolveIn;
							break;
						case VRMenuPresentationTraceResourceOperation::Update:
							++resource->updates;
							resource->fullUpdates += a_fullResource ? 1u : 0u;
							resource->partialUpdates += a_fullResource ? 0u : 1u;
							break;
						}
						if (a_fullResource) {
							resource->firstFullReplaceOrder =
								std::min(resource->firstFullReplaceOrder, globalOperationOrder);
						}
					}
				}
				if (globalSourceRelevant) {
					if (auto* resource = FindOrAddVRMenuPresentationTracePassResource(a_pass, sourceMatch)) {
						AttachVRMenuPresentationTraceEpoch(*resource);
						if (a_operationType == VRMenuPresentationTraceResourceOperation::Resolve)
							++resource->resolveOut;
						else if (a_operationType == VRMenuPresentationTraceResourceOperation::Copy)
							++resource->copyOut;
					}
				}
			});
		}

		g_vrMenuPresentationTraceCounters.resourceOperations.fetch_add(1, std::memory_order_acq_rel);
		LogVRMenuPresentationTraceLazy(
			"menu-resource-operation",
			[&]() { return std::format(
						"operation={} fullResource={} destination={} destinationGeneration=({}) source={} details=({}) producerPass(active={},frame={},order={}) globalOutputPass(active={},frame={},order={}) {}",
						a_operation,
						a_fullResource,
						DescribeVRMenuPresentationTraceResource(a_destination),
						DescribeVRMenuPresentationTraceGeneration(destinationGeneration),
						DescribeVRMenuPresentationTraceResource(a_source),
						a_details,
						passActive,
						passActive ? pass.frame : 0u,
						operationOrder,
						globalPassActive,
						globalPassFrame,
						globalOperationOrder,
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	bool IsFullVRMenuPresentationTraceCopy(
		ID3D11Resource* a_destination,
		UINT a_destinationSubresource,
		UINT a_destinationX,
		UINT a_destinationY,
		UINT a_destinationZ,
		ID3D11Resource* a_source,
		UINT a_sourceSubresource,
		const D3D11_BOX* a_sourceBox)
	{
		if (a_destinationSubresource != 0 || a_sourceSubresource != 0 ||
			a_destinationX != 0 || a_destinationY != 0 || a_destinationZ != 0) {
			return false;
		}
		D3D11_TEXTURE2D_DESC destinationDesc{};
		D3D11_TEXTURE2D_DESC sourceDesc{};
		if (!TryGetTexture2DDesc(a_destination, destinationDesc) || !TryGetTexture2DDesc(a_source, sourceDesc) ||
			destinationDesc.MipLevels != 1 || destinationDesc.ArraySize != 1 ||
			sourceDesc.MipLevels != 1 || sourceDesc.ArraySize != 1 ||
			destinationDesc.Width != sourceDesc.Width || destinationDesc.Height != sourceDesc.Height) {
			return false;
		}
		return !a_sourceBox ||
		       (a_sourceBox->left == 0 && a_sourceBox->top == 0 && a_sourceBox->front == 0 &&
				   a_sourceBox->right >= sourceDesc.Width && a_sourceBox->bottom >= sourceDesc.Height &&
				   a_sourceBox->back >= 1);
	}

	bool IsFullVRMenuPresentationTraceUpdate(
		ID3D11Resource* a_destination,
		UINT a_destinationSubresource,
		const D3D11_BOX* a_box)
	{
		D3D11_TEXTURE2D_DESC desc{};
		if (!TryGetTexture2DDesc(a_destination, desc) || a_destinationSubresource != 0 ||
			desc.MipLevels != 1 || desc.ArraySize != 1) {
			return false;
		}
		return !a_box ||
		       a_box->left == 0 && a_box->top == 0 && a_box->front == 0 &&
		           a_box->right >= desc.Width && a_box->bottom >= desc.Height && a_box->back >= 1;
	}

	bool IsFullVRMenuPresentationTraceResolve(
		ID3D11Resource* a_destination,
		UINT a_destinationSubresource,
		ID3D11Resource* a_source,
		UINT a_sourceSubresource)
	{
		D3D11_TEXTURE2D_DESC destinationDesc{};
		D3D11_TEXTURE2D_DESC sourceDesc{};
		return a_destinationSubresource == 0 && a_sourceSubresource == 0 &&
		       TryGetTexture2DDesc(a_destination, destinationDesc) &&
		       TryGetTexture2DDesc(a_source, sourceDesc) &&
		       destinationDesc.MipLevels == 1 && destinationDesc.ArraySize == 1 &&
		       sourceDesc.MipLevels == 1 && sourceDesc.ArraySize == 1;
	}

	struct VRMenuPresentationTraceOutputDescription
	{
		std::string text;
		bool projectedMenu = false;
		bool hudMenu = false;
		bool vrFramebuffer = false;
		bool menuBG = false;
		bool otherRegistered = false;
		bool unregistered = false;
		bool depthBound = false;
	};

	VRMenuPresentationTraceOutputDescription DescribeVRMenuPresentationTraceDrawOutputs(ID3D11DeviceContext* a_context)
	{
		VRMenuPresentationTraceOutputDescription result{};
		if (!a_context) {
			result.text = "null-context";
			result.unregistered = true;
			return result;
		}

		std::array<ID3D11RenderTargetView*, D3D11_SIMULTANEOUS_RENDER_TARGET_COUNT> rtvs{};
		ID3D11DepthStencilView* dsv = nullptr;
		a_context->OMGetRenderTargets(static_cast<UINT>(rtvs.size()), rtvs.data(), &dsv);
		result.depthBound = dsv != nullptr;
		auto releaseViews = ScopeExit([&]() {
			for (auto* rtv : rtvs) {
				if (rtv)
					rtv->Release();
			}
			if (dsv)
				dsv->Release();
		});

		result.text = "rtvs=[";
		bool first = true;
		bool anyOutput = false;
		for (uint32_t slot = 0; slot < rtvs.size(); ++slot) {
			if (!rtvs[slot])
				continue;
			anyOutput = true;
			ID3D11Resource* resource = nullptr;
			rtvs[slot]->GetResource(&resource);
			auto releaseResource = ScopeExit([&]() {
				if (resource)
					resource->Release();
			});
			const auto info = ResolveVRMenuPresentationTraceResource(resource);
			if (info.renderTargetIndex == static_cast<int>(RE::RENDER_TARGETS::kPROJECTEDMENU)) {
				result.projectedMenu = true;
			} else if (info.renderTargetIndex == static_cast<int>(RE::RENDER_TARGETS::kHUDMENU)) {
				result.hudMenu = true;
			} else if (info.renderTargetIndex == static_cast<int>(RE::RENDER_TARGETS::kVR_FRAMEBUFFER)) {
				result.vrFramebuffer = true;
			} else if (info.renderTargetIndex == static_cast<int>(RE::RENDER_TARGETS::kMENUBG)) {
				result.menuBG = true;
			} else if (info.renderTargetIndex >= 0) {
				result.otherRegistered = true;
			} else {
				result.unregistered = true;
			}

			if (!first)
				result.text += "; ";
			result.text += std::format("{}:{}", slot, DescribeVRMenuPresentationTraceView(rtvs[slot]));
			first = false;
		}
		if (!anyOutput)
			result.unregistered = true;
		result.text += std::format("] dsv={}", DescribeVRMenuPresentationTraceView(dsv));
		return result;
	}

	void RecordVRMenuPresentationTraceMapDraw(
		ID3D11DeviceContext* a_context,
		std::string_view a_operation,
		std::string_view a_arguments,
		const VRMenuPresentationTraceOutputDescription& a_outputs,
		bool a_hasCompositionSource,
		bool a_hasMenuOutput)
	{
		if (!IsVRMenuPresentationTraceMapActive())
			return;

		auto* accumulator = GetCurrentVRMenuPresentationTraceAccumulatorContext();
		const bool internalReplay = globals::features::upscaling.IsVRMenuParallelBridgeDrawInProgress();
		const bool directBridge = g_vrMenuPresentationTraceDirectDrawDepth != 0 && !internalReplay;
		const bool related = a_hasCompositionSource || a_hasMenuOutput || directBridge || internalReplay;
		const uint64_t ordinal =
			g_vrMenuPresentationTraceMapDrawOrdinal.fetch_add(1, std::memory_order_acq_rel) + 1u;
		uint32_t epochDrawOrdinal = 0;
		uint32_t mapEpochDrawOrdinal = 0;
		if (accumulator) {
			epochDrawOrdinal = accumulator->totalDraws;
			mapEpochDrawOrdinal = ++accumulator->mapDetailedDraws;
			accumulator->mapDetailedUnrelatedDraws += related ? 0u : 1u;
		}

		g_vrMenuPresentationTraceCounters.mapDetailedDraws.fetch_add(1, std::memory_order_acq_rel);
		if (accumulator) {
			g_vrMenuPresentationTraceCounters.mapDetailedDrawsInsideAccumulator.fetch_add(
				1,
				std::memory_order_acq_rel);
		} else {
			g_vrMenuPresentationTraceCounters.mapDetailedDrawsOutsideAccumulator.fetch_add(
				1,
				std::memory_order_acq_rel);
		}
		if (!related) {
			g_vrMenuPresentationTraceCounters.mapDetailedUnrelatedDraws.fetch_add(
				1,
				std::memory_order_acq_rel);
		}

		// The exhaustive Map discovery trace has already established the mixed
		// pass contract. Retain every relevant draw and exact bridge, plus a
		// periodic sample of unrelated draws; the counters and ordinals above
		// still account for every draw without formatting thousands of multi-KB
		// records per frame.
		static constexpr uint64_t kUnrelatedMapDrawSamplePeriod = 256u;
		if (!related && (ordinal % kUnrelatedMapDrawSamplePeriod) != 1u)
			return;

		const auto higher = g_vrMenuPresentationTraceHigherCallContext;
		LogVRMenuPresentationTraceLazy(
			"map-draw",
			[&]() { return std::format(
						"ordinal={} operation={} arguments=({}) classification(compositionSource={},menuOutput={},directBridge={},internalReplay={},unrelated={}) accumulator(epoch={},parentEpoch={},depth={},renderMode={},epochDrawOrdinal={},mapEpochDrawOrdinal={}) destination={} psInputs=[{}] {} {} higher(active={},readable={},wrapper=0x{:X},subject=0x{:X},flag={},mode={},selector={}) {}",
						ordinal,
						a_operation,
						a_arguments,
						a_hasCompositionSource,
						a_hasMenuOutput,
						directBridge,
						internalReplay,
						!related,
						accumulator ? accumulator->epochId : 0u,
						accumulator ? accumulator->parentEpochId : 0u,
						g_vrMenuPresentationTraceAccumulatorDepth,
						accumulator ? accumulator->renderMode : kVRMenuPresentationTraceUnknownRenderMode,
						epochDrawOrdinal,
						mapEpochDrawOrdinal,
						a_outputs.text,
						DescribeVRMenuPresentationTracePixelShaderInputs(a_context),
						DescribeVRMenuPresentationTraceDrawPipelineIdentity(a_context),
						DescribeVRMenuPresentationTraceBridgePipelineState(a_context),
						higher.active,
						higher.valuesReadable,
						higher.wrapperIdentity,
						higher.subjectIdentity,
						static_cast<uint32_t>(higher.flag),
						higher.mode,
						static_cast<uint32_t>(higher.selector),
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	void RecordVRMenuPresentationTraceAccumulatorDraw(
		ID3D11DeviceContext* a_context,
		const VRMenuPresentationTraceOutputDescription& a_outputs,
		bool a_hasCompositionSource,
		bool a_hasMenuOutput)
	{
		auto* context = GetCurrentVRMenuPresentationTraceAccumulatorContext();
		if (!context)
			return;

		const bool internalReplay = globals::features::upscaling.IsVRMenuParallelBridgeDrawInProgress();
		const bool directBridge = g_vrMenuPresentationTraceDirectDrawDepth != 0 && !internalReplay;
		const bool relevant = a_hasCompositionSource || a_hasMenuOutput || directBridge || internalReplay;
		++context->totalDraws;
		TrackVRMenuPresentationTraceAccumulatorDrawContext(*context, a_context);
		context->relevant = context->relevant || relevant;
		context->compositionSourceDraws += a_hasCompositionSource ? 1u : 0u;
		context->menuOutputDraws += a_hasMenuOutput ? 1u : 0u;
		context->internalReplayDraws += internalReplay ? 1u : 0u;
		context->destinationProjectedMenu += a_outputs.projectedMenu ? 1u : 0u;
		context->destinationHUDMenu += a_outputs.hudMenu ? 1u : 0u;
		context->destinationMenuBG += a_outputs.menuBG ? 1u : 0u;
		context->destinationVRFramebuffer += a_outputs.vrFramebuffer ? 1u : 0u;
		context->destinationOtherRegistered += a_outputs.otherRegistered ? 1u : 0u;
		context->destinationUnregistered += a_outputs.unregistered ? 1u : 0u;

		if (directBridge) {
			++context->genericDirectBridgeDraws;
		}

		if (!relevant) {
			++context->unrelatedDraws;
			if (context->bridgeDecisions == 0) {
				++context->unrelatedBeforeFirstBridge;
			} else {
				++context->unrelatedSinceLastBridge;
			}
		}
	}

	template <class ArgumentBuilder>
	void TraceVRMenuPresentationD3DDraw(
		ID3D11DeviceContext* a_context,
		std::string_view a_operation,
		ArgumentBuilder&& a_buildArguments) noexcept
	{
		try {
			if (!a_context || !IsVRMenuPresentationTraceActive())
				return;

			const uint32_t session = g_vrMenuPresentationTraceSession.load(std::memory_order_acquire);
			const bool mapTraceActive = IsVRMenuPresentationTraceMapActive();
			const bool producerPassActive = g_vrMenuPresentationTraceProducerPass.active &&
			                                g_vrMenuPresentationTraceProducerPass.session == session;
			auto& cache = g_vrMenuPresentationTracePSBindingCache;
			if (GetCurrentVRMenuPresentationTraceAccumulatorContext() || !cache.initialized ||
				cache.context != a_context || cache.session != session) {
				RefreshVRMenuPresentationTracePSBindingCache(a_context);
			}
			const bool globalOutputActive = HasVRMenuPresentationTraceGlobalOutput(a_context);
			std::optional<VRMenuPresentationTraceOutputDescription> accumulatorOutputs;
			if (GetCurrentVRMenuPresentationTraceAccumulatorContext()) {
				accumulatorOutputs = DescribeVRMenuPresentationTraceDrawOutputs(a_context);
				RecordVRMenuPresentationTraceAccumulatorDraw(
					a_context,
					*accumulatorOutputs,
					cache.sourceCount != 0,
					globalOutputActive);
			}
			if (!mapTraceActive && !producerPassActive && cache.sourceCount == 0 && !globalOutputActive)
				return;
			const std::string arguments = a_buildArguments();
			if (mapTraceActive) {
				if (!accumulatorOutputs)
					accumulatorOutputs = DescribeVRMenuPresentationTraceDrawOutputs(a_context);
				RecordVRMenuPresentationTraceMapDraw(
					a_context,
					a_operation,
					arguments,
					*accumulatorOutputs,
					cache.sourceCount != 0,
					globalOutputActive);
			}
			if (globalOutputActive)
				RecordVRMenuPresentationTraceGlobalOutputDraw(a_context, a_operation, arguments);
			if (producerPassActive)
				RecordVRMenuPresentationTraceProducerDraw(a_context, a_operation, arguments);
			if (cache.sourceCount == 0)
				return;

			std::string sourceText;
			uint32_t projectedInputs = 0;
			uint32_t hudInputs = 0;
			uint32_t completeGenerationInputs = 0;
			uint32_t incompleteGenerationInputs = 0;
			uint32_t unobservedGenerationInputs = 0;
			for (uint32_t slot = 0; slot < cache.sources.size(); ++slot) {
				if (!IsVRMenuPresentationTraceCompositionSource(cache.sources[slot]))
					continue;

				ID3D11ShaderResourceView* currentView = nullptr;
				a_context->PSGetShaderResources(slot, 1, &currentView);
				const bool hadSource = IsVRMenuPresentationTraceCompositionSource(cache.sources[slot]);
				cache.sources[slot] = ResolveVRMenuPresentationTraceCompositionSource(currentView);
				if (currentView)
					currentView->Release();
				const auto& source = cache.sources[slot];
				if (hadSource && !IsVRMenuPresentationTraceCompositionSource(source) && cache.sourceCount != 0)
					--cache.sourceCount;
				if (!IsVRMenuPresentationTraceCompositionSource(source))
					continue;
				if (!sourceText.empty())
					sourceText += "; ";
				const auto generation = GetVRMenuPresentationTraceGeneration(source);
				sourceText += std::format(
					"{}:{} view=0x{:X} resource=0x{:X} size={}x{} mips={} array={} samples={} format={} copy={} {}",
					slot,
					source.name,
					source.viewIdentity,
					source.resourceIdentity,
					source.width,
					source.height,
					source.mipLevels,
					source.arraySize,
					source.samples,
					static_cast<uint32_t>(source.format),
					source.usesTextureCopy,
					DescribeVRMenuPresentationTraceGeneration(generation));
				if (!generation.found) {
					++unobservedGenerationInputs;
				} else if (generation.complete) {
					++completeGenerationInputs;
				} else {
					++incompleteGenerationInputs;
				}
				if (source.target == RE::RENDER_TARGETS::kPROJECTEDMENU)
					++projectedInputs;
				else if (source.target == RE::RENDER_TARGETS::kHUDMENU)
					++hudInputs;
			}
			if (sourceText.empty())
				return;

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
			const auto outputs = accumulatorOutputs ?
			                         *accumulatorOutputs :
			                         DescribeVRMenuPresentationTraceDrawOutputs(a_context);
			const auto depth = DescribeVRMenuPresentationTraceDepthState(a_context);
			const uint32_t renderMode = GetCurrentVRMenuPresentationTraceAccumulatorMode();
			const auto higherCall = g_vrMenuPresentationTraceHigherCallContext;
			if (!IsVRMenuPresentationTraceActive() ||
				g_vrMenuPresentationTraceSession.load(std::memory_order_acquire) != session) {
				return;
			}

			g_vrMenuPresentationTraceCounters.compositionDraws.fetch_add(1, std::memory_order_acq_rel);
			g_vrMenuPresentationTraceLastCompositionEpochId.store(
				GetCurrentVRMenuPresentationTraceAccumulatorEpochId(),
				std::memory_order_release);
			g_vrMenuPresentationTraceCounters.projectedMenuInputs.fetch_add(projectedInputs, std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.hudMenuInputs.fetch_add(hudInputs, std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.generationConsumptions.fetch_add(
				projectedInputs + hudInputs,
				std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.generationCompleteConsumptions.fetch_add(
				completeGenerationInputs,
				std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.generationIncompleteConsumptions.fetch_add(
				incompleteGenerationInputs,
				std::memory_order_acq_rel);
			g_vrMenuPresentationTraceCounters.generationUnobservedConsumptions.fetch_add(
				unobservedGenerationInputs,
				std::memory_order_acq_rel);
			if (higherCall.active) {
				g_vrMenuPresentationTraceCounters.drawsWithHigherCall.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.drawsWithoutHigherCall.fetch_add(1, std::memory_order_acq_rel);
			}
			if (renderMode == 24u) {
				g_vrMenuPresentationTraceCounters.compositionRenderMode24.fetch_add(1, std::memory_order_acq_rel);
			} else if (renderMode == kVRMenuPresentationTraceUnknownRenderMode) {
				g_vrMenuPresentationTraceCounters.compositionRenderModeUnknown.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.compositionRenderModeOther.fetch_add(1, std::memory_order_acq_rel);
			}
			if (outputs.depthBound)
				g_vrMenuPresentationTraceCounters.compositionDepthBound.fetch_add(1, std::memory_order_acq_rel);
			if (depth.enabled) {
				g_vrMenuPresentationTraceCounters.compositionDepthEnabled.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.compositionDepthDisabled.fetch_add(1, std::memory_order_acq_rel);
			}
			const auto& upscaling = globals::features::upscaling;
			if (upscaling.IsVRRenderScaleModeActive()) {
				g_vrMenuPresentationTraceCounters.compositionRenderScaleActive.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.compositionRenderScaleInactive.fetch_add(1, std::memory_order_acq_rel);
			}
			if (upscaling.IsPresentationUpscalingActive()) {
				g_vrMenuPresentationTraceCounters.compositionPresentationUpscalingActive.fetch_add(
					1,
					std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.compositionPresentationUpscalingInactive.fetch_add(
					1,
					std::memory_order_acq_rel);
			}
			if (outputs.vrFramebuffer)
				g_vrMenuPresentationTraceCounters.destinationVRFramebuffer.fetch_add(1, std::memory_order_acq_rel);
			if (outputs.menuBG)
				g_vrMenuPresentationTraceCounters.destinationMenuBG.fetch_add(1, std::memory_order_acq_rel);
			if (outputs.otherRegistered)
				g_vrMenuPresentationTraceCounters.destinationOtherRegistered.fetch_add(1, std::memory_order_acq_rel);
			if (outputs.unregistered)
				g_vrMenuPresentationTraceCounters.destinationUnregistered.fetch_add(1, std::memory_order_acq_rel);

			LogVRMenuPresentationTraceLazy(
				"menu-composition-draw",
				[&]() { return std::format(
							"operation={} arguments=({}) sources=[{}] destination={} shaders(d3dVS=0x{:X},d3dPS=0x{:X},engineVS={},enginePS={}) accumulator(depth={},renderMode={}) {} higher(active={},readable={},wrapper=0x{:X},subject=0x{:X},flag={},mode={},selector={}) internalMenuReplay={} {}",
							a_operation,
							arguments,
							sourceText,
							outputs.text,
							GetCOMIdentityAddress(vertexShader),
							GetCOMIdentityAddress(pixelShader),
							engineVS,
							enginePS,
							g_vrMenuPresentationTraceAccumulatorDepth,
							renderMode,
							depth.text,
							higherCall.active,
							higherCall.valuesReadable,
							higherCall.wrapperIdentity,
							higherCall.subjectIdentity,
							static_cast<uint32_t>(higherCall.flag),
							higherCall.mode,
							static_cast<uint32_t>(higherCall.selector),
							globals::features::upscaling.IsVRMenuParallelBridgeDrawInProgress(),
							GetVRMenuPresentationTraceScopeDescription()); });
		} catch (const std::exception& e) {
			InvalidateVRMenuPresentationTraceAccumulatorDrawAccounting();
			ReportVRMenuPresentationTraceFault("while tracing a menu composition draw", e.what());
		} catch (...) {
			InvalidateVRMenuPresentationTraceAccumulatorDrawAccounting();
			ReportVRMenuPresentationTraceFault("while tracing a menu composition draw");
		}
	}

	void InvalidateVRMenuPresentationTraceLayer(std::string_view a_reason, uint32_t a_frame)
	{
		const uint64_t generation =
			g_vrMenuPresentationTraceCurrentLayerGeneration.exchange(0, std::memory_order_acq_rel);
		const uint64_t epoch =
			g_vrMenuPresentationTraceCurrentLayerEpoch.exchange(0, std::memory_order_acq_rel);
		const uint64_t lastOperationEpoch =
			g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.exchange(0, std::memory_order_acq_rel);
		const uint32_t commitFrame =
			g_vrMenuPresentationTraceCurrentLayerFrame.exchange(0, std::memory_order_acq_rel);
		const uint32_t operations =
			g_vrMenuPresentationTraceCurrentLayerOperations.exchange(0, std::memory_order_acq_rel);
		const bool published =
			g_vrMenuPresentationTraceCurrentLayerPublished.exchange(false, std::memory_order_acq_rel);
		if (generation == 0)
			return;

		LogVRMenuPresentationTraceLazy(
			"menu-layer-lifecycle",
			[&]() { return std::format(
						"action=invalidate reason={} layerGeneration={} firstEpoch={} lastOperationEpoch={} commitFrame={} observedFrame={} ageFrames={} operations={} published={} {}",
						a_reason,
						generation,
						epoch,
						lastOperationEpoch,
						commitFrame,
						a_frame,
						a_frame >= commitFrame ? a_frame - commitFrame : 0u,
						operations,
						published,
						GetVRMenuPresentationTraceScopeDescription()); });
	}

	void RecordVRMenuPresentationTraceLayerStageImpl(
		const Upscaling& a_upscaling,
		const VRMenuCompositionTargetMatch& a_source,
		const VRMenuCompositionTargetMatch& a_destination,
		uint32_t a_frame)
	{
		if (!IsVRMenuPresentationTraceActive())
			return;

		const auto& a_plan = a_upscaling.GetRuntimeResolutionPlan();
		uint64_t generation =
			g_vrMenuPresentationTraceCurrentLayerGeneration.load(std::memory_order_acquire);
		const uint64_t operationEpoch = GetCurrentVRMenuPresentationTraceAccumulatorEpochId();
		if (generation == 0) {
			generation =
				g_vrMenuPresentationTraceNextLayerGeneration.fetch_add(1, std::memory_order_acq_rel) + 1u;
			g_vrMenuPresentationTraceCurrentLayerGeneration.store(generation, std::memory_order_release);
			g_vrMenuPresentationTraceCurrentLayerEpoch.store(
				operationEpoch,
				std::memory_order_release);
			g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.store(
				operationEpoch,
				std::memory_order_release);
			g_vrMenuPresentationTraceCurrentLayerFrame.store(a_frame, std::memory_order_release);
			g_vrMenuPresentationTraceCurrentLayerOperations.store(0, std::memory_order_release);
			g_vrMenuPresentationTraceCurrentLayerPublished.store(false, std::memory_order_release);
		}
		g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.store(
			operationEpoch,
			std::memory_order_release);
		const uint32_t operation =
			g_vrMenuPresentationTraceCurrentLayerOperations.fetch_add(1, std::memory_order_acq_rel) + 1u;
		const uint64_t epoch =
			g_vrMenuPresentationTraceCurrentLayerEpoch.load(std::memory_order_acquire);
		const auto sourceGeneration = GetVRMenuPresentationTraceGeneration(a_source);
		LogVRMenuPresentationTraceLazy(
			"menu-layer-lifecycle",
			[&]() { return std::format(
						"action={} layerGeneration={} operation={} firstEpoch={} operationEpoch={} commitFrame={} source(name={},view=0x{:X},resource=0x{:X},size={}x{},format={},copy={},generation=({})) destination(name={},view=0x{:X},resource=0x{:X},size={}x{},format={}) runtimePlan(contractGeneration={},method={},owner={},outputTarget={},quality={},render={}x{},final={}x{},vendor={},foveated={},menuContext={},knownMenuContext={},loading={}) {}",
						operation == 1u ? "stage-begin" :
										  (operationEpoch == epoch ? "stage-append" : "stage-append-cross-epoch"),
						generation,
						operation,
						epoch,
						operationEpoch,
						a_frame,
						a_source.name,
						a_source.viewIdentity,
						a_source.resourceIdentity,
						a_source.width,
						a_source.height,
						static_cast<uint32_t>(a_source.format),
						a_source.usesTextureCopy,
						DescribeVRMenuPresentationTraceGeneration(sourceGeneration),
						a_destination.name,
						a_destination.viewIdentity,
						a_destination.resourceIdentity,
						a_destination.width,
						a_destination.height,
						static_cast<uint32_t>(a_destination.format),
						a_upscaling.GetActiveVRRenderScaleContractGeneration(),
						static_cast<uint32_t>(a_plan.upscaleMethod),
						static_cast<uint32_t>(a_plan.owner),
						static_cast<uint32_t>(a_plan.outputTarget),
						a_plan.qualityMode,
						ClampPositiveDimension(a_plan.engineRenderSize.x),
						ClampPositiveDimension(a_plan.engineRenderSize.y),
						ClampPositiveDimension(a_plan.finalOutputSize.x),
						ClampPositiveDimension(a_plan.finalOutputSize.y),
						a_plan.vendorMethod,
						a_plan.foveatedActive,
						a_plan.menuContextActive,
						a_plan.knownMenuContextActive,
						a_plan.loadingMenuActive,
						GetVRMenuPresentationTraceScopeDescription()); });

		if (operationEpoch == 0) {
			g_vrMenuPresentationTraceCurrentLayerPublished.store(true, std::memory_order_release);
			LogVRMenuPresentationTraceLazy(
				"menu-layer-lifecycle",
				[&]() { return std::format(
							"action=publish reason=no-accumulator layerGeneration={} commitEpoch=0 commitFrame={} operations={} {}",
							generation,
							a_frame,
							operation,
							GetVRMenuPresentationTraceScopeDescription()); });
		}
	}

	void PublishVRMenuPresentationTraceLayer(
		uint64_t a_epoch,
		bool a_accountingAuthoritative,
		bool a_endArgumentsMatch,
		bool a_sessionMatch)
	{
		const uint64_t generation =
			g_vrMenuPresentationTraceCurrentLayerGeneration.load(std::memory_order_acquire);
		if (generation == 0 ||
			g_vrMenuPresentationTraceCurrentLayerLastOperationEpoch.load(std::memory_order_acquire) != a_epoch) {
			return;
		}
		g_vrMenuPresentationTraceCurrentLayerPublished.store(true, std::memory_order_release);

		LogVRMenuPresentationTraceLazy(
			"menu-layer-lifecycle",
			[&]() { return std::format(
						"action=publish reason=accumulator-end layerGeneration={} firstEpoch={} publishedEpoch={} commitFrame={} operations={} accounting(authoritative={},endArgumentsMatch={},sessionMatch={}) {}",
						generation,
						g_vrMenuPresentationTraceCurrentLayerEpoch.load(std::memory_order_acquire),
						a_epoch,
						g_vrMenuPresentationTraceCurrentLayerFrame.load(std::memory_order_acquire),
						g_vrMenuPresentationTraceCurrentLayerOperations.load(std::memory_order_acquire),
						a_accountingAuthoritative,
						a_endArgumentsMatch,
						a_sessionMatch,
						GetVRMenuPresentationTraceScopeDescription()); });
	}
}

namespace
{
	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawIndexed
	{
		static void Replay(ID3D11DeviceContext* a_context, const CSXAcceptedDrawAPI::Arguments& a_args)
		{
			func(a_context, a_args.indexCount, a_args.startIndex, a_args.baseVertex);
		}
		static void thunk(ID3D11DeviceContext* a_context, UINT a_indexCount, UINT a_startIndexLocation, INT a_baseVertexLocation)
		{
			Upscaling::TryCaptureVRMenuPointerDraw(a_context, a_indexCount, 1,
				a_startIndexLocation, a_baseVertexLocation, 0, false);
			func(a_context, a_indexCount, a_startIndexLocation, a_baseVertexLocation);
			CSX::Api::PublishAcceptedDraw(a_context,
				{ CSXAcceptedDrawAPI::Indexed, a_indexCount, 1, a_startIndexLocation, a_baseVertexLocation, 0 }, &Replay);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawIndexed",
				[&]() { return std::format("indexCount={},startIndex={},baseVertex={}", a_indexCount, a_startIndexLocation, a_baseVertexLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11Draw
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_vertexCount, UINT a_startVertexLocation)
		{
			func(a_context, a_vertexCount, a_startVertexLocation);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"Draw",
				[&]() { return std::format("vertexCount={},startVertex={}", a_vertexCount, a_startVertexLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawIndexedInstanced
	{
		static void Replay(ID3D11DeviceContext* a_context, const CSXAcceptedDrawAPI::Arguments& a_args)
		{
			func(a_context, a_args.indexCount, a_args.instanceCount, a_args.startIndex, a_args.baseVertex, a_args.startInstance);
		}
		static void thunk(
			ID3D11DeviceContext* a_context,
			UINT a_indexCountPerInstance,
			UINT a_instanceCount,
			UINT a_startIndexLocation,
			INT a_baseVertexLocation,
			UINT a_startInstanceLocation)
		{
			Upscaling::TryCaptureVRMenuPointerDraw(a_context, a_indexCountPerInstance, a_instanceCount,
				a_startIndexLocation, a_baseVertexLocation, a_startInstanceLocation, true);
			func(
				a_context,
				a_indexCountPerInstance,
				a_instanceCount,
				a_startIndexLocation,
				a_baseVertexLocation,
				a_startInstanceLocation);
			CSX::Api::PublishAcceptedDraw(a_context,
				{ CSXAcceptedDrawAPI::IndexedInstanced, a_indexCountPerInstance, a_instanceCount,
					a_startIndexLocation, a_baseVertexLocation, a_startInstanceLocation },
				&Replay);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawIndexedInstanced",
				[&]() { return std::format(
							"indexCountPerInstance={},instanceCount={},startIndex={},baseVertex={},startInstance={}",
							a_indexCountPerInstance,
							a_instanceCount,
							a_startIndexLocation,
							a_baseVertexLocation,
							a_startInstanceLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawInstanced
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			UINT a_vertexCountPerInstance,
			UINT a_instanceCount,
			UINT a_startVertexLocation,
			UINT a_startInstanceLocation)
		{
			func(a_context, a_vertexCountPerInstance, a_instanceCount, a_startVertexLocation, a_startInstanceLocation);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawInstanced",
				[&]() { return std::format(
							"vertexCountPerInstance={},instanceCount={},startVertex={},startInstance={}",
							a_vertexCountPerInstance,
							a_instanceCount,
							a_startVertexLocation,
							a_startInstanceLocation); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawAuto
	{
		static void thunk(ID3D11DeviceContext* a_context)
		{
			func(a_context);
			TraceVRMenuPresentationD3DDraw(a_context, "DrawAuto", []() { return std::string{}; });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawIndexedInstancedIndirect
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Buffer* a_argumentBuffer, UINT a_alignedByteOffset)
		{
			func(a_context, a_argumentBuffer, a_alignedByteOffset);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawIndexedInstancedIndirect",
				[&]() { return std::format("argumentBuffer=0x{:X},offset={}", GetCOMIdentityAddress(a_argumentBuffer), a_alignedByteOffset); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DrawInstancedIndirect
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Buffer* a_argumentBuffer, UINT a_alignedByteOffset)
		{
			func(a_context, a_argumentBuffer, a_alignedByteOffset);
			TraceVRMenuPresentationD3DDraw(
				a_context,
				"DrawInstancedIndirect",
				[&]() { return std::format("argumentBuffer=0x{:X},offset={}", GetCOMIdentityAddress(a_argumentBuffer), a_alignedByteOffset); });
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <class Callback>
	void RunVRMenuPresentationTraceHookSafely(const char* a_context, Callback&& a_callback) noexcept;

	template <std::size_t Bank>
	struct VRMenuTraceD3D11PSSetShaderResources
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			UINT a_startSlot,
			UINT a_viewCount,
			ID3D11ShaderResourceView* const* a_srvs)
		{
			func(a_context, a_startSlot, a_viewCount, a_srvs);
			TrackVRMenuPresentationTracePSBindings(a_context, a_startSlot, a_viewCount, a_srvs);
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11Dispatch
	{
		static void thunk(ID3D11DeviceContext* a_context, UINT a_x, UINT a_y, UINT a_z)
		{
			func(a_context, a_x, a_y, a_z);
			RunVRMenuPresentationTraceHookSafely("while tracing Dispatch", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"Dispatch",
					"bound-uavs",
					"none",
					std::format("groups=[{},{},{}]", a_x, a_y, a_z));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11DispatchIndirect
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Buffer* a_argumentBuffer,
			UINT a_alignedByteOffset)
		{
			func(a_context, a_argumentBuffer, a_alignedByteOffset);
			RunVRMenuPresentationTraceHookSafely("while tracing DispatchIndirect", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"DispatchIndirect",
					"bound-uavs",
					DescribeVRMenuPresentationTraceResource(a_argumentBuffer),
					std::format("offset={}", a_alignedByteOffset));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <class Callback>
	void RunVRMenuPresentationTraceHookSafely(const char* a_context, Callback&& a_callback) noexcept
	{
		// D3D detours installed while Debug is active cannot be removed safely.
		// Keep their post-Debug Info path to one mode check and the original call.
		if (!IsVRMenuPresentationTraceActive())
			return;

		try {
			a_callback();
		} catch (const std::exception& e) {
			ReportVRMenuPresentationTraceFault(a_context, e.what());
		} catch (...) {
			ReportVRMenuPresentationTraceFault(a_context);
		}
	}

	template <std::size_t Bank>
	struct VRMenuTraceD3D11CopySubresourceRegion
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Resource* a_destination,
			UINT a_destinationSubresource,
			UINT a_destinationX,
			UINT a_destinationY,
			UINT a_destinationZ,
			ID3D11Resource* a_source,
			UINT a_sourceSubresource,
			const D3D11_BOX* a_sourceBox)
		{
			func(
				a_context,
				a_destination,
				a_destinationSubresource,
				a_destinationX,
				a_destinationY,
				a_destinationZ,
				a_source,
				a_sourceSubresource,
				a_sourceBox);
			RunVRMenuPresentationTraceHookSafely("while tracing CopySubresourceRegion", [&]() {
				const bool fullResource = IsFullVRMenuPresentationTraceCopy(
					a_destination,
					a_destinationSubresource,
					a_destinationX,
					a_destinationY,
					a_destinationZ,
					a_source,
					a_sourceSubresource,
					a_sourceBox);
				const std::string box = a_sourceBox ?
				                            std::format(
												"[{},{},{} -> {},{},{}]",
												a_sourceBox->left,
												a_sourceBox->top,
												a_sourceBox->front,
												a_sourceBox->right,
												a_sourceBox->bottom,
												a_sourceBox->back) :
				                            "full";
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"CopySubresourceRegion",
					VRMenuPresentationTraceResourceOperation::Copy,
					a_destination,
					a_source,
					fullResource,
					std::format(
						"dstSubresource={} dstOffset=[{},{},{}] srcSubresource={} srcBox={}",
						a_destinationSubresource,
						a_destinationX,
						a_destinationY,
						a_destinationZ,
						a_sourceSubresource,
						box));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11CopyResource
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11Resource* a_destination, ID3D11Resource* a_source)
		{
			func(a_context, a_destination, a_source);
			RunVRMenuPresentationTraceHookSafely("while tracing CopyResource", [&]() {
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"CopyResource",
					VRMenuPresentationTraceResourceOperation::Copy,
					a_destination,
					a_source,
					true,
					"full");
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11UpdateSubresource
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Resource* a_destination,
			UINT a_destinationSubresource,
			const D3D11_BOX* a_destinationBox,
			const void* a_sourceData,
			UINT a_sourceRowPitch,
			UINT a_sourceDepthPitch)
		{
			func(
				a_context,
				a_destination,
				a_destinationSubresource,
				a_destinationBox,
				a_sourceData,
				a_sourceRowPitch,
				a_sourceDepthPitch);
			RunVRMenuPresentationTraceHookSafely("while tracing UpdateSubresource", [&]() {
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"UpdateSubresource",
					VRMenuPresentationTraceResourceOperation::Update,
					a_destination,
					nullptr,
					IsFullVRMenuPresentationTraceUpdate(
						a_destination,
						a_destinationSubresource,
						a_destinationBox),
					std::format(
						"subresource={} hasBox={} rowPitch={} depthPitch={}",
						a_destinationSubresource,
						a_destinationBox != nullptr,
						a_sourceRowPitch,
						a_sourceDepthPitch));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearRenderTargetView
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11RenderTargetView* a_rtv, const FLOAT a_color[4])
		{
			func(a_context, a_rtv, a_color);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearRenderTargetView", [&]() {
				RecordVRMenuPresentationTraceColorClear(a_context, a_rtv, a_color);
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11CopyStructureCount
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Buffer* a_destination,
			UINT a_destinationOffset,
			ID3D11UnorderedAccessView* a_source)
		{
			func(a_context, a_destination, a_destinationOffset, a_source);
			RunVRMenuPresentationTraceHookSafely("while tracing CopyStructureCount", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"CopyStructureCount",
					DescribeVRMenuPresentationTraceResource(a_destination),
					DescribeVRMenuPresentationTraceView(a_source),
					std::format("destinationOffset={}", a_destinationOffset));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearUnorderedAccessViewUint
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11UnorderedAccessView* a_uav,
			const UINT a_values[4])
		{
			func(a_context, a_uav, a_values);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearUnorderedAccessViewUint", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"ClearUnorderedAccessViewUint",
					DescribeVRMenuPresentationTraceView(a_uav),
					"none",
					std::format(
						"values=[{},{},{},{}]",
						a_values ? a_values[0] : 0u,
						a_values ? a_values[1] : 0u,
						a_values ? a_values[2] : 0u,
						a_values ? a_values[3] : 0u));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearUnorderedAccessViewFloat
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11UnorderedAccessView* a_uav,
			const FLOAT a_values[4])
		{
			func(a_context, a_uav, a_values);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearUnorderedAccessViewFloat", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"ClearUnorderedAccessViewFloat",
					DescribeVRMenuPresentationTraceView(a_uav),
					"none",
					std::format(
						"values=[{:.6f},{:.6f},{:.6f},{:.6f}]",
						a_values ? a_values[0] : 0.0f,
						a_values ? a_values[1] : 0.0f,
						a_values ? a_values[2] : 0.0f,
						a_values ? a_values[3] : 0.0f));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ClearDepthStencilView
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11DepthStencilView* a_dsv,
			UINT a_clearFlags,
			FLOAT a_depth,
			UINT8 a_stencil)
		{
			func(a_context, a_dsv, a_clearFlags, a_depth, a_stencil);
			RunVRMenuPresentationTraceHookSafely("while tracing ClearDepthStencilView", [&]() {
				RecordVRMenuPresentationTraceDepthClear(a_context, a_dsv, a_clearFlags, a_depth, a_stencil);
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ResolveSubresource
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11Resource* a_destination,
			UINT a_destinationSubresource,
			ID3D11Resource* a_source,
			UINT a_sourceSubresource,
			DXGI_FORMAT a_format)
		{
			func(a_context, a_destination, a_destinationSubresource, a_source, a_sourceSubresource, a_format);
			RunVRMenuPresentationTraceHookSafely("while tracing ResolveSubresource", [&]() {
				RecordVRMenuPresentationTraceResourceTransfer(
					a_context,
					"ResolveSubresource",
					VRMenuPresentationTraceResourceOperation::Resolve,
					a_destination,
					a_source,
					IsFullVRMenuPresentationTraceResolve(
						a_destination,
						a_destinationSubresource,
						a_source,
						a_sourceSubresource),
					std::format(
						"dstSubresource={} srcSubresource={} format={}",
						a_destinationSubresource,
						a_sourceSubresource,
						static_cast<uint32_t>(a_format)));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11GenerateMips
	{
		static void thunk(ID3D11DeviceContext* a_context, ID3D11ShaderResourceView* a_srv)
		{
			func(a_context, a_srv);
			RunVRMenuPresentationTraceHookSafely("while tracing GenerateMips", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"GenerateMips",
					DescribeVRMenuPresentationTraceView(a_srv),
					"none",
					"full-mip-chain");
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11ExecuteCommandList
	{
		static void thunk(
			ID3D11DeviceContext* a_context,
			ID3D11CommandList* a_commandList,
			BOOL a_restoreContextState)
		{
			func(a_context, a_commandList, a_restoreContextState);
			RunVRMenuPresentationTraceHookSafely("while tracing ExecuteCommandList", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"ExecuteCommandList",
					std::format("commandList=0x{:X}", GetCOMIdentityAddress(a_commandList)),
					"none",
					std::format("restoreContextState={}", a_restoreContextState != FALSE));
			});
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	template <std::size_t Bank>
	struct VRMenuTraceD3D11FinishCommandList
	{
		static HRESULT thunk(
			ID3D11DeviceContext* a_context,
			BOOL a_restoreDeferredContextState,
			ID3D11CommandList** a_commandList)
		{
			const HRESULT result = func(a_context, a_restoreDeferredContextState, a_commandList);
			RunVRMenuPresentationTraceHookSafely("while tracing FinishCommandList", [&]() {
				RecordVRMenuPresentationTraceMapResourceOperation(
					a_context,
					"FinishCommandList",
					a_commandList && *a_commandList ?
						std::format("commandList=0x{:X}", GetCOMIdentityAddress(*a_commandList)) :
						"commandList=null",
					"none",
					std::format(
						"restoreDeferredContextState={},result=0x{:X}",
						a_restoreDeferredContextState != FALSE,
						static_cast<uint32_t>(result)));
			});
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	enum class VRMenuPresentationTraceD3DHookMethod : std::size_t
	{
		PSSetShaderResources,
		DrawIndexed,
		Draw,
		DrawIndexedInstanced,
		DrawInstanced,
		DrawAuto,
		DrawIndexedInstancedIndirect,
		DrawInstancedIndirect,
		Dispatch,
		DispatchIndirect,
		CopySubresourceRegion,
		CopyResource,
		UpdateSubresource,
		CopyStructureCount,
		ClearRenderTargetView,
		ClearUnorderedAccessViewUint,
		ClearUnorderedAccessViewFloat,
		ClearDepthStencilView,
		GenerateMips,
		ResolveSubresource,
		ExecuteCommandList,
		FinishCommandList,
		Count
	};
	static_assert(
		static_cast<std::size_t>(VRMenuPresentationTraceD3DHookMethod::Count) ==
		kVRMenuPresentationTraceD3DHookMethodCount);

	constexpr std::array<std::size_t, kVRMenuPresentationTraceD3DHookMethodCount>
		kVRMenuPresentationTraceD3DHookSlots{
			8u, 12u, 13u, 20u, 21u, 38u, 39u, 40u, 41u, 42u, 46u, 47u, 48u, 49u, 50u, 51u, 52u, 53u, 54u, 57u, 58u, 114u
		};
	constexpr std::array<VRMenuPresentationTraceD3DHookMethod, 7> kVRMenuPresentationTraceD3DDrawMethods{
		VRMenuPresentationTraceD3DHookMethod::DrawIndexed,
		VRMenuPresentationTraceD3DHookMethod::Draw,
		VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced,
		VRMenuPresentationTraceD3DHookMethod::DrawInstanced,
		VRMenuPresentationTraceD3DHookMethod::DrawAuto,
		VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstancedIndirect,
		VRMenuPresentationTraceD3DHookMethod::DrawInstancedIndirect
	};
	std::mutex g_vrMenuPresentationTraceD3DHookInstallMutex;
	std::array<
		std::array<std::uintptr_t, kVRMenuPresentationTraceD3DHookBankCount>,
		kVRMenuPresentationTraceD3DHookMethodCount>
		g_vrMenuPresentationTraceD3DHookTargets{};
	std::array<std::size_t, kVRMenuPresentationTraceD3DHookMethodCount>
		g_vrMenuPresentationTraceD3DHookTargetCounts{};
	std::size_t g_vrMenuPresentationTraceD3DHookBanksUsed = 0;
	struct VRMenuTraceD3D11CreateDeferredContext
	{
		static HRESULT thunk(
			ID3D11Device* a_device,
			UINT a_contextFlags,
			ID3D11DeviceContext** a_deferredContext)
		{
			const HRESULT result = func(a_device, a_contextFlags, a_deferredContext);
			if (SUCCEEDED(result) && a_deferredContext && *a_deferredContext) {
				try {
#ifdef DEVBENCH_BRIDGE_ENABLED
					Upscaling::InstallVRMenuPresentationTraceD3DHooks(*a_deferredContext);
#endif
				} catch (const std::exception& e) {
					ReportVRMenuPresentationTraceFault("while covering a created deferred context", e.what());
				} catch (...) {
					ReportVRMenuPresentationTraceFault("while covering a created deferred context");
				}
			}
			return result;
		}
		static inline REL::Relocation<decltype(thunk)> func;
	};

	struct VRMenuPresentationTraceD3DHookPendingRegistration
	{
		std::array<std::uintptr_t, kVRMenuPresentationTraceD3DHookMethodCount> targets{};
		std::array<bool, kVRMenuPresentationTraceD3DHookMethodCount> queued{};
	};

	bool IsVRMenuPresentationTraceD3DHookTargetCovered(
		VRMenuPresentationTraceD3DHookMethod a_method,
		std::uintptr_t a_target)
	{
		if (!a_target)
			return false;
		const auto method = static_cast<std::size_t>(a_method);
		const auto begin = g_vrMenuPresentationTraceD3DHookTargets[method].begin();
		const auto end = begin + g_vrMenuPresentationTraceD3DHookTargetCounts[method];
		return std::find(begin, end, a_target) != end;
	}

	bool IsVRMenuPresentationTraceD3DContextDrawCoverageCompleteUnlocked(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return false;
		auto* vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
		if (!vtable)
			return false;

		return std::all_of(
			kVRMenuPresentationTraceD3DDrawMethods.begin(),
			kVRMenuPresentationTraceD3DDrawMethods.end(),
			[&](VRMenuPresentationTraceD3DHookMethod a_method) {
				const auto method = static_cast<std::size_t>(a_method);
				return IsVRMenuPresentationTraceD3DHookTargetCovered(
					a_method,
					vtable[kVRMenuPresentationTraceD3DHookSlots[method]]);
			});
	}

	bool IsVRMenuPresentationTraceD3DContextHookCoverageCompleteUnlocked(ID3D11DeviceContext* a_context)
	{
		if (!a_context)
			return false;
		auto* vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
		if (!vtable)
			return false;

		for (std::size_t method = 0; method < kVRMenuPresentationTraceD3DHookMethodCount; ++method) {
			if (!IsVRMenuPresentationTraceD3DHookTargetCovered(
					static_cast<VRMenuPresentationTraceD3DHookMethod>(method),
					vtable[kVRMenuPresentationTraceD3DHookSlots[method]])) {
				return false;
			}
		}
		return true;
	}

	bool IsVRMenuPresentationTraceD3DContextDrawCoverageComplete(ID3D11DeviceContext* a_context)
	{
		std::scoped_lock lock(g_vrMenuPresentationTraceD3DHookInstallMutex);
		return IsVRMenuPresentationTraceD3DContextDrawCoverageCompleteUnlocked(a_context);
	}

	template <std::size_t Index, VRMenuPresentationTraceD3DHookMethod Method, class Hook>
	struct VRMenuPresentationTraceD3DHookRegistration
	{
		static LONG Queue(
			ID3D11DeviceContext* a_context,
			VRMenuPresentationTraceD3DHookPendingRegistration& a_pending)
		{
			auto vtable = *reinterpret_cast<std::uintptr_t**>(a_context);
			const auto method = static_cast<std::size_t>(Method);
			const auto target = vtable[Index];
			a_pending.targets[method] = target;
			if (IsVRMenuPresentationTraceD3DHookTargetCovered(Method, target))
				return NO_ERROR;

			Hook::func = target;
			const LONG result = DetourAttach(
				reinterpret_cast<PVOID*>(&Hook::func),
				reinterpret_cast<PVOID>(Hook::thunk));
			a_pending.queued[method] = result == NO_ERROR;
			return result;
		}
	};

	template <class... Registrations>
	LONG QueueVRMenuPresentationTraceD3DHooks(
		ID3D11DeviceContext* a_context,
		VRMenuPresentationTraceD3DHookPendingRegistration& a_pending)
	{
		LONG result = NO_ERROR;
		((result = result == NO_ERROR ? Registrations::Queue(a_context, a_pending) : result), ...);
		return result;
	}

	template <std::size_t Bank>
	LONG QueueVRMenuPresentationTraceD3DHookBank(
		ID3D11DeviceContext* a_context,
		VRMenuPresentationTraceD3DHookPendingRegistration& a_pending,
		bool a_indexedOnly)
	{
		if (a_indexedOnly) {
			return QueueVRMenuPresentationTraceD3DHooks<
				VRMenuPresentationTraceD3DHookRegistration<12, VRMenuPresentationTraceD3DHookMethod::DrawIndexed, VRMenuTraceD3D11DrawIndexed<Bank>>,
				VRMenuPresentationTraceD3DHookRegistration<20, VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced, VRMenuTraceD3D11DrawIndexedInstanced<Bank>>>(a_context, a_pending);
		}
#ifdef DEVBENCH_BRIDGE_ENABLED
		return QueueVRMenuPresentationTraceD3DHooks<
			VRMenuPresentationTraceD3DHookRegistration<8, VRMenuPresentationTraceD3DHookMethod::PSSetShaderResources, VRMenuTraceD3D11PSSetShaderResources<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<12, VRMenuPresentationTraceD3DHookMethod::DrawIndexed, VRMenuTraceD3D11DrawIndexed<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<13, VRMenuPresentationTraceD3DHookMethod::Draw, VRMenuTraceD3D11Draw<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<20, VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstanced, VRMenuTraceD3D11DrawIndexedInstanced<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<21, VRMenuPresentationTraceD3DHookMethod::DrawInstanced, VRMenuTraceD3D11DrawInstanced<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<38, VRMenuPresentationTraceD3DHookMethod::DrawAuto, VRMenuTraceD3D11DrawAuto<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<39, VRMenuPresentationTraceD3DHookMethod::DrawIndexedInstancedIndirect, VRMenuTraceD3D11DrawIndexedInstancedIndirect<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<40, VRMenuPresentationTraceD3DHookMethod::DrawInstancedIndirect, VRMenuTraceD3D11DrawInstancedIndirect<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<41, VRMenuPresentationTraceD3DHookMethod::Dispatch, VRMenuTraceD3D11Dispatch<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<42, VRMenuPresentationTraceD3DHookMethod::DispatchIndirect, VRMenuTraceD3D11DispatchIndirect<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<46, VRMenuPresentationTraceD3DHookMethod::CopySubresourceRegion, VRMenuTraceD3D11CopySubresourceRegion<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<47, VRMenuPresentationTraceD3DHookMethod::CopyResource, VRMenuTraceD3D11CopyResource<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<48, VRMenuPresentationTraceD3DHookMethod::UpdateSubresource, VRMenuTraceD3D11UpdateSubresource<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<49, VRMenuPresentationTraceD3DHookMethod::CopyStructureCount, VRMenuTraceD3D11CopyStructureCount<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<50, VRMenuPresentationTraceD3DHookMethod::ClearRenderTargetView, VRMenuTraceD3D11ClearRenderTargetView<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<51, VRMenuPresentationTraceD3DHookMethod::ClearUnorderedAccessViewUint, VRMenuTraceD3D11ClearUnorderedAccessViewUint<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<52, VRMenuPresentationTraceD3DHookMethod::ClearUnorderedAccessViewFloat, VRMenuTraceD3D11ClearUnorderedAccessViewFloat<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<53, VRMenuPresentationTraceD3DHookMethod::ClearDepthStencilView, VRMenuTraceD3D11ClearDepthStencilView<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<54, VRMenuPresentationTraceD3DHookMethod::GenerateMips, VRMenuTraceD3D11GenerateMips<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<57, VRMenuPresentationTraceD3DHookMethod::ResolveSubresource, VRMenuTraceD3D11ResolveSubresource<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<58, VRMenuPresentationTraceD3DHookMethod::ExecuteCommandList, VRMenuTraceD3D11ExecuteCommandList<Bank>>,
			VRMenuPresentationTraceD3DHookRegistration<114, VRMenuPresentationTraceD3DHookMethod::FinishCommandList, VRMenuTraceD3D11FinishCommandList<Bank>>>(
			a_context,
			a_pending);
#else
		return ERROR_NOT_SUPPORTED;
#endif
	}

	LONG QueueVRMenuPresentationTraceD3DHookBank(
		std::size_t a_bank,
		ID3D11DeviceContext* a_context,
		VRMenuPresentationTraceD3DHookPendingRegistration& a_pending,
		bool a_indexedOnly = false)
	{
		switch (a_bank) {
		case 0:
			return QueueVRMenuPresentationTraceD3DHookBank<0>(a_context, a_pending, a_indexedOnly);
		case 1:
			return QueueVRMenuPresentationTraceD3DHookBank<1>(a_context, a_pending, a_indexedOnly);
		case 2:
			return QueueVRMenuPresentationTraceD3DHookBank<2>(a_context, a_pending, a_indexedOnly);
		case 3:
			return QueueVRMenuPresentationTraceD3DHookBank<3>(a_context, a_pending, a_indexedOnly);
		case 4:
			return QueueVRMenuPresentationTraceD3DHookBank<4>(a_context, a_pending, a_indexedOnly);
		case 5:
			return QueueVRMenuPresentationTraceD3DHookBank<5>(a_context, a_pending, a_indexedOnly);
		case 6:
			return QueueVRMenuPresentationTraceD3DHookBank<6>(a_context, a_pending, a_indexedOnly);
		case 7:
			return QueueVRMenuPresentationTraceD3DHookBank<7>(a_context, a_pending, a_indexedOnly);
		default:
			return ERROR_NOT_ENOUGH_MEMORY;
		}
	}

	std::size_t RecordVRMenuPresentationTraceD3DHookBank(const VRMenuPresentationTraceD3DHookPendingRegistration& a_pending)
	{
		for (std::size_t method = 0; method < a_pending.queued.size(); ++method) {
			if (!a_pending.queued[method])
				continue;
			auto& count = g_vrMenuPresentationTraceD3DHookTargetCounts[method];
			g_vrMenuPresentationTraceD3DHookTargets[method][count++] = a_pending.targets[method];
		}
		return g_vrMenuPresentationTraceD3DHookBanksUsed++;
	}
}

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
		ClearVRMenuBridgeTraceCache();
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


namespace UpscalingDetail
{
	bool IsVRMenuBridgeHigherCallActive() noexcept
	{
		return g_vrMenuBridgeHigherCallContext.active;
	}

	bool AreVRMenuBridgeDrawScopesClosed() noexcept
	{
		return !g_vrMenuBridgeHigherCallContext.active && g_vrMenuBridgeDirectDrawDepth == 0;
	}

	bool IsVRMenuBridgeHigherHookInstalled() noexcept
	{
		return g_vrMenuBridgeHigherCallHookInstalled.load(std::memory_order_relaxed);
	}

	bool AreVRMenuBridgeHooksInstalled() noexcept
	{
		return g_vrMenuBridgeHigherCallHookInstalled.load(std::memory_order_acquire) &&
		       g_vrMenuBridgeDirectDrawHookInstalled.load(std::memory_order_acquire);
	}

	void RecordVRMenuTraceEvent(const RE::MenuOpenCloseEvent* a_event)
	{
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
	}

	void ArmVRMenuTraceFromCurrentMenus()
	{
		if (kEnableVRMenuPresentationTraceDiagnostics &&
			globals::game::isVR && ShouldEmitUpscalingDiagLogs()) {
			const uint32_t initialMenuMask = ReadVRMenuPresentationTraceMenuMask();
			if (initialMenuMask != 0 &&
				g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire) == 0) {
				ArmVRMenuPresentationTrace("event-registration", initialMenuMask);
			}
		}
	}

	void ResetVRMenuTraceForGameLoad(bool a_newGame)
	{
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
	}

	void RecordVRMenuTraceCompositeResultImpl(std::string_view a_result)
	{
		if (IsVRMenuPresentationTraceActive()) {
			g_vrMenuPresentationTraceCounters.finalCompositeAttempts.fetch_add(1, std::memory_order_acq_rel);
			if (a_result == "applied") {
				g_vrMenuPresentationTraceCounters.finalCompositeApplied.fetch_add(1, std::memory_order_acq_rel);
			} else {
				g_vrMenuPresentationTraceCounters.finalCompositeRejected.fetch_add(1, std::memory_order_acq_rel);
			}
		}
	}

	void RecordVRMenuTraceLayerConsumptionImpl(uint32_t a_eyeIndex, uint32_t a_frame)
	{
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
	}

	VRMenuDrawInterfaceTrace BeginVRMenuDrawInterfaceTraceImpl(int64_t a_argument)
	{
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
						a_argument,
						DescribeVRMenuPresentationTraceMenuMask(menuMask),
						GetVRMenuPresentationTraceScopeDescription(),
						DescribeVRMenuPresentationTraceOutputs(globals::d3d::context));
				});
		}
		return { presentationTraceSession, presentationTrace, producerTrace };
	}

	void EndVRMenuDrawInterfaceTraceImpl(VRMenuDrawInterfaceTrace a_trace, int64_t a_argument)
	{
		if (!a_trace.active)
			return;
		if (a_trace.producer)
			FlushVRMenuPresentationTraceProducerPass("draw-interface-end");
		if (IsVRMenuPresentationTraceActive() &&
			g_vrMenuPresentationTraceSession.load(std::memory_order_acquire) == a_trace.session) {
			g_vrMenuPresentationTraceCounters.drawInterfaceEnds.fetch_add(1, std::memory_order_acq_rel);
			LogVRMenuPresentationTraceLazy(
				"draw-interface-end",
				[&]() {
					const uint32_t menuMask = g_vrMenuPresentationTraceMenuMask.load(std::memory_order_acquire);
					return std::format(
						"argument=0x{:X} menus=\"{}\" {} {}",
						a_argument,
						DescribeVRMenuPresentationTraceMenuMask(menuMask),
						GetVRMenuPresentationTraceScopeDescription(),
						DescribeVRMenuPresentationTraceOutputs(globals::d3d::context));
				});
		}
		if (g_vrMenuPresentationTraceDrawInterfaceDepth != 0)
			--g_vrMenuPresentationTraceDrawInterfaceDepth;
	}
}
