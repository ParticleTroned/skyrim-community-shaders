#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Neural.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPreparation.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/ModelResolution.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Menu.h"
#include "RE/M/MapMenu.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/MenuLookup.h"
#include <Windows.h>
#include <array>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <mutex>
#include <optional>

using namespace UpscalingDetail;

bool Upscaling::NeedsCharacterCategoryShaders() const
{
	// Startup settings can change before the frame-frozen render policy advances.
	return loaded && settings.neuralRenderingEnabled &&
	       settings.neuralCharacterVisualIsolationEnabled &&
	       NeuralRendering::IsCharacterMaskActive(BuildConfiguredCharacterSettings(settings));
}

bool Upscaling::IsCharacterNeuralRenderingRouteConfigured() const
{
	return loaded && settings.neuralRenderingEnabled &&
	       settings.neuralCharacterVisualIsolationEnabled &&
	       NeuralRendering::IsCharacterMaskActive(GetCharacterNeuralRenderingSettings()) &&
	       IsNeuralRenderingRequested() &&
	       (NeuralRendering::UsesIndependentFinalLdrInputs(GetNeuralRenderingMode(), GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR) ||
			   (GetRuntimeUpscaleMethod() == UpscaleMethod::kDLSS &&
				   (GetNeuralRenderingMode() == NeuralRendering::RenderingMode::ReducedResolution || IsFoveatedVendorDispatchEnabled(UpscaleMethod::kDLSS)))) &&
	       !settings.foveatedPeripheryMaskVisualization &&
	       !IsNeuralRenderingFrameGenerationBlocked();
}

bool Upscaling::IsCharacterNeuralRenderingRouteRequested() const
{
	// Insertion switches block evaluation, not collection of source categories.
	if (!IsCharacterNeuralRenderingRouteConfigured())
		return false;
	const bool hardMenuBlocked =
		IsNeuralRenderingHardMenuBlocked(*this, globals::state);
	const auto admission = BuildNeuralTemporalAdmission(
		NeuralStereoRouteRole::Main,
		hardMenuBlocked,
		!hardMenuBlocked);
	return admission.admitted &&
	       admission.sourceWorldFrame == admission.currentFrame;
}

NeuralRendering::CharacterSettings Upscaling::GetCharacterNeuralRenderingSettings() const
{
	return BuildCharacterSettings(settings);
}

NeuralRendering::CharacterFocusMask Upscaling::GetCharacterFocusMask() const
{
	NeuralRendering::CharacterFocusMask mask{};
	const auto profile = GetActiveUpscalingFoveatedProfile();
	if (!profile.available)
		return mask;
	mask.visibleScale = profile.sharedVisibleScale;
	mask.horizontalScale = profile.centerHorizontalScale;
	mask.configuredFov = true;
	for (uint32_t eye = 0; eye < 2; ++eye)
		mask.offsets[eye] = { profile.centerOffsets[eye].x, profile.centerOffsets[eye].y };
	return mask;
}

bool Upscaling::GetCharacterNeuralRenderingProjectionExtent(uint32_t& a_widthPerEye, uint32_t& a_height) const
{
	uint32_t inputWidth = 0;
	uint32_t inputHeight = 0;
	return GetRuntimeFoveatedRegionDimensions(inputWidth, inputHeight, a_widthPerEye, a_height);
}

std::uint32_t Upscaling::GetCharacterNeuralRenderingCategoryMask() const noexcept
{
	return NeuralRendering::GetEnabledCharacterCategoryMask(BuildCharacterSettings(settings));
}

void Upscaling::ServiceNeuralRenderingPrewarm()
{
	auto& renderer = NeuralRendering::Renderer::Instance();
	const bool enabled = settings.neuralRenderingPrewarmEnabled && settings.neuralRenderingEnabled;
	const bool enabledChanged = enabled != neuralPrewarmWasEnabled;
	if (!enabled && !enabledChanged && !renderer.HasPrewarmWork())
		return;
	const auto* state = globals::state;
	const bool menu = state && (state->isMainMenuOpen || state->isLoadingMenuOpen);
	if (!menu && !enabledChanged && !renderer.HasPrewarmWork()) {
		neuralPrewarmWasMenu = false;
		return;
	}
	const auto now = GetTickCount64();
	const auto opportunity = ++neuralPrewarmOpportunity;
	if (!enabledChanged && menu == neuralPrewarmWasMenu && now < neuralPrewarmServiceAtMs)
		return;
	neuralPrewarmWasMenu = menu;
	neuralPrewarmServiceAtMs = now + NeuralRendering::PrewarmPolicy::kRetryIntervalMs;
	const auto service = [&](const NeuralRendering::PrewarmRequest* request, const char* reason) {
		if (renderer.ServicePrewarm(request, reason, opportunity))
			neuralPrewarmWasEnabled = enabled;
	};
	const auto defer = [&](const char* reason) { service(nullptr, reason); };
	if (!enabled)
		return defer("disabled");
	// Cached flags make gameplay cheap; current menu state alone permits creation.
	if (!globals::game::isVR || !(Util::IsMenuOpen<RE::MainMenu>(globals::game::ui) ||
									Util::IsMenuOpen<RE::LoadingMenu>(globals::game::ui)))
		return defer("awaiting_main_or_loading_menu");
	if (!IsNeuralRenderingRequested() || !NeuralRendering::Runtime::IsInstalled())
		return defer("nr_unavailable");
	if (const auto* blocker = NeuralRendering::PrewarmConfigurationBlocker(settings, globals::game::isVR))
		return defer(blocker);
	if (IsVRRenderScaleTransitionPending(vrRenderScaleTransitionState.load(std::memory_order_acquire)) ||
		!IsVRRenderScaleModeActive() || !runtimeResolutionPlan.foveatedRegion.IsValid())
		return defer("geometry_not_authoritative");
	const auto& region = runtimeResolutionPlan.foveatedRegion;
	const UpscalingDLSS::Extent extent{ region.inputWidthPerEye, region.inputHeight };
	if (!extent.width || !extent.height || !globals::d3d::device || !globals::d3d::context)
		return defer("geometry_not_authoritative");
	if (runtimeResolutionPlan.owner != ResolutionOwner::VRRenderScaleMode ||
		runtimeResolutionPlan.outputTarget != UpscalingOutputTarget::SubmitStageIntermediate || !globals::game::renderer)
		return defer("route_not_authoritative");
	auto* motion = REX::W32::AsReal(globals::game::renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR].texture);
	D3D11_TEXTURE2D_DESC motionDescription{};
	if (motion)
		motion->GetDesc(&motionDescription);
	if (motionDescription.Width != std::uint64_t(extent.width) * 2u || motionDescription.Height != extent.height || motionDescription.SampleDesc.Count != 1)
		return defer("resource_grid_not_authoritative");
	NeuralRendering::PrewarmRequest request{
		.source = extent,
		.device = reinterpret_cast<std::uintptr_t>(globals::d3d::device),
		.context = reinterpret_cast<std::uintptr_t>(globals::d3d::context),
		.generation = vrRenderScaleNextContractGeneration.load(std::memory_order_acquire),
		.slotMask = 0xcu,
		.networkPreset = NeuralRendering::Runtime::Instance().GetNetworkPreset(settings.neuralRenderingNetwork),
		.modelResolutionPercent = settings.neuralRenderingModelResolutionPercent,
		.peripheralCompressionPercent = settings.neuralRenderingPeripheralCompressionPercent,
		.pressureResolutionEnabled = settings.neuralRenderingPressureResolutionEnabled,
	};
	service(&request, "none");
}

void Upscaling::UpdateNeuralCombatState()
{
	auto* const ui = globals::game::ui;
	const bool worldAvailable = globals::state && ui &&
	                            !Util::IsMenuOpen<RE::MainMenu>(ui) &&
	                            !Util::IsMenuOpen<RE::LoadingMenu>(ui);
	std::optional<bool> inCombat;
	if (worldAvailable) {
		if (auto* player = RE::PlayerCharacter::GetSingleton())
			inCombat = player->IsInCombat();
	}
	neuralCombatState.Publish(inCombat, !worldAvailable || ui->GameIsPaused() || Util::IsMenuOpen<RE::MapMenu>(ui), GetTickCount64());
}

NeuralRendering::CombatPauseSnapshot Upscaling::GetNeuralCombatPauseSnapshot() const noexcept
{
	std::scoped_lock lock(neuralCombatPauseMutex);
	return neuralCombatPause.GetSnapshot();
}

NeuralRendering::CombatPauseSnapshot Upscaling::ResolveNeuralCombatPause() const noexcept
{
	std::scoped_lock lock(neuralCombatPauseMutex);
	const auto* state = globals::state;
	const auto frame = state ? state->frameCount : std::numeric_limits<uint32_t>::max();
	if (neuralCombatPause.HasFrame(frame))
		return neuralCombatPause.GetSnapshot();
	const bool enabled = settings.neuralRenderingEnabled && settings.neuralRenderingPauseInCombat;
	const auto sample = neuralCombatState.ConsumeSnapshot();
	return neuralCombatPause.Update(frame, enabled, sample.sampledAtMs, sample.inCombat, sample.gamePaused,
		sample.combatInterrupted, sample.gameplayInterrupted);
}

NeuralRendering::TemporalAdmissionResult Upscaling::BuildNeuralTemporalAdmission(
	NeuralStereoRouteRole a_role,
	bool a_menuContextActive,
	bool a_pausedContinuityAllowed) const noexcept
{
	const auto* state = globals::state;
	auto* const ui = globals::game::ui;
	const uint32_t invalidFrame = std::numeric_limits<uint32_t>::max();
	const NeuralRendering::TemporalAdmissionInputs inputs{
		.menuContextActive = a_menuContextActive,
		.gamePaused = ui && ui->GameIsPaused(),
		.pausedContinuityAllowed = a_pausedContinuityAllowed,
		.worldFrameStateAvailable = state != nullptr,
		.combatPaused = ResolveNeuralCombatPause().IsPaused(),
		.currentFrame = state ? state->frameCount : invalidFrame,
		.lastWorldRenderFrame = state ? state->lastWorldRenderFrame : invalidFrame,
		.lastCompletedWorldRenderFrame =
			state ? state->lastCompletedWorldRenderFrame : invalidFrame,
	};
	const auto route = a_role == NeuralStereoRouteRole::Submit ?
	                       NeuralRendering::TemporalRoute::Submit :
	                       NeuralRendering::TemporalRoute::Main;
	return NeuralRendering::EvaluateTemporalAdmission(route, inputs);
}

void Upscaling::ObserveNeuralTemporalAdmission(
	NeuralStereoRouteRole a_role,
	const NeuralRendering::TemporalAdmissionResult& a_admission) noexcept
{
	if (!IsNeuralRenderingEnabled())
		return;

	const auto routeIndex = static_cast<uint32_t>(a_role);
	if (routeIndex >= static_cast<uint32_t>(NeuralStereoRouteRole::Count))
		return;

	const uint32_t shift = routeIndex * 2u;
	const uint32_t fieldMask = 0b11u << shift;
	const uint32_t nextValue = (a_admission.admitted ? 0b10u : 0b01u) << shift;
	uint32_t previousState = neuralTemporalAdmissionLatch.load(std::memory_order_acquire);
	for (;;) {
		const uint32_t updatedState =
			(previousState & ~fieldMask) | nextValue;
		if (neuralTemporalAdmissionLatch.compare_exchange_weak(
				previousState,
				updatedState,
				std::memory_order_acq_rel,
				std::memory_order_acquire)) {
			const uint32_t previousValue = (previousState & fieldMask) >> shift;
			const uint32_t currentValue = nextValue >> shift;
			if (IsNeuralRenderingRequested() && previousValue != 0u &&
				previousValue != currentValue) {
				RequestHistoryReset();
			}
			return;
		}
	}
}

Upscaling::NeuralStereoFallbackReason Upscaling::GetNeuralTemporalFallbackReason(
	const NeuralRendering::TemporalAdmissionResult& a_admission) noexcept
{
	switch (a_admission.blockReason) {
	case NeuralRendering::TemporalAdmissionBlockReason::None:
		return NeuralStereoFallbackReason::None;
	case NeuralRendering::TemporalAdmissionBlockReason::MenuContext:
		return NeuralStereoFallbackReason::MenuContext;
	case NeuralRendering::TemporalAdmissionBlockReason::GamePaused:
		return NeuralStereoFallbackReason::GamePaused;
	case NeuralRendering::TemporalAdmissionBlockReason::TemporalSourceStale:
		return NeuralStereoFallbackReason::TemporalSourceStale;
	case NeuralRendering::TemporalAdmissionBlockReason::CombatPause:
		return NeuralStereoFallbackReason::CombatPause;
	default:
		return NeuralStereoFallbackReason::RouteIneligible;
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
Upscaling::VRRenderScaleStressSessionSnapshot Upscaling::GetVRRenderScaleStressSessionSnapshot() const
{
	std::scoped_lock lock(
		vrRenderScaleTransitionControllerMutex,
		vrRenderScaleStressSessionMutex);
	const uint64_t presentationQpc = QueryVRRenderScalePresentationQpc();
	auto snapshot = vrRenderScaleStressSession;
	if (snapshot.active) {
		PublishVRRenderScalePresentationStretchTelemetry(
			snapshot,
			VRPresentationStretchTelemetryPolicy::Inspect(
				vrRenderScalePresentationStretchSessionTelemetry,
				presentationQpc),
			GetVRRenderScalePresentationQpcFrequency());
	}
	return snapshot;
}

std::array<Upscaling::NeuralStereoRouteSnapshot, 2> Upscaling::GetNeuralStereoRouteSnapshot() const
{
	std::array<NeuralStereoRouteSnapshot, 2> snapshots{};
	{
		std::scoped_lock lock(neuralStereoRouteSnapshotMutex);
		snapshots = neuralStereoRouteSnapshots;
	}
	for (auto& snapshot : snapshots)
		PopulateNeuralRoutePassTelemetry(snapshot);
	return snapshots;
}

Upscaling::NeuralSubmitCycleSnapshot Upscaling::GetLatestNeuralSubmitCycleSnapshot() const
{
	std::scoped_lock lock(neuralStereoRouteSnapshotMutex);
	return latestNeuralSubmitCycleSnapshot;
}

#endif

uint64_t Upscaling::BeginNeuralSubmitPairBoundary(
	uint64_t a_compositorCycle,
	uintptr_t a_sourceIdentity,
	vr::EVRSubmitFlags a_flags) noexcept
{
	try {
		std::scoped_lock lock(neuralSubmitPairBoundaryMutex);
		auto& active = neuralSubmitPairBoundaryState;
		if (active.active || a_sourceIdentity == 0)
			return 0;
		active = {};
		if (++neuralSubmitPairBoundarySequence == 0)
			++neuralSubmitPairBoundarySequence;

		active.token = neuralSubmitPairBoundarySequence;
		active.compositorCycle = a_compositorCycle;
		active.frame = globals::state ? globals::state->frameCount : 0u;
		active.threadId = GetCurrentThreadId();
		active.sourceIdentity = a_sourceIdentity;
		active.flags = a_flags;
		active.active = true;
		return active.token;
	} catch (...) {
		return 0;
	}
}

void Upscaling::EndNeuralSubmitPairBoundary(uint64_t a_token) noexcept
{
	if (a_token == 0)
		return;
	try {
		std::scoped_lock lock(neuralSubmitPairBoundaryMutex);
		auto& active = neuralSubmitPairBoundaryState;
		if (active.active && active.token == a_token)
			active = {};
	} catch (...) {
		// Correlation failure must not alter the engine's Submit result.
	}
}

uint64_t Upscaling::ObserveNeuralSubmitPairBoundaryEye(
	uint64_t a_expectedToken,
	uint64_t a_compositorCycle,
	vr::EVREye a_eye,
	const vr::Texture_t* a_texture,
	vr::EVRSubmitFlags a_flags) noexcept
{
	try {
		if (a_expectedToken == 0 ||
			(a_eye != vr::Eye_Left && a_eye != vr::Eye_Right))
			return 0;

		std::scoped_lock lock(neuralSubmitPairBoundaryMutex);
		auto& active = neuralSubmitPairBoundaryState;
		if (!active.active || active.token != a_expectedToken)
			return 0;

		const uintptr_t openVRTextureIdentity =
			reinterpret_cast<uintptr_t>(a_texture);
		const uintptr_t directXHandleIdentity =
			a_texture && a_texture->handle &&
					a_texture->eType == vr::TextureType_DirectX ?
				reinterpret_cast<uintptr_t>(a_texture->handle) :
				0;
		const auto sourceIdentityMatch =
			NeuralRendering::ResolveSubmitSourceIdentityMatch(
				active.sourceIdentity,
				openVRTextureIdentity,
				directXHandleIdentity);
		const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
		const bool proven =
			active.threadId == GetCurrentThreadId() &&
			active.compositorCycle == a_compositorCycle &&
			active.frame == frame &&
			active.flags == a_flags &&
			sourceIdentityMatch != NeuralRendering::SubmitSourceIdentityMatch::None;
		if (!proven)
			return 0;

		return active.token;
	} catch (...) {
		return 0;
	}
}

const char* Upscaling::GetNeuralStereoRouteRoleName(NeuralStereoRouteRole a_role)
{
	switch (a_role) {
	case NeuralStereoRouteRole::Main:
		return "main";
	case NeuralStereoRouteRole::Submit:
		return "submit";
	default:
		return "unknown";
	}
}

const char* Upscaling::GetNeuralStereoPairDispositionName(NeuralStereoPairDisposition a_disposition)
{
	switch (a_disposition) {
	case NeuralStereoPairDisposition::NotRequested:
		return "not_requested";
	case NeuralStereoPairDisposition::NormalDLSSPair:
		return "normal_dlss_pair";
	case NeuralStereoPairDisposition::NeuralPair:
		return "neural_pair";
	case NeuralStereoPairDisposition::FallbackRequired:
		return "fallback_required";
	default:
		return "unknown";
	}
}

const char* Upscaling::GetNeuralStereoFallbackReasonName(NeuralStereoFallbackReason a_reason)
{
	switch (a_reason) {
	case NeuralStereoFallbackReason::None:
		return "none";
	case NeuralStereoFallbackReason::NeuralDisabled:
		return "neural_disabled";
	case NeuralStereoFallbackReason::MethodIneligible:
		return "method_ineligible";
	case NeuralStereoFallbackReason::RouteIneligible:
		return "route_ineligible";
	case NeuralStereoFallbackReason::MenuContext:
		return "menu_context";
	case NeuralStereoFallbackReason::GamePaused:
		return "game_paused";
	case NeuralStereoFallbackReason::TemporalSourceStale:
		return "temporal_source_stale";
	case NeuralStereoFallbackReason::MaskVisualization:
		return "mask_visualization";
	case NeuralStereoFallbackReason::FrameGeneration:
		return "frame_generation";
	case NeuralStereoFallbackReason::SubmitDeviceUnavailable:
		return "submit_device_unavailable";
	case NeuralStereoFallbackReason::SubmitPresentationGate:
		return "submit_presentation_gate";
	case NeuralStereoFallbackReason::SubmitSourceContractRejected:
		return "submit_source_contract_rejected";
	case NeuralStereoFallbackReason::SubmitResourcePreparationFailed:
		return "submit_resource_preparation_failed";
	case NeuralStereoFallbackReason::SubmitVendorDispatchFailed:
		return "submit_vendor_dispatch_failed";
	case NeuralStereoFallbackReason::SourceBatchUnavailable:
		return "source_batch_unavailable";
	case NeuralStereoFallbackReason::SourceSignatureUnproven:
		return "source_signature_unproven";
	case NeuralStereoFallbackReason::StereoPreflightFailed:
		return "stereo_preflight_failed";
	case NeuralStereoFallbackReason::CachedPairSignatureMismatch:
		return "cached_pair_signature_mismatch";
	case NeuralStereoFallbackReason::NeuralEvaluationFailed:
		return "neural_evaluation_failed";
	case NeuralStereoFallbackReason::CombatPause:
		return "combat_pause";
	case NeuralStereoFallbackReason::StereoDispatchFailed:
		return "stereo_dispatch_failed";
	default:
		return "unknown";
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::PublishNeuralSubmitCycleSnapshot(uint64_t a_compositorCycle, uint32_t a_frame) noexcept
{
	if (!IsNeuralRenderingEnabled())
		return;
	if constexpr (!NeuralRendering::kDevelopmentDiagnostics) {
		return;
	} else {
		try {
			std::scoped_lock lock(neuralStereoRouteSnapshotMutex);
			latestNeuralSubmitCycleSnapshot = {
				.entryObserved = true,
				.compositorCycle = a_compositorCycle,
				.frame = a_frame,
			};
		} catch (...) {
			// Submit-entry telemetry is observational and cannot affect presentation.
		}
	}
}

void Upscaling::RecordNeuralPassTelemetry(
	NeuralStereoRouteRole a_role,
	uint32_t a_eyeIndex,
	NeuralPhysicalPass a_pass,
	bool a_attempt,
	bool a_success,
	uint32_t a_frame) noexcept
{
	if (!IsNeuralRenderingEnabled())
		return;
	if constexpr (!NeuralRendering::kDevelopmentDiagnostics) {
		return;
	} else {
		try {
			const auto routeIndex = static_cast<std::size_t>(a_role);
			const auto passIndex = static_cast<std::size_t>(a_pass);
			if (routeIndex >= kNeuralRouteCount || a_eyeIndex >= kNeuralEyeCount ||
				passIndex >= kNeuralPhysicalPassCount || (!a_attempt && !a_success)) {
				return;
			}

			std::scoped_lock lock(neuralPassTelemetryMutex);
			auto* telemetry = neuralPassTelemetryFrames.Find(a_frame);
			if (!telemetry && !a_attempt)
				return;
			if (!telemetry)
				telemetry = &neuralPassTelemetryFrames.GetOrCreate(a_frame);
			if (a_attempt)
				UpscalingTelemetry::SaturatingIncrement(
					telemetry->attempts[routeIndex][a_eyeIndex][passIndex]);
			if (a_success)
				UpscalingTelemetry::SaturatingIncrement(
					telemetry->successes[routeIndex][a_eyeIndex][passIndex]);
		} catch (...) {
			// Physical-pass telemetry is observational and cannot affect rendering.
		}
	}
}

Upscaling::NeuralPassTelemetryFrame Upscaling::GetNeuralPassTelemetry(
	uint32_t a_frame) const noexcept
{
	try {
		std::scoped_lock lock(neuralPassTelemetryMutex);
		if (const auto* telemetry = neuralPassTelemetryFrames.Find(a_frame))
			return *telemetry;
	} catch (...) {
	}

	NeuralPassTelemetryFrame telemetry{};
	telemetry.frame = a_frame;
	return telemetry;
}

void Upscaling::PopulateNeuralRoutePassTelemetry(
	NeuralStereoRouteSnapshot& a_snapshot) const noexcept
{
	if constexpr (!NeuralRendering::kDevelopmentDiagnostics) {
		return;
	} else {
		const auto routeIndex = static_cast<std::size_t>(a_snapshot.role);
		if (routeIndex >= kNeuralRouteCount)
			return;

		a_snapshot.dlssEvaluationAttemptCount = {};
		a_snapshot.dlssEvaluationSuccessCount = {};
		a_snapshot.featureEvaluationAttemptCount = {};
		a_snapshot.featureEvaluationSuccessCount = {};
		a_snapshot.centerBlendAttemptCount = {};
		a_snapshot.centerBlendSuccessCount = {};
		a_snapshot.lateNeuralBlendAttemptCount = {};
		a_snapshot.lateNeuralBlendSuccessCount = {};
		a_snapshot.unexpectedPassEyeMask = 0;

		const auto dlssTelemetry =
			streamline.GetDLSSPassTelemetrySnapshot(a_snapshot.frame);
		if (dlssTelemetry.valid) {
			const auto dlssRoute =
				a_snapshot.role == NeuralStereoRouteRole::Submit ?
					Streamline::DLSSPassRoute::Submit :
					Streamline::DLSSPassRoute::Main;
			const auto dlssRouteIndex = static_cast<std::size_t>(dlssRoute);
			a_snapshot.dlssEvaluationAttemptCount =
				dlssTelemetry.attempts[dlssRouteIndex];
			a_snapshot.dlssEvaluationSuccessCount =
				dlssTelemetry.successes[dlssRouteIndex];
		}

		const auto neuralTelemetry = GetNeuralPassTelemetry(a_snapshot.frame);
		if (neuralTelemetry.valid) {
			const auto& attempts = neuralTelemetry.attempts[routeIndex];
			const auto& successes = neuralTelemetry.successes[routeIndex];
			const auto featureIndex =
				static_cast<std::size_t>(NeuralPhysicalPass::Feature18);
			const auto centerBlendIndex =
				static_cast<std::size_t>(NeuralPhysicalPass::CenterBlend);
			const auto lateBlendIndex =
				static_cast<std::size_t>(NeuralPhysicalPass::LateNeuralBlend);
			for (uint32_t eye = 0; eye < kNeuralEyeCount; ++eye) {
				a_snapshot.featureEvaluationAttemptCount[eye] =
					attempts[eye][featureIndex];
				a_snapshot.featureEvaluationSuccessCount[eye] =
					successes[eye][featureIndex];
				a_snapshot.centerBlendAttemptCount[eye] =
					attempts[eye][centerBlendIndex];
				a_snapshot.centerBlendSuccessCount[eye] =
					successes[eye][centerBlendIndex];
				a_snapshot.lateNeuralBlendAttemptCount[eye] =
					attempts[eye][lateBlendIndex];
				a_snapshot.lateNeuralBlendSuccessCount[eye] =
					successes[eye][lateBlendIndex];
			}
		}

		for (uint32_t eye = 0; eye < kNeuralEyeCount; ++eye) {
			if (a_snapshot.dlssEvaluationAttemptCount[eye] > 1u ||
				a_snapshot.featureEvaluationAttemptCount[eye] > 1u ||
				a_snapshot.centerBlendAttemptCount[eye] > 1u ||
				a_snapshot.lateNeuralBlendAttemptCount[eye] > 1u) {
				a_snapshot.unexpectedPassEyeMask |= 1u << eye;
			}
		}
	}
}

void Upscaling::PublishNeuralStereoRouteSnapshot(const NeuralStereoRouteSnapshot& a_snapshot) noexcept
{
	if (!IsNeuralRenderingEnabled())
		return;
	if constexpr (!NeuralRendering::kDevelopmentDiagnostics) {
		return;
	} else {
		try {
			const auto index = static_cast<std::size_t>(a_snapshot.role);
			if (index >= neuralStereoRouteSnapshots.size())
				return;

			auto snapshot = a_snapshot;
			PopulateNeuralRoutePassTelemetry(snapshot);
			{
				std::scoped_lock lock(neuralStereoRouteSnapshotMutex);
				if (++neuralStereoRouteSnapshotSequence == 0)
					++neuralStereoRouteSnapshotSequence;
				snapshot.sequence = neuralStereoRouteSnapshotSequence;
				neuralStereoRouteSnapshots[index] = snapshot;
			}
			RecordNeuralCaptureRoute(snapshot);
		} catch (...) {
			// Route telemetry is observational and cannot affect render submission.
		}
	}
}

#endif
