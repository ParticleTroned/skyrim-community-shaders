#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "NvidiaProject.h"

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Api/DevBenchJson.h"

#	include "Api/MainThreadDispatchPolicy.h"
#	include "Api/MainThreadDispatchState.h"
#	include "Api/RuntimeThreadAffinity.h"
#	include "Api/ServiceRegistry.h"
#	include "Api/UpscalingDevBenchBridge.h"
#	include "Api/UpscalingServicePolicy.h"
#	include "BuildProvenance.h"
#	include "Diagnostics/D3DTextureLifetimeTracker.h"
#	include "Diagnostics/VRPipelineDiagnostics.h"
#	include "Features/Upscaling.h"
#	include "Features/Upscaling/NeuralRendering/ExecutionEvidenceJson.h"
#	include "Features/Upscaling/NeuralRendering/ReconstructionTuningJson.h"
#	include "Features/Upscaling/NeuralRendering/Runtime.h"
#	include "Features/Upscaling/NeuralRendering/PrewarmPolicy.h"
#	include "Features/Upscaling/NeuralRendering/PackedCropEvidenceJson.h"
#	include "Features/Upscaling/NeuralRendering/CharacterTileCropPolicy.h"
#	include "Features/Upscaling/VRRenderScaleQualificationPolicy.h"
#	include "Features/Upscaling/VRRenderScaleReplacementTelemetryPolicy.h"
#	include "Features/VR.h"
#	include "Globals.h"
#	include "ShaderCache.h"
#	include "State.h"
#	include "Utils/NvidiaBindingWorkaround.h"
#	include "Utils/D3DContextProtection.h"
#	include "Utils/RendererContextAccess.h"
#	include "Utils/VRLoadingMenuClear.h"
#	include "Utils/Form.h"
#	include "Utils/FileSystem.h"
#	include "VRAPI/CSserviceapi.h"
#	include "VRAPI/CSupscalingapi.h"

#	include <tuple>
#	include <DevBenchAPI.h>
#	include <nlohmann/json.hpp>

#	include <algorithm>
#	include <array>
#	include <atomic>
#	include <chrono>
#	include <cctype>
#	include <cmath>
#	include <cstddef>
#	include <format>
#	include <functional>
#	include <future>
#	include <limits>
#	include <memory>
#	include <mutex>
#	include <optional>
#	include <stdexcept>
#	include <string>
#	include <string_view>
#	include <thread>
#	include <vector>

#	include "Features/Upscaling/NeuralRendering/CharacterRendering.h"
#	include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"

#	include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#	include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"

#	include "Features/Upscaling/NeuralRendering/Renderer.h"
#	include "Features/Upscaling/NeuralRendering/LifetimeDiagnosticsJson.h"
#	include "Features/Upscaling/NeuralRendering/ReplayCapture.h"
#	include "Features/Upscaling/NeuralRendering/ColorPipeline.h"

#	include "Profiler.h"

#	include "Menu.h"

#	include <bit>

#	include <cstdint>

namespace
{
	using json = nlohmann::json;

	constexpr auto kMainThreadTimeout = std::chrono::milliseconds(5000);
	constexpr std::size_t kDLSSDevBenchTraceDefaultReadLimit = 32;
	static_assert(kDLSSDevBenchTraceDefaultReadLimit <= Streamline::kDLSSDevBenchTraceCapacity);
	constexpr uint64_t kQualificationMaximumTimeoutMs = 120'000;
	constexpr double kQualificationFoveationFloatTolerance = 0.0001;
	std::atomic_bool g_registered{ false };
	std::atomic_uint64_t g_nextDiagnosticTrimEpoch{ 1ull << 63 };
	using SubmitBoundaryRejection = VRSubmitInputFreshnessPolicy::OuterBoundaryRejection;
	using SubmitInputRejection = VRSubmitInputFreshnessPolicy::ProducerRejection;
	using SubmitFreshnessWork = VRRenderScaleDevBenchBridge::SubmitFreshnessWork;
	template <class Enum>
	using SubmitFreshnessCounters = std::array<std::atomic_uint64_t,
		static_cast<std::size_t>(Enum::Count)>;
	SubmitFreshnessCounters<SubmitBoundaryRejection> g_submitBoundaryOutcomes{};
	struct SubmitFreshnessMethodCounters
	{
		SubmitFreshnessCounters<SubmitInputRejection> inputOutcomes{};
		SubmitFreshnessCounters<SubmitFreshnessWork> work{};
	};
	std::array<SubmitFreshnessMethodCounters, 3> g_submitFreshnessMethods{};
	constexpr std::array<const char*, 3> kSubmitFreshnessMethodNames{
		"fsr", "dlss", "other"
	};
	constexpr std::array<const char*, static_cast<std::size_t>(SubmitFreshnessWork::Count)>
		kSubmitFreshnessWorkNames{
			"fallbackPreparedHits", "fallbackOutputHits", "guideEncodeEyes",
			"colorCopyEyes", "inputSanitizationEyes", "vendorEyeAttempts",
			"vendorEyeRetries"
		};

	std::size_t SubmitFreshnessMethodIndex(std::uint32_t a_method) noexcept
	{
		if (a_method == static_cast<std::uint32_t>(Upscaling::UpscaleMethod::kFSR))
			return 0;
		if (a_method == static_cast<std::uint32_t>(Upscaling::UpscaleMethod::kDLSS))
			return 1;
		return 2;
	}

	template <class Enum>
	void RecordSubmitFreshnessCounter(
		SubmitFreshnessCounters<Enum>& a_counters,
		Enum a_counter,
		std::uint64_t a_amount = 1) noexcept
	{
		const auto index = static_cast<std::size_t>(a_counter);
		if (index < a_counters.size())
			a_counters[index].fetch_add(a_amount, std::memory_order_relaxed);
	}

	template <class Enum>
	json SubmitFreshnessOutcomeJson(const SubmitFreshnessCounters<Enum>& a_counters)
	{
		json outcomes = json::object();
		for (std::size_t index = 0; index < a_counters.size(); ++index) {
			const auto name = magic_enum::enum_name(static_cast<Enum>(index));
			outcomes[name == "None" ? "accepted" : std::string(name)] =
				a_counters[index].load(std::memory_order_relaxed);
		}
		return outcomes;
	}

	json BuildSubmitInputFreshness()
	{
		json methods = json::object();
		for (std::size_t method = 0; method < g_submitFreshnessMethods.size(); ++method) {
			const auto& counters = g_submitFreshnessMethods[method];
			json work = json::object();
			for (std::size_t index = 0; index < counters.work.size(); ++index) {
				work[kSubmitFreshnessWorkNames[index]] =
					counters.work[index].load(std::memory_order_relaxed);
			}
			methods[kSubmitFreshnessMethodNames[method]] = {
				{ "inputOutcomes", SubmitFreshnessOutcomeJson<SubmitInputRejection>(counters.inputOutcomes) },
				{ "work", std::move(work) },
			};
		}
		return {
			{ "schemaVersion", 1 },
			{ "counterScope", "process_lifetime" },
			{ "snapshotConsistency", "independently_sampled_atomic_counters" },
			{ "boundaryOutcomes", SubmitFreshnessOutcomeJson<SubmitBoundaryRejection>(g_submitBoundaryOutcomes) },
			{ "methods", std::move(methods) },
		};
	}

	const char* GetUpscaleMethodName(Upscaling::UpscaleMethod a_method)
	{
		switch (a_method) {
		case Upscaling::UpscaleMethod::kNONE:
			return "none";
		case Upscaling::UpscaleMethod::kTAA:
			return "taa";
		case Upscaling::UpscaleMethod::kFSR:
			return "fsr";
		case Upscaling::UpscaleMethod::kDLSS:
			return "dlss";
		default:
			return "unknown";
		}
	}

	const char* GetPhysicalPhaseName(
		Upscaling::VRRenderScalePhysicalPhase a_phase)
	{
		switch (a_phase) {
		case Upscaling::VRRenderScalePhysicalPhase::None:
			return "none";
		case Upscaling::VRRenderScalePhysicalPhase::Prepared:
			return "prepared";
		case Upscaling::VRRenderScalePhysicalPhase::CreatorEntered:
			return "creator_entered";
		case Upscaling::VRRenderScalePhysicalPhase::TableChanged:
			return "table_changed";
		case Upscaling::VRRenderScalePhysicalPhase::Reconciled:
			return "reconciled";
		case Upscaling::VRRenderScalePhysicalPhase::ContractPublished:
			return "contract_published";
		default:
			return "unknown";
		}
	}

	const char* GetPresentationPhaseName(
		Upscaling::VRRenderScalePresentationPhase a_phase)
	{
		switch (a_phase) {
		case Upscaling::VRRenderScalePresentationPhase::Idle:
			return "idle";
		case Upscaling::VRRenderScalePresentationPhase::Covered:
			return "covered";
		case Upscaling::VRRenderScalePresentationPhase::Repairing:
			return "repairing";
		case Upscaling::VRRenderScalePresentationPhase::AwaitingStereo:
			return "awaiting_stereo";
		case Upscaling::VRRenderScalePresentationPhase::StereoProven:
			return "stereo_proven";
		case Upscaling::VRRenderScalePresentationPhase::QuarantinedFailOpen:
			return "quarantined_fail_open";
		case Upscaling::VRRenderScalePresentationPhase::Released:
			return "released";
		default:
			return "unknown";
		}
	}

	const char* GetBackendName(Upscaling::VRRenderScaleBackendKind a_backend)
	{
		switch (a_backend) {
		case Upscaling::VRRenderScaleBackendKind::None:
			return "none";
		case Upscaling::VRRenderScaleBackendKind::DLSS:
			return "dlss";
		case Upscaling::VRRenderScaleBackendKind::FSRHost:
			return "fsr_host";
		case Upscaling::VRRenderScaleBackendKind::FSRRuntime:
			return "fsr_runtime";
		case Upscaling::VRRenderScaleBackendKind::FSR4Runtime:
			return "fsr4_runtime";
		default:
			return "unknown";
		}
	}

	bool IsFSRBackend(Upscaling::VRRenderScaleBackendKind a_backend)
	{
		return a_backend == Upscaling::VRRenderScaleBackendKind::FSRHost ||
		       a_backend == Upscaling::VRRenderScaleBackendKind::FSRRuntime ||
		       a_backend == Upscaling::VRRenderScaleBackendKind::FSR4Runtime;
	}

	bool HasCurrentVendorDispatch(
		Upscaling::UpscaleMethod a_method,
		Upscaling::VRRenderScaleBackendKind a_backend,
		uint32_t a_presentationFrame,
		uint32_t a_dispatchFrame,
		uint64_t a_dispatchSerial,
		bool a_runtimeFallback)
	{
		if (a_presentationFrame == 0 || a_dispatchFrame != a_presentationFrame)
			return false;
		if (a_method == Upscaling::UpscaleMethod::kDLSS) {
			return a_backend == Upscaling::VRRenderScaleBackendKind::DLSS &&
			       !a_runtimeFallback;
		}
		return a_method == Upscaling::UpscaleMethod::kFSR &&
		       IsFSRBackend(a_backend) && a_dispatchSerial != 0;
	}

	const char* GetPreparationEventTypeName(
		Upscaling::VRRenderScalePreparationEventType a_type)
	{
		using Type = Upscaling::VRRenderScalePreparationEventType;
		switch (a_type) {
		case Type::RequestQueued:
			return "request_queued";
		case Type::AdmissionCheck:
			return "admission_check";
		case Type::EarlyExit:
			return "early_exit";
		case Type::ShaderCacheBusyWait:
			return "shader_cache_busy_wait";
		case Type::SSSRaymarchPrewarm:
			return "sss_raymarch_prewarm";
		case Type::SSGIPrewarm:
			return "ssgi_prewarm";
		case Type::DLSSPreparation:
			return "dlss_preparation";
		case Type::FSRPreparation:
			return "fsr_preparation";
		case Type::FSR4Preparation:
			return "fsr4_preparation";
		case Type::D3DObjectCreation:
			return "d3d_object_creation";
		case Type::TotalPreparation:
			return "total_preparation";
		case Type::RequestToPrepared:
			return "request_to_prepared";
		case Type::PreparedToCreator:
			return "prepared_to_creator";
		default:
			return "unknown";
		}
	}

	const char* GetPreparationOutcomeName(
		Upscaling::VRRenderScalePreparationOutcome a_outcome)
	{
		using Outcome = Upscaling::VRRenderScalePreparationOutcome;
		switch (a_outcome) {
		case Outcome::Observed:
			return "observed";
		case Outcome::Eligible:
			return "eligible";
		case Outcome::Busy:
			return "busy";
		case Outcome::Ready:
			return "ready";
		case Outcome::NotNeeded:
			return "not_needed";
		case Outcome::Failed:
			return "failed";
		case Outcome::Superseded:
			return "superseded";
		case Outcome::DeviceChanged:
			return "device_changed";
		case Outcome::Cancelled:
			return "cancelled";
		case Outcome::ProtectedFallback:
			return "protected_fallback";
		default:
			return "unknown";
		}
	}

	json PreparationReasonNames(uint64_t a_mask)
	{
		using Reason = Upscaling::VRRenderScalePreparationReason;
		constexpr std::array reasons{
			std::pair{ Reason::InactiveRequest, "inactive_request" },
			std::pair{ Reason::WrongOrigin, "wrong_origin" },
			std::pair{ Reason::MethodIneligible, "method_ineligible" },
			std::pair{ Reason::RenderScaleDisabled, "render_scale_disabled" },
			std::pair{ Reason::QualityIneligible, "quality_ineligible" },
			std::pair{ Reason::MissingDevice, "missing_device" },
			std::pair{ Reason::InvalidDimensions, "invalid_dimensions" },
			std::pair{ Reason::DeviceLost, "device_lost" },
			std::pair{ Reason::PostLoadReset, "post_load_reset" },
			std::pair{ Reason::ProviderReset, "provider_reset" },
			std::pair{ Reason::ShaderCacheBusy, "shader_cache_busy" },
			std::pair{ Reason::AlreadyAttempted, "already_attempted" },
			std::pair{ Reason::MemoryUnavailable, "memory_unavailable" },
			std::pair{ Reason::Superseded, "superseded" },
			std::pair{ Reason::DeviceChanged, "device_changed" },
			std::pair{ Reason::ShaderFailure, "shader_failure" },
			std::pair{ Reason::ProviderFailure, "provider_failure" },
			std::pair{ Reason::NonDirectEdit, "non_direct_edit" },
		};
		json output = json::array();
		for (const auto& [reason, name] : reasons) {
			if ((a_mask & static_cast<uint64_t>(reason)) != 0)
				output.push_back(name);
		}
		return output;
	}

	json PreparationTelemetryJson(Upscaling& a_upscaling)
	{
		const auto telemetry =
			a_upscaling.GetVRRenderScalePreparationTelemetrySnapshot();
		std::vector<const Upscaling::VRRenderScalePreparationEvent*> ordered;
		ordered.reserve(telemetry.count);
		for (const auto& event : telemetry.events) {
			if (event.sequence != 0 &&
				event.sessionID == telemetry.sessionID) {
				ordered.push_back(std::addressof(event));
			}
		}
		std::sort(
			ordered.begin(),
			ordered.end(),
			[](const auto* a_left, const auto* a_right) {
				return a_left->sequence < a_right->sequence;
			});

		const auto milliseconds = [&](uint64_t a_ticks) {
			return telemetry.qpcFrequency == 0 ?
			           0.0 :
			           static_cast<double>(
						   (static_cast<long double>(a_ticks) * 1000.0L) /
						   static_cast<long double>(telemetry.qpcFrequency));
		};
		json events = json::array();
		for (const auto* event : ordered) {
			events.push_back({
				{ "sequence", event->sequence },
				{ "sessionId", event->sessionID },
				{ "requestId", event->requestID },
				{ "transitionEpoch", event->transitionEpoch },
				{ "optionsGeneration", event->optionsGeneration },
				{ "shaderDefinesGeneration", event->shaderDefinesGeneration },
				{ "deviceIdentity", static_cast<uint64_t>(event->deviceIdentity) },
				{ "frame", event->frame },
				{ "lastFrame", event->lastFrame },
				{ "occurrences", event->occurrences },
				{ "method", GetUpscaleMethodName(event->method) },
				{ "qualityMode", event->qualityMode },
				{ "dlssPreset", event->dlssPreset },
				{ "fsr4RuntimeEnabled", event->fsr4RuntimeEnabled },
				{ "renderEyeWidth", event->renderEyeWidth },
				{ "renderEyeHeight", event->renderEyeHeight },
				{ "displayEyeWidth", event->displayEyeWidth },
				{ "displayEyeHeight", event->displayEyeHeight },
				{ "event", GetPreparationEventTypeName(event->type) },
				{ "outcome", GetPreparationOutcomeName(event->outcome) },
				{ "reasonMask", event->reasonMask },
				{ "reasons", PreparationReasonNames(event->reasonMask) },
				{ "beginQpc", event->beginQpc },
				{ "endQpc", event->endQpc },
				{ "durationQpcTicks", event->durationQpcTicks },
				{ "durationMs", milliseconds(event->durationQpcTicks) },
				{ "bytecodeCompilationQpcTicks", event->bytecodeCompilationQpcTicks },
				{ "bytecodeCompilationMs", milliseconds(event->bytecodeCompilationQpcTicks) },
				{ "d3dObjectCreationQpcTicks", event->d3dObjectCreationQpcTicks },
				{ "d3dObjectCreationMs", milliseconds(event->d3dObjectCreationQpcTicks) },
			});
		}

		return {
			{ "schemaVersion", 1 },
			{ "devBenchOnly", true },
			{ "active", telemetry.active },
			{ "sessionId", telemetry.sessionID },
			{ "qpcFrequency", telemetry.qpcFrequency },
			{ "retainedEvents", telemetry.count },
			{ "capacity", telemetry.events.size() },
			{ "overwrittenEvents", telemetry.overwrittenEvents },
			{ "coalescedEvents", telemetry.coalescedEvents },
			{ "events", std::move(events) },
		};
	}

	namespace ReplacementTelemetry = VRRenderScaleReplacementTelemetryPolicy;

	ReplacementTelemetry::PreparationAdmission ClassifyPreparationAdmission(
		Upscaling::VRRenderScalePreparationOutcome a_outcome,
		uint64_t a_reasonMask)
	{
		using Outcome = Upscaling::VRRenderScalePreparationOutcome;
		if (ReplacementTelemetry::IsPreparationNotApplicable(a_reasonMask))
			return ReplacementTelemetry::PreparationAdmission::NotApplicable;
		switch (a_outcome) {
		case Outcome::Observed:
		case Outcome::Eligible:
			return ReplacementTelemetry::PreparationAdmission::Eligible;
		case Outcome::Busy:
			return ReplacementTelemetry::PreparationAdmission::Busy;
		case Outcome::Ready:
		case Outcome::NotNeeded:
			return ReplacementTelemetry::PreparationAdmission::Ready;
		case Outcome::ProtectedFallback:
			return ReplacementTelemetry::PreparationAdmission::ProtectedFallback;
		case Outcome::Failed:
		case Outcome::Superseded:
		case Outcome::DeviceChanged:
		case Outcome::Cancelled:
			return ReplacementTelemetry::PreparationAdmission::Failed;
		default:
			return ReplacementTelemetry::PreparationAdmission::NotApplicable;
		}
	}

	struct OwnedMutationBoundary
	{
		bool valid = false;
		uint64_t stressSessionID = 0;
		uint64_t transitionID = 0;
		uint64_t ownershipToken = 0;
		uint64_t requestID = 0;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		uintptr_t deviceIdentity = 0;
		uint32_t frame = 0;
		uint64_t tick = 0;
		std::string source;
	};

	ReplacementTelemetry::PresentationDisposition ToAuditDisposition(
		Upscaling::VRRenderScalePresentationPath a_path);

	json ReplacementPresentationEvidenceJson(
		Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const OwnedMutationBoundary& a_boundary,
		uint64_t a_physicalMutationEpoch,
		uint64_t a_physicalSerializationEpoch,
		uint64_t a_tick,
		uint32_t a_frame)
	{
		const auto replacement = [&]() -> const Upscaling::VRRenderScaleProfileSnapshot* {
			for (const auto* profile : {
					 std::addressof(a_controller.requested),
					 std::addressof(a_controller.applying) }) {
				if (profile->valid &&
					profile->transitionEpoch == a_controller.targetEpoch) {
					return profile;
				}
			}
			return nullptr;
		}();
		const uint64_t replacementRequestID = replacement ? replacement->requestID : 0;
		const uint64_t replacementTransitionEpoch =
			replacement ? replacement->transitionEpoch : a_controller.targetEpoch;
		const uint32_t replacementContractGeneration =
			replacement ? replacement->contractGeneration : 0;
		const uint64_t replacementDeviceIdentity = replacement ?
		                                               static_cast<uint64_t>(
														   reinterpret_cast<uintptr_t>(globals::d3d::device)) :
		                                               0;
		const auto admission =
			a_upscaling.GetVRRenderScalePreparationAdmissionSnapshot(
				replacementRequestID,
				replacementTransitionEpoch);
		const auto preparationAdmission = admission.observed ?
		                                      ClassifyPreparationAdmission(admission.outcome, admission.reasonMask) :
		                                      ReplacementTelemetry::PreparationAdmission::NotApplicable;

		const auto stereoIdentityMatches = [](const auto& a_eyes) {
			const auto& left = a_eyes[0];
			const auto& right = a_eyes[1];
			return left.valid && right.valid && left.path == right.path &&
			       left.frame == right.frame &&
			       left.compositorCycleToken != 0 &&
			       left.compositorCycleToken == right.compositorCycleToken &&
			       left.transitionEpoch == right.transitionEpoch &&
			       left.contractGeneration == right.contractGeneration &&
			       left.method == right.method && left.deviceIdentity != 0 &&
			       left.deviceIdentity == right.deviceIdentity &&
			       left.resourceRevision != 0 &&
			       left.resourceRevision == right.resourceRevision &&
			       !left.loadingOrMenuContext && !right.loadingOrMenuContext &&
			       !left.transitionCooldown && !right.transitionCooldown;
		};
		const auto& liveEyes = a_controller.presentation.eyes;
		const auto& presentationEyes =
			stereoIdentityMatches(liveEyes) ?
				liveEyes :
				a_controller.presentation.lastCoherentVendorEyes;
		const auto& left = presentationEyes[0];
		const auto& right = presentationEyes[1];
		const auto& currentProfile = a_controller.stable.valid ?
		                                 a_controller.stable :
		                                 a_controller.applied;
		const bool commonStereoIdentity =
			stereoIdentityMatches(presentationEyes);
		State::RenderTargetResourcePublicationDiagnostics resourcePublication{};
		if (globals::state) {
			resourcePublication =
				globals::state->GetCurrentMainRenderTargetResourcePublicationDiagnostics();
		}
		const bool currentProfileMatches = currentProfile.valid &&
		                                   left.transitionEpoch == currentProfile.transitionEpoch &&
		                                   left.contractGeneration == currentProfile.contractGeneration &&
		                                   left.method == currentProfile.method;
		const bool observedDimensions =
			left.inputWidth != 0 && left.inputHeight != 0 &&
			left.outputWidth != 0 && left.outputHeight != 0 &&
			left.inputWidth == right.inputWidth &&
			left.inputHeight == right.inputHeight &&
			left.outputWidth == right.outputWidth &&
			left.outputHeight == right.outputHeight;
		const bool profileDimensionsMatch = currentProfileMatches &&
		                                    left.inputWidth == currentProfile.renderEyeWidth &&
		                                    left.inputHeight == currentProfile.renderEyeHeight &&
		                                    left.outputWidth == currentProfile.displayEyeWidth &&
		                                    left.outputHeight == currentProfile.displayEyeHeight;
		const bool exactNativeWithoutProfile = !currentProfile.valid &&
		                                       left.path == Upscaling::VRRenderScalePresentationPath::NativeOriginal &&
		                                       right.path == Upscaling::VRRenderScalePresentationPath::NativeOriginal &&
		                                       left.inputWidth == left.outputWidth &&
		                                       left.inputHeight == left.outputHeight;
		const bool currentContractMatches =
			currentProfileMatches || exactNativeWithoutProfile;
		const bool exactDimensions = observedDimensions &&
		                             (profileDimensionsMatch || exactNativeWithoutProfile);
		const bool nativeDimensions = exactDimensions &&
		                              left.inputWidth == left.outputWidth &&
		                              left.inputHeight == left.outputHeight;
		const bool vendorBackendCoherent =
			left.vendorBackend != Upscaling::VRRenderScaleBackendKind::None &&
			left.vendorBackend == right.vendorBackend;
		const bool dlssBackend =
			left.vendorBackend == Upscaling::VRRenderScaleBackendKind::DLSS;
		const bool fsrBackend = IsFSRBackend(left.vendorBackend);
		const bool vendorDispatchProven =
			ReplacementTelemetry::HasCoherentVendorDispatch({
				.backendCoherent = vendorBackendCoherent,
				.dispatchFramesCurrent =
					HasCurrentVendorDispatch(
						left.method, left.vendorBackend, left.frame,
						left.vendorDispatchFrame, left.vendorDispatchSerial,
						left.vendorRuntimeFallback) &&
					HasCurrentVendorDispatch(
						right.method, right.vendorBackend, right.frame,
						right.vendorDispatchFrame, right.vendorDispatchSerial,
						right.vendorRuntimeFallback),
				.runtimeFallbackCoherent =
					left.vendorRuntimeFallback == right.vendorRuntimeFallback,
				.dlssBackend = dlssBackend,
				.fsrBackend = fsrBackend,
				.runtimeFallback = left.vendorRuntimeFallback,
				.leftDispatchSerial = left.vendorDispatchSerial,
				.rightDispatchSerial = right.vendorDispatchSerial,
				.sharedFSRDispatchRequired =
					left.path == Upscaling::VRRenderScalePresentationPath::NativeOriginal,
			});
		const auto proofKind = ReplacementTelemetry::ClassifyPresentationProof({
			.coherentStereoCycle = commonStereoIdentity,
			.currentProfileMatches = currentContractMatches,
			.publicationCurrent = resourcePublication.current,
			.exactDimensions = exactDimensions &&
		                       left.vendorBackend == right.vendorBackend,
			.nativeDimensions = nativeDimensions,
			.vendorDispatchProven = vendorDispatchProven,
			.renderScaleDisabled = exactNativeWithoutProfile ||
		                           (currentProfile.valid &&
									   !currentProfile.renderScaleModeEnabled),
			.foveatedVendorDisabled =
				!a_upscaling.UseActiveFoveatedPeripheryTAAProfile(),
			.staleVendorGenerationAbsent =
				left.vendorBackend == Upscaling::VRRenderScaleBackendKind::None &&
				right.vendorBackend == Upscaling::VRRenderScaleBackendKind::None &&
				left.vendorDispatchFrame == 0 && right.vendorDispatchFrame == 0 &&
				left.vendorDispatchSerial == 0 && right.vendorDispatchSerial == 0 &&
				!left.vendorRuntimeFallback && !right.vendorRuntimeFallback,
			.completedOutputStronglyOwned = left.resourceRevision != 0 &&
		                                    left.resourceRevision == right.resourceRevision &&
		                                    left.deviceIdentity != 0 && left.deviceIdentity == right.deviceIdentity,
			.disposition = ToAuditDisposition(left.path),
		});
		const bool currentPresentationProven =
			proofKind != ReplacementTelemetry::PresentationProofKind::None;
		const uint32_t providerResourceGeneration =
			left.method == Upscaling::UpscaleMethod::kDLSS ?
				a_controller.dlssLifecycle.runtimeGeneration :
			left.method == Upscaling::UpscaleMethod::kFSR ?
				a_controller.fsrLifecycle.runtimeGeneration :
				0;
		const bool creatorEntered =
			a_physicalMutationEpoch != 0 ||
			a_physicalSerializationEpoch != 0 ||
			a_controller.physicalPhase ==
				Upscaling::VRRenderScalePhysicalPhase::CreatorEntered ||
			a_controller.physicalPhase ==
				Upscaling::VRRenderScalePhysicalPhase::TableChanged ||
			a_controller.physicalPhase ==
				Upscaling::VRRenderScalePhysicalPhase::Reconciled ||
			a_controller.physicalPhase ==
				Upscaling::VRRenderScalePhysicalPhase::ContractPublished;
		const uint32_t presentationFrame = left.valid ? left.frame : a_frame;
		const bool physicalMutationStarted =
			ReplacementTelemetry::IsAtOrAfterMutationBoundary(
				presentationFrame,
				a_tick,
				{
					.valid = a_boundary.valid,
					.frame = a_boundary.frame,
					.qpcTick = a_boundary.tick,
				});
		const auto workGate = a_upscaling.GetVRVendorWorkGateSnapshot();
		const bool externalWorkGateDeferred =
			workGate.lifecycleGateRelevant &&
			(workGate.effectiveLifecycleMask != 0 ||
				workGate.postLoadResetPending);
		ReplacementTelemetry::MutationAdmissionFacts mutationFacts{
			.hasReplacement = replacement != nullptr,
			.superseded = a_controller.metrics.current.valid &&
			              a_controller.metrics.current.transitionEpoch == replacementTransitionEpoch &&
			              a_controller.metrics.current.superseded,
			.failed = (a_controller.dlssLifecycle.transitionEpoch == replacementTransitionEpoch &&
						  a_controller.dlssLifecycle.phase ==
							  Upscaling::VRVendorRuntimeLifecyclePhase::Failed) ||
			          (a_controller.fsrLifecycle.transitionEpoch == replacementTransitionEpoch &&
						  a_controller.fsrLifecycle.phase ==
							  Upscaling::VRVendorRuntimeLifecyclePhase::Failed),
			.physicalMutationStarted = physicalMutationStarted,
			.recoveryActive = a_controller.postLoadRecovery.active,
			.memoryDeferred = a_controller.relatchPlan.valid &&
			                  (a_controller.relatchPlan.projectedResidencyDeferred ||
								  a_controller.relatchPlan.systemCommitDeferred ||
								  a_controller.relatchPlan.pressureDeferred),
			.shaderDeferred = globals::shaderCache &&
			                  globals::shaderCache->IsCompiling(),
			.providerDeferred =
				(a_controller.dlssLifecycle.transitionEpoch == replacementTransitionEpoch &&
					a_controller.dlssLifecycle.phase ==
						Upscaling::VRVendorRuntimeLifecyclePhase::WaitingForDrain) ||
				(a_controller.fsrLifecycle.transitionEpoch == replacementTransitionEpoch &&
					a_controller.fsrLifecycle.phase ==
						Upscaling::VRVendorRuntimeLifecyclePhase::WaitingForDrain),
			.workGateDeferred = externalWorkGateDeferred,
			.cleanupDebt = a_controller.memoryTrim.pending ||
			               a_controller.retirement.pendingSets != 0 ||
			               a_controller.engineTargetRetirement.pending,
			.preparing = a_controller.state ==
			             Upscaling::VRRenderScaleTransitionState::Preparing,
			.queued = a_controller.state ==
			              Upscaling::VRRenderScaleTransitionState::Requested ||
			          a_controller.state ==
			              Upscaling::VRRenderScaleTransitionState::WaitingForSafePoint,
		};
		const auto mutationAdmission =
			ReplacementTelemetry::ClassifyMutationAdmission(mutationFacts);
		const bool mutationAdmissionBlocked =
			mutationAdmission == ReplacementTelemetry::MutationAdmission::MemoryDeferred ||
			mutationAdmission == ReplacementTelemetry::MutationAdmission::ShaderDeferred ||
			mutationAdmission == ReplacementTelemetry::MutationAdmission::ProviderDeferred ||
			mutationAdmission == ReplacementTelemetry::MutationAdmission::WorkGateDeferred ||
			mutationAdmission == ReplacementTelemetry::MutationAdmission::PreMutationRecovery ||
			mutationAdmission == ReplacementTelemetry::MutationAdmission::Failed ||
			mutationAdmission == ReplacementTelemetry::MutationAdmission::Superseded;
		const uint64_t mutationAdmissionReasonMask =
			(mutationFacts.memoryDeferred ? 1ull << 0 : 0) |
			(mutationFacts.shaderDeferred ? 1ull << 1 : 0) |
			(mutationFacts.providerDeferred ? 1ull << 2 : 0) |
			(mutationFacts.workGateDeferred ? 1ull << 3 : 0) |
			(mutationFacts.recoveryActive ? 1ull << 4 : 0) |
			(mutationFacts.failed ? 1ull << 5 : 0) |
			(mutationFacts.superseded ? 1ull << 6 : 0) |
			(mutationFacts.cleanupDebt ? 1ull << 7 : 0);
		json mutationAdmissionReasons = json::array();
		for (const auto& [mask, name] : std::array{
				 std::pair{ 1ull << 0, "memory_deferred" },
				 std::pair{ 1ull << 1, "shader_deferred" },
				 std::pair{ 1ull << 2, "provider_deferred" },
				 std::pair{ 1ull << 3, "work_gate_deferred" },
				 std::pair{ 1ull << 4, "recovery" },
				 std::pair{ 1ull << 5, "failed" },
				 std::pair{ 1ull << 6, "superseded" },
				 std::pair{ 1ull << 7, "cleanup_debt" } }) {
			if ((mutationAdmissionReasonMask & mask) != 0)
				mutationAdmissionReasons.push_back(name);
		}
		ReplacementTelemetry::MutationExpectation mutationExpectation =
			ReplacementTelemetry::MutationExpectation::Unknown;
		std::string_view mutationExpectationReason = "replacement_not_observed";
		if (replacement && a_controller.relatchPlan.valid &&
			a_controller.relatchPlan.transitionEpoch == replacementTransitionEpoch) {
			using Action = Upscaling::VRRenderScaleRelatchAction;
			constexpr uint32_t mutationActions =
				static_cast<uint32_t>(Action::RecreateRenderTargets) |
				static_cast<uint32_t>(Action::ResetDLSS) |
				static_cast<uint32_t>(Action::ResetFSR) |
				static_cast<uint32_t>(Action::RecreateFSR) |
				static_cast<uint32_t>(Action::RefreshPresentation);
			mutationExpectation =
				(a_controller.relatchPlan.actionMask & mutationActions) != 0 ?
					ReplacementTelemetry::MutationExpectation::Required :
					ReplacementTelemetry::MutationExpectation::NotRequired;
			mutationExpectationReason =
				mutationExpectation == ReplacementTelemetry::MutationExpectation::Required ?
					"physical_relatch_plan" :
					"compatible_contract_reuse";
		}
		const bool commonPath = left.valid && right.valid && left.path == right.path;
		const char* selectedDisposition =
			commonPath ?
				Upscaling::GetVRRenderScalePresentationPathName(left.path) :
			left.valid || right.valid ?
				"mixed" :
				"none";
		const auto eyeJson = [a_tick](const Upscaling::VRRenderScalePresentationEyeSnapshot& a_eye) {
			return json{
				{ "valid", a_eye.valid },
				{ "path", Upscaling::GetVRRenderScalePresentationPathName(a_eye.path) },
				{ "frame", a_eye.frame },
				{ "qpcTick", a_tick },
				{ "generation", a_eye.contractGeneration },
				{ "deviceIdentity", static_cast<uint64_t>(a_eye.deviceIdentity) },
				{ "resourceRevision", a_eye.resourceRevision },
				{ "renderWidth", a_eye.inputWidth },
				{ "renderHeight", a_eye.inputHeight },
				{ "displayWidth", a_eye.outputWidth },
				{ "displayHeight", a_eye.outputHeight },
				{ "compositorCycleToken", a_eye.compositorCycleToken },
				{ "transitionEpoch", a_eye.transitionEpoch },
				{ "method", GetUpscaleMethodName(a_eye.method) },
				{ "backend", GetBackendName(a_eye.vendorBackend) },
				{ "vendorDispatchFrame", a_eye.vendorDispatchFrame },
				{ "vendorDispatchSerial", a_eye.vendorDispatchSerial },
				{ "vendorRuntimeFallback", a_eye.vendorRuntimeFallback },
				{ "loadingOrMenuContext", a_eye.loadingOrMenuContext },
				{ "transitionCooldown", a_eye.transitionCooldown },
			};
		};
		const json presentationProof{
			{ "proven", currentPresentationProven },
			{ "kind", ReplacementTelemetry::GetProofKindName(proofKind) },
			{ "frame", currentPresentationProven ? json(left.frame) : json(nullptr) },
			{ "qpcTick", currentPresentationProven ? json(a_tick) : json(nullptr) },
			{ "method", currentPresentationProven ?
							json(GetUpscaleMethodName(left.method)) :
							json(nullptr) },
			{ "methodValue", currentPresentationProven ?
								 json(static_cast<uint32_t>(left.method)) :
								 json(nullptr) },
			{ "qualityMode", currentPresentationProven && currentProfile.valid ?
								 json(currentProfile.qualityMode) :
								 json(nullptr) },
			{ "renderScaleMode", currentPresentationProven ?
									 json(currentProfile.valid &&
										  currentProfile.renderScaleModeEnabled) :
									 json(nullptr) },
			{ "backend", currentPresentationProven ?
							 json(GetBackendName(left.vendorBackend)) :
							 json(nullptr) },
			{ "backendValue", currentPresentationProven ?
								  json(static_cast<uint32_t>(left.vendorBackend)) :
								  json(nullptr) },
			{ "vendorDispatchProven", currentPresentationProven ?
										  json(vendorDispatchProven) :
										  json(nullptr) },
			{ "requestId", currentPresentationProven ?
							   json(currentProfile.requestID) :
							   json(nullptr) },
			{ "transitionEpoch", currentPresentationProven ?
									 json(left.transitionEpoch) :
									 json(nullptr) },
			{ "contractGeneration", currentPresentationProven ?
										json(left.contractGeneration) :
										json(nullptr) },
			{ "providerRuntimeGeneration", currentPresentationProven ?
											   json(providerResourceGeneration) :
											   json(nullptr) },
			{ "resourcePublicationGeneration", currentPresentationProven ?
												   json(resourcePublication.publishedGeneration) :
												   json(nullptr) },
			{ "resourceRevision", currentPresentationProven ?
									  json(left.resourceRevision) :
									  json(nullptr) },
			{ "renderWidth", currentPresentationProven ?
								 json(left.inputWidth) :
								 json(nullptr) },
			{ "renderHeight", currentPresentationProven ?
								  json(left.inputHeight) :
								  json(nullptr) },
			{ "displayWidth", currentPresentationProven ?
								  json(left.outputWidth) :
								  json(nullptr) },
			{ "displayHeight", currentPresentationProven ?
								   json(left.outputHeight) :
								   json(nullptr) },
			{ "deviceIdentity", currentPresentationProven ?
									json(static_cast<uint64_t>(left.deviceIdentity)) :
									json(nullptr) },
			{ "compositorCycleToken", currentPresentationProven ?
										  json(left.compositorCycleToken) :
										  json(nullptr) },
			{ "leftEye", eyeJson(left) },
			{ "rightEye", eyeJson(right) },
		};

		return {
			{ "schemaRevision", 15 },
			{ "observationFrame", a_frame },
			{ "presentationProof", presentationProof },
			{ "currentPresentationProven", currentPresentationProven },
			{ "currentPresentationGeneration",
				currentPresentationProven ? json(left.contractGeneration) : json(nullptr) },
			{ "currentPresentationDeviceIdentity",
				currentPresentationProven ?
					json(static_cast<uint64_t>(left.deviceIdentity)) :
					json(nullptr) },
			{ "currentPresentationResourceRevision",
				currentPresentationProven ? json(left.resourceRevision) : json(nullptr) },
			{ "currentPresentationProviderGeneration",
				currentPresentationProven ? json(providerResourceGeneration) : json(nullptr) },
			{ "replacementRequestId", replacementRequestID },
			{ "replacementTransitionEpoch", replacementTransitionEpoch },
			{ "replacementContractGeneration", replacementContractGeneration },
			{ "replacementDeviceIdentity", replacementDeviceIdentity },
			{ "replacementAdmissionObserved", admission.observed },
			{ "preparationAdmission", {
										  { "status", ReplacementTelemetry::GetPreparationAdmissionName(
														  preparationAdmission) },
										  { "observed", admission.observed },
										  { "sequence", admission.observed ? json(admission.sequence) : json(nullptr) },
										  { "frame", admission.observed ? json(admission.frame) : json(nullptr) },
										  { "outcome", admission.observed ?
														   json(GetPreparationOutcomeName(admission.outcome)) :
														   json("not_observed") },
										  { "reasonMask", admission.reasonMask },
										  { "reasons", PreparationReasonNames(admission.reasonMask) },
									  } },
			{ "replacementMutationAdmission", {
												  { "status", ReplacementTelemetry::GetMutationAdmissionName(mutationAdmission) },
												  { "blocked", mutationAdmissionBlocked },
												  { "reasonMask", mutationAdmissionReasonMask },
												  { "reasons", mutationAdmissionReasons },
											  } },
			{ "replacementAdmissionBlocked", mutationAdmissionBlocked },
			{ "replacementAdmissionSequence", admission.observed ? json(admission.sequence) : json(nullptr) },
			{ "replacementAdmissionFrame", admission.observed ? json(admission.frame) : json(nullptr) },
			{ "replacementAdmissionOutcome", admission.observed ? json(GetPreparationOutcomeName(admission.outcome)) : json("not_observed") },
			{ "replacementAdmissionBlockReasonMask", mutationAdmissionReasonMask },
			{ "replacementAdmissionBlockReasons", mutationAdmissionReasons },
			{ "mutationExpectation", ReplacementTelemetry::GetMutationExpectationName(mutationExpectation) },
			{ "mutationExpectationReason", mutationExpectationReason },
			{ "physicalMutationStarted", physicalMutationStarted },
			{ "physicalMutationSource", physicalMutationStarted ? json(a_boundary.source) : json("none") },
			{ "physicalMutationEpoch", a_physicalMutationEpoch },
			{ "physicalSerializationEpoch", a_physicalSerializationEpoch },
			{ "engineTargetCreatorEntered", creatorEntered },
			{ "selectedPresentationDisposition", selectedDisposition },
			{ "completedOutputReuse", commonPath && left.path == Upscaling::VRRenderScalePresentationPath::ValidatedPresentationHold },
			{ "completedOutputOwnershipProven", currentPresentationProven && left.path == Upscaling::VRRenderScalePresentationPath::ValidatedPresentationHold },
			{ "leftEye", eyeJson(left) },
			{ "rightEye", eyeJson(right) },
		};
	}

	const char* GetOriginName(Upscaling::VRUpscalingTransitionOrigin a_origin)
	{
		switch (a_origin) {
		case Upscaling::VRUpscalingTransitionOrigin::CSMenu:
			return "cs_menu";
		case Upscaling::VRUpscalingTransitionOrigin::VRAPI:
			return "vrapi";
		case Upscaling::VRUpscalingTransitionOrigin::RecoveryRelatch:
			return "recovery_relatch";
		case Upscaling::VRUpscalingTransitionOrigin::PostLoadSync:
			return "post_load_sync";
		default:
			return "unknown";
		}
	}

	const char* GetApplyDispositionName(Upscaling::UpscalingTransitionApplyDisposition a_disposition)
	{
		switch (a_disposition) {
		case Upscaling::UpscalingTransitionApplyDisposition::Rejected:
			return "rejected";
		case Upscaling::UpscalingTransitionApplyDisposition::NoChange:
			return "no_change";
		case Upscaling::UpscalingTransitionApplyDisposition::AppliedSynchronously:
			return "applied_synchronously";
		case Upscaling::UpscalingTransitionApplyDisposition::Queued:
			return "queued";
		case Upscaling::UpscalingTransitionApplyDisposition::Deferred:
			return "deferred";
		case Upscaling::UpscalingTransitionApplyDisposition::Coalesced:
			return "coalesced";
		default:
			return "unknown";
		}
	}

	const char* GetApplyRejectionName(Upscaling::UpscalingTransitionApplyRejection a_rejection)
	{
		switch (a_rejection) {
		case Upscaling::UpscalingTransitionApplyRejection::None:
			return "none";
		case Upscaling::UpscalingTransitionApplyRejection::OpenComposite:
			return "open_composite";
		case Upscaling::UpscalingTransitionApplyRejection::TransitionOwnership:
			return "transition_ownership";
		case Upscaling::UpscalingTransitionApplyRejection::NeuralRenderScaleRequired:
			return "neural_render_scale_required";
		case Upscaling::UpscalingTransitionApplyRejection::QueueRejected:
			return "queue_rejected";
		default:
			return "unknown";
		}
	}

	json ProfileJson(const Upscaling::VRRenderScaleProfileSnapshot& a_profile)
	{
		return {
			{ "valid", a_profile.valid },
			{ "active", a_profile.active },
			{ "requestID", a_profile.requestID },
			{ "transitionEpoch", a_profile.transitionEpoch },
			{ "preparationOptionsGeneration", a_profile.preparationOptionsGeneration },
			{ "contractGeneration", a_profile.contractGeneration },
			{ "method", GetUpscaleMethodName(a_profile.method) },
			{ "qualityMode", a_profile.qualityMode },
			{ "dlssPreset", a_profile.dlssPreset },
			{ "renderScale", a_profile.renderScale },
			{ "renderScaleMode", a_profile.renderScaleModeEnabled },
			{ "fsr4RuntimeEnabled", a_profile.fsr4RuntimeEnabled },
			{ "displayEyeWidth", a_profile.displayEyeWidth },
			{ "displayEyeHeight", a_profile.displayEyeHeight },
			{ "renderEyeWidth", a_profile.renderEyeWidth },
			{ "renderEyeHeight", a_profile.renderEyeHeight },
			{ "queuedFrame", a_profile.queuedFrame },
			{ "origin", GetOriginName(a_profile.origin) },
			{ "backend", GetBackendName(a_profile.resources.backend) },
			{ "foveatedVendorDispatch", a_profile.resources.foveatedVendorDispatch },
			{ "peripheryTAA", a_profile.resources.peripheryTAA },
		};
	}

	json LifecycleJson(const Upscaling::VRVendorRuntimeLifecycleSnapshot& a_lifecycle)
	{
		return {
			{ "method", GetUpscaleMethodName(a_lifecycle.method) },
			{ "backend", GetBackendName(a_lifecycle.backend) },
			{ "phase", Upscaling::GetVRVendorRuntimeLifecyclePhaseName(a_lifecycle.phase) },
			{ "transitionEpoch", a_lifecycle.transitionEpoch },
			{ "requestedGeneration", a_lifecycle.requestedGeneration },
			{ "runtimeGeneration", a_lifecycle.runtimeGeneration },
			{ "stateFrame", a_lifecycle.stateFrame },
			{ "attempts", a_lifecycle.attempts },
			{ "deferrals", a_lifecycle.deferrals },
			{ "failures", a_lifecycle.failures },
			{ "resourcesPresent", a_lifecycle.resourcesPresent },
			{ "readyForContract", a_lifecycle.readyForContract },
		};
	}

	json VendorWorkGateJson(const Upscaling::VRVendorWorkGateSnapshot& a_gate)
	{
		const auto sourceNames = [](uint32_t a_mask) {
			json names = json::array();
			for (const auto source : VRVendorRelatchPolicy::kWorkGateSources) {
				if ((a_mask & VRVendorRelatchPolicy::ToMask(source)) != 0u)
					names.push_back(VRVendorRelatchPolicy::GetWorkGateSourceName(source));
			}
			return names;
		};

		return {
			{ "state", a_gate.state },
			{ "epoch", a_gate.stateEpoch },
			{ "active", a_gate.active },
			{ "activeMask", a_gate.activeMask },
			{ "effectiveLifecycleMask", a_gate.effectiveLifecycleMask },
			{ "gameEntryOwnerMask", a_gate.gameEntryOwnerMask },
			{ "sources", sourceNames(a_gate.activeMask) },
			{ "effectiveSources", sourceNames(a_gate.effectiveLifecycleMask) },
			{ "processStartup", a_gate.processStartup },
			{ "mainMenu", a_gate.mainMenu },
			{ "loadingMenu", a_gate.loadingMenu },
			{ "preLoadGame", a_gate.preLoadGame },
			{ "gameLoadNotification", a_gate.gameLoadNotification },
			{ "lifecycleGateRelevant", a_gate.lifecycleGateRelevant },
			{ "lifecycleMutationDeferred", a_gate.lifecycleMutationDeferred },
			{ "existingVendorDispatchReady", a_gate.existingVendorDispatchReady },
			{ "postLoadResetPending", a_gate.postLoadResetPending },
			{ "relatchQueued", a_gate.relatchQueued },
			{ "relatchInProgress", a_gate.relatchInProgress },
			{ "relatchFramePending", a_gate.relatchFramePending },
			{ "relatchPostLoadSettle", a_gate.relatchPostLoadSettle },
			{ "mainMenuActive", a_gate.mainMenuActive },
			{ "loadingPresentationActive", a_gate.loadingPresentationActive },
			{ "raceSexPresentationActive", a_gate.raceSexPresentationActive },
			{ "saveLoadProtectionActive", a_gate.saveLoadProtectionActive },
			{ "ordinarySaveRecovery", {
										  { "saveToken", a_gate.ordinarySaveToken },
										  { "presentationReady", a_gate.ordinarySavePresentationReady },
										  { "persistenceBlocked", a_gate.ordinarySavePersistenceBlocked },
										  { "proofSaveToken", a_gate.ordinarySaveProof.identity.saveToken },
										  { "contractGeneration", a_gate.ordinarySaveProof.identity.generation },
										  { "resourceKey", a_gate.ordinarySaveProof.identity.resourceKey },
										  { "method", a_gate.ordinarySaveProof.identity.method },
										  { "commonResourceGeneration", a_gate.ordinarySaveProof.identity.commonResourceGeneration },
										  { "intermediateGeneration", a_gate.ordinarySaveProof.identity.intermediateGeneration },
										  { "firstFrame", a_gate.ordinarySaveProof.firstFrame },
										  { "lastCompleteFrame", a_gate.ordinarySaveProof.lastCompleteFrame },
										  { "stableFrames", a_gate.ordinarySaveProof.stableFrames },
										  { "requiredStereoFrames", VROrdinarySaveRecovery::kRequiredStereoFrames },
										  { "producerScope", a_gate.ordinarySaveProof.boundary.scopeToken },
										  { "submitFlags", a_gate.ordinarySaveProof.boundary.submitFlags },
										  { "qualifiedFrame", a_gate.ordinarySaveProof.qualifiedFrame },
										  { "qualifiedCycle", a_gate.ordinarySaveProof.qualifiedCycle },
										  { "lastObservedCycle", a_gate.ordinarySaveProof.cycle },
									  } },
			{ "completedWorldFrame", a_gate.completedWorldFrame },
			{ "recoveryPending", a_gate.recoveryPending },
			{ "relatchPending", a_gate.relatchPending },
			{ "profileTransitionPending", a_gate.profileTransitionPending },
			{ "gameEntryReleaseReady", a_gate.gameEntryReleaseReady },
			{ "stabilizerSync", {
									{ "loadingSerial", a_gate.loadingTransitionSerial },
									{ "serialOpen", a_gate.loadingTransitionSerialOpen },
									{ "closeFrame", a_gate.loadingTransitionCloseFrame },
									{ "sourceCellFormID", a_gate.loadingTransitionSourceCellFormID },
									{ "destinationCellFormID", a_gate.loadingTransitionDestinationCellFormID },
									{ "destinationObservationWorldFrame", a_gate.loadingTransitionDestinationObservationWorldFrame },
									{ "lastResolvedCellFormID", a_gate.lastResolvedWorldCellFormID },
									{ "currentPlayerCellFormID", a_gate.currentPlayerCellFormID },
									{ "lastCompletedWorldRenderFrame", a_gate.lastCompletedWorldRenderFrame },
									{ "pendingSyncFrame", a_gate.stabilizerPendingSyncFrame },
									{ "resolvedSyncFrame", a_gate.stabilizerResolvedSyncFrame },
									{ "configuredUpscaleMethod", a_gate.configuredUpscaleMethod },
									{ "configuredQualityMode", a_gate.configuredQualityMode },
									{ "configuredRenderScaleMode", a_gate.configuredRenderScaleMode },
									{ "configuredDLSSPreset", a_gate.configuredDLSSPreset },
								} },
		};
	}

	json FsrDispatchJson(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		bool a_shaderCompilationActive)
	{
		const auto* desired = [&]() -> const Upscaling::VRRenderScaleProfileSnapshot* {
			if (a_controller.requested.valid)
				return &a_controller.requested;
			if (a_controller.applying.valid)
				return &a_controller.applying;
			if (a_controller.stable.valid)
				return &a_controller.stable;
			if (a_controller.applied.valid)
				return &a_controller.applied;
			return nullptr;
		}();
		const auto* authoritative = [&]() -> const Upscaling::VRRenderScaleProfileSnapshot* {
			if (a_controller.stable.valid)
				return &a_controller.stable;
			if (a_controller.applied.valid)
				return &a_controller.applied;
			if (a_controller.applying.valid)
				return &a_controller.applying;
			return nullptr;
		}();

		const bool desiredFsr = desired && desired->method == Upscaling::UpscaleMethod::kFSR;
		const bool authoritativeFsr = authoritative && authoritative->method == Upscaling::UpscaleMethod::kFSR;
		const bool backendConverged =
			desiredFsr && authoritativeFsr &&
			desired->active == authoritative->active &&
			desired->renderScaleModeEnabled == authoritative->renderScaleModeEnabled &&
			desired->fsr4RuntimeEnabled == authoritative->fsr4RuntimeEnabled &&
			desired->resources.backend == authoritative->resources.backend &&
			desired->renderEyeWidth == authoritative->renderEyeWidth &&
			desired->renderEyeHeight == authoritative->renderEyeHeight &&
			desired->displayEyeWidth == authoritative->displayEyeWidth &&
			desired->displayEyeHeight == authoritative->displayEyeHeight;
		const auto& leftDispatch = a_controller.fidelity.eyes[0];
		const auto& rightDispatch = a_controller.fidelity.eyes[1];
		const bool leftDispatchValid =
			a_controller.fidelity.active &&
			a_controller.fidelity.method == Upscaling::UpscaleMethod::kFSR &&
			(a_controller.fidelity.evaluationEyeMask & 0x1u) != 0 &&
			leftDispatch.fsrDispatchPathValid &&
			leftDispatch.fsrDispatchSerial != 0;
		const bool rightDispatchValid =
			a_controller.fidelity.active &&
			a_controller.fidelity.method == Upscaling::UpscaleMethod::kFSR &&
			(a_controller.fidelity.evaluationEyeMask & 0x2u) != 0 &&
			rightDispatch.fsrDispatchPathValid &&
			rightDispatch.fsrDispatchSerial != 0;
		json actualDispatchEyes = json::array();
		for (std::size_t eyeIndex = 0; eyeIndex < a_controller.fidelity.eyes.size(); ++eyeIndex) {
			const auto& eye = a_controller.fidelity.eyes[eyeIndex];
			const bool valid = eyeIndex == 0 ? leftDispatchValid : rightDispatchValid;
			actualDispatchEyes.push_back({
				{ "valid", valid },
				{ "frame", valid ? eye.frame : 0u },
				{ "backend", valid ? GetBackendName(eye.fsrDispatchBackend) : "none" },
				{ "runtimeFallback", valid && eye.fsrRuntimeFallback },
				{ "serial", valid ? eye.fsrDispatchSerial : 0u },
			});
		}
		const bool actualDispatchBothEyesValid =
			a_controller.fidelity.bothEyesValid &&
			leftDispatchValid &&
			rightDispatchValid &&
			leftDispatch.frame == rightDispatch.frame &&
			leftDispatch.fsrDispatchSerial != rightDispatch.fsrDispatchSerial;
		const bool actualDispatchBackendConverged =
			actualDispatchBothEyesValid &&
			leftDispatch.fsrDispatchBackend == rightDispatch.fsrDispatchBackend;
		const bool actualRuntimeFallbackObserved =
			(leftDispatchValid && leftDispatch.fsrRuntimeFallback) ||
			(rightDispatchValid && rightDispatch.fsrRuntimeFallback);

		return {
			{ "desiredValid", desired != nullptr },
			{ "desiredMethod", desired ? GetUpscaleMethodName(desired->method) : "none" },
			{ "desiredActive", desired && desired->active },
			{ "desiredFsr4RuntimeEnabled", desiredFsr && desired->fsr4RuntimeEnabled },
			{ "desiredBackend", desired ? GetBackendName(desired->resources.backend) : "none" },
			{ "authoritativeValid", authoritative != nullptr },
			{ "authoritativeMethod", authoritative ? GetUpscaleMethodName(authoritative->method) : "none" },
			{ "authoritativeActive", authoritative && authoritative->active },
			{ "authoritativeFsr4RuntimeEnabled", authoritativeFsr && authoritative->fsr4RuntimeEnabled },
			{ "authoritativeBackend", authoritative ? GetBackendName(authoritative->resources.backend) : "none" },
			{ "fsrBackendConverged", backendConverged },
			{ "evaluationActive", a_controller.fidelity.active },
			{ "evaluationMethod", GetUpscaleMethodName(a_controller.fidelity.method) },
			{ "expectedEvaluationBackend", GetBackendName(a_controller.fidelity.backend) },
			{ "evaluationTransitionEpoch", a_controller.fidelity.transitionEpoch },
			{ "evaluationContractGeneration", a_controller.fidelity.contractGeneration },
			{ "evaluationBothEyesValid", a_controller.fidelity.bothEyesValid },
			{ "actualDispatchBothEyesValid", actualDispatchBothEyesValid },
			{ "actualDispatchBackendConverged", actualDispatchBackendConverged },
			{ "actualDispatchFrame", actualDispatchBothEyesValid ? leftDispatch.frame : 0u },
			{ "actualDispatchBackend", actualDispatchBackendConverged ? GetBackendName(leftDispatch.fsrDispatchBackend) : (actualDispatchBothEyesValid ? "mixed" : "none") },
			{ "actualRuntimeFallbackObserved", actualRuntimeFallbackObserved },
			{ "actualDispatchEyes", std::move(actualDispatchEyes) },
			{ "contractResourcesPresent", a_controller.fsrLifecycle.resourcesPresent },
			{ "contractReady", a_controller.fsrLifecycle.readyForContract },
			{ "contractLifecyclePhase", Upscaling::GetVRVendorRuntimeLifecyclePhaseName(a_controller.fsrLifecycle.phase) },
			{ "contractLifecycleFailures", a_controller.fsrLifecycle.failures },
			{ "shaderCompilationActive", a_shaderCompilationActive },
		};
	}

	json AuthorityJson(Upscaling& a_upscaling)
	{
		const auto snapshot =
			a_upscaling.GetVRRenderScaleAuthorityDiagnosticSnapshot();
		const auto& facts = snapshot.facts;
		const auto& resolution = snapshot.resolution;
		json owners = json::array();
		for (std::uint8_t index = 0;
			index < static_cast<std::uint8_t>(
						VRRenderScaleAuthorityPolicy::Owner::Count);
			++index) {
			const auto owner =
				static_cast<VRRenderScaleAuthorityPolicy::Owner>(index);
			if ((resolution.owners &
					VRRenderScaleAuthorityPolicy::ToMask(owner)) != 0) {
				owners.push_back(
					VRRenderScaleAuthorityPolicy::GetOwnerName(owner));
			}
		}

		json services = json::array();
		for (std::uint8_t index = 0;
			index < static_cast<std::uint8_t>(
						VRRenderScaleAuthorityPolicy::ServiceClass::Count);
			++index) {
			const auto service =
				static_cast<VRRenderScaleAuthorityPolicy::ServiceClass>(index);
			if ((resolution.services &
					VRRenderScaleAuthorityPolicy::ToMask(service)) != 0) {
				services.push_back(
					VRRenderScaleAuthorityPolicy::GetServiceClassName(service));
			}
		}

		json inconsistencies = json::array();
		for (std::uint8_t index = 0;
			index < static_cast<std::uint8_t>(
						VRRenderScaleAuthorityPolicy::Inconsistency::Count);
			++index) {
			const auto inconsistency =
				static_cast<VRRenderScaleAuthorityPolicy::Inconsistency>(index);
			if ((resolution.inconsistencies &
					VRRenderScaleAuthorityPolicy::ToMask(inconsistency)) != 0) {
				inconsistencies.push_back(
					VRRenderScaleAuthorityPolicy::GetInconsistencyName(
						inconsistency));
			}
		}

		return {
			{ "schemaVersion", 1 },
			{ "diagnosticOnly", true },
			{ "productionSchedulingEffect", "none" },
			{ "controllerRevision", snapshot.controllerRevision },
			{ "controllerRevisionStable", snapshot.controllerRevisionStable },
			{ "ownerMask", resolution.owners },
			{ "owners", std::move(owners) },
			{ "serviceMask", resolution.services },
			{ "serviceClasses", std::move(services) },
			{ "unmappedOwnerMask", resolution.unmappedOwners },
			{ "inconsistencyMask", resolution.inconsistencies },
			{ "inconsistencies", std::move(inconsistencies) },
			{ "ownerSummary", {
								  { "controller", {
													  { "transitionEpoch", facts.controllerTransitionEpoch },
													  { "presentationEpoch", facts.controllerPresentationEpoch },
													  { "stateMirrorBusy", facts.controllerStateMirrorBusy },
													  { "stableRuntimeProfileHint", facts.stableRuntimeProfileHint },
												  } },
								  { "pendingRequest", {
														  { "present", facts.pendingRequestPresent },
														  { "requestId", facts.pendingRequestID },
														  { "transitionEpoch", facts.pendingRequestEpoch },
													  } },
								  { "deferredRequest", {
														   { "present", facts.deferredRequestPresent },
														   { "requestId", facts.deferredRequestID },
														   { "transitionEpoch", facts.deferredRequestEpoch },
														   { "hint", facts.deferredRequestHint },
													   } },
								  { "physicalRelatch", {
														   { "queued", facts.physicalRelatchQueued },
														   { "inProgress", facts.physicalRelatchInProgress },
														   { "transitionEpoch", facts.physicalRelatchEpoch },
													   } },
								  { "postLoad", {
													{ "resetPending", facts.postLoadResetPending },
													{ "resetEpoch", facts.pendingPostLoadResetEpoch },
													{ "deferredRecoveryEpoch", facts.deferredPostLoadRecoveryEpoch },
													{ "recoveryActive", facts.postLoadRecoveryActive },
													{ "recoveryEpoch", facts.postLoadRecoveryEpoch },
												} },
								  { "preMutationFallback", {
															   { "admissionActive", facts.preMutationFallbackAdmissionActive },
															   { "transitionEpoch", facts.preMutationFallbackEpoch },
															   { "providerNeutralRecoveryEpoch", facts.providerNeutralRecoveryEpoch },
														   } },
								  { "postMutation", {
														{ "unresolvedPhysicalEpoch", facts.unresolvedPhysicalMutationEpoch },
														{ "serializationEpoch", facts.postMutationSerializationEpoch },
														{ "chainSerial", facts.postMutationChainSerial },
													} },
								  { "vendorWorkGate", {
														  { "ownerMask", facts.vendorWorkGateOwnerMask },
														  { "ownerEpoch", facts.vendorWorkGateOwnerEpoch },
													  } },
								  { "compositorHold", {
														  { "active", facts.compositorHoldActive },
														  { "epoch", facts.compositorHoldEpoch },
														  { "cycleDrainPending", facts.compositorCycleDrainPending },
														  { "awaitingSyncEpoch", facts.compositorAwaitingSyncEpoch },
													  } },
								  { "nativeRestore", {
														 { "active", facts.nativeRestoreActive },
														 { "ownerEpoch", facts.nativeRestoreOwnerEpoch },
														 { "presentationGuardEpoch", facts.nativeRestorePresentationGuardEpoch },
													 } },
								  { "cleanup", {
												   { "intermediateRetirementPending", facts.intermediateRetirementPending },
												   { "engineTargetRetirementPending", facts.engineTargetRetirementPending },
												   { "memoryTrimPending", facts.memoryTrimPending },
												   { "memoryTrimOwnerEpoch", facts.memoryTrimOwnerEpoch },
											   } },
								  { "providerLifecycle", {
															 { "dlssResetPending", facts.dlssResetPending },
															 { "dlssResetGeneration", facts.dlssResetGeneration },
															 { "fsrResetPending", facts.fsrResetPending },
															 { "fsrResetGeneration", facts.fsrResetGeneration },
															 { "dlssActive", facts.dlssLifecycleActive },
															 { "fsrActive", facts.fsrLifecycleActive },
															 { "resourceTrackingSyncPending", facts.resourceTrackingSyncPending },
															 { "dlssViewportPreparationPending", facts.dlssViewportPreparationPending },
														 } },
								  { "fpsStabilizerSyncFrame", facts.fpsStabilizerSyncFrame },
							  } },
		};
	}

	json CPUPerformanceJson(Upscaling& a_upscaling)
	{
		using Counter = Upscaling::VRRenderScaleCPUPerformanceCounter;
		const auto counters =
			a_upscaling.GetVRRenderScaleCPUPerformanceSnapshot();
		const auto value = [&](Counter a_counter) {
			return counters[static_cast<std::size_t>(a_counter)];
		};
		const auto microseconds = [](uint64_t a_nanoseconds) {
			return static_cast<double>(a_nanoseconds) / 1000.0;
		};
		const auto averageMicroseconds = [&](Counter a_total, Counter a_count) {
			const uint64_t count = value(a_count);
			return count == 0 ?
			           0.0 :
			           microseconds(value(a_total)) / static_cast<double>(count);
		};
		const uint32_t frame =
			globals::state ? globals::state->frameCount : 0u;
		const bool active =
			a_upscaling.IsVRRenderScaleCPUPerformanceTelemetryActive();
		const uint64_t sessionID =
			a_upscaling.GetVRRenderScaleCPUPerformanceSessionID();
		const uint64_t startFrame = value(Counter::WindowStartFrame);

		return {
			{ "schemaVersion", 1 },
			{ "devBenchOnly", true },
			{ "active", active },
			{ "sessionId", sessionID },
			{ "state", active ? "active" : (sessionID != 0 ? "stopped" : "reset") },
			{ "window", {
							{ "initialized", sessionID != 0 },
							{ "startFrame", startFrame },
							{ "currentFrame", frame },
							{ "elapsedFrames", sessionID != 0 && frame >= startFrame ? frame - startFrame : 0u },
						} },
			{ "generationResourceValidation", {
												  { "fullValidations", value(Counter::ResourceFullValidations) },
												  { "contractPublishes", value(Counter::ResourceContractPublishes) },
												  { "contractInvalidations", value(Counter::ResourceContractInvalidations) },
												  { "stableChecks", value(Counter::ResourceContractStableChecks) },
												  { "stableHits", value(Counter::ResourceContractStableHits) },
												  { "stableMisses", value(Counter::ResourceContractStableMisses) },
											  } },
			{ "compactPresentationContract", {
												 { "publishes", value(Counter::HotContractPublishes) },
												 { "reuses", value(Counter::HotContractReuses) },
											 } },
			{ "stateProportionalSafety", {
											 { "promotion", { { "fastSkips", value(Counter::PromotionFastSkips) }, { "candidates", value(Counter::PromotionCandidates) } } },
											 { "boundsGuard", { { "fastSkips", value(Counter::BoundsGuardFastSkips) }, { "candidates", value(Counter::BoundsGuardCandidates) } } },
											 { "deferredRecovery", { { "fastSkips", value(Counter::DeferredRecoveryFastSkips) }, { "candidates", value(Counter::DeferredRecoveryCandidates) } } },
											 { "nativeGuard", { { "fastSkips", value(Counter::NativeGuardFastSkips) }, { "candidates", value(Counter::NativeGuardCandidates) } } },
											 { "engineRetirement", { { "fastSkips", value(Counter::RetirementFastSkips) }, { "services", value(Counter::RetirementServices) } } },
											 { "memoryTrim", { { "fastSkips", value(Counter::TrimFastSkips) }, { "services", value(Counter::TrimServices) } } },
											 { "memoryTelemetry", { { "fastSkips", value(Counter::MemoryTelemetryFastSkips) }, { "candidates", value(Counter::MemoryTelemetryCandidates) } } },
											 { "postMutationGuard", { { "fastSkips", value(Counter::PostMutationGuardFastSkips) }, { "services", value(Counter::PostMutationGuardServices) } } },
										 } },
			{ "strongStereoPacket", {
										{ "fastSkips", value(Counter::PresentationPacketFastSkips) },
										{ "captures", value(Counter::PresentationPacketCaptures) },
										{ "cycleReuses", value(Counter::PresentationPacketCycleReuses) },
										{ "lifetimeReuses", value(Counter::PresentationLifetimeReuses) },
										{ "lifetimeRebuilds", value(Counter::PresentationLifetimeRebuilds) },
										{ "invalidations", value(Counter::PresentationPacketInvalidations) },
										{ "commitValidations", value(Counter::PresentationCommitValidations) },
										{ "commitAccepts", value(Counter::PresentationCommitAccepts) },
										{ "commitRejects", value(Counter::PresentationCommitRejects) },
										{ "queueWaitAverageMicroseconds", averageMicroseconds(Counter::PresentationQueueWaitTotalNanoseconds, Counter::PresentationPacketCaptures) },
										{ "queueWaitMaximumMicroseconds", microseconds(value(Counter::PresentationQueueWaitMaximumNanoseconds)) },
										{ "queueHoldAverageMicroseconds", averageMicroseconds(Counter::PresentationQueueHoldTotalNanoseconds, Counter::PresentationPacketCaptures) },
										{ "queueHoldMaximumMicroseconds", microseconds(value(Counter::PresentationQueueHoldMaximumNanoseconds)) },
									} },
		};
	}

	json BuildAdapterIdentity()
	{
		if (!globals::d3d::device) {
			return {
				{ "available", false },
				{ "reason", "d3d11_device_unavailable" },
			};
		}

		winrt::com_ptr<IDXGIDevice> dxgiDevice;
		if (FAILED(globals::d3d::device->QueryInterface(IID_PPV_ARGS(dxgiDevice.put())))) {
			return {
				{ "available", false },
				{ "reason", "dxgi_device_query_failed" },
			};
		}
		winrt::com_ptr<IDXGIAdapter> adapter;
		if (FAILED(dxgiDevice->GetAdapter(adapter.put()))) {
			return {
				{ "available", false },
				{ "reason", "dxgi_adapter_query_failed" },
			};
		}
		DXGI_ADAPTER_DESC description{};
		if (FAILED(adapter->GetDesc(&description))) {
			return {
				{ "available", false },
				{ "reason", "dxgi_adapter_description_failed" },
			};
		}

		LARGE_INTEGER driverVersion{};
		// DXGI reports driver versions through IDXGIDevice; D3D11 interfaces are unsupported here.
		const bool driverVersionAvailable =
			SUCCEEDED(adapter->CheckInterfaceSupport(__uuidof(IDXGIDevice), &driverVersion));
		const auto high = static_cast<uint32_t>(driverVersion.HighPart);
		const auto low = static_cast<uint32_t>(driverVersion.LowPart);
		const std::string driverVersionText = driverVersionAvailable ?
		                                          std::format("{}.{}.{}.{}", high >> 16, high & 0xffffu, low >> 16, low & 0xffffu) :
		                                          std::string{};
		return {
			{ "available", true },
			{ "description", globals::state ? globals::state->adapterDescription : std::string{} },
			{ "vendorId", description.VendorId },
			{ "deviceId", description.DeviceId },
			{ "subsystemId", description.SubSysId },
			{ "revision", description.Revision },
			{ "luidHigh", description.AdapterLuid.HighPart },
			{ "luidLow", description.AdapterLuid.LowPart },
			{ "driverVersionAvailable", driverVersionAvailable },
			{ "driverVersion", driverVersionText },
			{ "driverVersionRaw", static_cast<uint64_t>(driverVersion.QuadPart) },
		};
	}

	json BuildGraphicsContextStatus()
	{
		const auto observation = Util::InspectImmediateContextProtection(globals::d3d::context);
		const auto loadingClear = Util::VRLoadingMenuClear::GetStatus();
		const bool apiReady = SUCCEEDED(observation.status);
		const bool rendererOwnershipAvailable = Util::GetRendererContextLock(globals::game::renderer, globals::d3d::context) != nullptr;
		return {
			{ "policy", "renderer_ownership" },
			{ "contextAvailable", observation.contextAvailable },
			{ "immediateContext", observation.immediateContext },
			{ "deviceFlags", observation.deviceFlags },
			{ "singleThreadedDevice", (observation.deviceFlags & D3D11_CREATE_DEVICE_SINGLETHREADED) != 0 },
			{ "multithreadAvailable", observation.multithreadAvailable },
			{ "multithreadProtected", observation.multithreadProtected },
			{ "apiReady", apiReady },
			{ "rendererOwnershipAvailable", rendererOwnershipAvailable },
			{ "ready", apiReady && rendererOwnershipAvailable && loadingClear.ready },
			{ "hresult", static_cast<int32_t>(observation.status) },
			{ "loadingMenuClear", {
									  { "state", loadingClear.state },
									  { "installed", loadingClear.installed },
									  { "applicable", loadingClear.applicable },
									  { "ready", loadingClear.ready },
									  { "attempted", loadingClear.attempted },
									  { "executed", loadingClear.executed },
									  { "deferred", loadingClear.deferred },
									  { "missingRenderer", loadingClear.missingRenderer },
								  } },
		};
	}

	constexpr const char* kNeuralRenderingDescriptor = R"nr({
  "description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. foveation.settings.legacyTaaProfile reports a retained pre-confirmation TAA profile. Its bounded geometry and processing footprint are preserved across save/load; maskSetupFinished remains false. Geometry edits require switching to FOV only and confirming mask setup. peripheryTaaSetupReady includes retained legacy profiles. peripheralCompressionPercent defaults to 100 and is one 0..100 slider for both active FOV masks and full rectangular eye views. Zero disables compression; 20 protects the inner 80 percent of view scale and compresses the outer band. The active FOV shape, per-eye centres and proportions are retained. Compression reduces the NR working grid within the existing crop, with a bounded density floor so lowering NR resolution cannot increase model or guide dimensions at the footprint limit. Stereo compression retains the shared mapping while either eye saves pixels, including when rounding leaves its peer at ordinary dimensions. It supports guided reconstruction and shares the preparation/reconstruction passes. Scene + categories supports compression with compositor blending in the original output grid. Actors only, provider blending, restricted partial-source and compact-input routes retain ordinary NR. Image quality and GPU savings require matched runtime comparison. nr_peripheral_compare provides a bounded nonpersistent ordinary/identity/compressed_experiment lease; user enable and safety checks still apply. modelResolution.peripheralCompression reports the frozen geometry and fallback reason. guidedConfidenceRejectionPercent is a saved live 0..100 confidence rejection slider shown below Face detail protection only in Developer Mode (Debug/Trace). Saved values remain effective at Info and every other log level; the API is available independently of menu visibility; 0 preserves current guided corrections and higher values smoothly reject weaker source matches using existing weights, without recompilation; changing reconstruction invalidates cached presentation and requests temporal history reset, including downstream DLSS, while retaining healthy native resources. guidedReconstruction defaults true and automatically applies 2x2 source-colour-guided NR residual reconstruction when uniform NR resolution or admitted peripheral compression reduces the working grid in both before- and after-upscaling routes. Compression remains eligible at 100 percent NR resolution; unreduced and unsupported inputs retain bilinear reconstruction when needed. modelReconstruction.unpackedModel reports the actual sampling grid. nr_reconstruction_compare starts a nonpersisted, revision-checked Auto/Basic/GuidedExperiment frame lease; generation changes, reset, failure or expiry restore Auto. modelResolution reports the frozen frame decision, reason and active comparison lease. Scaled-C model reconstruction and source-space selection share one private output pass when a model-resolution boundary is required. modelResolution.lastRequest.selectedOutput reports completed selection for its frame; sourceTransport.lastModelOutputSelected reports the latest request's completed-selection flag in sourceTransport schemaVersion 4. The whole evaluated batch must complete before either selected eye is consumed. Eligible raw A/C model preparation writes admitted shared D3D11/D3D12 inputs for scene, actors and Multi-Crop; active colour processing shares depth/motion while retaining private colour proxies; compact recovery retains staged preparation. Basic reconstruction uses bilinear filtering of the NR residual within each eye or packed tile. Colour processing remains ordered at the model grid before final reconstruction and selection. Native 100 percent full-frame C without a model boundary retains its existing selection path. characterPackedCrops (Multi-Crop) defaults false and, when enabled, packs separated actor contexts independently per eye in A/C, and combines with parallelEyes in VR. Packing retains the NR scale and exact CSX masks, may change model appearance, and falls back to the enclosing ROI unless atlas area is at least 25% smaller. Single ROI and atlas evaluation reuse the same scale-derived backing textures and native feature per eye; atlas extent describes evaluated work, not allocation size. Movement changes rectangles and resets temporal history without model creation. Multi-Crop keeps preparation resident even during single-ROI fallback at 100 percent. Memory admission accounts for the full single-ROI capacity; this does not retain a second model cache. modelResolution.lastRequest.packedCrops and source transport slots report actual source/model/atlas rectangles; requested settings alone do not prove packing ran. parallelEyes defaults true and requests independent D3D12 queues for warmed compatible VR eye pairs in A/B/C. Initialization remains serial. Queue or native-evaluation failure latches serial scheduling for the session, subject to safe recovery; unsafe drain or device removal remains quarantined. Performance lastFeatureParallel and lastEvaluationGpuMicroseconds belong to lastFeatureFrameId, not the latest submission or requested settings. Per-region microseconds use their owning queue frequency; unmeasured regions are null. Parallel feature GPU time includes the queue join, while eye durations can overlap and must not be added to estimate elapsed time. These measurements reuse enabled profiler timestamps; captureFrameEvidence is not required. Scheduling status does not prove simultaneous hardware execution. New FOV + TAA profiles require explicit maskSetupFinished=true confirmation after checking the FOV-only fit. Shared-view checks must pass when headset projection data is available; unavailable headset projection data requires manual per-eye and binocular checks before confirmation. Outer controls are locked in TAA; centre size and inner feather remain adjustable. disableOuterFeather retains the inner blend. automaticHeadsetSetup=true under foveation_configure starts a conservative FOV-only fit from each OpenVR visible-area outline, using full-eye bounds if absent. Outer Coverage (automaticMaskScaling, 25..100 percent) scales each eye's original outline uniformly and automatically refits size, R/L expansion and independent eye offsets, filling shared coverage at full strength. 100 restores the maximum supplied headset view. Calibrate Masks optimizes manual outer edits; it may be unchanged after automatic refitting. Headset outline changes require new setup. nr_stall_recovery inspects automatic command-backpressure recovery. simulateTransientStall=true injects a logical timeout at a completed frame boundary; it does not stall the hardware or simulate device removal. Recovery still waits for real fence completion, 10/20/30 second cooldowns and safe full teardown, with three automatic attempts per session. Device removal, unsafe drain or 60 seconds without completion keeps NR quarantined. pressureResolutionEnabled defaults true and enables temporary NR resolution reduction under memory pressure in A/C, retaining modelResolutionPercent as the restoration target. Recovery includes active probation; memoryRecovery reports learned application-wide demand, not exact native allocations. characterSceneStrengthsEnabled defaults false and enables ordinary-scene material strength adjustments in A/C without actor-only coverage. Unselected surfaces retain normal NR; selected strength zero restores the original surface. characterEnabled takes precedence and shares those selections and strengths. Both scopes use one shared model configuration and add no per-category evaluations. Ordinary-scene adjustments do not apply actor-only distance, focus, size, crop or edge controls; their mask and evaluation retain the full configured NR region. nr_toggle invokes the same master toggle as keyboard and controller bindings, at a completed render-frame boundary. It preserves other settings and reports nr_toggle_rejected with a reason when the feature/provider is unavailable, enabling is faulted/quarantined or configuration retirement fails. It is non-idempotent: inspect nr_status after an ambiguous transport timeout before retrying. NR defaults off in reduced_resolution mode. NR uses the pinned 310.9.16 SDK through the D3D12 NGX API with the CSX project identity. The rendering-adapter driver must meet the pinned RTX Remix Windows minimum before NR can run. nr_status.runtime.driverSupport reports installedRelease, minimumRelease, nullable needsUpdate, queryResult and an actionable message without initializing NGX. nr_configure rejects activation on a confirmed outdated driver with nr_driver_update_required; disabling NR and ordinary upscaling/FOV remain available. Unknown detection retains NGX compatibility checks. Compatible user-supplied runtimes 310.8 and newer are admitted with diagnostic-only hashes. providerIdentity separates pinned-reference digest matching, unchecked signature, and observed legacy initialization; unsupported GPU/driver combinations fail closed. NR DLL file versions 310.8 and 310.9 limit intensity to 0..1. Only 310.9 limits localStructureStrength and skinStructureStrength to 0..1; 310.8 retains 0..2. LocalToneStrength remains 0..2. Other versions retain 0..2 for all four controls. Presets and saved settings are clamped to these limits; nr_configure rejects out-of-range overrides before mutation. nr_status.tuningLimits reports the inclusive maxima. Version detection uses file metadata, not SHA-256. nr_status settings describe requested preferences; effectiveExecution separately reports the configured route policy, including mandatory staged output for reduced_resolution and mono submission on SE/AE. Neither replaces frame-attributed execution evidence. nr_status exposes runtime.installed, runtime.requiredDll and runtime.installationNotice. NR remains registered with disabled menu controls when Shaders/Upscaling/Streamline/nvngx_dlssnr.dll is absent from the installed CSX mod folder. sl.dlss_nr.dll is not required. Missing providers never request NR rendering, require Render Scale or suppress normal FOV + TAA. Actor types are independent toggles characterHumans, characterOtherHumanoids, characterCreatures, characterAnimals and characterOtherActors, all enabled by default. Shared material selections apply only to enabled actor types in all A/C modes. Known human races and their morph descendants are Humans; remaining NPC-keyword races are Other humanoids, including elves, Orcs, Khajiit and Argonians. Trolls take precedence over Animal; other Animal-keyword races are Animals; remaining creature/undead/Daedra/dragon/Dwarven keyword races are Beasts / creatures; unmatched races use Other / unknown. Skin includes opaque current skin-armour attachments of non-humanoid actors. nr_status exposes currentActorGroups, currentExcludedActorGroups and currentActorGroupReasons for actors with classifiable geometry. characterArmor and characterWeapons independently include worn clothing/armour/shields and actor-attached weapons/ammunition; both default false. characterArmorStrength and characterWeaponsStrength independently blend their selected material from 0 to 1, default 1; zero excludes that category in Actors only and restores its original appearance during ordinary-scene adjustments. All five material strengths are available in the UI, persisted settings and nr_status, and share CSX compositor and NR provider application. characterMinimumFacePixelSize uses full-eye final-output pixels in every A/C mode, independently of internal render resolution. Body-skin materials retain their category; race skin armour is excluded from Armour / clothing, loose world items are excluded, and transparent/player geometry stays excluded. Actor NR uses one enclosing ROI per nonempty eye unless opt-in Multi-Crop admits a smaller packed layout. characterFocusScale (0.25-1, default 0.75) selects whole actors relative to the visible FOV mask, reusing its exact centres and horizontal shape; 1 adds no exclusion. Without configured FOV it uses a full-size mask centred at offset (0,0) in each eye. The same either-eye decision, hysteresis, eligibility hold and eight-frame fade apply to A/C and mono; excluded actors return to ordinary rendering without enabling TAA. nr_status reports the resolved focusMask geometry. Ordinary stereo submission is unchanged. After-upscaling and before-DLSS NR with character selection support SE/AE/VR; shared FOV masks and stereo scheduling require Skyrim VR. FSR supports after-upscaling NR on NVIDIA GPUs, with coverage inherited from VR FOV. FSR rejects before-DLSS NR. Reduced-resolution NR runs before DLSS, which owns temporal reconstruction. modelResolutionPercent (integer 30..100, default 90) independently scales model input width and height in full_resolution and reduced_resolution, reconstructing at the unchanged route resolution. After-upscaling NR retains temporal processing; changes to scale or source crop reset their histories. 100 uses the original NR resolution. centralAreaPercent (integer 25..100, default 100) independently limits NR to the shared FOV shape with saved per-eye centres; centralFeatherPixels (integer 0..256, default 64) softens its boundary in output pixels. Neither changes upscaler coverage. NR strength and scene/DLSS settings remain unchanged; model pixels alone do not establish a performance gain. Reduced-resolution NR in VR requires active Render Scale. Enabled Renderscale NR blocks incompatible Upscaling and Stabilizer profile selections. Existing incompatible saved profiles leave NR inactive, preserving its mode and master request without a full-resolution fallback. nr_status exposes renderScalePrerequisite. Flat NR evaluates one mono view; saved stereo scheduling preferences are ignored there. Actor diagnostics report one view on SE/AE and two on VR. NR has two independent placements: full_resolution (0, A) after upscaling, and reduced_resolution (2, C) before DLSS. Render Scale never automatically selects C. Both inherit VR FOV: off means full-eye coverage, on means the shared partial FOV mask; a full-size mask remains full-eye coverage. Legacy foveated (1) maps to A. fovOnly and renderscaleFov are derived compatibility assertions, not independent switches. A mismatching assertion is rejected with nr_coverage_inherited; use foveation_configure to change shared coverage. Character selection combines with both placements. Shared partial FOV coverage requires a compatible DLSS/FSR profile; nr_configure accepts valid settings even when FOV is unavailable: the master remains editable and NR waits without rendering. nr_readiness reports fov_not_configured, and nr_status exposes fovPrerequisite. Unavailable FOV-dependent NR requests remain inactive. With the NR provider installed, NR uses the centre-only FOV profile: enabling NR disables FOV + TAA and returns fovTaaDisabled; foveation controls reject attempts to enable TAA while NR is enabled. Set both eye masks precisely. Switching into or out of reduced-resolution NR retires native ownership before another input domain can evaluate; failed retirement rejects the enabled transition. nr_configure, nr_cycle_modes, nr_reset, foveation_configure and foveation_cycle reserve one command and acquire native renderer ownership at the completed render-frame boundary before accessing settings or retiring resources. Renderer contention defers that same command to a later frame without blocking rendering. renderer_command_busy rejects concurrent requests; renderer_unavailable rejects a missing context; renderer_command_timeout cancels a command not admitted within five seconds. These rejections report ok=false and mutationApplied=false, and a cancelled command cannot run later. An admitted command returns its actual result even if execution exceeds the admission deadline. renderer_command_failed reports mutationApplied=null after an unexpected execution error; inspect state before retrying. A transport timeout remains ambiguous and must not be blindly retried. Disabling NR remains accepted after backend retirement failure; resetSucceeded reports retirement separately from transitionSucceeded. Configuration resetAttempted/resetSucceeded describe resource retirement, which may preserve a healthy backend; explicit nr_reset still requests full backend teardown. Control and inspect Community Shaders VR render-scale stress iterations, DLSS Neural Rendering, Actor NR masking, and foveated-center tuning. nr_memory_recovery reports session-only memory recovery and automatic buffer conservation (entry at 80% projected budget or 1 GiB headroom, exit after 5 seconds at or below 75% with 1.5 GiB headroom); optional durationMilliseconds from 0 to 30000 injects bounded recoverable pressure, with zero clearing injection. Add conservationOnly=true to elevate usage to at least 81% for testing reclamation without intentionally forcing suspension; actual high pressure and projected allocations can still suspend NR. Alternatively, simulateDlssWarning=true injects one DLSS budget warning through the production recovery notification path; requested NR and a healthy backend are required, and durationMilliseconds must be omitted. DLSS budget warnings retain valid DLSS output and request NR recovery only while NR is requested. Pressure temporarily uses the normal baseline and releases every native feature and NR texture with both-API completion proof while retaining a healthy initialized backend. Fresh shared-budget samples can trigger cold eviction when retained backend memory leaves insufficient headroom; idle and recovery retention also expire. Warm and cold startup demands are learned independently, and switching startup kind preserves the recovery cooldown. nr_status exposes renderer.memoryRetirement with backendRetained, successful warmRetirements, coldEvictions, retiredAtMilliseconds, lastReason and retention limits. These transition counters do not measure physical VRAM relief. Recovery resumes after consecutive fresh budget samples with fresh history. Recovery cooldown is measured from completed resource retirement: initially 5 seconds, then 15, 30 and at most 60 seconds after repeated failures. Rebuilding requires 3 seconds of consecutive fresh headroom, which may overlap cooldown, followed by 10 seconds of successful active probation. Retry backoff resets only after 30 seconds of continuously successful active NR; menus and observation gaps do not count. Failed rebuild demand is retained across ordinary resets, while an ordinary reset clears simulated pressure. Device loss and unsafe teardown retain quarantine. Saved NR preferences are unchanged. nr_status exposes renderer.memoryConservation with activation thresholds, cumulative reclamation counters and explicit unknown byte accounting. Reclaimed bytes estimate net logical capacity; physical residency and native allocations are not measured. nr_status exposes renderer.memoryRecovery with budget validity, estimated admission reserve, counters, dlssWarning for the current recovery, dlssWarnings counting accepted notifications, and separately labelled simulated samples; native allocation sizes remain unknown. nr_status exposes lifetimeDiagnostics: a bounded 64-record CPU history of native batches and retirements, armed by nr_color captureFrameEvidence. It records resource identities, ROI/history changes, native create/evaluate outcomes and read-only fence observations; the first failure freezes the window across resets and capture disable. It adds no waits or queue commands and does not establish GPU fault causation. nr_status returns the legacy NR runtime, routes, temporal admission, GPU telemetry, and frame-attributed per-eye character diagnostics. NR runtime admission is independent of Developer Mode and Streamline logging: compatible user-supplied runtimes with a readable version of 310.8 or newer are admitted; SHA-256 identifies the file without imposing an allowlist. SDK initialization and feature discovery are not attempted. The admitted provider owns feature dispatch, and parameter allocation and destruction use the same retained provider or verified NVIDIA DriverStore core. Explicit provider-reported driver update requirements fail closed. Actor diagnostics count authored face, skin, hair, armour and weapon pixels across the active low-resolution eye input, report visible/rejected evaluation pixels and exact frozen/current depth coordinates, and retain frame-keyed preparation history for asynchronous Feature 18 attribution. lastFeature18GpuSample takes expected physical calls from the same completed sample's frozen execution, not output ownership. physicalPlanAvailable and physicalPlanSource distinguish captured attribution from unavailable_capture_evidence_required; submissionId and generation are decimal strings or null. Expected physical counts/masks and missing/unexpected physical masks are null without matching plan evidence. Missing evidence never infers native counts from preparation; logical coverage remains a legacy frame-only diagnostic. physicalScopeMatchesExecution is the native-plan check; physicalScopeMatchesPreparation is its compatibility alias. Same-frame category/depth capture is idempotent. Temporal history resets retain only current-frame authoring admissions and immutable category/depth source; stale admissions and prepared masks expire. Full resource invalidation still expires both authoring decisions and captured source. characterRendering.runtime.lastPreparationFailure preserves the failing frame, source frame, capture frame, generation, slot, category masks and reason after recovery. Feature 18 bypasses current CPU-selection or completed GPU-category-superset empty proofs bound to source, capture, policy and prepared contents; pending, stale or failed bounds never prove empty. Diagnostic forced-zero is identified separately. Delayed diagnostic coverage never suppresses current-frame evaluation. Empty transactions retain native resources without initialization or keepalive evaluation and reset history on successful re-entry. Diagnostic coverage measurement runs only on policy changes or a fixed cadence. experimentalGpuMaskSupport is a DevBench-only session experiment, default false, and selects the current GPU support mask dispatcher; false retains the reference rectangle dispatcher for matched qualification. GPU mask work consumes current category-superset bounds without waiting for CPU readiness, retains exact depth/distance and sampling tests, and clears departed quantized selection tiles once. Small and completed dense cases retain the reference dispatcher. Actor ROI planning uses current CPU animated-material bounds, conservative fallbacks, immediate growth and delayed shrink, with no GPU reduction or readback. maskRoiStatus describes CPU bounds, while cropDecision and cropQualificationKey identify the inference-domain decision. characterCropMode is 0 calibrated (session), 1 cropped (default) or 2 uncropped. All choices retain the same Actor output mask and A/C route. Cropped uses the stable enclosure without a cost profile and expands for coverage safety. Calibrated is an optional comparison using full input until matching session-only quality and whole-frame cost evidence is admitted through nr_crop_calibrate. No profile is implied by pixel area. experimentalCurrentContext is a DevBench-only session experiment, default false. Only authored single-region character NR in reduced_resolution may replace retained motion headroom with current proven support plus the existing spatial padding. Current padded contexts below 128 pixels in either dimension retain the original envelope; this is a conservative experiment qualification bound, not a guarantee against device removal. A/B, debug masks and uncertain bounds retain baseline behavior. Allocation capacity and C reset-every-evaluation remain unchanged. Captured roi.contextPolicy identifies actual application; temporalEnvelope retains the baseline bounds. No quality or performance benefit is qualified. All character policy, projected observations, actor admissions, camera matrices and depth constants latch by source frame for source capture and both eyes; effectiveCategoryMask and effectiveCategoryStrengths report the prepared policy. Edits take effect with the next source frame; uncertain coverage retains a conservative enclosure and diagnostics report the current single-ROI decision. Feature 18 always uses its working automatic-mask invocation; with characterEnabled=true, characterVisualIsolationEnabled=true unions the current per-eye projected selected actor-material eligibility bounds into one private Feature 18 compute subrect; current projected geometry supplies the required enclosure without waiting for GPU bounds. It composites the partial output over normal DLSS through CSX's exact per-eye R8_UNORM 0..1 selection mask. Feature 18 color, depth-guide, motion-vector, provider-output, and late-overlay work are restricted to that rectangle. The Upscaled-Center baseline composite still covers the existing center so normal DLSS fills pixels outside the exact mask. characterProviderBlending=false (default) applies strengths in the CSX compositor. true selects NR provider blending through UIAlpha with the same actor/material mask, strengths and edge controls; CSX keeps exact zero-mask ownership without multiplying strength twice. This works at the common A/C evaluation boundary and adds an ROI-sized alpha pass, not an inference saving. Backbuffer uses the prepared model colour input. Switching changes native resource identity and uses bounded retirement; provider errors retain the baseline and existing NR failure latch. characterRendering.settings.providerBlending reports the preference; visualMasking.status, mechanism and scope describe that configured policy and do not prove current execution. renderer.providerBlending and feature18ProviderBlending identify the last requested invocation, not a success guarantee. Native replay capture does not support this extra input. Character isolation forces the Upscaled Center route to staged output so normal DLSS remains available without an extra baseline copy; final-LDR and submit routes already preserve a separate baseline. Full resolution and Foveated always use Final LDR before UI, including with Render Scale disabled; Renderscale NR remains before DLSS. nr_configure insertionPoint is an optional assertion of that fixed placement and rejects conflicts before mutation. nr_configure strictly accepts one or more NR or character controls through the in-game reset/history contract; useAutoMask=false is rejected. nr_status, nr_configure, nr_cycle_modes and nr_reset return explicit ok results; transition failure is never reported as success. Mode or FOV-routing switches retain a healthy backend and its compatible resources; history is invalidated and evaluation is blocked for the transition frame. Resource-key changes still retire incompatible slots through bounded GPU waits. Master changes and routing switches with a failed backend retain full retirement. resetAttempted identifies full backend retirement, independently of historyResetRequested. Debug-view-only changes are applied without a history reset. nr_cycle_modes preserves the VR-only four-lane stereo implementation cycle; use nr_configure mode=full_resolution or mode=reduced_resolution to select either mono route. foveation_configure disableOuterFeather is saved and defaults false. True removes the outer fade and shared FOV NR feather support while keeping the centre-to-TAA transition inside the hard boundary. It remains active outside debug mode; calibration, automatic scaling, preview and shared-view checks support both states. fovOnlyOuterFeather remembers the configured fade and inherited inner TAA blend; final-LDR NR feather remains separate when the outer fade is enabled. No performance gain is implied. FOV preview reports approximate combined mask area saved against the full CSX eye image; 80-percent opaque amber diagonal stripes mark each eye's own missing coverage by default, with solid outer outlines and no feather band. Shared-view gaps are checked automatically in binocularCoverage, excluding monocular directions; identical masks are not required. Calibration verifies full-strength coverage of the saved outer reference before changing settings. Session-only maskBinocularGapVisualization only changes the diagnostic overlay without resetting history. foveation_configure calibrateMasks captures each eye's full-strength outer fit and uses headset nasal visibility bounds to complete that eye independently; it jointly minimizes size, horizontal expansion and offsets, preserves outer feather support, and requires recalibration of legacy references; automaticMaskScaling (50..130 percent) refits from that saved reference and updates existing controls. foveation_configure atomically applies validated foveation controls on the main thread. nr_readiness reports nr_memory_recovery_pending while requested NR is recovering, and nr_backend_faulted for a latched or quarantined requested backend. Disabled or unavailable NR does not add these blockers. nr_readiness is a read-only, versioned prepared-NR-scene quiescence check; it reports loading, compilation, target publication, device, resource-transition and scaled-profile/fidelity gates with reasons and full telemetry. A native controller may be settled in Idle or Active; loading and resource-transition gates remain mandatory. It does not qualify presentation or replace render-scale release qualification. Existing render-scale mutations require Skyrim VR and developer mode; apply additionally requires an active stress capture.",
  "outputSchema":{"description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged.","type":"object","properties":{"foveation":{"type":"object","properties":{"binocularCoverage":{"type":"object","description":"Automatic configured shared-view coverage check, independent of the visualization overlay. Unknown checks have hasGap=null. Monocular directions do not require matching masks.","properties":{"available":{"type":"boolean"},"hasGap":{"type":["boolean","null"]},"checkedVertices":{"type":"array","items":{"type":"integer","minimum":0},"minItems":2,"maxItems":2},"uncoveredVertices":{"type":"array","items":{"type":"integer","minimum":0},"minItems":2,"maxItems":2},"scope":{"const":"shared_viewing_directions"},"requiresIdenticalMasks":{"const":false},"automatic":{"const":true}}},"settings":{"type":"object","properties":{"fovOnlyOuterFeather":{"type":"number","minimum":0,"maximum":0.1,"description":"Saved FOV-only outer fade; plan reports normal and effective reconstruction support separately."},"disableOuterFeather":{"type":"boolean"},"effectiveOuterFeather":{"type":"number","minimum":0,"maximum":0.1,"description":"Zero when the saved disableOuterFeather preference is enabled."}}},"calibration":{"type":"object","description":"Saved outer-edge reference and current scaling preference. Reference availability does not certify current headset fit or runtime execution.","properties":{"referenceAvailable":{"type":"boolean"},"automaticMaskScaling":{"type":"number","minimum":25,"maximum":100},"referencePeripheryTaa":{"type":"boolean"},"referenceOuterScale":{"type":"number"},"referenceHorizontalScale":{"type":"number"},"referenceCenters":{"type":"array","minItems":4,"maxItems":4,"items":{"type":"number"}},"leftToRightProjection":{"type":"array","minItems":9,"maxItems":9,"items":{"type":"number"}},"method":{"const":"bounded_outer_contour_fit"},"minimumPercent":{"const":70},"maximumPercent":{"const":130}}},"visualization":{"type":"object","description":"Both eyes must cover shared viewing directions; monocular edges use their own mask. The per-eye area metric counts each eye's combined centre, TAA and feather support once within the full CSX eye image, independently of headset visibility and the amber striped stereo warning.","properties":{"areaReference":{"const":"full_csx_eye_image"},"approximate":{"const":true},"includesFeather":{"const":true},"sharedViewRequiresBothEyes":{"const":true},"areaSavedPercent":{"type":"array","minItems":2,"maxItems":2,"items":{"type":"number","minimum":0,"maximum":100},"description":"Left then right approximate percentage of full CSX FOV outside the combined mask; zero at full coverage. Not measured performance savings."},"colors":{"type":"object","additionalProperties":{"type":"string"}}}}}},"neuralRendering":{"type":"object","properties":{"runtime":{"type":"object","properties":{"runtimeBundled":{"const":false},"userRuntimeNotice":{"type":"string"},"driverRequirements":{"type":"object","properties":{"needsUpdate":{"type":["boolean","null"]},"minimumMajor":{"type":["integer","null"]},"minimumMinor":{"type":["integer","null"]},"updateQuery":{"type":["integer","null"]},"majorQuery":{"type":["integer","null"]},"minorQuery":{"type":["integer","null"]}}},"identityClassification":{"enum":["unknown","pinned_reference_match","no_reference_match"],"description":"Artifact digest classification; independent of version admission, signature and GPU support."},"publisherTrustEstablished":{"const":false,"description":"Legacy signer-trust field: Authenticode is not checked for the user provider."},"providerIdentity":{"type":"object","description":"Cold-probe evidence from the locked file, independent of admission. A mismatch does not prove modification. An exact reference match does not prove GPU support or installation source. Initialization evidence survives failed admission and rollback; the next probe or successful explicit shutdown clears it. Identity, driver requirements and route share renderer lifecycle ownership.","properties":{"exactReleaseMatch":{"enum":["unknown","pinned_reference_match","no_reference_match"]},"evidence":{"enum":["none","locked_file_sha256"]},"signatureStatus":{"const":"not_checked"},"installationOrigin":{"const":"unverified"},"referenceSha256":{"type":"string"},"referencePackage":{"type":"string"},"referenceSource":{"type":"string"},"nativeAbiEvidence":{"enum":["untested","legacy_initialization_failed","legacy_initialized"],"description":"Legacy loader/initializer attempt, independent of later feature creation and GPU support. Failure can occur before the native entry point. Untested means no attempt."},"loadedFileIdentity":{"enum":["unverified","verified_at_initialization"]}}},"api":{"const":"NGX_D3D12_DIRECT_PROVIDER","description":"Legacy provider initialization without SDK discovery."},"sdkDiscoveryDetail":{"type":"string","description":"Reports that SDK discovery was not attempted; initialization uses the legacy provider route."},"driverSupport":{"type":"object","description":"Rendering-adapter driver detection before NGX initialization; versions use major * 100 + minor. Unknown detection does not reject NR.","properties":{"installedRelease":{"type":["integer","null"]},"minimumRelease":{"type":"integer"},"needsUpdate":{"type":["boolean","null"]},"queryResult":{"type":"integer"},"message":{"type":"string"}}}}},"networkSelection":{"type":"object","description":"Requested and effective native creation hints; does not identify the internal model selected by native preset 0.","properties":{"supported":{"type":"boolean"},"requested":{"type":"integer","minimum":0,"maximum":2},"effectivePreset":{"type":"integer","minimum":0,"maximum":2},"featurePresets":{"type":"array","minItems":4,"maxItems":4,"items":{"type":["integer","null"],"minimum":0,"maximum":2},"description":"Creation hints in logical feature slot order; null means no valid configured resident feature."},"scope":{"const":"native_creation_preset_not_provider_internal_model"}}},"tuningLimits":{"type":"object","description":"Inclusive maxima for the requested network and detected DLL; minimum is zero. Legacy on 310.9 uses the 310.8 ranges. Default and Newer retain the DLL ranges. Probed metadata takes precedence over cached installed metadata.","properties":{"intensity":{"type":"number","enum":[1,2]},"localToneStrength":{"const":2},"localStructureStrength":{"type":"number","enum":[1,2]},"skinStructureStrength":{"type":"number","enum":[1,2]}}},"apiVersion":{"const":12},"prewarmConfiguration":{"type":"object","description":"Configured prewarm eligibility, independent of logging and current menu opportunity. settings.prewarmEnabled retains the saved preference; renderer.prewarm reports actual progress.","properties":{"supported":{"type":"boolean"},"enabled":{"type":"boolean","description":"Saved preference is on and configuration is supported; does not imply prewarming is running."},"reason":{"type":"string"}}},"settings":{"type":"object","properties":{"faceDetailProtectionPercent":{"type":"integer","minimum":0,"maximum":100,"description":"Saved requested face-detail protection strength; active redistribution requires eligible scene NR and current source-matched NPC heads within 1 metre of the camera or stereo eye midpoint. Strength fades over 0.75 to 1 metre; distant heads skip projection and face mapping."},"parallelEyes":{"type":"boolean","default":false,"description":"VR only: overlap a warmed stereo pair on independent queues. Retains image settings. A parallel failure latches serial execution across resets until process restart. First native creation and non-stereo routes remain serial."},"prewarmEnabled":{"type":"boolean"}}},"renderer":{"type":"object","properties":{"prewarm":{"type":"object","description":"Optional VR native-only preparation, unused lease, exact adoption, cumulative stage cost and submission state. Provider allocation size is unknown. Native lifecycle counters include lazy calls.","properties":{"generation":{"type":"integer","minimum":0},"selectedSlotMask":{"type":"integer","minimum":0},"preparedSlotMask":{"type":"integer","minimum":0},"unusedSlotMask":{"type":"integer","minimum":0},"adoptedSlotMask":{"type":"integer","minimum":0},"missedSlotMask":{"type":"integer","minimum":0},"leaseExpiresAtMs":{"type":"integer","minimum":0},"stages":{"type":"integer","minimum":0},"totalStageCpuMicroseconds":{"type":"integer","minimum":0},"stageCpuMicroseconds":{"type":"array","description":"Cumulative CPU microseconds for backend, left model, right model; attempts counted even when unsuccessful.","items":{"type":"integer","minimum":0},"minItems":3,"maxItems":3},"nativeCreateCalls":{"type":"integer","minimum":0},"nativeReleaseCalls":{"type":"integer","minimum":0},"reservedBytes":{"type":"integer","minimum":0},"fenceIssued":{"type":"integer","minimum":0},"creationInputWidth":{"type":"integer","minimum":0},"creationInputHeight":{"type":"integer","minimum":0},"creationOutputWidth":{"type":"integer","minimum":0},"creationOutputHeight":{"type":"integer","minimum":0},"stage":{"type":"string"},"reason":{"type":"string"},"providerAllocationBytes":{"type":"null"},"fenceCompleted":{"type":["integer","null"],"minimum":0},"deviceRemoved":{"type":"boolean"}}},"parallelEyesAvailable":{"type":"boolean"},"parallelEyesDisabled":{"type":"boolean"},"parallelEyesLastSubmission":{"type":"boolean","description":"Actual scheduling of the last submitted NR pair; false also covers warmup and single-eye work."},"shaderGenerationApplied":{"type":"integer","minimum":0},"shaderGenerationRequested":{"type":"integer","minimum":0},"memoryConservation":{"type":"object","description":"Reclaims optional buffers using the same bounded reserve as allocation admission, with absolute headroom hysteresis.","properties":{"active":{"type":"boolean"},"entries":{"type":"integer","minimum":0},"exits":{"type":"integer","minimum":0},"stableHeadroomMilliseconds":{"type":"integer","minimum":0},"retiredSlots":{"type":"integer","minimum":0},"trimmedColorBuffers":{"type":"integer","minimum":0},"reclaimedLogicalBytes":{"type":["integer","null"],"minimum":0,"description":"Cumulative estimated net logical texture capacity reclaimed; null if any retired texture size was unknown. Excludes native allocations and physical residency."},"reclaimedLogicalBytesKnown":{"type":"boolean"},"physicalResidencyMeasured":{"const":false},"byteScope":{"type":"string"},"qualityChanged":{"const":false},"enterReserveMarginBytes":{"type":"integer","minimum":0},"exitReserveMarginBytes":{"type":"integer","minimum":0}},"required":["active","entries","exits","stableHeadroomMilliseconds","retiredSlots","trimmedColorBuffers","reclaimedLogicalBytes","reclaimedLogicalBytesKnown","physicalResidencyMeasured","byteScope","qualityChanged","enterReserveMarginBytes","exitReserveMarginBytes"]},"nativeStartup":{"type":"object","description":"Private NR startup preserves the complete render-scale stereo transaction. One native eye is evaluated per frame, completion is polled, and baseline rendering continues until the intended pair is ready. Estimates use creation capacity, not actor crop area. DXGI growth is process-wide and includes uncertainty. Lifecycle-only aggregate NGX growth and requested scratch size can raise conservative estimates, never lower the cold floor or add resident bytes twice. Missing statistics retain process-based admission; exact per-eye residency is unavailable.","properties":{"pending":{"type":"boolean"},"slot":{"type":["integer","null"],"minimum":0},"stage":{"type":"string","enum":["idle","creation","initial_evaluation"]},"readySlotMask":{"type":"integer","minimum":0},"reservedBytes":{"type":"integer","minimum":0},"exactNativeAllocationBytes":{"type":"null"},"estimates":{"type":"array","items":{"type":"object","properties":{"slot":{"type":"integer","minimum":0},"runtimeVersion":{"type":"integer","minimum":0},"network":{"type":"integer","minimum":0},"inputWidth":{"type":"integer","minimum":0},"inputHeight":{"type":"integer","minimum":0},"outputWidth":{"type":"integer","minimum":0},"outputHeight":{"type":"integer","minimum":0},"colorWidth":{"type":"integer","minimum":0},"colorHeight":{"type":"integer","minimum":0},"colorFormat":{"type":"integer","minimum":0},"outputFormat":{"type":"integer","minimum":0},"motionFormat":{"type":"integer","minimum":0},"estimatedBytes":{"type":"integer","minimum":0},"upscaling":{"type":"boolean"},"providerBlending":{"type":"boolean"},"controlMask":{"type":"boolean"},"observedProcessGrowthBytes":{"type":["integer","null"],"minimum":0,"description":"Peak process-wide growth during native creation and/or initial evaluation. Null until observed; never exact NR allocation bytes."},"observedProviderGrowthBytes":{"type":["integer","null"],"minimum":0,"description":"Aggregate provider growth across matching lifecycle boundaries, not exact per-eye residency. Null when unavailable."},"scratchRequestedBytes":{"type":["integer","null"],"minimum":0,"description":"Requested per-feature scratch buffer size; excludes alignment and residency. Null until observed."},"calibrated":{"type":"boolean","description":"Three complete stable startups calibrated this exact creation configuration; provider totals plus externally owned scratch are compared with overlapping process growth."}}}}}},"memoryRecovery":{"type":"object","description":"Session recovery for recoverable pressure. Rebuilding is followed by ten seconds of successful active probation. Admission keeps pending allocations separate from learned application-wide recovery demand; neither is a measurement of native NGX bytes. Device loss remains quarantined.","properties":{"phase":{"type":"string","enum":["ready","retiring","waiting_for_headroom","rebuilding","probation"]},"budgetValid":{"type":"boolean"},"budgetResult":{"type":"integer"},"sampleSimulated":{"type":"boolean"},"nativeAllocationBytes":{"type":"null","description":"Native NGX allocation bytes are unavailable."},"budgetBytes":{"type":"integer","minimum":0},"usageBytes":{"type":"integer","minimum":0},"headroomBytes":{"type":"integer","minimum":0},"estimatedAdditionalBytes":{"type":"integer","minimum":0,"description":"Upcoming texture allocations plus configuration-specific conservative native demand, including stereo and replacement overlap. Process-memory observations are uncertain and do not measure exact NR bytes."},"nativeFeatureReserveBytes":{"type":"null","description":"No fixed allowance: native demand depends on the final creation configuration."},"suspensions":{"type":"integer","minimum":0},"retirements":{"type":"integer","minimum":0},"resumes":{"type":"integer","minimum":0},"outOfMemoryFailures":{"type":"integer","minimum":0},"bypasses":{"type":"integer","minimum":0},"sampledAtMilliseconds":{"type":"integer","minimum":0},"retryAfterMilliseconds":{"type":"integer","minimum":0},"retryLevel":{"type":"integer","minimum":0},"pendingAllocationBytes":{"type":"integer","minimum":0,"description":"Other owners' outstanding allocation reservations; kept separate from reported process usage and learned NR demand."},"admissionDemandBytes":{"type":"integer","minimum":0,"description":"Current NR admission estimate. Waiting uses the greater of upcoming allocations and learned recovery demand; resident allocations are not reserved again."},"observedRecoveryDemandBytes":{"type":"integer","minimum":0,"description":"Conservative application-wide demand learned around unsuccessful rebuilding. Scene uploads can contribute; this is not native allocation attribution."},"rapidRelapses":{"type":"integer","minimum":0,"description":"Recoveries suspended again within the bounded startup observation interval."},"rebuildAttempts":{"type":"integer","minimum":0,"description":"Recovery attempts admitted after completed retirement and sustained headroom."},"demandProbes":{"type":"integer","minimum":0,"description":"Bounded relaxations of uncertain recovery demand after a long waiting interval."},"headroomHealthyMilliseconds":{"type":"integer","minimum":0,"description":"Last continuously observed fresh headroom interval, excluding gaps and repeated cached-sample time."},"activeHealthyMilliseconds":{"type":"integer","minimum":0,"description":"Last continuously observed interval with complete successful NR transactions and fresh budget samples."},"minimumOffMilliseconds":{"type":"integer","minimum":0,"description":"Minimum cooldown measured from successful resource retirement."},"stableHeadroomMilliseconds":{"type":"integer","minimum":0,"description":"Required fresh headroom observation interval; it may overlap cooldown."},"probationMilliseconds":{"type":"integer","minimum":0,"description":"Successful active observation required to complete rebuilding probation."},"retryResetActiveMilliseconds":{"type":"integer","minimum":0,"description":"Continuous successful active NR observation required to clear retry backoff."},"dlssWarnings":{"type":"integer","minimum":0,"description":"Accepted DLSS budget-warning notifications."},"failedAdmissionBarrier":{"type":"boolean","description":"A rapid failed rebuild still requires materially better admission capacity or a bounded uncertainty probe."},"dlssWarning":{"type":"boolean","description":"A DLSS memory warning remains active until recovery probation completes."},"startupKind":{"type":"string","enum":["cold","warm"],"description":"Selected startup demand profile; warm and cold observations are retained independently."},"reserveBytes":{"type":"integer","minimum":0,"description":"Five percent of current DXGI budget, bounded to 512-1536 MiB."},"allocationCapacityBytes":{"type":"integer","minimum":0,"description":"Current headroom after the reserve and other owners pending allocations; no credit for future releases."}},"required":["phase","budgetValid","budgetResult","sampleSimulated","nativeAllocationBytes","budgetBytes","usageBytes","headroomBytes","estimatedAdditionalBytes","nativeFeatureReserveBytes","suspensions","retirements","resumes","outOfMemoryFailures","bypasses","sampledAtMilliseconds","retryAfterMilliseconds","retryLevel","pendingAllocationBytes","admissionDemandBytes","observedRecoveryDemandBytes","rapidRelapses","rebuildAttempts","demandProbes","headroomHealthyMilliseconds","activeHealthyMilliseconds","minimumOffMilliseconds","stableHeadroomMilliseconds","probationMilliseconds","retryResetActiveMilliseconds","dlssWarnings","failedAdmissionBarrier","dlssWarning","startupKind","reserveBytes","allocationCapacityBytes"]},"stallRecovery":{"type":"object","additionalProperties":false,"description":"Failure-only transient backpressure recovery. Attempts persist across safe resets; pending work is polled only while NR is latched. No automatic recovery for device removal, unsafe drains or other error classes.","properties":{"pending":{"type":"boolean"},"attempts":{"type":"integer","minimum":0,"maximum":3},"maximumAttempts":{"const":3},"pollIntervalMilliseconds":{"const":500},"cooldownMilliseconds":{"type":"integer","enum":[0,10000,20000,30000],"description":"Cooldown for the next automatic attempt; zero means the session retry allowance is exhausted."},"maximumWaitMilliseconds":{"const":60000},"failedAtMilliseconds":{"type":"integer","minimum":0},"lastPollAtMilliseconds":{"type":"integer","minimum":0},"issuedFence":{"type":"integer","minimum":0},"completedFence":{"type":["integer","null"],"minimum":0},"completionKnown":{"type":"boolean"}},"required":["pending","attempts","maximumAttempts","pollIntervalMilliseconds","cooldownMilliseconds","maximumWaitMilliseconds","failedAtMilliseconds","lastPollAtMilliseconds","issuedFence","completedFence","completionKnown"]},"memoryRetirement":{"type":"object","properties":{"backendRetained":{"type":"boolean","description":"Native features and NR textures are retired; a healthy initialized backend remains resident."},"warmRetirements":{"type":"integer","minimum":0},"coldEvictions":{"type":"integer","minimum":0},"retiredAtMilliseconds":{"type":"integer","minimum":0},"lastReason":{"type":"string","enum":["none","resources_released","insufficient_headroom","idle_timeout"]},"blockedWindowMilliseconds":{"type":"integer","minimum":0},"idleRetentionMilliseconds":{"type":"integer","minimum":0},"recoveryRetentionMilliseconds":{"type":"integer","minimum":0}},"required":["backendRetained","warmRetirements","coldEvictions","retiredAtMilliseconds","lastReason","blockedWindowMilliseconds","idleRetentionMilliseconds","recoveryRetentionMilliseconds"]}}},"renderScalePrerequisite":{"type":"object","properties":{"required":{"type":"boolean"},"available":{"type":"boolean"},"locked":{"type":"boolean","description":"Enabled Renderscale NR blocks incompatible upscaling profile selections until NR is disabled or another mode is chosen."}}},"fovPrerequisite":{"type":"object","properties":{"required":{"type":"boolean"},"available":{"type":"boolean"},"reason":{"type":"string"}},"description":"FOV-dependent NR requires active supported foveation with partial centre-only profile coverage; reduced-route allocation alone does not satisfy this prerequisite."},"runtimeSupport":{"type":"object","description":"A/C and Actor NR single ROI support SE/AE/VR; foveated rendering, FOV restriction and stereo implementation controls are VR-only. Reduced resolution requires NVIDIA DLSS. Unsupported enabled configurations are rejected before mutation.","properties":{"nvidiaGpu":{"type":"boolean","description":"The active rendering device is NVIDIA; required for every NR mode."},"fullResolution":{"type":"boolean"},"foveated":{"type":"boolean"},"reducedResolution":{"type":"boolean"},"character":{"type":"boolean"},"stereoSubmission":{"type":"boolean"},"requestedConfiguration":{"type":"boolean"},"reason":{"type":"string"}}},"modelResolution":{"type":"object","description":"Requested and configured NR model percentages remain the user's restoration target. effectivePercent is the last renderer policy percentage, including optional pressure relief; it is not proof of committed output. lastRequest records its frame, attempted source/model dimensions, outputCommitted and committedPercent (null when no NR output was committed). Failed or stale requests never imply current successful scaling.","properties":{"requestedPercent":{"type":"integer","minimum":30,"maximum":100},"configuredPercent":{"type":"integer","minimum":30,"maximum":100},"lastRequest":{"type":"object","properties":{"frame":{"type":"integer"},"percent":{"type":"integer","minimum":30,"maximum":100},"sharedInputs":{"type":"boolean","description":"True after eligible raw colour, depth and motion inputs were prepared directly into admitted interop textures, including actors and packed crops. Actor masks retain private selection/protection and current source coverage guards. Active colour processing and compact recovery retain staged preparation."},"selectedOutput":{"type":"boolean","description":"True only after the entire evaluated batch completed fused residual reconstruction and source-space selection into private C outputs for this request frame. False for failed requests and native C without a model-resolution boundary; inspect frame and outputCommitted."},"source":{"type":"object"},"model":{"type":"object"},"packedCrops":{"type":"object","description":"Attempted per-eye source-to-atlas mapping; appearance can differ. Consult frame and outputCommitted; cached slots do not prove current use.","properties":{"active":{"type":"boolean"},"cropCount":{"type":"integer","minimum":0,"maximum":4},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0},"unpackedWidth":{"type":"integer","minimum":0},"unpackedHeight":{"type":"integer","minimum":0},"tiles":{"type":"array","maxItems":4,"items":{"type":"object","properties":{"source":{"type":"object","properties":{"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0}},"required":["x","y","width","height"]},"model":{"type":"object","properties":{"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0}},"required":["x","y","width","height"]},"atlas":{"type":"object","properties":{"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0}},"required":["x","y","width","height"]}}}}}},"outputCommitted":{"type":"boolean"},"committedPercent":{"type":["integer","null"],"minimum":30,"maximum":100}}},"pressureResolutionEnabled":{"type":"boolean","description":"Whether temporary resolution relief was enabled for the last renderer policy update; settings.pressureResolutionEnabled is the requested preference."},"effectivePercent":{"type":"integer","minimum":30,"maximum":100,"description":"Last renderer policy percentage after optional pressure relief, never a committed-output guarantee."}}},"requestedConfiguration":{"type":"object"},"requestedConfigurationFingerprint":{"type":"string"},"sourceTransport":{"type":"object","description":"Schema version 4 adds the latest renderer request fused-selection completion flag. Allocation accounting plus explicitly requested nonblocking current-mask packed-coverage inspection; current GPU validation prevents asynchronous layout proposals from committing incomplete coverage. Read-only unique input/private-output allocation, private colour/model-resolution texture bytes and retained-lease accounting. Logical texture bytes exclude physical driver/native residency; nativeAllocationBytes is unavailable. Active/cached/native slot masks are distinct. Rejection keys survive mode, frame and target-FPS edits; explicit nr_reset clears them only after both-API retirement. No speculative prewarm. Recoverable NR memory pressure retries only after safe retirement and stable budget headroom.","properties":{"schemaVersion":{"const":4},"lastModelOutputSelected":{"type":"boolean","description":"The latest renderer request completed fused private model reconstruction and selection; consult frame-attributed modelResolution.lastRequest rather than requested settings."},"packedCropAdmission":{"type":"array","maxItems":4,"description":"Last CPU atlas decision per logical feature slot, with evaluation/source frames and generation. Available even when no atlas is admitted; does not prove GPU coverage or output commit.","items":{"type":"object","properties":{"featureSlot":{"type":"integer","minimum":0,"maximum":3},"frame":{"type":["integer","null"]},"sourceWorldFrame":{"type":["integer","null"]},"generation":{"type":"integer"},"stage":{"type":"string","enum":["source_planning","model_projection","atlas_layout","area_admission","provider_compatibility","admitted"]},"reason":{"type":"string"},"sourcePlanning":{"type":"object","properties":{"contextPixels":{"type":"integer","minimum":0},"samplingGuardPixels":{"type":"integer","minimum":0},"alignmentPixels":{"type":"integer","minimum":1}}},"baselineSourcePixels":{"type":"integer","minimum":0},"layoutBaselineModelPixels":{"type":["integer","null"]},"effectiveBaselineModelPixels":{"type":["integer","null"]},"candidateModelPixels":{"type":["integer","null"]},"candidateWidth":{"type":["integer","null"]},"candidateHeight":{"type":["integer","null"]},"minimumAreaSavingPercent":{"const":25},"minimumAtlasSidePixels":{"type":"integer","minimum":1},"scope":{"const":"cpu_atlas_admission_not_gpu_coverage_or_committed_output"}}}},"packedCoverageGuard":{"type":"object","description":"Last reconstruction batch coverage guard. Inspect repeatedly to obtain a completed asynchronous GPU sample; null means unmeasured. Sampling occurs only after an explicit DevBench request, on the render thread.","properties":{"lastBatchGuarded":{"type":"boolean"},"lastBatchFrame":{"type":["integer","null"]},"completedSampleFrame":{"type":["integer","null"]},"wholeBatchFallback":{"type":["boolean","null"],"description":"Coverage miss retains both eyes in VR or the single flat eye; null before a completed sample."},"inspectionPending":{"type":"boolean"},"inspectionResult":{"type":"integer"},"scope":{"type":"string"},"sampling":{"type":"string"}}},"modelResolutionPrivateLogicalBytes":{"type":"integer","minimum":0,"description":"Private model-resolution textures only; shared targets are already counted in transport bytes. Caller-owned Selected destinations are excluded. Consult logicalBytesKnown."},"slots":{"type":"array","items":{"type":"object","properties":{"modelResolutionPrivateLogicalBytes":{"type":["integer","null"],"minimum":0},"packedCrops":{"type":"object","description":"Attempted per-eye source-to-atlas mapping; appearance can differ. Consult frame and outputCommitted; cached slots do not prove current use.","properties":{"active":{"type":"boolean"},"cropCount":{"type":"integer","minimum":0,"maximum":4},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0},"unpackedWidth":{"type":"integer","minimum":0},"unpackedHeight":{"type":"integer","minimum":0},"tiles":{"type":"array","maxItems":4,"items":{"type":"object","properties":{"source":{"type":"object","properties":{"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0}},"required":["x","y","width","height"]},"model":{"type":"object","properties":{"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0}},"required":["x","y","width","height"]},"atlas":{"type":"object","properties":{"x":{"type":"integer","minimum":0},"y":{"type":"integer","minimum":0},"width":{"type":"integer","minimum":0},"height":{"type":"integer","minimum":0}},"required":["x","y","width","height"]}}}}}}}}}}},"lifetimeDiagnostics":{"type":"object","description":"CPU-only opt-in native lifetime observations; 64 chronological records, overwrite count and a first-failure window retained across reset and disable. Identity and fence values are decimal strings; unavailable completed fences are null. Fence snapshots include parallelQueue, parallelFence, parallelIssued and parallelCompleted; safe completion includes both queues. Retirement frame fields identify the last renderer request.","properties":{"schemaVersion":{"const":1},"enabled":{"type":"boolean"},"frozen":{"type":"boolean"},"capacity":{"const":64},"totalRecords":{"type":"integer"},"overwrittenRecords":{"type":"integer"},"diagnosticFailures":{"type":"integer"},"records":{"type":"array","maxItems":64},"firstFailure":{"type":["object","null"]}}},"captureEvidence":{"type":"object","description":"Opt-in frozen source transactions with schema-1 executionEvidence: A/full, B/foveated and C/pre-upscale identity, capture/config epochs, exact physical regions and grids, CPU stages and delayed nonblocking D3D11/D3D12 timings, actual evaluation counts, logical bytes, mask bounds and producer outcomes. parallelEyes records actual queue selection; parallel aggregateEvaluationGpu is summed overlapping work, while wholeFeatureBatchGpuLegacy measures joined elapsed time. Per-region roi separates output-crop-local conservative guarded sampling support, exclusive output copies, dense inference context, optional retained spatial envelope and full output allocation capacity under the existing source identity."},"characterRendering":{"type":"object","properties":{"profiling":{"type":"object","properties":{"lastFeature18GpuSample":{"type":"object","properties":{"physicalPlanAvailable":{"type":"boolean"},"physicalPlanSource":{"enum":["frozen_execution","unavailable_capture_evidence_required"]},"submissionId":{"type":["string","null"]},"generation":{"type":["string","null"]},"physicalScopeMatchesExecution":{"type":"boolean"},"expectedPhysicalFeatureSlotMask":{"type":["integer","null"]},"expectedFeatureEvaluationCount":{"type":["integer","null"]},"missingExpectedPhysicalFeatureSlotMask":{"type":["integer","null"]},"unexpectedPhysicalFeatureSlotMask":{"type":["integer","null"]},"sampledScopeExpectedPhysicalSlotMask":{"type":["integer","null"]},"sampledScopeExpectedEvaluationCount":{"type":["integer","null"]}}}}},"settings":{"type":"object","properties":{"experimentalGpuMaskSupport":{"type":"boolean"},"experimentalCurrentContext":{"type":"boolean","description":"Requested session-only C context experiment; captured ROI contextPolicy reports actual application."}}},"runtime":{"type":"object","properties":{"currentSkinnedBounds":{"type":"integer","description":"Unique material meshes using current animated bone bounds in observationFrame."},"currentConservativeBounds":{"type":"integer","description":"Unique material meshes retaining world bounds, including morphing meshes and incomplete or over-budget skins."},"currentUnboundedGeometry":{"type":"integer","description":"Meshes without finite bounds; selected categories require full-eye coverage."},"currentBoundsBoneBudgetUsed":{"type":"integer","description":"Reserved bone work this observationFrame; at most 4096."},"earlyMaskBounds":{"type":"object","description":"Asynchronous 16x16 authored-category grid proposals for Multi-Crop. Nonblocking D3D11 query polling and readback track completed source frames; unavailable proposals retain geometry crops. A current-mask GPU coverage guard validates admitted packed layouts before either selected eye is consumed.","properties":{"queued":{"type":"integer","minimum":0},"ringBusy":{"type":"integer","minimum":0},"polls":{"type":"integer","minimum":0},"pending":{"type":"integer","minimum":0},"ready":{"type":"integer","minimum":0},"used":{"type":"integer","minimum":0},"geometryFallbacks":{"type":"integer","minimum":0},"failures":{"type":"integer","minimum":0},"lastQueuedFrame":{"type":"integer","minimum":0},"lastUsedSourceFrame":{"type":"integer","minimum":0},"readbackBytes":{"type":"integer","minimum":0},"lastPollCpuMs":{"type":"number","minimum":0},"lastFailure":{"type":"string"},"lastFailureResult":{"type":"integer"}}},"lastPreparationFailure":{"type":["object","null"],"properties":{"sequence":{"type":"integer"},"detail":{"type":"string"},"frame":{"type":"integer"},"sourceWorldFrame":{"type":"integer"},"capturedFrame":{"type":"integer"},"generation":{"type":"integer"},"featureSlot":{"type":"integer"},"eye":{"type":"integer"},"requestedCategories":{"type":"integer"},"capturedCategories":{"type":"integer"}}},"eyes":{"type":"array","description":"One mono view on SE/AE; left and right on VR.","minItems":1,"maxItems":2,"items":{"type":"object","properties":{"effectiveCategoryMask":{"type":"integer"},"effectiveCategoryStrengths":{"type":"array","items":{"type":"number"},"minItems":5,"maxItems":5},"actorEnclosureCountsAvailable":{"type":"boolean","description":"False when fused scene selection skips actor enclosure planning; other actor and regional scene masks report measured enclosures."},"packedCropPlanning":{"type":"object","properties":{"contextPixels":{"type":"integer","minimum":0},"samplingGuardPixels":{"type":"integer","minimum":0},"alignmentPixels":{"type":"integer","minimum":1}},"description":"Exact source-planning reason, input count, padded regions after merging and retained source contexts in eye-local source output pixels. candidateExamined=false preserves not-examined state; mergedRegionCount is null. tileSourceFrame identifies a grid actually used; null means geometry proposals."},"tileCropStatus":{"type":"string","description":"async_occupied_tiles_16_gpu_guarded proposes crops from a completed category grid at most four frames old. Actual packed execution validates the exact current selection and required context on the GPU; either eye missing coverage retains base imagery for both eyes. geometry_fallback retains CPU crops."},"tileCropSourceFrame":{"type":["integer","null"],"description":"Captured frame used only for an asynchronous crop proposal; never a current mask or empty proof."},"tileCropTileSize":{"type":"integer","const":16},"tileCropOccupiedTiles":{"type":"integer","minimum":0},"tileCropRegions":{"type":"integer","minimum":0,"maximum":4},"maskRoiStatus":{"type":"string","description":"scene_full_inference_region_mask retains full inference while resolving category masks in material enclosures. scene_fused_selection skips mask dispatch and actor enclosure planning. cpu_geometry_single uses animated material enclosures for actor masks without GPU readback; cpu_proven_empty or disabled otherwise."},"maskRoiReadbackWaitMs":{"type":"number","description":"Zero: ROI planning does not wait for GPU readback."},"emptyProof":{"type":"string","enum":["none","cpu_selection","gpu_category_superset","diagnostic_zero"],"description":"NoWork proof kind bound to the prepared source/capture/policy; diagnostic forced-zero is not character visibility."},"sourceCaptureSerial":{"type":"integer","minimum":0,"description":"Identity of the immutable category capture used by this prepared eye."},"maskRoiGpuProvenEmpty":{"type":"boolean","description":"True only for a completed current category-superset empty proof, never pending or delayed diagnostic coverage."},"maskRoiCurrentFrame":{"type":"boolean","description":"True when eligibility and the exact material mask use the matching immutable source frame. Asynchronous tile proposals are separate and are validated against current selection on the GPU."},"maskRoiPlanningCpuMs":{"type":"number","description":"CPU time for crop planning from captured geometry and completed 16x16 layout proposals, with no GPU wait. Zero unless opt-in captureFrameEvidence measured this preparation."},"maskRoiReadbackFenceValue":{"type":"integer","minimum":0,"description":"Compatibility field, always zero. Asynchronous tile proposals track D3D11 query completion separately; this field is not their completion fence."}}}}}}}},"performance":{"type":"object","properties":{"parallelCommandSubmissions":{"type":"integer","minimum":0,"description":"Submissions with both queues joined and primary completion accepted; a later D3D11 wait may still fail. Serial count is commandSubmissions minus this value."},"lastFeatureParallel":{"type":["boolean","null"],"description":"Scheduling used by lastFeatureFrameId; null before a completed GPU sample."},"lastEvaluationGpuMicroseconds":{"type":"array","items":{"type":["integer","null"],"minimum":0},"description":"Per-region durations for lastFeatureFrameId. For parallel stereo, indices 0 and 1 are left and right. Unmeasured regions are null; overlapping work is not elapsed time."}}}}},"resetAttempted":{"type":"boolean","description":"Native resources required retirement. Switching between pre-DLSS reduced-resolution NR and post-DLSS full/foveated NR retires native ownership even when healthy; retirement may preserve a healthy initialized backend. Same-domain mask changes only reset history. Explicit nr_reset requests full backend teardown."},"resetSucceeded":{"type":["boolean","null"],"description":"Native resource retirement result, or null when no retirement was attempted. A healthy initialized backend may be retained. A false result does not reject disabling NR; unsafe resources remain retained."},"fovTaaDisabled":{"type":"boolean","description":"nr_configure selected the saved centre-only FOV profile because enabled NR forbids FOV + TAA."},"historyResetRequested":{"type":"boolean","description":"Temporal history was invalidated independently of backend retirement."}}},
  "inputSchema":{
    "type":"object",
    "properties":{"parallelEyes":{"type":"boolean","default":true,"description":"Request overlapping VR eye evaluation for warmed native models in A/C (including legacy B). On by default; the Debug UI setting also applies at Info logging. Mono, explicit serial submission, transport bypass and model creation stay serial. Queue failure latches serial execution for the session. Does not reset NR history."},"prewarmEnabled":{"type":"boolean","default":true,"description":"Saved preference for exact native preparation during safe VR Main/Loading menus, on by default when supported and inactive otherwise. The Debug UI setting also applies at Info logging. Supports full-view Before DLSS with automatic masks, including reduced NR resolution, peripheral compression and adaptive NR resolution when authoritative geometry and effective pressure policy are available. Actor and scene category selection and UI correction must be off. prewarmConfiguration reports configuration eligibility separately from this preference and actual renderer.prewarm progress. Does not reset active NR history."},
      "action":{"type":"string","description":"nr_status includes optional provider installation status and the full required DLL name and installation notice. NR/FOV mutations execute at a completed render-frame boundary under native ownership. Concurrent requests, unavailable context or expired unclaimed requests reject with mutationApplied=false; cancelled commands cannot run later. Claimed execution returns its actual result; transport timeouts remain ambiguous.","enum":["status","record","start","apply","stop","reset","probe_start","probe_stop","probe_record","probe_reset","nr_readiness","nr_crop_diagnostics","nr_status","nr_toggle","nr_configure","nr_cycle_modes","nr_reset","nr_memory_recovery","nr_stall_recovery","foveation_configure","foveation_cycle","nr_shader_invalidate","nr_reconstruction_compare","nr_peripheral_compare"]},
      "durationMilliseconds":{"type":"integer","minimum":0,"maximum":30000,"description":"For nr_memory_recovery only: simulate recoverable pressure for this duration; zero clears simulation. Omit to inspect state. Session-only; does not change saved NR settings or simulate device loss."},
      "conservationOnly":{"type":"boolean","const":true,"description":"For nr_memory_recovery with durationMilliseconds only: elevate pressure to at least 81% budget to exercise automatic reclamation. Actual pressure is never lowered; NR can still suspend if required allocations exceed remaining headroom. Zero duration clears injection."},
      "clear":{"type":"boolean","description":"nr_crop_diagnostics only: clear retained CPU transition evidence without resetting NR."},
      "simulateTransientStall":{"type":"boolean","const":true,"description":"For nr_stall_recovery only: inject one logical backpressure timeout on a healthy requested NR backend. Real GPU fences and safe teardown remain required; no hardware hang or device removal is injected."},
      "simulateDlssWarning":{"type":"boolean","const":true,"description":"For nr_memory_recovery only: inject one DLSS budget warning through the production notification path. Requires requested NR and a healthy backend. Cannot be combined with durationMilliseconds. Omit both to inspect state."},
      "method":{"type":"string","enum":["dlss","fsr"]},
      "enabled":{"type":"boolean"},
      "mode":{"oneOf":[{"type":"string","enum":["full_resolution","reduced_resolution"]},{"type":"integer","enum":[0,2]}],"description":"A: full_resolution (0) runs after upscaling, independently of Render Scale. C: reduced_resolution (2) runs before scaled DLSS and requires Render Scale in VR. Both inherit coverage from VR FOV. Legacy foveated/1 is accepted as an alias for A."},
      "fovOnly":{"type":"boolean","deprecated":true,"description":"Compatibility assertion for inherited shared VR FOV coverage. Must match the current derived value; change coverage through foveation_configure instead."},
      "renderscaleFov":{"type":"boolean","deprecated":true,"description":"Compatibility assertion for the same inherited VR FOV coverage as fovOnly. It cannot independently change NR or DLSS coverage."},
      "expectedBuildId":{"type":"string","description":"Exact producer Build ID; mismatches reject the operation before execution."},
      "insertionPoint":{"type":"string","enum":["upscaled_center","final_ldr_pre_ui"],"description":"Optional placement assertion: full_resolution (including legacy foveated) requires final_ldr_pre_ui; reduced_resolution requires upscaled_center. A conflicting request is rejected without changing settings."},
      "qualityMode":{"type":"integer","minimum":0,"maximum":6},
      "dlssPreset":{"type":"integer","minimum":0,"maximum":5},
      "implementation":{"type":"string","enum":["per_eye_staged_commit","stereo_batched_staged_commit","per_eye_direct_commit","stereo_batched_direct_commit"]},
      "matrixIndex":{"type":"integer","minimum":0,"maximum":3},
      "preset":{"type":"integer","minimum":0,"maximum":4,"default":4,"description":"Appearance preset: Custom, Balanced, Fabric Detail, Natural or Strong. Defaults to Strong; provider-specific tuning limits still apply."},
      "intensity":{"type":"number","minimum":0,"maximum":2,"description":"Maximum 1 for NR DLL 310.8 and 310.9; otherwise 2. See nr_status.tuningLimits."},
      "localToneStrength":{"type":"number","minimum":0,"maximum":2,"description":"Range 0..2 for both NR DLL 310.8 and 310.9."},
      "localStructureStrength":{"type":"number","minimum":0,"maximum":2,"description":"Maximum 1 for lightweight preset B; maximum 2 for legacy preset A. See nr_status.tuningLimits."},
      "skinStructureStrength":{"type":"number","minimum":0,"maximum":2,"description":"Maximum 1 for lightweight preset B; maximum 2 for legacy preset A. See nr_status.tuningLimits."},
      "style":{"type":"integer","minimum":0,"maximum":2,"description":"Appearance: 0 Standard, 1 Natural, 2 Cinematic."},
      "network":{"type":"integer","minimum":0,"maximum":2,"description":"Network choice: saved 0 and alias 2 select lightweight native preset B (2); saved 1 selects legacy native preset A (1), independently of appearance style. Explicit hints require the 310.9 runtime family; other compatible user-supplied versions use their native default. NVIDIA SDK Default is hint 0, fixed by SDK version rather than tracking driver or OTA changes. Switching clamps values without rescaling."},
      "batchedStereo":{"type":"boolean"},
      "directCommit":{"type":"boolean"},
      "optimizedStereoPath":{"type":"boolean"},
      "useAutoMask":{"type":"boolean"},
      "uiCorrection":{"type":"boolean"},
      "characterEnabled":{"type":"boolean","description":"Restrict NR to selected actors and materials, reusing the shared category strengths."},
      "characterSceneStrengthsEnabled":{"type":"boolean","description":"Default-off material strength adjustments during ordinary scene NR in A/C. Shares actor groups and material strengths with Actors only. Unselected surfaces keep scene NR; selected strength zero restores original pixels. One shared model configuration, no per-category evaluations. Actors only takes precedence."},
      "characterVisualIsolationEnabled":{"type":"boolean"},
      "experimentalCurrentContext":{"type":"boolean","description":"Session-only, default-off C single-region current-context experiment; preserves spatial padding, allocation capacity, baseline historical envelope and conservative fallback. Padded contexts below 128 pixels in either dimension leave the original ROI unchanged. A/B retain their baseline context. Actual applied policy is captured in roi.contextPolicy."},
      "experimentalGpuMaskSupport":{"type":"boolean","description":"Session-only, default-off current GPU support mask dispatcher. True enables the unqualified sparse candidate; false selects the reference rectangle dispatcher for matched tests; native ROI, context and output ownership are unchanged. Standalone toggles use normal character-settings admission."},
      "characterFaces":{"type":"boolean"},
      "characterSkin":{"type":"boolean"},
      "characterHair":{"type":"boolean"},
      "characterHumans":{"type":"boolean"},
      "characterOtherHumanoids":{"type":"boolean"},
      "characterCreatures":{"type":"boolean"},
      "characterAnimals":{"type":"boolean"},
      "characterOtherActors":{"type":"boolean"},
      "characterArmor":{"type":"boolean"},
      "characterWeapons":{"type":"boolean"},
      "characterProviderBlending":{"type":"boolean"},
      "characterPackedCrops":{"type":"boolean","default":false,"description":"Multi-Crop, off by default and exposed in the Debug UI; saved preferences also apply at Info: A/C Actors-only per-eye crop packing. Combines with parallelEyes for batched VR scheduling. Requires cropped actor evaluation. Preserves masks and independent scale; layout changes reset history. Requires at least 25% less evaluated area, otherwise retains enclosing ROI. Context changes may change appearance."},
      "characterFaceStrength":{"type":"number","minimum":0.0,"maximum":1.0},
      "characterSkinStrength":{"type":"number","minimum":0.0,"maximum":1.0},
      "characterHairStrength":{"type":"number","minimum":0.0,"maximum":1.0},
      "characterArmorStrength":{"type":"number","minimum":0.0,"maximum":1.0},
      "characterWeaponsStrength":{"type":"number","minimum":0.0,"maximum":1.0},
      "characterMaximumDistanceMeters":{"type":"number","minimum":0.0,"maximum":30.0},
      "characterAdaptiveRoiSelection":{"type":"boolean"},
      "characterFocusScale":{"type":"number","minimum":0.25,"maximum":1.0},
      "characterMinimumFacePixelSize":{"type":"integer","minimum":1,"maximum":4096},
      "characterCropMode":{"type":"integer","minimum":0,"maximum":2,"description":"0 calibrated session comparison (qualified contexts only), 1 cropped (default, no cost profile required), 2 uncropped Actor-only comparison. Exact mask and route stay unchanged."},
      "characterRoiMargin":{"type":"number","minimum":0.0,"maximum":1.0},
      "centralAreaPercent":{"type":"integer","minimum":25,"maximum":100,"default":100,"description":"Independent NR central-area linear size in A/C, using the shared FOV superellipse, horizontal expansion and saved per-eye centres even when FOV is off. Default centres are view centres. Does not alter DLSS/FSR coverage. 100 disables the independent NR-only restriction; smaller values enable it. Its checkbox and sliders are visible in Neural Rendering > Mode at all log levels. Headset and actor masks still apply."},
      "centralFeatherPixels":{"type":"integer","minimum":0,"maximum":256,"default":64,"description":"NR central-area feather in final-output pixels using the mask gradient for a more even width around stretched FOV shapes; independent of NR model resolution. Zero is a hard edge. Used below 100 percent central area."},
      "pressureResolutionEnabled":{"type":"boolean","default":true,"description":"Temporarily reduce NR resolution under memory pressure, then gradually restore the requested percentage after sustained headroom; texture detail and scene resolution are unchanged."},
"guidedReconstruction":{"type":"boolean","default":true,"description":"Automatically use a 2x2 guided residual kernel when NR resolution or peripheral compression reduces the working grid, including compression at 100 percent NR resolution. Unreduced or unsupported inputs use bilinear reconstruction when needed. Independent scale and strength are unchanged."},
      "faceDetailProtectionPercent":{"type":"integer","minimum":0,"maximum":100,"default":0,"description":"Saved face-detail protection strength for scene NR Before DLSS with active peripheral compression. Zero disables redistribution; 100 requests maximum preference for observed NPC head regions within 1 metre of the camera or stereo eye midpoint, within safe background-sampling limits. Protection fades from full requested strength at 0.75 metres to zero at 1 metre. Distant heads are rejected before projection; without eligible heads the ordinary compression shaders run. Basic detection and distance checks still cost CPU time. Intermediate values scale the requested strength, not facial quality or pixel share. Model and guide dimensions stay fixed; background detail may soften and CPU projection/shader arithmetic add work. Requires current source-matched head bounds for each eye. Control changes reset history; moving heads preserve the restored scene-grid DLSS history."},
      "experimentalFaceDetailProtectionPercent":{"type":"integer","minimum":0,"maximum":100,"default":0,"description":"Deprecated alias for the saved faceDetailProtectionPercent setting. Cannot be combined with faceDetailProtectionPercent."},
      "experimentalShadowTransferPercent":{"type":"integer","minimum":0,"maximum":100,"default":100,"description":"DevBench-only, session-only compressed shadow transfer protection. 100 reproduces production; 0 transfers the unbounded residual. Reuses existing taps and passes. First nondefault use compiles and caches a specialized shader; subsequent strengths reuse it. No allocation or history reset."},
      "experimentalFootprintSubdivisions":{"type":"integer","enum":[1,2,4],"default":2,"description":"DevBench-only, session-only compressed preparation subdivisions per axis: 1/4/16 rectangles. Colour and guides share coverage. 2 matches production. First use compiles and caches an optimized preparation variant; returning to it reuses the shader and storage. Reset temporal history and settle before visual or GPU capture. Does not recreate the model."},
      "experimentalPerChannelClamping":{"type":"boolean","default":true,"description":"DevBench-only, session-only output comparison. True matches production per-channel clamping; false restores whole-pixel finite-range rejection. Nonfinite input always retains source. First use compiles and caches a specialized shader; later toggles reuse it without texture allocation."},
      "experimentalDepthSampleMotion":{"type":"boolean","default":true,"description":"DevBench-only, session-only compressed motion comparison. True matches production depth-sample anchoring; false uses the inverse-warped model-cell centre. Reset temporal history on changes without recreating the model. No extra pass."},
      "guidedConfidenceRejectionPercent":{"type":"integer","minimum":0,"maximum":100,"default":0,"description":"Saved guided-NR confidence rejection, default zero. The UI slider below Face detail protection is visible only in Developer Mode (Debug/Trace). Saved values and API updates remain effective at Info and all other log levels when guided reconstruction applies. Zero preserves current guided corrections. Higher percentages smoothly fade weaker source matches; 100 rejects confidence at or below 0.5 and retains full corrections at confidence 1. Requires guided reconstruction on a reduced working grid. Reuses existing samples and weights. Changes reset temporal history and cached presentation while retaining healthy native model storage, without shader recompilation. Saved preferences apply at every logging level."},
      "peripheralCompressionPercent":{"type":"integer","minimum":0,"maximum":100,"default":100,"description":"Outer compression band in percent of current view scale. Defaults to 100, compressing the complete view. Zero disables it; 20 protects an inner 80-percent shape. Uses the active FOV shape or the full rectangle. Supports guided reconstruction and Scene + categories with compositor blending; Actors only, provider blending and compact inputs retain ordinary NR. Category strengths remain in the original output grid. Effective scene strengths of one bypass category processing without changing saved controls; explicit diagnostics retain masks. Pixel-aligned Scene + categories before DLSS resolves category strengths directly inside required model reconstruction, without a separate mask dispatch. Provider blending and diagnostic views retain materialized masks. Remaining scene-mask work uses current affected-material enclosures, retaining full-scene inference, full-strength background and conservative full-eye fallback for uncertain bounds. This changes sampling, not FOV coverage."},
      "peripheralCompression":{"type":"boolean","deprecated":true,"description":"Legacy alias: false selects 0 percent, true selects 20 percent. Cannot be combined with peripheralCompressionPercent."},
      "pauseInCombat":{"type":"boolean","default":true,"description":"Enabled by default. Pause NR during player combat; resume after three continuous seconds of peaceful, unpaused gameplay. Map menus interrupt recovery even when their pause flag is cleared. Normal upscaling remains active."},
      "reconstructionOverride":{"type":"string","enum":["auto","basic","guided_experiment"],"description":"Temporary comparison only. Guided experiment bypasses qualification and cutoff, retaining enable, domain, geometry and ownership checks."},
      "peripheralOverride":{"type":"string","enum":["auto","ordinary","identity","compressed_experiment"],"description":"Nonpersistent comparison mode; compression still requires the user setting and support checks."},
      "reconstructionOverrideFrames":{"type":"integer","minimum":0,"maximum":600,"description":"Frame lease: zero for auto, 1 to 600 otherwise. Expires or cancels on generation change, reset or failure."},
      "peripheralOverrideFrames":{"type":"integer","minimum":0,"maximum":600,"description":"Frame lease: zero for auto, 1 to 600 otherwise. Expires or cancels on generation change, reset or failure."},
      "expectedReconstructionOverrideRevision":{"type":"integer","minimum":1,"description":"Compare-and-set revision from modelResolution.reconstructionOverride; stale changes are rejected."},
      "expectedPeripheralOverrideRevision":{"type":"integer","minimum":1,"description":"Compare-and-set revision from modelResolution.peripheralOverride; stale changes are rejected."},
      "modelResolutionPercent":{"type":"integer","minimum":30,"maximum":100,"default":90,"description":"Independent NR input width and height percentage in every rendering mode. 100 preserves the original NR resolution. Full-resolution and foveated modes retain temporal processing and reset history when scale or source crop changes. Scene resolution, DLSS configuration and enhancement strengths are unchanged. Applies at the normal owned configuration boundary; status separates the request from frame-attributed model dimensions."},
      "singleSubrectScale":{"type":"number","minimum":0.25,"maximum":1.0},
      "characterRoiHoldFrames":{"type":"integer","minimum":0,"maximum":30},
      "characterDepthAwareFeather":{"type":"boolean"},
      "characterVisibilityDepthTest":{"type":"boolean"},
      "characterFeatherRadius":{"type":"integer","minimum":0,"maximum":4},
      "characterFeatherDepthThreshold":{"type":"number","minimum":0.0,"maximum":0.05},
      "characterDebugView":{"type":"string","enum":["off","character_mask","roi_rectangles","dlss5_output"]},
      "characterMaskTestMode":{"type":"string","enum":["authored","force_zero","force_one","force_half","invert_authored","authored_without_visibility_depth"]},
      "foveatedEnabled":{"type":"boolean"},
      "peripheryTaaEnabled":{"type":"boolean","description":"Requires a confirmed FOV-only mask or a retained legacyTaaProfile; rejected while NR is enabled. Mode switches retain the saved profile. Legacy TAA geometry is locked until switching to FOV only and completing mask setup."},
      "fovOnlyCenterScale":{"type":"number","minimum":0.25,"maximum":1.0},
      "peripheryTaaCenterScale":{"type":"number","minimum":0.25,"maximum":1.0,"description":"Inner DLSS/FSR size, bounded by the inherited FOV-only mask. Effective bounds are reported in foveation ranges. Changing it preserves the outer boundary and calibration. Retained legacy TAA profiles lock this control to the saved value."},
      "peripheryTaaOuterScale":{"type":"number","minimum":0.25,"maximum":1.0,"description":"Inherited from FOV-only coverage including feather support, or retained from a legacy TAA profile. A supplied value must match the effective value; independent edits are rejected."},
      "centerHorizontalScale":{"type":"number","minimum":1.0,"maximum":2.0},
      "leftEyeOffsetX":{"type":"number","minimum":-0.3,"maximum":0.3},
      "leftEyeOffsetY":{"type":"number","minimum":-0.3,"maximum":0.3},
      "rightEyeOffsetX":{"type":"number","minimum":-0.3,"maximum":0.3},
      "rightEyeOffsetY":{"type":"number","minimum":-0.3,"maximum":0.3},
      "fovOnlyOuterFeather":{"type":"number","minimum":0.0,"maximum":0.1,"description":"FOV-only outer fade in eye UV units, default 0.05. Controls normal FOV support and shared lighting, SSGI and screen-space shadow feathering. Zero retains the 0.0001 minimum unless disableOuterFeather=true. FOV + TAA inherits this feather; final-LDR NR may retain wider support through neuralFinalLdrBlendFeather when the outer fade is enabled. Recalibrate after changing this value. No performance gain is implied."},
      "disableOuterFeather":{"type":"boolean","default":false,"description":"Saved debug control: use an exact hard outer FOV boundary, retaining the inner FOV-to-TAA blend within it. Remains active in Info mode; preserves configured feather width and calibration reference."},
      "peripheryTaaBlendFeather":{"type":"number","minimum":0.0,"maximum":0.1,"description":"Centre-to-TAA blend width. Independently adjustable after mask setup; effective width stays inside the confirmed outer boundary. Wide masks beyond the ring limit retain their existing support. Retained legacy TAA profiles lock this control to the saved value."},
      "neuralFinalLdrBlendFeather":{"type":"number","minimum":0.0,"maximum":0.1},
      "maskVisualization":{"type":"boolean","description":"Session-only setup preview, default false; saving settings does not persist it and loading settings disables it. Preview each eye's own mask outlines and missing coverage, including while an in-game menu is open. Closing the CSX menu disables this preview without changing the fitted mask; maskBinocularGapVisualization is an optional DevBench diagnostic overlay. Shared-view gap warnings are checked automatically through binocularCoverage, independently of visualization. Preview bypasses DLSS/FSR, TAA and NR and can shimmer; disable it to judge image quality. Area saved includes feather support and is not measured performance."},
      "maskBinocularGapVisualization":{"type":"boolean","description":"Session-only diagnostic overlay, default false. Normal UI setup shows only each eye's own mask and reports shared-view gaps automatically. True stripes shared directions missing full-strength coverage in either eye for DevBench inspection; it does not enable the automatic check or alter calibration/history."},
      "maskSetupFinished":{"type":"boolean","const":true,"description":"Explicitly confirm the user-checked FOV-only mask and unlock FOV + TAA. Requires enabled VR FOV in a loaded scene and passing shared-view checks when headset projection data is available. If headset projection data is unavailable, this explicitly accepts the manually checked fit; automatic calibration and scaling still require valid headset data. Does not refit geometry. Send separately from all other controls. Outer geometry edits invalidate confirmation; inner size, inner feather and disableOuterFeather preserve it."},
      "calibrateMasks":{"type":"boolean","const":true,"description":"In FOV-only mode, retain each eye's full-strength outer contour, complete its nasal coverage from headset optics, and jointly fit size, R/L expansion and offsets. Preserve outer feather support and the current Outer Coverage percentage. Manual changes save the adjusted contour at that percentage; an unchanged fit retains its reference to avoid accumulating padding. Legacy scene-camera references require recalibration. May combine with manual controls, but not automaticMaskScaling or automaticHeadsetSetup. Failure preserves settings."},
      "automaticHeadsetSetup":{"type":"boolean","const":true,"description":"Ordinary in-game menus do not block setup; main-menu and loading protection remain active. In FOV only, capture conservative per-eye OpenVR visible outlines and jointly fit mask size, R/L expansion and both offsets at 100 percent. 100 percent is the maximum supplied headset view and may save zero eye-texture area. Lower automaticMaskScaling to preserve the outline while refitting the centre automatically. Missing meshes use full-eye bounds. Cannot combine with calibration, scaling, mode or manual geometry controls; outer feather and visualization controls are allowed. Failure preserves settings."},
      "automaticMaskScaling":{"type":"number","minimum":25,"maximum":100,"description":"In FOV only, refit relative to the saved reference percentage: lower shrinks coverage, higher expands it, and the reference percentage restores calibration. Automatic headset setup starts at 100; manual calibration retains the current percentage. Confirm the new fit before selecting TAA. Cannot combine with manual geometry, calibrateMasks or automaticHeadsetSetup. Headset geometry or FOV-only feather changes require new setup; switching modes or changing TAA inner size does not."},
      "control":{"type":"string","enum":["master","periphery_taa","fov_only_center_scale","periphery_taa_center_scale","center_horizontal_scale","left_eye_offset_x","left_eye_offset_y","right_eye_offset_x","right_eye_offset_y","neural_final_ldr_blend_feather","mask_visualization"]},
      "valueIndex":{"type":"integer","minimum":0,"maximum":2},
      "expectedConfigurationFingerprint":{"type":"string","pattern":"^[0-9a-f]{32}$","description":"Reject nr_configure before mutation if requested full configuration changed."}
    },
    "required":["action"],
    "allOf":[{"if":{"properties":{"action":{"const":"nr_configure"}},"required":["action"]},"then":{"minProperties":2,"not":{"required":["faceDetailProtectionPercent","experimentalFaceDetailProtectionPercent"]},"propertyNames":{"enum":["action","expectedBuildId","expectedConfigurationFingerprint","enabled","mode","fovOnly","renderscaleFov","modelResolutionPercent","guidedReconstruction","guidedConfidenceRejectionPercent","experimentalShadowTransferPercent","faceDetailProtectionPercent","experimentalFaceDetailProtectionPercent","experimentalFootprintSubdivisions","experimentalPerChannelClamping","experimentalDepthSampleMotion","parallelEyes","prewarmEnabled","pressureResolutionEnabled","centralAreaPercent","centralFeatherPixels","insertionPoint","preset","intensity","localToneStrength","localStructureStrength","skinStructureStrength","style","network","batchedStereo","directCommit","implementation","optimizedStereoPath","useAutoMask","uiCorrection","singleSubrectScale","characterEnabled","characterSceneStrengthsEnabled","characterVisualIsolationEnabled","experimentalCurrentContext","experimentalGpuMaskSupport","characterFaces","characterSkin","characterHair","characterHumans","characterOtherHumanoids","characterCreatures","characterAnimals","characterOtherActors","characterArmor","characterWeapons","characterProviderBlending","characterPackedCrops","characterFaceStrength","characterSkinStrength","characterHairStrength","characterArmorStrength","characterWeaponsStrength","characterMaximumDistanceMeters","characterAdaptiveRoiSelection","characterFocusScale","characterMinimumFacePixelSize","characterCropMode","characterRoiMargin","characterRoiHoldFrames","characterDepthAwareFeather","characterVisibilityDepthTest","characterFeatherRadius","characterFeatherDepthThreshold","characterDebugView","characterMaskTestMode","peripheralCompression","pauseInCombat"]}}},{"if":{"properties":{"action":{"const":"foveation_configure"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","expectedBuildId","foveatedEnabled","peripheryTaaEnabled","fovOnlyCenterScale","fovOnlyOuterFeather","disableOuterFeather","peripheryTaaCenterScale","peripheryTaaOuterScale","centerHorizontalScale","leftEyeOffsetX","leftEyeOffsetY","rightEyeOffsetX","rightEyeOffsetY","peripheryTaaBlendFeather","neuralFinalLdrBlendFeather","maskVisualization","maskBinocularGapVisualization","calibrateMasks","automaticMaskScaling","automaticHeadsetSetup","maskSetupFinished"]},"anyOf":[{"required":["foveatedEnabled"]},{"required":["peripheryTaaEnabled"]},{"required":["fovOnlyCenterScale"]},{"required":["fovOnlyOuterFeather"]},{"required":["disableOuterFeather"]},{"required":["peripheryTaaCenterScale"]},{"required":["peripheryTaaOuterScale"]},{"required":["centerHorizontalScale"]},{"required":["leftEyeOffsetX"]},{"required":["leftEyeOffsetY"]},{"required":["rightEyeOffsetX"]},{"required":["rightEyeOffsetY"]},{"required":["peripheryTaaBlendFeather"]},{"required":["neuralFinalLdrBlendFeather"]},{"required":["maskVisualization"]},{"required":["maskBinocularGapVisualization"]},{"required":["calibrateMasks"]},{"required":["automaticMaskScaling"]},{"required":["automaticHeadsetSetup"]},{"required":["maskSetupFinished"]}],"allOf":[{"if":{"required":["automaticMaskScaling"]},"then":{"not":{"anyOf":[{"required":["calibrateMasks"]},{"required":["fovOnlyCenterScale"]},{"required":["fovOnlyOuterFeather"]},{"required":["disableOuterFeather"]},{"required":["peripheryTaaCenterScale"]},{"required":["peripheryTaaOuterScale"]},{"required":["centerHorizontalScale"]},{"required":["leftEyeOffsetX"]},{"required":["leftEyeOffsetY"]},{"required":["rightEyeOffsetX"]},{"required":["rightEyeOffsetY"]},{"required":["peripheryTaaBlendFeather"]},{"required":["automaticHeadsetSetup"]}]}}},{"if":{"required":["automaticHeadsetSetup"]},"then":{"not":{"anyOf":[{"required":["calibrateMasks"]},{"required":["automaticMaskScaling"]},{"required":["peripheryTaaEnabled"]},{"required":["fovOnlyCenterScale"]},{"required":["peripheryTaaCenterScale"]},{"required":["peripheryTaaOuterScale"]},{"required":["centerHorizontalScale"]},{"required":["leftEyeOffsetX"]},{"required":["leftEyeOffsetY"]},{"required":["rightEyeOffsetX"]},{"required":["rightEyeOffsetY"]},{"required":["peripheryTaaBlendFeather"]}]}}}]}},{"if":{"properties":{"action":{"const":"foveation_cycle"}},"required":["action"]},"then":{"required":["control"],"propertyNames":{"enum":["action","expectedBuildId","control","valueIndex"]}}},{"if":{"properties":{"action":{"const":"foveation_cycle"},"control":{"enum":["master","periphery_taa","center_horizontal_scale","mask_visualization"]}},"required":["action","control"]},"then":{"properties":{"valueIndex":{"maximum":1}}}},{"if":{"properties":{"action":{"const":"nr_toggle"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","expectedBuildId"]}}},{"if":{"properties":{"action":{"const":"nr_memory_recovery"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","expectedBuildId","durationMilliseconds","simulateDlssWarning","conservationOnly"]}}},{"if":{"required":["durationMilliseconds"]},"then":{"properties":{"action":{"const":"nr_memory_recovery"}},"not":{"required":["simulateDlssWarning"]}}},{"if":{"properties":{"action":{"const":"nr_stall_recovery"}},"required":["action"]},"then":{"propertyNames":{"enum":["action","expectedBuildId","simulateTransientStall"]}}},{"if":{"required":["simulateTransientStall"]},"then":{"properties":{"action":{"const":"nr_stall_recovery"}}}},{"if":{"required":["simulateDlssWarning"]},"then":{"properties":{"action":{"const":"nr_memory_recovery"}}}},{"if":{"required":["conservationOnly"]},"then":{"required":["durationMilliseconds"]}},{"if":{"required":["maskSetupFinished"]},"then":{"properties":{"action":{"const":"foveation_configure"}},"propertyNames":{"enum":["action","expectedBuildId","maskSetupFinished"]}}},{"if":{"properties":{"action":{"const":"nr_reconstruction_compare"}},"required":["action"]},"then":{"required":["reconstructionOverride","reconstructionOverrideFrames","expectedReconstructionOverrideRevision"],"propertyNames":{"enum":["action","expectedBuildId","reconstructionOverride","reconstructionOverrideFrames","expectedReconstructionOverrideRevision"]}}},{"if":{"properties":{"action":{"const":"nr_peripheral_compare"}},"required":["action"]},"then":{"required":["peripheralOverride","peripheralOverrideFrames","expectedPeripheralOverrideRevision"],"propertyNames":{"enum":["action","expectedBuildId","peripheralOverride","peripheralOverrideFrames","expectedPeripheralOverrideRevision"]}}}]
  }
})nr";

	json NeuralImplementationJson(bool a_batchedStereo, bool a_directCommit)
	{
		return {
			{ "id", NeuralRendering::GetImplementationName(a_batchedStereo, a_directCommit) },
			{ "displayName", NeuralRendering::GetImplementationDisplayName(a_batchedStereo, a_directCommit) },
			{ "purpose", NeuralRendering::GetImplementationPurposeName(a_batchedStereo, a_directCommit) },
			{ "purposeDescription", NeuralRendering::GetImplementationPurpose(a_batchedStereo, a_directCommit) },
			{ "stereoSubmission", NeuralRendering::GetStereoSubmissionName(a_batchedStereo) },
			{ "outputCommit", NeuralRendering::GetOutputCommitName(a_directCommit) },
			{ "batchedStereo", a_batchedStereo },
			{ "directCommit", a_directCommit },
		};
	}

	json NeuralImplementationMatrixJson()
	{
		json matrix = json::array();
		for (uint32_t index = 0;
			index < NeuralRendering::kPipelineImplementations.size(); ++index) {
			const auto implementation =
				NeuralRendering::kPipelineImplementations[index];
			auto lane = NeuralImplementationJson(
				implementation.batchedStereo, implementation.directCommit);
			lane["index"] = index;
			matrix.push_back(std::move(lane));
		}
		return matrix;
	}

	json NeuralInsertionPointJson(NeuralRendering::InsertionPoint a_insertionPoint)
	{
		return {
			{ "id", NeuralRendering::GetInsertionPointName(a_insertionPoint) },
			{ "displayName", NeuralRendering::GetInsertionPointDisplayName(a_insertionPoint) },
			{ "value", static_cast<uint32_t>(a_insertionPoint) },
			{ "experimental", false },
		};
	}

	json NeuralInsertionPointMatrixJson()
	{
		json matrix = json::array();
		for (std::size_t index = 0;
			index < NeuralRendering::kInsertionPointCount; ++index) {
			matrix.push_back(NeuralInsertionPointJson(
				static_cast<NeuralRendering::InsertionPoint>(index)));
		}
		return matrix;
	}

	json NeuralInsertionPointPerformanceJson(
		const NeuralRendering::RendererPerformanceTelemetry& a_performance)
	{
		json telemetry = json::array();
		for (std::size_t index = 0;
			index < NeuralRendering::kInsertionPointCount; ++index) {
			const auto insertionPoint =
				static_cast<NeuralRendering::InsertionPoint>(index);
			telemetry.push_back({
				{ "id", NeuralRendering::GetInsertionPointName(insertionPoint) },
				{ "value", index },
				{ "featureGpuSamples", a_performance.featureGpuSamplesByInsertionPoint[index] },
				{ "featureGpuMicroseconds", a_performance.featureGpuMicrosecondsByInsertionPoint[index] },
			});
		}
		return telemetry;
	}

	enum class FoveationCycleControl : uint8_t
	{
		Master,
		PeripheryTAA,
		FovOnlyCenterScale,
		PeripheryTAACenterScale,
		CenterHorizontalScale,
		LeftEyeOffsetX,
		LeftEyeOffsetY,
		RightEyeOffsetX,
		RightEyeOffsetY,
		NeuralFinalLdrBlendFeather,
		MaskVisualization,
	};

	struct FoveationControlDescriptor
	{
		FoveationCycleControl control;
		std::string_view name;
	};

	constexpr std::array kFoveationControlDescriptors{
		FoveationControlDescriptor{ FoveationCycleControl::Master, "master" },
		FoveationControlDescriptor{ FoveationCycleControl::PeripheryTAA, "periphery_taa" },
		FoveationControlDescriptor{ FoveationCycleControl::FovOnlyCenterScale, "fov_only_center_scale" },
		FoveationControlDescriptor{ FoveationCycleControl::PeripheryTAACenterScale, "periphery_taa_center_scale" },
		FoveationControlDescriptor{ FoveationCycleControl::CenterHorizontalScale, "center_horizontal_scale" },
		FoveationControlDescriptor{ FoveationCycleControl::LeftEyeOffsetX, "left_eye_offset_x" },
		FoveationControlDescriptor{ FoveationCycleControl::LeftEyeOffsetY, "left_eye_offset_y" },
		FoveationControlDescriptor{ FoveationCycleControl::RightEyeOffsetX, "right_eye_offset_x" },
		FoveationControlDescriptor{ FoveationCycleControl::RightEyeOffsetY, "right_eye_offset_y" },
		FoveationControlDescriptor{ FoveationCycleControl::NeuralFinalLdrBlendFeather, "neural_final_ldr_blend_feather" },
		FoveationControlDescriptor{ FoveationCycleControl::MaskVisualization, "mask_visualization" },
	};

	constexpr std::array<float, 3> kCenterScaleCycleValues{
		FoveatedCommon::kCenterScaleMin,
		0.60f,
		FoveatedCommon::kCenterScaleMax,
	};
	constexpr std::array<float, 2> kHorizontalScaleCycleValues{
		FoveatedCommon::kCenterHorizontalScaleMin,
		FoveatedCommon::kCenterHorizontalScaleMax,
	};
	constexpr std::array<float, 3> kManualOffsetCycleValues{
		Upscaling::kFoveatedManualOffsetMin,
		0.0f,
		Upscaling::kFoveatedManualOffsetMax,
	};
	constexpr std::array<float, 3> kBlendFeatherCycleValues{
		Upscaling::kFoveatedBlendFeatherMin,
		0.05f,
		Upscaling::kFoveatedBlendFeatherMax,
	};
	constexpr double kCenterScaleRequestMin = 0.25;
	constexpr double kCenterScaleRequestMax = 1.0;
	constexpr double kCenterHorizontalScaleRequestMin = 1.0;
	constexpr double kCenterHorizontalScaleRequestMax = 2.0;
	constexpr double kManualOffsetRequestMin = -0.3;
	constexpr double kManualOffsetRequestMax = 0.3;
	constexpr double kBlendFeatherRequestMin = 0.0;
	constexpr double kBlendFeatherRequestMax = 0.1;
	constexpr double kPeripheryTAAOuterScaleRequestMin = 0.25;
	constexpr double kPeripheryTAAOuterScaleRequestMax = 1.0;
	constexpr bool RequestBoundMatchesRuntime(double a_request, float a_runtime)
	{
		const auto difference = a_request - static_cast<double>(a_runtime);
		constexpr auto tolerance =
			static_cast<double>(std::numeric_limits<float>::epsilon());
		return difference >= -tolerance && difference <= tolerance;
	}

	static_assert(RequestBoundMatchesRuntime(kCenterScaleRequestMin,
		FoveatedCommon::kCenterScaleMin));
	static_assert(RequestBoundMatchesRuntime(kCenterScaleRequestMax,
		FoveatedCommon::kCenterScaleMax));
	static_assert(RequestBoundMatchesRuntime(kCenterHorizontalScaleRequestMin,
		FoveatedCommon::kCenterHorizontalScaleMin));
	static_assert(RequestBoundMatchesRuntime(kCenterHorizontalScaleRequestMax,
		FoveatedCommon::kCenterHorizontalScaleMax));
	static_assert(RequestBoundMatchesRuntime(kManualOffsetRequestMin,
		Upscaling::kFoveatedManualOffsetMin));
	static_assert(RequestBoundMatchesRuntime(kManualOffsetRequestMax,
		Upscaling::kFoveatedManualOffsetMax));
	static_assert(RequestBoundMatchesRuntime(kBlendFeatherRequestMin,
		Upscaling::kFoveatedBlendFeatherMin));
	static_assert(RequestBoundMatchesRuntime(kBlendFeatherRequestMax,
		Upscaling::kFoveatedBlendFeatherMax));
	static_assert(RequestBoundMatchesRuntime(kPeripheryTAAOuterScaleRequestMin,
		Upscaling::kPeripheryTAAOuterScaleMin));
	static_assert(RequestBoundMatchesRuntime(kPeripheryTAAOuterScaleRequestMax,
		Upscaling::kPeripheryTAAOuterScaleMax));

	const char* GetFoveationCycleControlName(FoveationCycleControl a_control)
	{
		for (const auto& descriptor : kFoveationControlDescriptors) {
			if (descriptor.control == a_control)
				return descriptor.name.data();
		}
		return "unknown";
	}

	std::optional<FoveationCycleControl> ParseFoveationCycleControl(
		const std::string& a_name)
	{
		for (const auto& descriptor : kFoveationControlDescriptors) {
			if (a_name == descriptor.name)
				return descriptor.control;
		}
		return std::nullopt;
	}

	template <class T>
	json FoveatedPointJson(const T& a_point)
	{
		return { { "x", a_point.x }, { "y", a_point.y } };
	}

	void AppendDistinctFoveationCycleValue(
		std::vector<float>& a_values,
		float a_value)
	{
		if (a_values.empty() ||
			std::abs(a_values.back() - a_value) > 1.0e-6f) {
			a_values.push_back(a_value);
		}
	}

	std::vector<float> GetPeripheryTAACenterScaleCycleValues(const Upscaling::Settings& settings)
	{
		const float minimum = FoveatedMaskCalibration::MinimumInnerScale(settings);
		const float maximum = FoveatedCommon::ClampCenterScale(settings.foveatedCenterArea);
		std::vector<float> values;
		values.reserve(3u);
		AppendDistinctFoveationCycleValue(values, minimum);
		AppendDistinctFoveationCycleValue(values, minimum + (maximum - minimum) * 0.5f);
		AppendDistinctFoveationCycleValue(values, maximum);
		return values;
	}

	json FoveationCycleMatrixJson(const Upscaling::Settings& a_settings)
	{
		return json::array({
			{ { "control", "master" }, { "values", json::array({ false, true }) } },
			{ { "control", "periphery_taa" }, { "values", json::array({ false, true }) } },
			{ { "control", "fov_only_center_scale" }, { "values", kCenterScaleCycleValues } },
			{ { "control", "periphery_taa_center_scale" }, { "values", GetPeripheryTAACenterScaleCycleValues(a_settings) } },
			{ { "control", "center_horizontal_scale" }, { "values", kHorizontalScaleCycleValues } },
			{ { "control", "left_eye_offset_x" }, { "values", kManualOffsetCycleValues } },
			{ { "control", "left_eye_offset_y" }, { "values", kManualOffsetCycleValues } },
			{ { "control", "right_eye_offset_x" }, { "values", kManualOffsetCycleValues } },
			{ { "control", "right_eye_offset_y" }, { "values", kManualOffsetCycleValues } },
			{ { "control", "neural_final_ldr_blend_feather" }, { "values", kBlendFeatherCycleValues } },
			{ { "control", "mask_visualization" }, { "values", json::array({ false, true }) } },
		});
	}

	const char* GetFoveatedModeId(Upscaling::FoveatedUpscalingMode a_mode)
	{
		switch (a_mode) {
		case Upscaling::FoveatedUpscalingMode::CenterOnly:
			return "fov_only";
		case Upscaling::FoveatedUpscalingMode::PeripheralTAA:
			return "periphery_taa";
		case Upscaling::FoveatedUpscalingMode::Disabled:
		default:
			return "disabled";
		}
	}

	json FoveatedRectJson(const FoveatedRegionPlan::Rect& a_rect)
	{
		return {
			{ "valid", a_rect.IsValid() },
			{ "minX", a_rect.minX },
			{ "minY", a_rect.minY },
			{ "maxX", a_rect.maxX },
			{ "maxY", a_rect.maxY },
			{ "width", a_rect.Width() },
			{ "height", a_rect.Height() },
		};
	}

	json FoveatedPlanEyeJson(
		const FoveatedRegionPlan::Eye& a_eye,
		uint32_t a_eyeIndex)
	{
		return {
			{ "eye", a_eyeIndex },
			{ "centerOffset", FoveatedPointJson(a_eye.centerOffset) },
			{ "pinholeOffset", FoveatedPointJson(a_eye.pinholeOffset) },
			{ "output", FoveatedRectJson(a_eye.output) },
			{ "input", FoveatedRectJson(a_eye.input) },
			{ "encodeInput", FoveatedRectJson(a_eye.encodeInput) },
			{ "centerInteriorOutput", FoveatedRectJson(a_eye.centerInteriorOutput) },
			{ "centerUnderlayHoleOutput", FoveatedRectJson(a_eye.centerUnderlayHoleOutput) },
			{ "peripheryTaaOuterOutput", FoveatedRectJson(a_eye.peripheryTAAOuterOutput) },
			{ "peripheryTaaHistoryOutput", FoveatedRectJson(a_eye.peripheryTAAHistoryOutput) },
			{ "peripheryTaaOuterInput", FoveatedRectJson(a_eye.peripheryTAAOuterInput) },
		};
	}

	float ClampFoveationFeatherForStatus(float a_value)
	{
		return std::clamp(
			std::isfinite(a_value) ? a_value : FoveatedCommon::kCenterFeather,
			Upscaling::kFoveatedBlendFeatherMin,
			Upscaling::kFoveatedBlendFeatherMax);
	}

	bool NearlyEqualFoveationValue(float a_left, float a_right)
	{
		return std::abs(a_left - a_right) <= 0.00001f;
	}

	bool FoveatedPlanMatchesSettings(
		const Upscaling& a_upscaling,
		const Upscaling::RuntimeResolutionPlan& a_resolutionPlan,
		const Upscaling::ActiveUpscalingFoveatedProfile& a_profile,
		bool a_refreshPending,
		float a_expectedSupportFeather)
	{
		if (a_refreshPending ||
			a_resolutionPlan.upscaleMethod != a_upscaling.GetRuntimeUpscaleMethod() ||
			a_resolutionPlan.foveatedActive != a_profile.available) {
			return false;
		}

		const auto& plan = a_resolutionPlan.foveatedRegion;
		if (!a_profile.available)
			return !plan.IsValid();
		if (!plan.IsValid() ||
			a_resolutionPlan.peripheryTAAActive !=
				a_profile.usesPeripheryTAAOuterMask ||
			!NearlyEqualFoveationValue(plan.centerScale, a_profile.vendorCenterScale) ||
			!NearlyEqualFoveationValue(
				plan.centerHorizontalScale, a_profile.centerHorizontalScale) ||
			!NearlyEqualFoveationValue(
				plan.centerFeather, a_expectedSupportFeather)) {
			return false;
		}

		const float expectedOuterScale =
			a_profile.usesPeripheryTAAOuterMask ?
				a_profile.sharedVisibleScale :
				0.0f;
		if (!NearlyEqualFoveationValue(
				plan.peripheryTAAOuterScale, expectedOuterScale)) {
			return false;
		}

		const uint32_t eyeCount = globals::game::isVR ? 2u : 1u;
		for (uint32_t eye = 0; eye < eyeCount; ++eye) {
			if (!NearlyEqualFoveationValue(
					plan.eyes[eye].centerOffset.x,
					a_profile.centerOffsets[eye].x) ||
				!NearlyEqualFoveationValue(
					plan.eyes[eye].centerOffset.y,
					a_profile.centerOffsets[eye].y)) {
				return false;
			}
		}
		return true;
	}

	json FoveatedPlanJson(
		const Upscaling& a_upscaling,
		const Upscaling::ActiveUpscalingFoveatedProfile& a_profile)
	{
		const auto& resolutionPlan = a_upscaling.GetRuntimeResolutionPlan();
		const auto& plan = resolutionPlan.foveatedRegion;
		const uint32_t observedFrame =
			globals::state ? globals::state->frameCount : 0u;
		const uint32_t latchedFrame =
			a_upscaling.GetRuntimeResolutionPlanFrame();
		const uint32_t currentWorkFrame =
			a_upscaling.GetRuntimeResolutionWorkFrame();
		const bool refreshPending =
			currentWorkFrame == std::numeric_limits<uint32_t>::max() ||
			latchedFrame != currentWorkFrame;
		const bool peripheryPathActive = a_upscaling.IsPeripheryTAAPathActive(
			a_upscaling.GetRuntimeUpscaleMethod());
		const float normalBlendFeather = ClampFoveationFeatherForStatus(
			peripheryPathActive ?
				FoveatedMaskCalibration::GetInnerFeather(a_upscaling.settings) :
				FoveatedCommon::GetOuterFeather(a_upscaling.settings.foveatedOuterBlendFeather, a_upscaling.settings.foveatedDisableOuterFeather));
		const bool finalLdrNeuralSupportRequested =
			a_upscaling.GetRuntimeUpscaleMethod() == Upscaling::UpscaleMethod::kDLSS &&
			!a_upscaling.settings.foveatedDisableOuterFeather &&
			a_upscaling.settings.neuralRenderingEnabled &&
			!a_upscaling.settings.foveatedPeripheryMaskVisualization &&
			a_upscaling.GetNeuralRenderingInsertionPoint() ==
				NeuralRendering::InsertionPoint::FinalLdrPreUi;
		const float finalLdrBlendFeather = ClampFoveationFeatherForStatus(
			a_upscaling.settings.neuralRenderingBlendFeather);
		const float expectedSupportFeather = finalLdrNeuralSupportRequested ?
		                                         std::max(normalBlendFeather, finalLdrBlendFeather) :
		                                         normalBlendFeather;
		const bool finalLdrNeuralSupportLatched =
			!refreshPending && a_profile.available &&
			resolutionPlan.foveatedActive && plan.IsValid() &&
			finalLdrNeuralSupportRequested &&
			NearlyEqualFoveationValue(
				plan.centerFeather, expectedSupportFeather);

		json eyes = json::array();
		for (uint32_t eye = 0; eye < 2u; ++eye) {
			eyes.push_back(FoveatedPlanEyeJson(
				plan.eyes[eye],
				eye));
		}

		json latchedFrameJson = nullptr;
		if (latchedFrame != std::numeric_limits<uint32_t>::max())
			latchedFrameJson = latchedFrame;
		json currentWorkFrameJson = nullptr;
		if (currentWorkFrame != std::numeric_limits<uint32_t>::max())
			currentWorkFrameJson = currentWorkFrame;
		json effectiveNotBeforeFrame = nullptr;
		json measurementSafeFromFrame = nullptr;
		if (refreshPending) {
			effectiveNotBeforeFrame = observedFrame;
			measurementSafeFromFrame = observedFrame ==
			                                   std::numeric_limits<uint32_t>::max() ?
			                               observedFrame :
			                               observedFrame + 1u;
		}

		return {
			{ "observedFrame", observedFrame },
			{ "latchedFrame", std::move(latchedFrameJson) },
			{ "currentWorkFrame", std::move(currentWorkFrameJson) },
			{ "refreshPending", refreshPending },
			{ "effectiveNotBeforeFrame", std::move(effectiveNotBeforeFrame) },
			{ "measurementSafeFromFrame", std::move(measurementSafeFromFrame) },
			{ "matchesRequestedSettings", FoveatedPlanMatchesSettings(
											  a_upscaling,
											  resolutionPlan,
											  a_profile,
											  refreshPending,
											  expectedSupportFeather) },
			{ "upscaleMethod", GetUpscaleMethodName(resolutionPlan.upscaleMethod) },
			{ "foveatedActive", resolutionPlan.foveatedActive },
			{ "peripheryTaaActive", resolutionPlan.peripheryTAAActive },
			{ "valid", plan.IsValid() },
			{ "inputWidthPerEye", plan.inputWidthPerEye },
			{ "inputHeight", plan.inputHeight },
			{ "outputWidthPerEye", plan.outputWidthPerEye },
			{ "outputHeight", plan.outputHeight },
			{ "centerScale", plan.centerScale },
			{ "normalBlendFeather", normalBlendFeather },
			{ "finalLdrNeuralSupportRequested", finalLdrNeuralSupportRequested },
			{ "finalLdrNeuralSupportLatched", finalLdrNeuralSupportLatched },
			{ "finalLdrBlendFeather", finalLdrBlendFeather },
			{ "expectedSupportFeather", expectedSupportFeather },
			{ "effectiveSupportFeather", plan.centerFeather },
			{ "centerHorizontalScale", plan.centerHorizontalScale },
			{ "peripheryTaaOuterScale", plan.peripheryTAAOuterScale },
			{ "eyes", std::move(eyes) },
		};
	}

	json FoveationStatusJson(const Upscaling& a_upscaling)
	{
		const auto& settings = a_upscaling.settings;
		const bool legacyTaaProfile = FoveatedMaskCalibration::HasLegacyTaaProfile(settings);
		const bool legacyControlsLocked = settings.periphery_taa_enable && legacyTaaProfile;
		const auto activeProfile = a_upscaling.GetActiveUpscalingFoveatedProfile();
		const auto coverage = a_upscaling.GetFoveatedMaskCoverage();
		const auto binocular = a_upscaling.GetFoveatedBinocularCoverage();
		json activeOffsets = json::array();
		for (const auto& offset : activeProfile.centerOffsets) {
			activeOffsets.push_back({ { "x", offset.x }, { "y", offset.y } });
		}

		return {
			{ "settings", {
							  { "foveatedEnabled", settings.foveatedVendorDispatch },
							  { "peripheryTaaEnabled", settings.periphery_taa_enable },
							  { "maskSetupFinished", FoveatedMaskCalibration::HasFovOnlySetup(settings) },
							  { "peripheryTaaSetupReady", FoveatedMaskCalibration::HasPeripheryTaaSetup(settings) },
							  { "legacyTaaProfile", legacyTaaProfile },
							  { "fovOnlyCenterScale", settings.foveatedCenterArea },
							  { "fovOnlyOuterFeather", settings.foveatedOuterBlendFeather },
							  { "disableOuterFeather", settings.foveatedDisableOuterFeather },
							  { "effectiveOuterFeather", FoveatedCommon::GetOuterFeather(settings.foveatedOuterBlendFeather, settings.foveatedDisableOuterFeather) },
							  { "peripheryTaaCenterScale", settings.periphery_taa_center_area },
							  { "peripheryTaaOuterScale", settings.periphery_taa_outer_scale },
							  { "centerHorizontalScale", settings.foveatedCenterHorizontalScale },
							  { "leftEyeOffsetX", settings.foveatedLeftEyeMaskOffsetX },
							  { "leftEyeOffsetY", settings.foveatedLeftEyeMaskOffsetY },
							  { "rightEyeOffsetX", settings.foveatedRightEyeMaskOffsetX },
							  { "rightEyeOffsetY", settings.foveatedRightEyeMaskOffsetY },
							  { "peripheryTaaBlendFeather", settings.periphery_taa_center_blend_feather },
							  { "neuralFinalLdrBlendFeather", settings.neuralRenderingBlendFeather },
							  { "maskVisualization", settings.foveatedPeripheryMaskVisualization },
						  } },
			{ "active", {
							{ "available", activeProfile.available },
							{ "mode", Upscaling::GetFoveatedUpscalingModeName(activeProfile.mode) },
							{ "modeId", GetFoveatedModeId(activeProfile.mode) },
							{ "displayName", Upscaling::GetFoveatedUpscalingModeName(activeProfile.mode) },
							{ "modeValue", static_cast<uint32_t>(activeProfile.mode) },
							{ "usesPeripheryTaa", activeProfile.usesPeripheryTAAOuterMask },
							{ "vendorCenterScale", activeProfile.vendorCenterScale },
							{ "sharedVisibleScale", activeProfile.sharedVisibleScale },
							{ "centerHorizontalScale", activeProfile.centerHorizontalScale },
							{ "centerOffsets", std::move(activeOffsets) },
							{ "maskVisualization", settings.foveatedPeripheryMaskVisualization },
							{ "neuralSuppressedByMaskVisualization", settings.neuralRenderingEnabled && settings.foveatedPeripheryMaskVisualization },
						} },
			{ "ranges", {
							{ "centerScale", { { "minimum", FoveatedCommon::kCenterScaleMin }, { "maximum", FoveatedCommon::kCenterScaleMax } } },
							{ "peripheryTaaCenterScale", { { "minimum", legacyControlsLocked ? settings.periphery_taa_center_area : FoveatedMaskCalibration::MinimumInnerScale(settings) }, { "maximum", legacyControlsLocked ? settings.periphery_taa_center_area : settings.foveatedCenterArea } } },
							{ "centerHorizontalScale", { { "minimum", FoveatedCommon::kCenterHorizontalScaleMin }, { "maximum", FoveatedCommon::kCenterHorizontalScaleMax } } },
							{ "manualOffset", { { "minimum", Upscaling::kFoveatedManualOffsetMin }, { "maximum", Upscaling::kFoveatedManualOffsetMax } } },
							{ "blendFeather", { { "minimum", Upscaling::kFoveatedBlendFeatherMin }, { "maximum", Upscaling::kFoveatedBlendFeatherMax } } },
							{ "peripheryTaaOuterScale", { { "minimum", Upscaling::kPeripheryTAAOuterScaleMin }, { "maximum", Upscaling::kPeripheryTAAOuterScaleMax } } },
						} },
			{ "binocularCoverage", {
									   { "available", binocular.available },
									   { "hasGap", binocular.available ? json(binocular.hasGap) : json(nullptr) },
									   { "checkedVertices", binocular.checkedVertices },
									   { "uncoveredVertices", binocular.uncoveredVertices },
									   { "scope", "shared_viewing_directions" },
									   { "requiresIdenticalMasks", false },
									   { "automatic", true },
								   } },
			{ "visualization", {
								   { "areaReference", "full_csx_eye_image" },
								   { "approximate", true },
								   { "includesFeather", true },
								   { "maskBinocularGapVisualization", a_upscaling.foveatedMaskBinocularGapVisualization },
								   { "mode", a_upscaling.foveatedMaskBinocularGapVisualization ? "binocular_gap_overlay" : "own_eye_setup" },
								   { "sharedViewRequiresBothEyes", a_upscaling.foveatedMaskBinocularGapVisualization },
								   { "areaSavedPercent", { coverage[0].savedPercent, coverage[1].savedPercent } },
								   { "colors", { { "leftFov", "magenta" }, { "rightFov", "green" }, { "overlap", "white" }, { "taa", "charcoal" }, { "uncovered", "amber_diagonal_stripes" } } },
							   } },
			{ "calibration", { { "referenceAvailable", FoveatedMaskCalibration::IsValid(settings.foveatedCalibrationReference) }, { "profileCompatible", FoveatedMaskCalibration::MatchesProfile(settings.foveatedCalibrationReference, false, settings.foveatedCenterArea, FoveatedCommon::GetOuterFeather(settings.foveatedOuterBlendFeather)) }, { "automaticMaskScaling", settings.foveatedAutomaticMaskScaling }, { "referencePeripheryTaa", settings.foveatedCalibrationReference.peripheryTaa }, { "referenceOuterScale", settings.foveatedCalibrationReference.outer.scale }, { "referenceHorizontalScale", settings.foveatedCalibrationReference.outer.horizontalScale }, { "referenceCenters", settings.foveatedCalibrationReference.outer.centers }, { "leftToRightProjection", settings.foveatedCalibrationReference.leftToRight }, { "referenceVersion", settings.foveatedCalibrationReference.version }, { "referenceCoveragePercent", settings.foveatedCalibrationReference.coveragePercent }, { "innerLimits", settings.foveatedCalibrationReference.innerLimits }, { "method", FoveatedMaskCalibration::UsesHeadsetOutline(settings.foveatedCalibrationReference) ? "headset_visible_outline" : "per_eye_headset_nasal_fit" }, { "outlineVertexCounts", { settings.foveatedCalibrationReference.headsetOutlines[0].size(), settings.foveatedCalibrationReference.headsetOutlines[1].size() } }, { "projectionSource", "headset_optics" }, { "minimumPercent", FoveatedMaskCalibration::kMinimumPercent }, { "maximumPercent", FoveatedMaskCalibration::kMaximumPercent } } },
			{ "plan", FoveatedPlanJson(a_upscaling, activeProfile) },
			{ "cycleMatrix", FoveationCycleMatrixJson(settings) },
		};
	}

	const char* GetCharacterDebugViewName(NeuralRendering::CharacterDebugView a_view)
	{
		switch (a_view) {
		case NeuralRendering::CharacterDebugView::Off:
			return "off";
		case NeuralRendering::CharacterDebugView::CharacterMask:
			return "character_mask";
		case NeuralRendering::CharacterDebugView::RoiRectangles:
			return "roi_rectangles";
		case NeuralRendering::CharacterDebugView::Dlss5Output:
			return "dlss5_output";
		default:
			return "unknown";
		}
	}

	const char* GetCharacterMaskTestModeName(
		NeuralRendering::CharacterMaskTestMode a_mode)
	{
		switch (a_mode) {
		case NeuralRendering::CharacterMaskTestMode::Authored:
			return "authored";
		case NeuralRendering::CharacterMaskTestMode::ForceZero:
			return "force_zero";
		case NeuralRendering::CharacterMaskTestMode::ForceOne:
			return "force_one";
		case NeuralRendering::CharacterMaskTestMode::ForceHalf:
			return "force_half";
		case NeuralRendering::CharacterMaskTestMode::InvertAuthored:
			return "invert_authored";
		case NeuralRendering::CharacterMaskTestMode::AuthoredWithoutVisibilityDepth:
			return "authored_without_visibility_depth";
		default:
			return "unknown";
		}
	}

	json ProfileTimerJson(std::string_view a_name)
	{
		if (!globals::profiler) {
			return {
				{ "available", false },
				{ "reason", "profiler_unavailable" },
			};
		}

		const auto& results = globals::profiler->GetResults();
		const auto result = std::ranges::find_if(
			results, [a_name](const Profiler::TimerResult& a_result) {
				return a_result.name == a_name;
			});
		if (result == results.end()) {
			return {
				{ "available", false },
				{ "reason", "timer_not_observed" },
			};
		}

		return {
			{ "available", true },
			{ "valid", result->valid },
			{ "activeGpu", result->activeGpu },
			{ "activeCpu", result->activeCpu },
			{ "gpuMilliseconds", result->hasGpu ? json(result->gpuTimeMs) : json(nullptr) },
			{ "gpuAverageMilliseconds", result->hasGpu ? json(result->avgMs) : json(nullptr) },
			{ "gpuP95Milliseconds", result->hasGpu ? json(result->p95Ms) : json(nullptr) },
			{ "cpuMilliseconds", result->hasCpu ? json(result->cpuTimeMs) : json(nullptr) },
			{ "cpuAverageMilliseconds", result->hasCpu ? json(result->cpuAvgMs) : json(nullptr) },
			{ "cpuP95Milliseconds", result->hasCpu ? json(result->cpuP95Ms) : json(nullptr) },
		};
	}

	json CharacterRenderingStatusJson(const Upscaling& a_upscaling)
	{
		const auto namedCounts = [](const auto& keys, const auto& values) {
			json result = json::object();
			for (std::size_t i = 0; i < keys.size(); ++i)
				result[std::string(keys[i])] = values[i];
			return result;
		};
		const auto& settings = a_upscaling.settings;
		const auto focusMask = a_upscaling.GetCharacterFocusMask();
		const auto snapshot =
			NeuralRendering::CharacterRendering::Instance().GetSnapshot();
		const auto rendererSnapshot =
			NeuralRendering::Renderer::Instance().GetSnapshot();
		const auto routeSnapshots = a_upscaling.GetNeuralStereoRouteSnapshot();
		const auto debugView = NeuralRendering::ClampCharacterDebugView(
			settings.neuralCharacterDebugView);
		const auto maskTestMode = NeuralRendering::ClampCharacterMaskTestMode(
			settings.neuralCharacterMaskTestMode);

		json eyes = json::array();
		std::uint32_t currentPreparedCharacterSlotMask = 0;
		std::uint32_t currentEvaluationRequiredCharacterSlotMask = 0;
		std::uint32_t currentSuccessfulCharacterSlotMask = 0;
		std::uint32_t currentAbortedCharacterSlotMask = 0;
		const std::uint32_t observedFrame =
			globals::state ? globals::state->frameCount : 0u;
		for (std::size_t eyeIndex = 0; eyeIndex < (globals::game::isVR ? 2u : 1u); ++eyeIndex) {
			const auto& eye = snapshot.eyes[eyeIndex];
			if (eye.maskPrepared && eye.frame == observedFrame &&
				eye.featureSlot < 32u) {
				currentPreparedCharacterSlotMask |= 1u << eye.featureSlot;
			}
			const auto coveragePreparation = std::ranges::find_if(
				snapshot.preparedFrames, [&](const auto& a_prepared) {
					return eye.maskCoverageReady &&
				           a_prepared.frame == eye.frame;
				});
			const bool coverageMatchesPreparation =
				coveragePreparation != snapshot.preparedFrames.end() &&
				eye.maskCoverageFeatureSlot < coveragePreparation->widths.size() &&
				(coveragePreparation->preparedSlotMask &
					(1u << eye.maskCoverageFeatureSlot)) != 0u &&
				coveragePreparation->sourceWorldFrames[eye.maskCoverageFeatureSlot] ==
					eye.maskCoverageFrame &&
				coveragePreparation->contentSerials[eye.maskCoverageFeatureSlot] != 0 &&
				coveragePreparation->contentSerials[eye.maskCoverageFeatureSlot] ==
					eye.maskCoverageContentSerial &&
				coveragePreparation->widths[eye.maskCoverageFeatureSlot] ==
					eye.maskCoverageWidth &&
				coveragePreparation->heights[eye.maskCoverageFeatureSlot] ==
					eye.maskCoverageHeight;
			json regions = json::array();
			for (const auto& region : eye.regions) {
				regions.push_back({
					{ "minX", region.minX },
					{ "minY", region.minY },
					{ "maxX", region.maxX },
					{ "maxY", region.maxY },
					{ "width", region.maxX > region.minX ? region.maxX - region.minX : 0u },
					{ "height", region.maxY > region.minY ? region.maxY - region.minY : 0u },
					{ "pixels", region.Area() },
				});
			}
			const auto evaluationPixels =
				static_cast<std::uint64_t>(eye.evaluationWidth) *
				eye.evaluationHeight;
			eyes.push_back({
				{ "eye", eyeIndex },
				{ "frame", eye.frame },
				{ "sourceWorldFrame", eye.sourceWorldFrame },
				{ "contentSerial", eye.contentSerial },
				{ "featureSlot", eye.featureSlot },
				{ "evaluationWidth", eye.evaluationWidth },
				{ "evaluationHeight", eye.evaluationHeight },
				{ "evaluationPixels", evaluationPixels },
				{ "eligibleFaceActors", eye.visibleFaces },
				{ "actorEnclosureCountsAvailable", eye.actorEnclosureCountsAvailable },
				{ "eligibleCharacterActors", eye.visibleCharacterRegions },
				{ "selectedCharacterActors", eye.selectedCharacterRegions },
				{ "adaptivelyCulledCharacterActors", eye.adaptivelyCulledCharacterRegions },
				{ "mergedEligibilityRegions", eye.mergedRegions },
				{ "fullEyeEligibilityFallback", eye.fullEyeEligibilityFallback },
				{ "projectionDiagnostics", {
											   { "uncertainActors", eye.projectionUncertainActors },
											   { "clippedGeometry", eye.projectionClippedGeometry },
											   { "fallbackActorFormId", eye.projectionFallbackActorFormId != 0 ? json(eye.projectionFallbackActorFormId) : json(nullptr) },
											   { "fallbackCategory", static_cast<std::uint32_t>(eye.projectionFallbackCategory) },
											   { "fallbackReason", eye.projectionFallbackActorFormId != 0 ? json(NeuralRendering::CharacterProjectionReasonName(eye.projectionFallbackReason)) : json(nullptr) },
										   } },
				{ "eligibilityPixels", eye.roiPixels },
				{ "eligibilityCoveragePercent", eye.roiCoveragePercent },
				{ "computeSubrect", {
										{ "baseX", eye.computeSubrect.baseX },
										{ "baseY", eye.computeSubrect.baseY },
										{ "width", eye.computeSubrect.width },
										{ "height", eye.computeSubrect.height },
										{ "valid", eye.computeSubrect.IsValid() },
									} },
				{ "computeSubrectPixels", eye.computeSubrectPixels },
				{ "computeSubrectCoveragePercent", eye.computeSubrectCoveragePercent },
				{ "maskRoiStatus", eye.maskRoiStatus },
				{ "tileCropStatus", eye.tileCropStatus },
				{ "tileCropSourceFrame", eye.tileCropSourceFrame == std::numeric_limits<std::uint32_t>::max() ? json(nullptr) : json(eye.tileCropSourceFrame) },
				{ "tileCropTileSize", NeuralRendering::kCharacterOccupancyTileSize },
				{ "tileCropOccupiedTiles", eye.tileCropOccupiedTiles },
				{ "tileCropRegions", eye.tileCropRegions },
				{ "packedCropPlanning", NeuralRendering::PackedCropPlanningJson(eye.packedCropPlanning) },
				{ "cropDecision", eye.cropDecision },
				{ "cropQualificationKey", std::to_string(eye.cropQualificationKey) },
				{ "cropCandidate", { { "x", eye.cropCandidate.baseX }, { "y", eye.cropCandidate.baseY }, { "width", eye.cropCandidate.width }, { "height", eye.cropCandidate.height } } },
				{ "maskRoiCurrentFrame", eye.maskRoiCurrentFrame },
				{ "maskRoiGpuProvenEmpty", eye.maskRoiGpuProvenEmpty },
				{ "maskRoiOccupiedTiles", eye.maskRoiOccupiedTiles },
				{ "maskRoiRequiredSubrect", {
												{ "baseX", eye.maskRoiRequiredSubrect.baseX },
												{ "baseY", eye.maskRoiRequiredSubrect.baseY },
												{ "width", eye.maskRoiRequiredSubrect.width },
												{ "height", eye.maskRoiRequiredSubrect.height },
												{ "valid", eye.maskRoiRequiredSubrect.IsValid() },
											} },
				{ "maskRoiReadbackWaitMs", eye.maskRoiReadbackWaitMs },
				{ "maskRoiPlanningCpuMs", eye.maskRoiPlanningCpuMs },
				{ "maskRoiReadbackFenceValue", eye.maskRoiReadbackFenceValue },
				{ "effectiveCategoryMask", eye.effectiveCategoryMask },
				{ "effectiveCategoryStrengths", eye.effectiveCategoryStrengths },
				{ "maskRoiLastFailure", eye.maskRoiLastFailure },
				{ "maskRoiLastFailureResult", eye.maskRoiLastFailureResult },
				{ "maskRoiLastFailureFrame", eye.maskRoiLastFailureFrame != UINT32_MAX ? json(eye.maskRoiLastFailureFrame) : json(nullptr) },
				{ "maskRoiLastFailureWaitMs", eye.maskRoiLastFailureWaitMs },
				{ "maskRoiReadbackAttempts", eye.maskRoiReadbackAttempts },
				{ "maskRoiReadbackSuccesses", eye.maskRoiReadbackSuccesses },
				{ "maskRoiReadbackFallbacks", eye.maskRoiReadbackFallbacks },
				{ "maskPixels", eye.maskCoverageReady ? json(eye.maskPixels) : json(nullptr) },
				{ "maskCoveragePercent", eye.maskCoverageReady ? json(eye.maskCoveragePercent) : json(nullptr) },
				{ "maskCoverageSampleFrame", eye.maskCoverageReady ? json(eye.maskCoverageFrame) : json(nullptr) },
				{ "maskCoverageSampleFeatureSlot", eye.maskCoverageReady ? json(eye.maskCoverageFeatureSlot) : json(nullptr) },
				{ "maskCoverageSampleWidth", eye.maskCoverageReady ? json(eye.maskCoverageWidth) : json(nullptr) },
				{ "maskCoverageSampleHeight", eye.maskCoverageReady ? json(eye.maskCoverageHeight) : json(nullptr) },
				{ "maskCoverageSampleContentSerial", eye.maskCoverageReady ? json(eye.maskCoverageContentSerial) : json(nullptr) },
				{ "maskCoverageSampleAgeFrames", eye.maskCoverageReady ? json(observedFrame - eye.maskCoverageFrame) : json(nullptr) },
				{ "maskCoverageMatchesEvaluation", coverageMatchesPreparation },
				{ "maskCoverageReady", eye.maskCoverageReady },
				{ "maskCoverageMatchesCurrentPolicy", eye.maskCoverageMatchesCurrentPolicy },
				{ "authoredCategoryPixelCountSpace", "active_eye_input_pixels_before_visibility" },
				{ "visibleCategoryPixelCountSpace", "feature18_evaluation_pixels_after_visibility_and_distance_inside_eligibility" },
				{ "authoredCategoryPixels", {
												{ "face", eye.maskCoverageReady ? json(eye.authoredCategoryPixels[0]) : json(nullptr) },
												{ "skin", eye.maskCoverageReady ? json(eye.authoredCategoryPixels[1]) : json(nullptr) },
												{ "hair", eye.maskCoverageReady ? json(eye.authoredCategoryPixels[2]) : json(nullptr) },
												{ "armor", eye.maskCoverageReady ? json(eye.authoredCategoryPixels[3]) : json(nullptr) },
												{ "weapons", eye.maskCoverageReady ? json(eye.authoredCategoryPixels[4]) : json(nullptr) },
											} },
				{ "visibleCategoryPixels", {
											   { "face", eye.maskCoverageReady ? json(eye.visibleCategoryPixels[0]) : json(nullptr) },
											   { "skin", eye.maskCoverageReady ? json(eye.visibleCategoryPixels[1]) : json(nullptr) },
											   { "hair", eye.maskCoverageReady ? json(eye.visibleCategoryPixels[2]) : json(nullptr) },
											   { "armor", eye.maskCoverageReady ? json(eye.visibleCategoryPixels[3]) : json(nullptr) },
											   { "weapons", eye.maskCoverageReady ? json(eye.visibleCategoryPixels[4]) : json(nullptr) },
										   } },
				{ "visibilityRejectedPixels", eye.maskCoverageReady ? json(eye.visibilityRejectedPixels) : json(nullptr) },
				{ "distanceRejectedPixels", eye.maskCoverageReady ? json(eye.distanceRejectedPixels) : json(nullptr) },
				{ "zeroCoverageBypassRequested", eye.zeroCoverageBypassRequested },
				{ "zeroCoverageBypassResolved", eye.zeroCoverageBypassResolved },
				{ "zeroCoverageBypassedFeature18", eye.zeroCoverageBypassed },
				{ "feature18EvaluationSucceeded", eye.feature18EvaluationSucceeded },
				{ "zeroCoverageCpuProven", eye.zeroCoverageCpuProven },
				{ "emptyProof", NeuralRendering::GetCharacterEmptyProofName(eye.emptyProof) },
				{ "sourceCaptureSerial", eye.sourceCaptureSerial },
				{ "feature18Disposition", NeuralRendering::GetCharacterFeature18DispositionName(eye.feature18Disposition) },
				{ "depthCoordinates", {
										  { "valid", eye.depthCoordinatesValid },
										  { "authoredStereoWidth", eye.authoredStereoWidth },
										  { "authoredDepthHeight", eye.authoredDepthHeight },
										  { "authoredEyeBaseX", eye.authoredEyeBaseX },
										  { "authoredCropGlobalLeft", eye.authoredEyeBaseX + eye.inputCropLeft },
										  { "authoredCropGlobalRight", eye.authoredEyeBaseX + eye.inputCropLeft + eye.inputCropWidth },
										  { "authoredCropTop", eye.inputCropTop },
										  { "authoredCropBottom", eye.inputCropTop + eye.inputCropHeight },
										  { "currentDepthWidth", eye.currentDepthWidth },
										  { "currentDepthHeight", eye.currentDepthHeight },
										  { "inputCropLeft", eye.inputCropLeft },
										  { "inputCropTop", eye.inputCropTop },
										  { "inputCropWidth", eye.inputCropWidth },
										  { "inputCropHeight", eye.inputCropHeight },
										  { "capturedJitterX", eye.capturedJitterX },
										  { "capturedJitterY", eye.capturedJitterY },
										  { "mapping", "output_uv_to_eye_local_crop_then_global_eye_base" },
									  } },
				{ "outputCoordinates", {
										   { "cropLeft", eye.outputCropLeft },
										   { "cropTop", eye.outputCropTop },
										   { "cropWidth", eye.outputCropWidth },
										   { "cropHeight", eye.outputCropHeight },
										   { "maskIsCropLocal", true },
									   } },
				{ "maskPrepared", eye.maskPrepared },
				{ "evaluationRequired", eye.evaluationRequired },
				{ "eligibilityRegions", std::move(regions) },
			});
		}
		const auto currentPreparation = std::ranges::find_if(
			snapshot.preparedFrames, [&](const auto& a_prepared) {
				return a_prepared.frame == observedFrame;
			});
		const bool currentPreparationFound =
			currentPreparation != snapshot.preparedFrames.end();
		if (currentPreparationFound) {
			currentPreparedCharacterSlotMask = currentPreparation->preparedSlotMask;
			currentEvaluationRequiredCharacterSlotMask =
				currentPreparation->evaluationRequiredSlotMask;
			currentSuccessfulCharacterSlotMask =
				currentPreparation->successfulSlotMask;
			currentAbortedCharacterSlotMask =
				currentPreparation->abortedSlotMask;
		}
		const std::uint32_t lastFeatureSlotMask =
			rendererSnapshot.performance.lastFeatureSlotMask;
		constexpr std::uint32_t kLogicalFeatureSlotMask = 0x0Fu;
		constexpr auto kPhysicalFeatureSlotMask = NeuralRendering::RegionRouteMask(kLogicalFeatureSlotMask);
		const std::uint32_t lastLogicalFeatureSlotMask =
			NeuralRendering::LogicalRegionMask(lastFeatureSlotMask);
		const std::uint32_t lastFeatureLogicalEyeCount =
			rendererSnapshot.performance.lastFeatureLogicalEyeCount;
		const auto attributedPreparation = std::ranges::find_if(
			snapshot.preparedFrames, [&](const auto& a_prepared) {
				return a_prepared.frame ==
			           rendererSnapshot.performance.lastFeatureFrameId;
			});
		const bool attributedPreparationFound =
			attributedPreparation != snapshot.preparedFrames.end();
		const std::uint32_t preparedCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->preparedSlotMask :
				0u;
		const std::uint32_t evaluationRequiredCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->evaluationRequiredSlotMask :
				0u;
		const std::uint32_t bypassRequestedCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->bypassRequestedSlotMask :
				0u;
		const std::uint32_t resolutionRecordedCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->resolutionRecordedSlotMask :
				0u;
		const std::uint32_t evaluatedCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->evaluatedSlotMask :
				0u;
		const std::uint32_t successfulCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->successfulSlotMask :
				0u;
		const std::uint32_t bypassedCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->bypassedSlotMask :
				0u;
		const std::uint32_t abortedCharacterSlotMask =
			attributedPreparationFound ?
				attributedPreparation->abortedSlotMask :
				0u;
		auto expectedEvaluationMask = [](
										  std::uint32_t a_preparedMask,
										  std::uint32_t a_requiredMask) noexcept {
			return a_preparedMask & a_requiredMask;
		};
		const std::uint32_t expectedFeatureSlotMask =
			expectedEvaluationMask(
				preparedCharacterSlotMask,
				evaluationRequiredCharacterSlotMask);
		const std::uint32_t currentExpectedFeatureSlotMask =
			expectedEvaluationMask(
				currentPreparedCharacterSlotMask,
				currentEvaluationRequiredCharacterSlotMask);
		const auto& executionPlan = rendererSnapshot.performance.lastExecutionPlan;
		auto resolveExpectedPhysicalSlots = [&](
												std::uint32_t a_logicalMask,
												std::uint32_t& a_physicalMask,
												std::uint32_t& a_evaluationCount) noexcept {
			a_physicalMask = 0u;
			a_evaluationCount = 0u;
			if (!executionPlan || !a_logicalMask ||
				(a_logicalMask & ~kLogicalFeatureSlotMask) != 0u)
				return false;
			a_physicalMask = executionPlan->physicalSlotMask & NeuralRendering::RegionRouteMask(a_logicalMask);
			a_evaluationCount = static_cast<std::uint32_t>(std::popcount(a_physicalMask));
			if (NeuralRendering::LogicalRegionMask(a_physicalMask) != a_logicalMask)
				return false;
			return true;
		};
		std::uint32_t expectedPhysicalFeatureSlotMask = 0u;
		std::uint32_t expectedFeatureEvaluationCount = 0u;
		const bool expectedFeatureRegionCountsValid =
			resolveExpectedPhysicalSlots(
				expectedFeatureSlotMask,
				expectedPhysicalFeatureSlotMask,
				expectedFeatureEvaluationCount);
		std::uint32_t sampledScopeExpectedPhysicalSlotMask = 0u;
		std::uint32_t sampledScopeExpectedEvaluationCount = 0u;
		const bool sampledScopeRegionCountsValid =
			resolveExpectedPhysicalSlots(
				lastLogicalFeatureSlotMask,
				sampledScopeExpectedPhysicalSlotMask,
				sampledScopeExpectedEvaluationCount);
		const std::uint32_t missingPreparedFeatureSlots =
			preparedCharacterSlotMask & ~lastLogicalFeatureSlotMask;
		const std::uint32_t missingExpectedFeatureSlots =
			expectedFeatureSlotMask & ~lastLogicalFeatureSlotMask;
		const std::uint32_t unexpectedFeatureSlots =
			lastLogicalFeatureSlotMask & ~expectedFeatureSlotMask;
		const std::uint32_t missingExpectedPhysicalFeatureSlots =
			expectedPhysicalFeatureSlotMask & ~lastFeatureSlotMask;
		const std::uint32_t unexpectedPhysicalFeatureSlots =
			lastFeatureSlotMask & ~expectedPhysicalFeatureSlotMask;
		const bool featureTimingIsStereoPair =
			lastFeatureLogicalEyeCount == 2u;
		const bool featureTimingIsEyeSample =
			lastFeatureLogicalEyeCount == 1u;
		const bool featureTimingLogicalEyeCountMatches =
			lastFeatureLogicalEyeCount ==
			static_cast<std::uint32_t>(
				std::popcount(lastLogicalFeatureSlotMask));
		const bool featureTimingPhysicalScopeMatches =
			sampledScopeRegionCountsValid &&
			lastFeatureSlotMask == sampledScopeExpectedPhysicalSlotMask &&
			rendererSnapshot.performance.lastFeatureEvaluationCount ==
				sampledScopeExpectedEvaluationCount &&
			(lastFeatureSlotMask & ~kPhysicalFeatureSlotMask) == 0u;
		const bool featureTimingSlotsMatch =
			lastLogicalFeatureSlotMask != 0u &&
			unexpectedFeatureSlots == 0u &&
			featureTimingLogicalEyeCountMatches &&
			featureTimingPhysicalScopeMatches &&
			(featureTimingIsStereoPair ?
					lastLogicalFeatureSlotMask == expectedFeatureSlotMask :
					featureTimingIsEyeSample);
		const bool featureTimingMatchesPreparedMask =
			attributedPreparationFound && expectedFeatureSlotMask != 0 &&
			expectedFeatureRegionCountsValid && featureTimingSlotsMatch;
		const bool visualIsolationConfigured =
			settings.neuralRenderingEnabled &&
			(settings.neuralCharacterRenderingEnabled || settings.neuralCharacterSceneStrengthsEnabled) &&
			settings.neuralCharacterVisualIsolationEnabled;
		const bool mainCenterCommitForcedStaged =
			visualIsolationConfigured &&
			NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(settings.neuralRenderingMode)) ==
				NeuralRendering::InsertionPoint::UpscaledCenter;
		const bool privateSingleSubrectEnabled =
			settings.neuralRenderingSingleSubrectScale < 1.0f &&
			!(visualIsolationConfigured && !settings.neuralCharacterRenderingEnabled);
		const bool dynamicCharacterRoiEnabled = visualIsolationConfigured && settings.neuralCharacterRenderingEnabled;
		const bool dynamicCharacterSingleRectEnabled =
			dynamicCharacterRoiEnabled;
		auto routeCommittedForCurrentFrame = [observedFrame](
												 const auto& a_route,
												 std::uint32_t a_expectedEyeMask) {
			return a_route.valid && a_route.frame == observedFrame &&
			       a_route.pairComplete &&
			       a_route.appliedEyeMask == a_expectedEyeMask &&
			       a_route.committedEyeMask == a_expectedEyeMask &&
			       a_route.disposition ==
			           Upscaling::NeuralStereoPairDisposition::NeuralPair;
		};
		const std::uint32_t currentMainExpectedEyeMask =
			currentExpectedFeatureSlotMask & 0b0011u;
		const std::uint32_t currentSubmitExpectedEyeMask =
			(currentExpectedFeatureSlotMask & 0b1100u) >> 2u;
		const bool currentMainRouteExpected = currentMainExpectedEyeMask != 0u;
		const bool currentSubmitRouteExpected = currentSubmitExpectedEyeMask != 0u;
		const bool currentMainRouteCommitted =
			routeCommittedForCurrentFrame(
				routeSnapshots[0], currentMainExpectedEyeMask);
		const bool currentSubmitRouteCommitted =
			routeCommittedForCurrentFrame(
				routeSnapshots[1], currentSubmitExpectedEyeMask);
		const bool visualIsolationRouteCommitted =
			(currentMainRouteExpected || currentSubmitRouteExpected) &&
			(!currentMainRouteExpected || currentMainRouteCommitted) &&
			(!currentSubmitRouteExpected || currentSubmitRouteCommitted);
		const bool visualIsolationEffective =
			visualIsolationConfigured && currentPreparationFound &&
			currentExpectedFeatureSlotMask != 0u &&
			(currentSuccessfulCharacterSlotMask &
				currentExpectedFeatureSlotMask) ==
				currentExpectedFeatureSlotMask &&
			(currentAbortedCharacterSlotMask &
				currentExpectedFeatureSlotMask) == 0u &&
			visualIsolationRouteCommitted;

		return {
			{ "settings", {
							  { "enabled", settings.neuralCharacterRenderingEnabled },
							  { "sceneStrengthsEnabled", settings.neuralCharacterSceneStrengthsEnabled },
							  { "scope", settings.neuralCharacterRenderingEnabled ? "actors_only" : settings.neuralCharacterSceneStrengthsEnabled ? "scene_adjustments" :
																																					"off" },
							  { "characterVisualIsolationEnabled", settings.neuralCharacterVisualIsolationEnabled },
							  { "faces", settings.neuralCharacterFacesEnabled },
							  { "skin", settings.neuralCharacterSkinEnabled },
							  { "hair", settings.neuralCharacterHairEnabled },
							  { "humans", settings.neuralCharacterHumansEnabled },
							  { "otherHumanoids", settings.neuralCharacterOtherHumanoidsEnabled },
							  { "creatures", settings.neuralCharacterCreaturesEnabled },
							  { "animals", settings.neuralCharacterAnimalsEnabled },
							  { "otherActors", settings.neuralCharacterOtherActorsEnabled },
							  { "armor", settings.neuralCharacterArmorEnabled },
							  { "weapons", settings.neuralCharacterWeaponsEnabled },
							  { "providerBlending", settings.neuralCharacterProviderBlending },
							  { "packedCrops", settings.neuralCharacterPackedCrops },
							  { "faceStrength", settings.neuralCharacterFaceStrength },
							  { "skinStrength", settings.neuralCharacterSkinStrength },
							  { "hairStrength", settings.neuralCharacterHairStrength },
							  { "armorStrength", settings.neuralCharacterArmorStrength },
							  { "weaponsStrength", settings.neuralCharacterWeaponsStrength },
							  { "maximumDistanceMeters", settings.neuralCharacterMaximumDistanceMeters },
							  { "adaptiveRoiSelection", settings.neuralCharacterAdaptiveRoiSelectionEnabled },
							  { "focusScale", settings.neuralCharacterFocusScale },
							  { "focusMask", { { "configuredFov", focusMask.configuredFov },
												 { "visibleScale", focusMask.visibleScale },
												 { "effectiveScale", focusMask.visibleScale * settings.neuralCharacterFocusScale },
												 { "horizontalScale", focusMask.horizontalScale },
												 { "eyeOffsets", focusMask.offsets },
												 { "exclusionActive", FoveatedCommon::IsActiveCoverage(settings.neuralCharacterFocusScale) } } },
							  { "experimentalCurrentContext", settings.neuralCharacterCurrentContextEnabled },
							  { "experimentalGpuMaskSupport", settings.neuralCharacterGpuMaskSupportEnabled },
							  { "minimumFacePixelSize", settings.neuralCharacterMinimumFacePixelSize },
							  { "cropMode", settings.neuralCharacterCropMode },
							  { "roiMargin", settings.neuralCharacterRoiMargin },
							  { "roiHoldFrames", settings.neuralCharacterRoiHoldFrames },
							  { "depthAwareFeather", settings.neuralCharacterDepthAwareFeatherEnabled },
							  { "visibilityDepthTest", settings.neuralCharacterVisibilityDepthTestEnabled },
							  { "featherRadius", settings.neuralCharacterFeatherRadius },
							  { "featherDepthThreshold", settings.neuralCharacterDepthThreshold },
							  { "debugView", GetCharacterDebugViewName(debugView) },
							  { "debugViewValue", static_cast<std::uint32_t>(debugView) },
							  { "maskTestMode", GetCharacterMaskTestModeName(maskTestMode) },
							  { "maskTestModeValue", static_cast<std::uint32_t>(maskTestMode) },
						  } },
			{ "capability", {
								{ "visualMasking", {
													   { "implemented", snapshot.visualMaskImplemented },
													   { "providerValidated", snapshot.visualMaskProviderValidated },
													   { "status", settings.neuralCharacterProviderBlending ? "provider_alpha_with_csx_ownership" : "csx_output_composite" },
													   { "statusScope", "configured_policy" },
													   { "publicProductSemanticsDescribed", true },
													   { "exactBindingContractPublished", false },
													   { "mechanism", settings.neuralCharacterProviderBlending ? "provider_alpha_plus_csx_output_composite_r8" : snapshot.visualMaskMechanism },
													   { "format", {
																	   { "value", "R8_UNORM" },
																	   { "experimental", true },
																	   { "providerDeclared", false },
																   } },
													   { "valueRange", {
																		   { "value", "0..1" },
																		   { "experimental", true },
																		   { "providerDeclared", false },
																	   } },
													   { "scope", settings.neuralCharacterProviderBlending ? "per_eye_provider_blend_and_output_composite" : "per_eye_output_composite" },
													   { "feature18UseAutoMask", rendererSnapshot.useAutoMask },
													   { "feature18ControlMaskPresent", rendererSnapshot.nativeControlMask },
													   { "feature18ProviderBlending", rendererSnapshot.providerBlending },
													   { "feature18UIAlphaProtection", rendererSnapshot.providerBlending && !rendererSnapshot.nativeControlMask },
													   { "feature18RequestFrame", rendererSnapshot.frameId },
													   { "feature18InvocationMatchesEvidenceFrame", rendererSnapshot.frameId == observedFrame },
												   } },
								{ "visualIsolation", {
														 { "requested", settings.neuralCharacterVisualIsolationEnabled },
														 { "configured", visualIsolationConfigured },
														 { "active", visualIsolationEffective },
														 { "evidenceFrame", observedFrame },
														 { "expectedFeatureSlotMask", currentExpectedFeatureSlotMask },
														 { "successfulFeatureSlotMask", currentSuccessfulCharacterSlotMask },
														 { "routeCommitted", visualIsolationRouteCommitted },
														 { "mainRouteExpected", currentMainRouteExpected },
														 { "mainRouteCommitted", currentMainRouteCommitted },
														 { "submitRouteExpected", currentSubmitRouteExpected },
														 { "submitRouteCommitted", currentSubmitRouteCommitted },
														 { "guarantee", "feature18_output_composited_only_on_csx_mask_support" },
														 { "finalVisibilityClassificationGuaranteed", false },
														 { "requestedOutputCommit", settings.neuralRenderingDirectCommit ? "direct" : "staged" },
														 { "effectiveUpscaledCenterOutputCommit", mainCenterCommitForcedStaged ? "staged" : (settings.neuralRenderingDirectCommit ? "direct" : "staged") },
														 { "mainCenterCommitForcedStaged", mainCenterCommitForcedStaged },
														 { "mainCenterBaseline", "existing_normal_dlss_center" },
														 { "submitFloatBaseline", "existing_normal_dlss_center" },
														 { "disabledPurpose", "normal_full_center_feature18_control" },
														 { "emptyStereoPairPolicy", settings.neuralCharacterRenderingEnabled ? "bypass_empty_eye_evaluate_nonempty_eye" : "evaluate_scene_without_actors" },
													 } },
								{ "computeRoi", {
													{ "supported", snapshot.computeRoiSupported },
													{ "dynamicCharacterRoiEnabled", dynamicCharacterRoiEnabled },
													{ "dynamicCharacterSingleRectEnabled", dynamicCharacterSingleRectEnabled },
													{ "privateSingleSubrectEnabled", dynamicCharacterRoiEnabled || privateSingleSubrectEnabled },
													{ "privateSingleSubrectScale", settings.neuralRenderingSingleSubrectScale },
													{ "source", dynamicCharacterRoiEnabled ? "current_cpu_material_geometry" : "configured_nr_region" },
													{ "planningRequiresGpuReadback", false },
													{ "planningWaitsForGpu", false },
													{ "gpuBoundsReadbackOptional", true },
													{ "reason", snapshot.computeRoiReason },
													{ "resolvedMode", dynamicCharacterSingleRectEnabled ? "dynamic_character_single_rect_inference" : (privateSingleSubrectEnabled ? "static_centered_single_rect_inference" : "full_frame_inference") },
													{ "inferenceRestrictedToRois", dynamicCharacterRoiEnabled || privateSingleSubrectEnabled },
													{ "preciseMaskAuthority", "csx_selected_actor_material_mask" },
												} },
								{ "categoryProvenance", {
															{ "vrAttachmentFormat", "R16G16_UNORM" },
															{ "legacyAttachmentFormat", "R16_UNORM" },
															{ "vrBytesPerPixel", 4 },
															{ "legacyBytesPerPixel", 2 },
															{ "additionalVrBytesPerPixel", 2 },
															{ "inverseVertexAoBits", 16 },
															{ "attachmentAllocatedWhenFeatureDisabled", true },
															{ "frozenDepthSnapshotConditional", true },
														} },
							} },
			{ "runtime", {
							 { "status", snapshot.status },
							 { "detail", snapshot.detail },
							 { "observations", snapshot.observations },
							 { "observationFrame", snapshot.observationFrame != std::numeric_limits<std::uint32_t>::max() ? json(snapshot.observationFrame) : json(nullptr) },
							 { "currentObservations", snapshot.currentObservations },
							 { "currentActorGroups", namedCounts(NeuralRendering::kCharacterActorGroupKeys, snapshot.currentActorGroups) },
							 { "currentExcludedActorGroups", namedCounts(NeuralRendering::kCharacterActorGroupKeys, snapshot.currentExcludedActorGroups) },
							 { "currentActorGroupReasons", namedCounts(NeuralRendering::kCharacterActorGroupReasonKeys, snapshot.currentActorGroupReasons) },
							 { "currentSkinnedBounds", snapshot.currentSkinnedBounds },
							 { "currentConservativeBounds", snapshot.currentConservativeBounds },
							 { "currentUnboundedGeometry", snapshot.currentUnboundedGeometry },
							 { "currentBoundsBoneBudgetUsed", snapshot.currentBoundsBoneBudgetUsed },
							 { "observationCapacityDrops", snapshot.observationCapacityDrops },
							 { "currentCategoryObservations", {
																  { "face", snapshot.currentCategoryObservations[0] },
																  { "skin", snapshot.currentCategoryObservations[1] },
																  { "hair", snapshot.currentCategoryObservations[2] },
																  { "armor", snapshot.currentCategoryObservations[3] },
																  { "weapons", snapshot.currentCategoryObservations[4] },
															  } },
							 { "currentClassificationRejections", {
																	  { "player", snapshot.currentClassificationRejections[0] },
																	  { "blendedMaterial", snapshot.currentClassificationRejections[1] },
																	  { "alphaTestAndBlend", snapshot.currentClassificationRejections[2] },
																	  { "ambiguousFaceGen", snapshot.currentClassificationRejections[3] },
																	  { "unsupportedMaterial", snapshot.currentClassificationRejections[4] },
																  } },
							 { "classificationRejections", {
															   { "player", snapshot.classificationRejections[0] },
															   { "blendedMaterial", snapshot.classificationRejections[1] },
															   { "alphaTestAndBlend", snapshot.classificationRejections[2] },
															   { "ambiguousFaceGen", snapshot.classificationRejections[3] },
															   { "unsupportedMaterial", snapshot.classificationRejections[4] },
														   } },
							 { "earlyMaskBounds", {
													  { "queued", snapshot.earlyMaskBounds.queued },
													  { "ringBusy", snapshot.earlyMaskBounds.ringBusy },
													  { "polls", snapshot.earlyMaskBounds.polls },
													  { "pending", snapshot.earlyMaskBounds.pending },
													  { "ready", snapshot.earlyMaskBounds.ready },
													  { "used", snapshot.earlyMaskBounds.used },
													  { "geometryFallbacks", snapshot.earlyMaskBounds.geometryFallbacks },
													  { "failures", snapshot.earlyMaskBounds.failures },
													  { "lastQueuedFrame", snapshot.earlyMaskBounds.lastQueuedFrame },
													  { "lastUsedSourceFrame", snapshot.earlyMaskBounds.lastUsedSourceFrame },
													  { "readbackBytes", snapshot.earlyMaskBounds.readbackBytes },
													  { "lastPollCpuMs", snapshot.earlyMaskBounds.lastPollCpuMs },
													  { "lastPollCpuAvailable", snapshot.earlyMaskBounds.lastPollCpuAvailable },
													  { "lastFailure", snapshot.earlyMaskBounds.lastFailure },
													  { "lastFailureResult", snapshot.earlyMaskBounds.lastFailureResult },
												  } },
							 { "categoryCaptureAttempts", snapshot.categoryCaptureAttempts },
							 { "categoryCaptureSuccesses", snapshot.categoryCaptureSuccesses },
							 { "categoryCaptureFailures", snapshot.categoryCaptureFailures },
							 { "categoryCaptureEmptyBypasses", snapshot.categoryCaptureEmptyBypasses },
							 { "categoryCaptureReuses", snapshot.categoryCaptureReuses },
							 { "categoryCaptureFrame", snapshot.categoryCaptureReady ? json(snapshot.categoryCaptureFrame) : json(nullptr) },
							 { "categoryCaptureReady", snapshot.categoryCaptureReady },
							 { "categoryCaptureEmpty", snapshot.categoryCaptureEmpty },
							 { "authoredMaskCoverageSampleIntervalFrames", NeuralRendering::CharacterPolicy::kCoverageSampleIntervalFrames },
							 { "gpuCoverageSamplingRequiresDebugView", true },
							 { "gpuCoverageSamplingActive", debugView != NeuralRendering::CharacterDebugView::Off },
							 { "forcedMaskCoverageSampleIntervalFrames", NeuralRendering::CharacterPolicy::kCoverageSampleIntervalFrames },
							 { "preparationAttempts", snapshot.preparationAttempts },
							 { "preparationSuccesses", snapshot.preparationSuccesses },
							 { "preparationFailures", snapshot.preparationFailures },
							 { "lastPreparationFailure", snapshot.lastPreparationFailure.sequence ? json{ { "sequence", snapshot.lastPreparationFailure.sequence }, { "detail", snapshot.lastPreparationFailure.detail }, { "frame", snapshot.lastPreparationFailure.frame }, { "sourceWorldFrame", snapshot.lastPreparationFailure.sourceWorldFrame }, { "capturedFrame", snapshot.lastPreparationFailure.capturedFrame }, { "generation", snapshot.lastPreparationFailure.generation }, { "featureSlot", snapshot.lastPreparationFailure.featureSlot }, { "eye", snapshot.lastPreparationFailure.eye }, { "requestedCategories", snapshot.lastPreparationFailure.requestedCategories }, { "capturedCategories", snapshot.lastPreparationFailure.capturedCategories } } : json(nullptr) },
							 { "readbackDrops", snapshot.readbackDrops },
							 { "provenEmptyFeatureBypassRequests", snapshot.provenEmptyFeatureBypassRequests },
							 { "provenEmptyFeatureBypasses", snapshot.provenEmptyFeatureBypasses },
							 { "currentPreparedCharacterSlotMask", currentPreparedCharacterSlotMask },
							 { "currentPreparationFound", currentPreparationFound },
							 { "currentBypassRequestedSlotMask", currentPreparationFound ? currentPreparation->bypassRequestedSlotMask : 0u },
							 { "currentResolutionRecordedSlotMask", currentPreparationFound ? currentPreparation->resolutionRecordedSlotMask : 0u },
							 { "currentEvaluatedSlotMask", currentPreparationFound ? currentPreparation->evaluatedSlotMask : 0u },
							 { "currentSuccessfulSlotMask", currentPreparationFound ? currentPreparation->successfulSlotMask : 0u },
							 { "currentBypassedSlotMask", currentPreparationFound ? currentPreparation->bypassedSlotMask : 0u },
							 { "currentAbortedSlotMask", currentPreparationFound ? currentPreparation->abortedSlotMask : 0u },
							 { "eyes", std::move(eyes) },
						 } },
			{ "profiling", {
							   { "categoryCapture", ProfileTimerJson("Upscaling::DLSS5CharacterCategoryCapture") },
							   { "maskGeneration", ProfileTimerJson("Upscaling::DLSS5CharacterMask") },
							   { "roiSetup", ProfileTimerJson("Upscaling::DLSS5CharacterRoiSetup") },
							   { "dlss5Evaluation", {
														{ "perEye", ProfileTimerJson("Upscaling::DLSSNeuralRendering") },
														{ "batchedStereo", ProfileTimerJson("Upscaling::DLSSNeuralRenderingStereo") },
														{ "sequentialStereo", ProfileTimerJson("Upscaling::DLSSNeuralRenderingSequentialStereo") },
													} },
							   { "lastFeature18GpuSample", {
															   { "available", rendererSnapshot.performance.lastFeatureFrameId != std::numeric_limits<std::uint32_t>::max() },
															   { "frame", rendererSnapshot.performance.lastFeatureFrameId != std::numeric_limits<std::uint32_t>::max() ? json(rendererSnapshot.performance.lastFeatureFrameId) : json(nullptr) },
															   { "gpuMicroseconds", rendererSnapshot.performance.lastFeatureGpuMicroseconds },
															   { "pixelCount", rendererSnapshot.performance.lastFeaturePixelCount },
															   { "evaluationCount", rendererSnapshot.performance.lastFeatureEvaluationCount },
															   { "slotMask", lastFeatureSlotMask },
															   { "physicalSlotMask", lastFeatureSlotMask },
															   { "logicalSlotMask", lastLogicalFeatureSlotMask },
															   { "logicalEyeCount", lastFeatureLogicalEyeCount },
															   { "insertionPoint", NeuralRendering::GetInsertionPointName(rendererSnapshot.performance.lastInsertionPoint) },
															   { "preparedCharacterSlotMask", preparedCharacterSlotMask },
															   { "evaluationRequiredCharacterSlotMask", evaluationRequiredCharacterSlotMask },
															   { "bypassRequestedCharacterSlotMask", bypassRequestedCharacterSlotMask },
															   { "resolutionRecordedCharacterSlotMask", resolutionRecordedCharacterSlotMask },
															   { "evaluatedCharacterSlotMask", evaluatedCharacterSlotMask },
															   { "successfulCharacterSlotMask", successfulCharacterSlotMask },
															   { "bypassedCharacterSlotMask", bypassedCharacterSlotMask },
															   { "abortedCharacterSlotMask", abortedCharacterSlotMask },
															   { "expectedFeatureSlotMask", expectedFeatureSlotMask },
															   { "expectedPhysicalFeatureSlotMask", expectedFeatureRegionCountsValid ? json(expectedPhysicalFeatureSlotMask) : json(nullptr) },
															   { "expectedFeatureEvaluationCount", expectedFeatureRegionCountsValid ? json(expectedFeatureEvaluationCount) : json(nullptr) },
															   { "expectedFeatureRegionCountsValid", expectedFeatureRegionCountsValid },
															   { "preparedFrameFound", attributedPreparationFound },
															   { "identityStrength", "legacy_frame_only_diagnostic" },
															   { "physicalPlanAvailable", executionPlan.has_value() },
															   { "physicalPlanSource", executionPlan ? "frozen_execution" : "unavailable_capture_evidence_required" },
															   { "submissionId", executionPlan ? json(std::to_string(executionPlan->submissionId)) : json(nullptr) },
															   { "generation", executionPlan ? json(std::to_string(executionPlan->generation)) : json(nullptr) },
															   { "transactionEvidencePath", "neuralRendering.captureEvidence.routes[].executionEvidence" },
															   { "missingPreparedFeatureSlotMask", missingPreparedFeatureSlots },
															   { "missingExpectedFeatureSlotMask", missingExpectedFeatureSlots },
															   { "unexpectedFeatureSlotMask", unexpectedFeatureSlots },
															   { "missingExpectedPhysicalFeatureSlotMask", expectedFeatureRegionCountsValid ? json(missingExpectedPhysicalFeatureSlots) : json(nullptr) },
															   { "unexpectedPhysicalFeatureSlotMask", expectedFeatureRegionCountsValid ? json(unexpectedPhysicalFeatureSlots) : json(nullptr) },
															   { "sampledScopeExpectedPhysicalSlotMask", sampledScopeRegionCountsValid ? json(sampledScopeExpectedPhysicalSlotMask) : json(nullptr) },
															   { "sampledScopeExpectedEvaluationCount", sampledScopeRegionCountsValid ? json(sampledScopeExpectedEvaluationCount) : json(nullptr) },
															   { "sampledScopeRegionCountsValid", sampledScopeRegionCountsValid },
															   { "logicalEyeCountMatchesSlotMask", featureTimingLogicalEyeCountMatches },
															   { "physicalScopeMatchesPreparation", featureTimingPhysicalScopeMatches },
															   { "physicalScopeMatchesExecution", featureTimingPhysicalScopeMatches },
															   { "correlationScope", featureTimingIsStereoPair ? "stereo_pair" : (featureTimingIsEyeSample ? "eye_sample" : "invalid") },
															   { "coversPreparedStereoPair", featureTimingIsStereoPair && featureTimingMatchesPreparedMask && lastLogicalFeatureSlotMask == expectedFeatureSlotMask },
															   { "matchesPreparedCharacterMask", featureTimingMatchesPreparedMask },
														   } },
							   { "composite", ProfileTimerJson("Upscaling::DLSS5CharacterComposite") },
							   { "total", {
											  { "available", false },
											  { "reason", "D3D11 profile components and asynchronous D3D12 Feature 18 samples are exposed separately; no uncorrelated sum is reported" },
										  } },
						   } },
		};
	}

	json NeuralNativeStartupJson(const NeuralRendering::RendererSnapshot& snapshot)
	{
		json estimates = json::array();
		for (std::size_t slot = 0; slot < snapshot.nativeMemoryKeys.size(); ++slot) {
			if (!snapshot.nativeMemoryKeys[slot] || !snapshot.nativeMemoryEstimates[slot])
				continue;
			const auto& key = *snapshot.nativeMemoryKeys[slot];
			const auto& estimate = *snapshot.nativeMemoryEstimates[slot];
			estimates.push_back({ { "slot", slot }, { "runtimeVersion", key.runtimeVersion }, { "network", key.network },
				{ "inputWidth", key.creation.input.width }, { "inputHeight", key.creation.input.height },
				{ "outputWidth", key.creation.output.width }, { "outputHeight", key.creation.output.height },
				{ "colorWidth", key.color.width }, { "colorHeight", key.color.height },
				{ "colorFormat", key.colorFormat }, { "outputFormat", key.outputFormat }, { "motionFormat", key.motionFormat },
				{ "upscaling", key.upscaling }, { "providerBlending", key.providerBlending }, { "controlMask", key.controlMask },
				{ "estimatedBytes", estimate.bytes }, { "calibrated", estimate.calibrated }, { "observedProcessGrowthBytes", estimate.observed ? json(estimate.observedProcessGrowth) : json(nullptr) },
				{ "observedProviderGrowthBytes", estimate.observedProviderGrowth ? json(*estimate.observedProviderGrowth) : json(nullptr) },
				{ "scratchRequestedBytes", estimate.scratchBytes ? json(*estimate.scratchBytes) : json(nullptr) } });
		}
		const auto& pending = snapshot.nativeStartup;
		return { { "pending", pending.active }, { "slot", pending.active ? json(pending.slot) : json(nullptr) },
			{ "stage", !pending.active ? "idle" : pending.evaluated ? "initial_evaluation" :
																	  "creation" },
			{ "readySlotMask", snapshot.nativeReadySlotMask }, { "reservedBytes", snapshot.nativeStartupReservedBytes },
			{ "estimates", std::move(estimates) }, { "exactNativeAllocationBytes", nullptr } };
	}

	json NeuralMemoryRecoveryJson(const NeuralRendering::MemoryRecoveryPolicy& policy)
	{
		using Policy = NeuralRendering::MemoryRecoveryPolicy;
		const auto headroomHealthyMs = policy.healthyWindow && policy.lastHealthySampleMs >= policy.healthySinceMs ?
		                                   policy.lastHealthySampleMs - policy.healthySinceMs :
		                                   0;
		const auto activeHealthyMs = policy.activeWindow && policy.lastActiveSampleMs >= policy.activeSinceMs ?
		                                 policy.lastActiveSampleMs - policy.activeSinceMs :
		                                 0;
		return {
			{ "phase", NeuralRendering::ToString(policy.phase) },
			{ "startupKind", NeuralRendering::ToString(policy.startupKind) },
			{ "budgetValid", policy.sample.valid },
			{ "budgetResult", policy.sample.result },
			{ "sampleSimulated", policy.sample.simulated },
			{ "sampledAtMilliseconds", policy.sample.sampledAtMs },
			{ "retryAfterMilliseconds", policy.retryAfterMs },
			{ "retryLevel", policy.retryLevel },
			{ "budgetBytes", policy.sample.budgetBytes },
			{ "usageBytes", policy.sample.usageBytes },
			{ "headroomBytes", policy.sample.Headroom() },
			{ "reserveBytes", NeuralRendering::MemoryHeadroomPolicy::Reserve(policy.sample.budgetBytes) },
			{ "allocationCapacityBytes", NeuralRendering::MemoryHeadroomPolicy::Capacity(policy.sample, policy.pendingBytes) },
			{ "estimatedAdditionalBytes", policy.requiredBytes },
			{ "pendingAllocationBytes", policy.pendingBytes },
			{ "admissionDemandBytes", policy.admissionDemandBytes },
			{ "observedRecoveryDemandBytes", policy.observedRecoveryDemandBytes },
			{ "failedAdmissionBarrier", policy.failedAdmissionBarrier },
			{ "rapidRelapses", policy.rapidRelapses },
			{ "rebuildAttempts", policy.rebuildAttempts },
			{ "demandProbes", policy.demandProbes },
			{ "headroomHealthyMilliseconds", headroomHealthyMs },
			{ "activeHealthyMilliseconds", activeHealthyMs },
			{ "minimumOffMilliseconds", Policy::kMinimumOffMs },
			{ "stableHeadroomMilliseconds", Policy::kStableHeadroomMs },
			{ "probationMilliseconds", Policy::kProbationMs },
			{ "retryResetActiveMilliseconds", Policy::kRetryResetMs },
			{ "nativeFeatureReserveBytes", nullptr },
			{ "nativeAllocationBytes", nullptr },
			{ "suspensions", policy.suspensions },
			{ "retirements", policy.retirements },
			{ "resumes", policy.resumes },
			{ "outOfMemoryFailures", policy.outOfMemoryFailures },
			{ "dlssWarning", policy.dlssWarning },
			{ "dlssWarnings", policy.dlssWarnings },
			{ "bypasses", policy.bypasses },
		};
	}

	json NeuralStallRecoveryJson(const NeuralRendering::StallRecoveryPolicy& policy)
	{
		using Policy = NeuralRendering::StallRecoveryPolicy;
		return { { "pending", policy.pending }, { "attempts", policy.attempts },
			{ "maximumAttempts", Policy::kMaximumAttempts }, { "pollIntervalMilliseconds", Policy::kPollIntervalMs },
			{ "cooldownMilliseconds", policy.CooldownMs() }, { "maximumWaitMilliseconds", Policy::kMaximumWaitMs },
			{ "failedAtMilliseconds", policy.failedAtMs }, { "lastPollAtMilliseconds", policy.lastPollAtMs },
			{ "issuedFence", policy.fences.issued },
			{ "completedFence", policy.fences.completedKnown ? json(policy.fences.completed) : json(nullptr) },
			{ "completionKnown", policy.fences.completedKnown } };
	}

	json NeuralMemoryRetirementJson(const NeuralRendering::MemoryRetirementPolicy& policy)
	{
		using Policy = NeuralRendering::MemoryRetirementPolicy;
		return { { "backendRetained", policy.backendRetained },
			{ "warmRetirements", policy.warmRetirements }, { "coldEvictions", policy.coldEvictions },
			{ "retiredAtMilliseconds", policy.retiredAtMs }, { "lastReason", NeuralRendering::ToString(policy.lastReason) },
			{ "blockedWindowMilliseconds", Policy::kBlockedWindowMs },
			{ "idleRetentionMilliseconds", Policy::kIdleRetentionMs },
			{ "recoveryRetentionMilliseconds", Policy::kRecoveryRetentionMs } };
	}

	json NeuralMemoryConservationJson(const NeuralRendering::MemoryConservationPolicy& policy)
	{
		using Policy = NeuralRendering::MemoryConservationPolicy;
		return { { "active", policy.active }, { "entries", policy.entries }, { "exits", policy.exits },
			{ "enterReserveMarginBytes", NeuralRendering::MemoryHeadroomPolicy::kConservationMargin },
			{ "exitReserveMarginBytes", NeuralRendering::MemoryHeadroomPolicy::kRecoveryMargin },
			{ "stableHeadroomMilliseconds", Policy::kStableHeadroomMs },
			{ "retiredSlots", policy.retiredSlots }, { "trimmedColorBuffers", policy.trimmedColorBuffers },
			{ "reclaimedLogicalBytes", policy.reclaimedLogicalBytesKnown ? json(policy.reclaimedLogicalBytes) : json(nullptr) },
			{ "reclaimedLogicalBytesKnown", policy.reclaimedLogicalBytesKnown }, { "physicalResidencyMeasured", false },
			{ "byteScope", "cumulative_estimated_net_logical_capacity_reclaimed_excludes_native_allocations" },
			{ "qualityChanged", false } };
	}

	json NeuralRenderingStatusJson(const Upscaling& a_upscaling)
	{
		const auto tuningLimits = NeuralRendering::Runtime::Instance().GetTuningLimits(a_upscaling.settings.neuralRenderingNetwork);
		json featureNetworkPresets = json::array();
		for (const auto preset : NeuralRendering::Runtime::Instance().GetFeatureNetworkPresets())
			featureNetworkPresets.push_back(preset == UINT32_MAX ? json(nullptr) : json(preset));
		const auto snapshot = NeuralRendering::Renderer::Instance().GetSnapshot();
		json evaluationGpuMicroseconds = json::array();
		for (const auto& microseconds : snapshot.performance.lastEvaluationGpuMicroseconds)
			evaluationGpuMicroseconds.push_back(microseconds ? json(*microseconds) : json(nullptr));
		json failuresByStage = json::array();
		for (std::size_t index = 0;
			index < static_cast<std::size_t>(NeuralRendering::RendererStage::Count);
			++index) {
			const auto stage = static_cast<NeuralRendering::RendererStage>(index);
			failuresByStage.push_back({
				{ "stage", NeuralRendering::ToString(stage) },
				{ "stageValue", index },
				{ "failures", snapshot.counters.failuresByStage[index] },
			});
		}

		json slots = json::array();
		for (std::size_t index = 0;
			index < NeuralRendering::Runtime::kFeatureSlotCount;
			++index) {
			slots.push_back({
				{ "slot", index },
				{ "successes", snapshot.counters.slotSuccesses[index] },
				{ "failures", snapshot.counters.slotFailures[index] },
			});
		}

		const auto routeSnapshots = a_upscaling.GetNeuralStereoRouteSnapshot();
		const auto submitCycle = a_upscaling.GetLatestNeuralSubmitCycleSnapshot();
		const uint32_t observedFrame = globals::state ? globals::state->frameCount : 0u;
		const bool submitCycleCurrentFrame =
			submitCycle.entryObserved && submitCycle.frame == observedFrame;
		uint64_t latestRouteSequence = 0;
		json routes = json::array();
		for (const auto& route : routeSnapshots) {
			latestRouteSequence = std::max(latestRouteSequence, route.sequence);
			const bool submitRole =
				route.role == Upscaling::NeuralStereoRouteRole::Submit;
			const bool freshForCurrentFrame = route.valid && route.frame == observedFrame;
			const bool freshForCurrentCycle =
				!submitRole ||
				(submitCycleCurrentFrame && submitCycle.compositorCycle != 0 &&
					route.valid && route.compositorCycle == submitCycle.compositorCycle);
			json eyes = json::array();
			for (uint32_t eye = 0; eye < 2; ++eye) {
				const uint32_t eyeBit = 1u << eye;
				eyes.push_back({
					{ "eye", eye },
					{ "prepared", (route.preparedEyeMask & eyeBit) != 0 },
					{ "attempted", (route.attemptedEyeMask & eyeBit) != 0 },
					{ "applied", (route.appliedEyeMask & eyeBit) != 0 },
					{ "bypassed", (route.bypassedEyeMask & eyeBit) != 0 },
					{ "neuralCommitted", (route.committedEyeMask & eyeBit) != 0 },
					{ "dlssEvaluated", (route.dlssEyeMask & eyeBit) != 0 },
					{ "dlssEvaluationAttempts", route.dlssEvaluationAttemptCount[eye] },
					{ "dlssEvaluationSuccesses", route.dlssEvaluationSuccessCount[eye] },
					{ "feature18EvaluationAttempts", route.featureEvaluationAttemptCount[eye] },
					{ "feature18EvaluationSuccesses", route.featureEvaluationSuccessCount[eye] },
					{ "centerBlendAttempts", route.centerBlendAttemptCount[eye] },
					{ "centerBlendSuccesses", route.centerBlendSuccessCount[eye] },
					{ "lateNeuralBlendAttempts", route.lateNeuralBlendAttemptCount[eye] },
					{ "lateNeuralBlendSuccesses", route.lateNeuralBlendSuccessCount[eye] },
					{ "unexpectedPassCountDetected", (route.unexpectedPassEyeMask & eyeBit) != 0 },
				});
			}
			const auto routeInsertionPoint =
				static_cast<NeuralRendering::InsertionPoint>(route.insertionPoint);
			const auto& temporalAdmission = route.temporalAdmission;
			routes.push_back({
				{ "valid", route.valid },
				{ "role", Upscaling::GetNeuralStereoRouteRoleName(route.role) },
				{ "roleValue", static_cast<uint32_t>(route.role) },
				{ "sequence", route.sequence },
				{ "compositorCycle", route.compositorCycle },
				{ "frame", route.frame },
				{ "fresh", freshForCurrentFrame && freshForCurrentCycle },
				{ "freshForCurrentFrame", freshForCurrentFrame },
				{ "freshForCurrentCycle", freshForCurrentCycle },
				{ "generation", route.generation },
				{ "arrangement", NeuralRendering::GetPipelineArrangementName(
									 static_cast<NeuralRendering::PipelineArrangement>(route.arrangement)) },
				{ "arrangementValue", route.arrangement },
				{ "insertionPoint", NeuralRendering::GetInsertionPointName(routeInsertionPoint) },
				{ "insertionPointValue", route.insertionPoint },
				{ "requested", route.requested },
				{ "eligible", route.eligible },
				{ "sourceBatchEligible", route.sourceBatchEligible },
				{ "sourceSignatureProven", route.sourceSignatureProven },
				{ "pairComplete", route.pairComplete },
				{ "gates", {
							   { "colorBuffersHDRKnown", route.colorBuffersHDRKnown },
							   { "colorBuffersHDR", route.colorBuffersHDRKnown ? json(route.colorBuffersHDR) : json(nullptr) },
							   { "hdrRequired", route.hdrRequired },
							   { "hdrClassification", route.colorBuffersHDRKnown ? (route.colorBuffersHDR ? "hdr" : "ldr") : "unknown" },
							   { "frameGenerationActive", route.frameGenerationActive },
							   { "frameGenerationPassed", route.frameGenerationGatePassed },
							   { "knownMenuContext", temporalAdmission.menuContextActive },
							   { "hardMenuBlocked", route.hardMenuBlocked },
							   { "lateMenuCompositeReady", route.lateMenuCompositeReady },
							   { "csOverlayOpen", route.csOverlayOpen },
							   { "menuContinuityAllowed", route.menuContinuityAllowed },
							   { "gamePaused", temporalAdmission.gamePaused },
							   { "pausedContinuityAllowed", temporalAdmission.pausedContinuityAllowed },
							   { "pausedSubmitContinuityAllowed", temporalAdmission.pausedContinuityAllowed },
							   { "worldFrameStateAvailable", temporalAdmission.worldFrameStateAvailable },
							   { "worldFrameStarted", temporalAdmission.worldFrameStarted },
							   { "worldFrameCompleted", temporalAdmission.worldFrameCompleted },
							   { "retainedWorldFrame", temporalAdmission.retainedWorldFrame },
							   { "temporalSourceFresh", temporalAdmission.temporalSourceFresh },
						   } },
				{ "temporalAdmission", {
										   { "admitted", temporalAdmission.admitted },
										   { "blockReason", NeuralRendering::GetTemporalAdmissionBlockReasonName(temporalAdmission.blockReason) },
										   { "currentFrame", temporalAdmission.currentFrame },
										   { "sourceWorldFrame", temporalAdmission.sourceWorldFrame },
										   { "lastWorldRenderFrame", temporalAdmission.lastWorldRenderFrame },
										   { "lastCompletedWorldRenderFrame", temporalAdmission.lastCompletedWorldRenderFrame },
									   } },
				{ "pairDisposition", Upscaling::GetNeuralStereoPairDispositionName(route.disposition) },
				{ "fallbackReason", Upscaling::GetNeuralStereoFallbackReasonName(route.fallbackReason) },
				{ "unexpectedPassEyeMask", route.unexpectedPassEyeMask },
				{ "eyeMasks", {
								  { "prepared", route.preparedEyeMask },
								  { "attempted", route.attemptedEyeMask },
								  { "applied", route.appliedEyeMask },
								  { "bypassed", route.bypassedEyeMask },
								  { "neuralCommitted", route.committedEyeMask },
								  { "dlss", route.dlssEyeMask },
							  } },
				{ "eyes", std::move(eyes) },
			});
		}

		const bool batchedStereo = a_upscaling.settings.neuralRenderingBatchedStereo;
		const bool directCommit = a_upscaling.settings.neuralRenderingDirectCommit;
		const bool effectiveDirectCommit = NeuralRendering::EffectiveDirectCommit(a_upscaling.GetNeuralRenderingMode(), directCommit);
		const auto insertionPoint = a_upscaling.GetNeuralRenderingInsertionPoint();
		const bool fovRequired = NeuralRendering::RequiresFoveatedMask(a_upscaling.GetNeuralRenderingMode(), a_upscaling.settings.neuralRenderingFovOnly, globals::game::isVR, a_upscaling.settings.neuralRenderingRenderscaleFov);
		const bool fovAvailable = a_upscaling.IsNeuralRenderingFovConfigurationAvailable();
		const auto* prewarmBlocker = NeuralRendering::PrewarmConfigurationBlocker(a_upscaling.settings, globals::game::isVR);
		return {
			{ "apiVersion", 12 },
			{ "renderScalePrerequisite", {
											 { "required", NeuralRendering::RequiresVRRenderScale(globals::game::isVR, a_upscaling.GetNeuralRenderingMode()) },
											 { "available", a_upscaling.IsNeuralRenderingUpscalingAvailable() },
											 { "locked", a_upscaling.IsNeuralRenderingRenderScaleRequired() },
										 } },
			{ "fovPrerequisite", { { "required", fovRequired }, { "available", fovAvailable }, { "reason", fovRequired && !fovAvailable ? "Configure and enable FOV in Upscaling before using FOV-dependent NR" : "ready" } } },
			{ "runtimeSupport", {
									{ "nvidiaGpu", a_upscaling.IsNeuralRenderingHardwareSupported() },
									{ "fullResolution", true },
									{ "foveated", globals::game::isVR },
									{ "reducedResolution", true },
									{ "character", true },
									{ "stereoSubmission", globals::game::isVR },
									{ "requestedConfiguration", NeuralRendering::IsRenderingConfigurationSupported(globals::game::isVR, a_upscaling.GetNeuralRenderingMode()) },
									{ "reason", "Foveated rendering requires Skyrim VR; full-resolution, reduced-resolution and character selection support SE/AE/VR" },
								} },
			{ "requestedConfiguration", a_upscaling.GetNeuralRequestedConfiguration() },
			{ "requestedConfigurationFingerprint", a_upscaling.GetNeuralRequestedConfigurationFingerprint() },
			{ "captureEvidence", a_upscaling.GetNeuralCaptureStatus() },
			{ "sourceTransport", NeuralRendering::Renderer::Instance().GetSourceTransportDiagnostics() },
			{ "lifetimeDiagnostics", NeuralRendering::LifetimeDiagnosticsJson(NeuralRendering::Renderer::Instance().GetLifetimeDiagnostics(), NeuralRendering::Color::Registry::Instance().CaptureEvidenceEnabled()) },
			{ "arrangement", NeuralRendering::GetPipelineArrangementName(a_upscaling.GetNeuralRenderingArrangement()) },
			{ "effectiveExecution", {
										{ "scope", "configured_route_policy_not_execution_evidence" },
										{ "stereoSubmission", globals::game::isVR ? NeuralRendering::GetStereoSubmissionName(batchedStereo) : "mono" },
										{ "outputCommit", NeuralRendering::GetOutputCommitName(effectiveDirectCommit) },
										{ "directCommit", effectiveDirectCommit },
										{ "forcedStaged", directCommit && !effectiveDirectCommit },
										{ "reason", directCommit && !effectiveDirectCommit ? "reduced_resolution_requires_staged_output" : "requested_preference" },
									} },
			{ "implementationMatrix", NeuralImplementationMatrixJson() },
			{ "insertionPointMatrix", NeuralInsertionPointMatrixJson() },
			{ "foveation", FoveationStatusJson(a_upscaling) },
			{ "characterRendering", CharacterRenderingStatusJson(a_upscaling) },
			{ "prewarmConfiguration", {
										  { "supported", prewarmBlocker == nullptr },
										  { "enabled", a_upscaling.settings.neuralRenderingPrewarmEnabled && !prewarmBlocker },
										  { "reason", prewarmBlocker ? prewarmBlocker : (a_upscaling.settings.neuralRenderingPrewarmEnabled ? "supported" : "disabled") },
									  } },
			{ "settings", {
							  { "executionScope", "requested_preferences" },
							  { "enabled", a_upscaling.settings.neuralRenderingEnabled },
							  { "mode", NeuralRendering::GetRenderingModeName(a_upscaling.GetNeuralRenderingMode()) },
							  { "modeValue", static_cast<uint32_t>(a_upscaling.GetNeuralRenderingMode()) },
							  { "fovOnly", a_upscaling.settings.neuralRenderingFovOnly },
							  { "renderscaleFov", a_upscaling.settings.neuralRenderingRenderscaleFov },
							  { "modelResolutionPercent", a_upscaling.settings.neuralRenderingModelResolutionPercent },
							  { "guidedReconstruction", a_upscaling.settings.neuralRenderingGuidedReconstruction },
							  { "guidedConfidenceRejectionPercent", a_upscaling.settings.neuralRenderingConfidenceRejectionPercent },
							  { "experimentalReconstruction", NeuralRendering::ReconstructionTuningJson(a_upscaling.settings.neuralReconstructionTuning) },
							  { "peripheralCompression", a_upscaling.settings.neuralRenderingPeripheralCompressionPercent != 0 },
							  { "peripheralCompressionPercent", a_upscaling.settings.neuralRenderingPeripheralCompressionPercent },
							  { "faceDetailProtectionPercent", a_upscaling.settings.neuralRenderingFaceDetailProtectionPercent },
							  { "pauseInCombat", a_upscaling.settings.neuralRenderingPauseInCombat },
							  { "pressureResolutionEnabled", a_upscaling.settings.neuralRenderingPressureResolutionEnabled },
							  { "prewarmEnabled", a_upscaling.settings.neuralRenderingPrewarmEnabled },
							  { "parallelEyes", a_upscaling.settings.neuralRenderingParallelEyes },
							  { "centralAreaPercent", a_upscaling.settings.neuralRenderingCentralAreaPercent },
							  { "centralFeatherPixels", a_upscaling.settings.neuralRenderingCentralFeatherPixels },
							  { "insertionPoint", NeuralRendering::GetInsertionPointName(insertionPoint) },
							  { "insertionPointValue", static_cast<uint32_t>(insertionPoint) },
							  { "selectedInsertionPoint", NeuralInsertionPointJson(insertionPoint) },
							  { "batchedStereo", batchedStereo },
							  { "directCommit", directCommit },
							  { "stereoSubmission", NeuralRendering::GetStereoSubmissionName(batchedStereo) },
							  { "outputCommit", NeuralRendering::GetOutputCommitName(directCommit) },
							  { "implementation", NeuralRendering::GetImplementationName(batchedStereo, directCommit) },
							  { "comparisonPurpose", NeuralRendering::GetImplementationPurposeName(batchedStereo, directCommit) },
							  { "comparisonPurposeLabel", NeuralRendering::GetImplementationPurpose(batchedStereo, directCommit) },
							  { "selectedImplementation", NeuralImplementationJson(batchedStereo, directCommit) },
							  { "preset", a_upscaling.settings.neuralRenderingPreset },
							  { "intensity", a_upscaling.settings.neuralRenderingIntensity },
							  { "localToneStrength", a_upscaling.settings.neuralRenderingLocalTone },
							  { "localStructureStrength", a_upscaling.settings.neuralRenderingLocalStructure },
							  { "skinStructureStrength", a_upscaling.settings.neuralRenderingSkinStructure },
							  { "style", a_upscaling.settings.neuralRenderingStyle },
							  { "network", a_upscaling.settings.neuralRenderingNetwork },
							  { "useAutoMask", a_upscaling.settings.neuralRenderingAutoMask },
							  { "uiCorrection", a_upscaling.settings.neuralRenderingUICorrection },
							  { "singleSubrectScale", a_upscaling.settings.neuralRenderingSingleSubrectScale },
						  } },
			{ "networkSelection", {
									  { "supported", NeuralRendering::Runtime::Instance().SupportsNetworkSelection() },
									  { "requested", a_upscaling.settings.neuralRenderingNetwork },
									  { "effectivePreset", NeuralRendering::Runtime::Instance().GetNetworkPreset(a_upscaling.settings.neuralRenderingNetwork) },
									  { "savedDefaultPreset", 2 },
									  { "sdkDefaultHint", 0 },
									  { "sdkDefaultTracksDriver", false },
									  { "featurePresets", featureNetworkPresets },
									  { "scope", "native_creation_preset_not_provider_internal_model" },
								  } },
			{ "tuningLimits", {
								  { "intensity", tuningLimits.intensity },
								  { "localToneStrength", tuningLimits.localToneStrength },
								  { "localStructureStrength", tuningLimits.localStructureStrength },
								  { "skinStructureStrength", tuningLimits.skinStructureStrength },
							  } },
			{ "safeControlContract", {
										 { "useAutoMask", {
															  { "fixed", true },
															  { "requiredValue", true },
															  { "policy", "automatic_with_csx_character_output_isolation" },
														  } },
										 { "uiCorrection", { { "fixed", true }, { "requiredValue", false } } },
									 } },
			{ "routeObservation", {
									  { "currentFrame", observedFrame },
									  { "currentSubmitCycle", submitCycleCurrentFrame ? submitCycle.compositorCycle : 0u },
									  { "submitCycleSource", "submit_entry" },
									  { "submitEntryObserved", submitCycle.entryObserved },
									  { "submitCycleCurrentFrame", submitCycleCurrentFrame },
									  { "latestSubmitFrame", submitCycle.frame },
									  { "latestSubmitCycle", submitCycle.compositorCycle },
									  { "latestSequence", latestRouteSequence },
								  } },
			{ "eyeMaskSemantics", {
									  { "prepared", "complete renderer arguments were prepared for the eye" },
									  { "attempted", "NVIDIA Feature 18 evaluation was entered for the eye" },
									  { "applied", "the renderer committed a successful eye output before pair-level fallback" },
									  { "neuralCommitted", "the final coherent stereo pair retained the neural output" },
									  { "unexpectedPassCountDetected", "one or more pass kinds executed more than once for the eye" },
								  } },
			{ "stereoRoutes", std::move(routes) },
			{ "runtime", {
							 { "status", snapshot.status },
							 { "trust", snapshot.trust },
							 { "identityClassification", NeuralRendering::ToString(snapshot.runtimeIdentity.releaseMatch) },
							 { "publisherTrustEstablished", false },
							 { "providerIdentity", {
													   { "exactReleaseMatch", NeuralRendering::ToString(snapshot.runtimeIdentity.releaseMatch) },
													   { "evidence", snapshot.runtimeIdentity.releaseMatch == NeuralRendering::ProviderReleaseMatch::Unknown ? "none" : "locked_file_sha256" },
													   { "signatureStatus", "not_checked" },
													   { "installationOrigin", "unverified" },
													   { "referenceSha256", NeuralRendering::Runtime::Reference().sha256 },
													   { "referencePackage", NeuralRendering::Runtime::Reference().package },
													   { "referenceSource", NeuralRendering::Runtime::Reference().source },
													   { "nativeAbiEvidence", NeuralRendering::ToString(snapshot.runtimeIdentity.initialization) },
													   { "loadedFileIdentity", snapshot.runtimeIdentity.initialization == NeuralRendering::ProviderInitialization::Succeeded ? "verified_at_initialization" : "unverified" },
												   } },
							 { "admissionPolicy", "version_and_provider_initialization" },
							 { "developerModeRequired", false },
							 { "streamlineLogLevelAffectsAdmission", false },
							 { "allowUnlistedPatchedOrUnsignedRuntime", true },
							 { "streamlineLogLevel", a_upscaling.settings.streamlineLogLevel },
							 { "failureStage", snapshot.runtimeFailureStage },
							 { "detail", snapshot.detail },
							 { "path", snapshot.runtimePath },
							 { "installed", NeuralRendering::Runtime::IsInstalled() },
							 { "requiredDll", "nvngx_dlssnr.dll" },
							 { "runtimeBundled", false },
							 { "userRuntimeNotice", NeuralRendering::Runtime::kUserRuntimeNotice },
							 { "driverRequirements", NeuralRendering::Evidence::DriverRequirementsJson(snapshot.runtimeDriverRequirements) },
							 { "driverSupport", NeuralRendering::Evidence::DriverSupportJson(NeuralRendering::Runtime::GetDriverSupport()) },
							 { "installationNotice", NeuralRendering::Runtime::IsInstalled() ? "" : NeuralRendering::Runtime::kMissingRuntimeNotice },
							 { "sha256", snapshot.runtimeHash },
							 { "version", snapshot.runtimeVersion },
							 { "successfulFrames", snapshot.runtimeSuccessfulFrames },
							 { "ngxResult", snapshot.ngxResult },
							 { "api", snapshot.runtimeInitializationRoute.first },
							 { "sdkDiscoveryDetail", snapshot.runtimeInitializationRoute.second },
							 { "projectId", NvidiaProject::kId },
						 } },
			{ "combatPause", [&a_upscaling]() {
				 const auto pause = a_upscaling.GetNeuralCombatPauseSnapshot();
				 return json{ { "sampled", pause.sampled }, { "frame", pause.sampled ? json(pause.frame) : json(nullptr) },
					 { "phase", NeuralRendering::GetCombatPausePhaseName(pause.phase) }, { "paused", pause.IsPaused() },
					 { "resumeDelayMs", NeuralRendering::kCombatResumeDelayMs }, { "remainingMs", pause.remainingMs } };
			 }() },
			{ "renderer", {
							  { "lastCompletedStage", NeuralRendering::ToString(snapshot.lastCompletedStage) },
							  { "shaderGenerationRequested", snapshot.shaderGenerationRequested },
							  { "shaderGenerationApplied", snapshot.shaderGenerationApplied },
							  { "parallelEyesAvailable", snapshot.parallelEyesAvailable },
							  { "parallelEyesDisabled", snapshot.parallelEyesDisabled },
							  { "parallelEyesLastSubmission", snapshot.parallelEyesLastSubmission },
							  { "prewarm", { { "stage", snapshot.prewarm.stage }, { "reason", snapshot.prewarm.reason }, { "generation", snapshot.prewarm.key.generation }, { "selectedSlotMask", snapshot.prewarm.key.slotMask }, { "preparedSlotMask", snapshot.prewarm.preparedMask }, { "unusedSlotMask", snapshot.prewarm.unusedMask }, { "adoptedSlotMask", snapshot.prewarm.adoptedMask }, { "missedSlotMask", snapshot.prewarm.missedMask }, { "leaseExpiresAtMs", snapshot.prewarm.expiresAtMs }, { "stages", snapshot.prewarm.stages }, { "totalStageCpuMicroseconds", snapshot.prewarm.stageMicroseconds }, { "stageCpuMicroseconds", snapshot.prewarm.stageCpuMicroseconds }, { "providerAllocationBytes", nullptr }, { "nativeCreateCalls", snapshot.nativeLifecycle.creates }, { "nativeReleaseCalls", snapshot.nativeLifecycle.releases }, { "reservedBytes", snapshot.prewarmReservedBytes }, { "fenceIssued", snapshot.prewarmSubmission.issued }, { "fenceCompleted", snapshot.prewarmSubmission.completedKnown ? json(snapshot.prewarmSubmission.completed) : json(nullptr) }, { "deviceRemoved", snapshot.prewarmSubmission.deviceRemoved }, { "creationInputWidth", snapshot.prewarm.key.layout.creation.input.width }, { "creationInputHeight", snapshot.prewarm.key.layout.creation.input.height }, { "creationOutputWidth", snapshot.prewarm.key.layout.creation.output.width }, { "creationOutputHeight", snapshot.prewarm.key.layout.creation.output.height } } },
							  { "failureStage", NeuralRendering::ToString(snapshot.failureStage) },
							  { "lastResult", snapshot.lastResult },
							  { "featureSlot", snapshot.featureSlot },
							  { "failureFeatureSlot", snapshot.failureFeatureSlot },
							  { "frame", snapshot.frameId },
							  { "sourceWorldFrame", snapshot.sourceWorldFrame },
							  { "generation", snapshot.generation },
							  { "insertionPoint", NeuralRendering::GetInsertionPointName(snapshot.insertionPoint) },
							  { "insertionPointValue", static_cast<uint32_t>(snapshot.insertionPoint) },
							  { "successes", snapshot.successes },
							  { "failures", snapshot.failures },
							  { "featureUpscaling", snapshot.featureUpscaling },
							  { "stallRecovery", NeuralStallRecoveryJson(snapshot.stallRecovery) },
							  { "memoryRecovery", NeuralMemoryRecoveryJson(snapshot.memoryRecovery) },
							  { "nativeStartup", NeuralNativeStartupJson(snapshot) },
							  { "memoryRetirement", NeuralMemoryRetirementJson(snapshot.memoryRetirement) },
							  { "memoryConservation", NeuralMemoryConservationJson(snapshot.memoryConservation) },
							  { "failureLatched", snapshot.failureLatched },
							  { "quarantined", snapshot.quarantined },
							  { "outputCommitted", snapshot.outputCommitted },
							  { "controlMaskPresent", snapshot.controlMaskPresent && !snapshot.providerBlending },
							  { "providerBlending", snapshot.providerBlending },
							  { "useAutoMask", snapshot.useAutoMask },
						  } },
			{ "modelResolution", {
									 { "requestedPercent", a_upscaling.settings.neuralRenderingModelResolutionPercent },
									 { "pressureResolutionEnabled", snapshot.pressureResolutionEnabled },
									 { "effectivePercent", snapshot.effectiveModelResolutionPercent },
									 { "reconstructionOverride", { { "mode", NeuralRendering::GetGuidedReconstructionOverrideName(snapshot.reconstructionOverride.mode) }, { "revision", snapshot.reconstructionOverride.revision }, { "remainingFrames", snapshot.reconstructionOverride.remainingFrames }, { "historyResetPending", snapshot.reconstructionOverride.historyResetPending } } },
									 { "peripheralOverride", { { "mode", NeuralRendering::GetPeripheralCompressionOverrideName(snapshot.peripheralOverride.mode) }, { "revision", snapshot.peripheralOverride.revision }, { "remainingFrames", snapshot.peripheralOverride.remainingFrames }, { "historyResetPending", snapshot.peripheralOverride.historyResetPending } } },
									 { "peripheralCompression", NeuralRendering::Evidence::PeripheralCompressionJson(snapshot.peripheralCompression) },
									 { "guidedQualification", { { "cutoffPercent", NeuralRendering::kGuidedReconstructionQualification.maximumPercent }, { "beforeUpscaling", NeuralRendering::kGuidedReconstructionQualification.beforeUpscaling }, { "afterUpscaling", NeuralRendering::kGuidedReconstructionQualification.afterUpscaling }, { "kernel", "2x2" } } },
									 { "configuredPercent", NeuralRendering::EffectiveModelResolutionPercent(a_upscaling.GetNeuralRenderingMode(), a_upscaling.settings.neuralRenderingModelResolutionPercent) },
									 { "lastRequest", {
														  { "frame", snapshot.frameId },
														  { "percent", snapshot.modelResolutionPercent },
														  { "sharedInputs", snapshot.modelSharedInputs },
														  { "selectedOutput", snapshot.modelOutputSelected },
														  { "reconstructionPrepared", snapshot.reconstructionPrepared },
														  { "reconstructionMode", NeuralRendering::GetGuidedReconstructionModeName(snapshot.guidedReconstruction.mode) },
														  { "reconstructionReason", NeuralRendering::GetGuidedReconstructionReasonName(snapshot.guidedReconstruction.reason) },
														  { "packedCrops", NeuralRendering::PackedCropLayoutJson(snapshot.packedCropLayout) },
														  { "source", { { "width", snapshot.modelSourceWidth }, { "height", snapshot.modelSourceHeight } } },
														  { "model", { { "width", snapshot.modelWidth }, { "height", snapshot.modelHeight } } },
														  { "outputCommitted", snapshot.outputCommitted },
														  { "committedPercent", snapshot.outputCommitted ? json(snapshot.modelResolutionPercent) : json(nullptr) },
													  } },
								 } },
			{ "dimensions", {
								{ "color", { { "width", snapshot.colorWidth }, { "height", snapshot.colorHeight } } },
								{ "guide", { { "width", snapshot.guideWidth }, { "height", snapshot.guideHeight } } },
								{ "output", { { "width", snapshot.outputWidth }, { "height", snapshot.outputHeight } } },
								{ "computeSubrect", {
														{ "baseX", snapshot.computeSubrect.baseX },
														{ "baseY", snapshot.computeSubrect.baseY },
														{ "width", snapshot.computeSubrect.width },
														{ "height", snapshot.computeSubrect.height },
														{ "pixels", snapshot.computeSubrect.Area() },
													} },
								{ "controlMask", { { "width", snapshot.controlMaskWidth }, { "height", snapshot.controlMaskHeight } } },
							} },
			{ "resources", { { "formats", {
											  { "color", snapshot.colorFormat },
											  { "depthSource", snapshot.depthSourceFormat },
											  { "depthView", snapshot.depthViewFormat },
											  { "motionVectors", snapshot.motionVectorFormat },
											  { "output", snapshot.outputFormat },
											  { "controlMask", snapshot.controlMaskFormat },
										  } } } },
			{ "counters", {
							  { "attempts", snapshot.counters.attempts },
							  { "successes", snapshot.counters.successes },
							  { "failures", snapshot.counters.failures },
							  { "validationFailures", snapshot.counters.validationFailures },
							  { "interopInitializations", snapshot.counters.interopInitializations },
							  { "runtimeInitializations", snapshot.counters.runtimeInitializations },
							  { "resourceRebuilds", snapshot.counters.resourceRebuilds },
							  { "depthGuideCopies", snapshot.counters.depthGuideCopies },
							  { "controlMaskCopies", snapshot.counters.controlMaskCopies },
							  { "featureEvaluations", snapshot.counters.featureEvaluations },
							  { "outputCommits", snapshot.counters.outputCommits },
							  { "stereoAttempts", snapshot.counters.stereoAttempts },
							  { "stereoSuccesses", snapshot.counters.stereoSuccesses },
							  { "stereoFailures", snapshot.counters.stereoFailures },
							  { "callerHistoryResets", snapshot.counters.callerHistoryResets },
							  { "forcedHistoryResets", snapshot.counters.forcedHistoryResets },
							  { "discontinuousHistoryResets", snapshot.counters.discontinuousHistoryResets },
							  { "resetAttempts", snapshot.counters.resetAttempts },
							  { "resetSuccesses", snapshot.counters.resetSuccesses },
							  { "resetFailures", snapshot.counters.resetFailures },
							  { "deviceRemovals", snapshot.counters.deviceRemovals },
							  { "quarantines", snapshot.counters.quarantines },
							  { "latchedBypasses", snapshot.counters.latchedBypasses },
							  { "quarantinedBypasses", snapshot.counters.quarantinedBypasses },
							  { "failuresByStage", std::move(failuresByStage) },
						  } },
			{ "performance", {
								 { "d3d11PreparationCpuEnqueueSamples", snapshot.performance.d3d11PreparationCpuEnqueueSamples },
								 { "d3d11PreparationCpuEnqueueMicroseconds", snapshot.performance.d3d11PreparationCpuEnqueueMicroseconds },
								 { "lastD3D11PreparationCpuEnqueueMicroseconds", snapshot.performance.lastD3D11PreparationCpuEnqueueMicroseconds },
								 { "maximumD3D11PreparationCpuEnqueueMicroseconds", snapshot.performance.maximumD3D11PreparationCpuEnqueueMicroseconds },
								 { "outputCommitCpuEnqueueSamples", snapshot.performance.outputCommitCpuEnqueueSamples },
								 { "outputCommitCpuEnqueueMicroseconds", snapshot.performance.outputCommitCpuEnqueueMicroseconds },
								 { "lastOutputCommitCpuEnqueueMicroseconds", snapshot.performance.lastOutputCommitCpuEnqueueMicroseconds },
								 { "maximumOutputCommitCpuEnqueueMicroseconds", snapshot.performance.maximumOutputCommitCpuEnqueueMicroseconds },
								 { "commandSubmissions", snapshot.performance.commandSubmissions },
								 { "parallelCommandSubmissions", snapshot.performance.parallelCommandSubmissions },
								 { "mainCommandSubmissions", snapshot.performance.mainCommandSubmissions },
								 { "submitCommandSubmissions", snapshot.performance.submitCommandSubmissions },
								 { "stereoCommandSubmissions", snapshot.performance.stereoCommandSubmissions },
								 { "mainStereoCommandSubmissions", snapshot.performance.mainStereoCommandSubmissions },
								 { "submitStereoCommandSubmissions", snapshot.performance.submitStereoCommandSubmissions },
								 { "backpressureWaits", snapshot.performance.backpressureWaits },
								 { "backpressureWaitMicroseconds", snapshot.performance.backpressureWaitMicroseconds },
								 { "maximumBackpressureWaitMicroseconds", snapshot.performance.maximumBackpressureWaitMicroseconds },
								 { "featureGpuSamples", snapshot.performance.featureGpuSamples },
								 { "featureGpuReadbackFailures", snapshot.performance.featureGpuReadbackFailures },
								 { "featureGpuMicroseconds", snapshot.performance.featureGpuMicroseconds },
								 { "mainFeatureGpuSamples", snapshot.performance.mainFeatureGpuSamples },
								 { "mainFeatureGpuMicroseconds", snapshot.performance.mainFeatureGpuMicroseconds },
								 { "submitFeatureGpuSamples", snapshot.performance.submitFeatureGpuSamples },
								 { "submitFeatureGpuMicroseconds", snapshot.performance.submitFeatureGpuMicroseconds },
								 { "byInsertionPoint", NeuralInsertionPointPerformanceJson(snapshot.performance) },
								 { "unexpectedFeatureSlotMaskSamples", snapshot.performance.unexpectedFeatureSlotMaskSamples },
								 { "invalidInsertionPointSamples", snapshot.performance.invalidInsertionPointSamples },
								 { "lastFeatureGpuMicroseconds", snapshot.performance.lastFeatureGpuMicroseconds },
								 { "maximumFeatureGpuMicroseconds", snapshot.performance.maximumFeatureGpuMicroseconds },
								 { "lastFeaturePixelCount", snapshot.performance.lastFeaturePixelCount },
								 { "lastFeatureFrameId", snapshot.performance.lastFeatureFrameId },
								 { "lastFeatureParallel", snapshot.performance.featureGpuSamples ? json(snapshot.performance.lastFeatureParallel) : json(nullptr) },
								 { "lastEvaluationGpuMicroseconds", std::move(evaluationGpuMicroseconds) },
								 { "lastFeatureEvaluationCount", snapshot.performance.lastFeatureEvaluationCount },
								 { "lastFeatureLogicalEyeCount", snapshot.performance.lastFeatureLogicalEyeCount },
								 { "lastFeatureSlotMask", snapshot.performance.lastFeatureSlotMask },
								 { "lastInsertionPoint", NeuralRendering::GetInsertionPointName(snapshot.performance.lastInsertionPoint) },
								 { "lastInsertionPointValue", static_cast<uint32_t>(snapshot.performance.lastInsertionPoint) },
							 } },
			{ "slots", std::move(slots) },
		};
	}

	const CSX::UpscalingAPI::Interface001* QueryUpscalingService();

	json BuildPhysicalStatus(Upscaling& a_upscaling)
	{
		const auto controller = a_upscaling.GetVRRenderScaleTransitionSnapshot();
		const auto session = a_upscaling.GetVRRenderScaleStressSessionSnapshot();
		const auto vendorWorkGate = a_upscaling.GetVRVendorWorkGateSnapshot();
		const auto& resolutionPlan = a_upscaling.GetRuntimeResolutionPlan();
		const auto mainPassDiagnostics =
			a_upscaling.GetVRMainPassDispatchDiagnosticSnapshot();
		const auto nativeRestorePreparation =
			a_upscaling.GetVRNativeRestorePreparationDiagnosticSnapshot();
		const uint32_t frame = globals::state ? globals::state->frameCount : 0u;

		json eyes = json::array();
		for (const auto& eye : controller.fidelity.eyes) {
			eyes.push_back({
				{ "frame", eye.frame },
				{ "generation", eye.generation },
				{ "inputWidth", eye.inputWidth },
				{ "inputHeight", eye.inputHeight },
				{ "outputWidth", eye.outputWidth },
				{ "outputHeight", eye.outputHeight },
				{ "evaluated", eye.evaluated },
				{ "valid", eye.valid },
			});
		}
		json presentationEyes = json::array();
		for (const auto& eye : controller.presentation.eyes) {
			presentationEyes.push_back({
				{ "valid", eye.valid },
				{ "path", Upscaling::GetVRRenderScalePresentationPathName(eye.path) },
				{ "frame", eye.frame },
				{ "transitionEpoch", eye.transitionEpoch },
				{ "contractGeneration", eye.contractGeneration },
				{ "method", GetUpscaleMethodName(eye.method) },
				{ "inputWidth", eye.inputWidth },
				{ "inputHeight", eye.inputHeight },
				{ "expectedInputWidth", eye.expectedInputWidth },
				{ "expectedInputHeight", eye.expectedInputHeight },
				{ "outputWidth", eye.outputWidth },
				{ "outputHeight", eye.outputHeight },
				{ "consecutiveFrames", eye.consecutiveFrames },
				{ "loadingOrMenuContext", eye.loadingOrMenuContext },
				{ "transitionCooldown", eye.transitionCooldown },
			});
		}
		const auto observationsSinceStart = [](uint64_t a_current, uint64_t a_baseline) {
			return a_current >= a_baseline ? a_current - a_baseline : a_current;
		};

		return {
			{ "frame", frame },
			{ "adapter", BuildAdapterIdentity() },
			{ "submitInputFreshness", BuildSubmitInputFreshness() },
			{ "modeStatus", Upscaling::GetVRRenderScaleModeStatusName(a_upscaling.GetVRRenderScaleModeStatus()) },
			{ "runtimeRouting", {
									{ "configuredMethod", GetUpscaleMethodName(a_upscaling.GetConfiguredUpscaleMethodForTransition()) },
									{ "runtimeMethod", GetUpscaleMethodName(a_upscaling.GetRuntimeUpscaleMethod()) },
									{ "runtimeQualityMode", a_upscaling.GetRuntimeQualityMode() },
									{ "renderScaleRequested", a_upscaling.IsRenderScaleModeRequested() },
									{ "renderScaleLatched", a_upscaling.IsVRRenderScaleModeLatched() },
									{ "perfModeActive", a_upscaling.IsPerfModeActive() },
									{ "presentationUpscalingActive", a_upscaling.IsPresentationUpscalingActive() },
								} },
			{ "runtimeResolutionPlan", {
										   { "method", GetUpscaleMethodName(resolutionPlan.upscaleMethod) },
										   { "owner", std::string(magic_enum::enum_name(resolutionPlan.owner)) },
										   { "outputTarget", std::string(magic_enum::enum_name(resolutionPlan.outputTarget)) },
										   { "qualityMode", resolutionPlan.qualityMode },
										   { "engineRenderWidth", resolutionPlan.engineRenderSize.x },
										   { "engineRenderHeight", resolutionPlan.engineRenderSize.y },
										   { "finalOutputWidth", resolutionPlan.finalOutputSize.x },
										   { "finalOutputHeight", resolutionPlan.finalOutputSize.y },
										   { "vendorMethod", resolutionPlan.vendorMethod },
										   { "menuContextActive", resolutionPlan.menuContextActive },
									   } },
			{ "mainPassDispatch", {
									  { "lastStage", std::string(magic_enum::enum_name(mainPassDiagnostics.lastStage)) },
									  { "lastFrame", mainPassDiagnostics.lastFrame },
									  { "callCount", mainPassDiagnostics.callCount },
									  { "encodeAttemptCount", mainPassDiagnostics.encodeAttemptCount },
									  { "encodeSuccessCount", mainPassDiagnostics.encodeSuccessCount },
									  { "vendorResetBlockedCount", mainPassDiagnostics.vendorResetBlockedCount },
									  { "fidelityAttemptCount", mainPassDiagnostics.fidelityAttemptCount },
									  { "fidelitySuccessCount", mainPassDiagnostics.fidelitySuccessCount },
								  } },
			{ "nativeRestorePreparation", {
											  { "rejectMask", nativeRestorePreparation.rejectMask },
											  { "frame", nativeRestorePreparation.frame },
											  { "compositorCycleToken", nativeRestorePreparation.compositorCycleToken },
											  { "commitOutcome", nativeRestorePreparation.commitOutcome },
											  { "commitFrame", nativeRestorePreparation.commitFrame },
											  { "commitCompositorCycleToken", nativeRestorePreparation.commitCompositorCycleToken },
											  { "commitAttemptCount", nativeRestorePreparation.commitAttemptCount },
											  { "commitSuccessCount", nativeRestorePreparation.commitSuccessCount },
										  } },
			{ "authorityLiveness", AuthorityJson(a_upscaling) },
			{ "cpuPerformance", CPUPerformanceJson(a_upscaling) },
			{ "preparation", PreparationTelemetryJson(a_upscaling) },
			{ "retryTelemetry", a_upscaling.BuildVRRenderScaleRetryTelemetry() },
			{ "pipelineDiagnostics", {
										 { "configuredForNextStartup", a_upscaling.settings.pipelineDiagnostics },
										 { "configuredStructuredForNextStartup", a_upscaling.settings.pipelineDiagnosticsStructured },
										 { "capture", VRPipelineDiagnostics::GetStatusSnapshot() },
									 } },
			{ "fsrDispatch", FsrDispatchJson(controller, globals::shaderCache && globals::shaderCache->IsCompiling()) },
			{ "fsrHostLifecycle", {
									  { "quarantined", a_upscaling.fidelityFX.IsHostFSRStateQuarantined() },
									  { "lastContextCreateResult", static_cast<int32_t>(a_upscaling.fidelityFX.GetLastFSRContextCreateResult()) },
								  } },
			{ "vendorWorkGate", VendorWorkGateJson(vendorWorkGate) },
			{ "graphicsContext", BuildGraphicsContextStatus() },
			{ "renderScaleSelectionPolicy", {
												{ "linkedToUpscaling", a_upscaling.settings.renderScaleLinkedToUpscaling },
												{ "rememberedPreference", a_upscaling.GetVRRenderScaleModePreference() },
												{ "requestedActive", a_upscaling.GetVRRenderScaleModeRequested() },
												{ "physicallyActive", a_upscaling.IsVRRenderScaleModeLatched() },
											} },
			{ "loadPresentationProbe", a_upscaling.BuildVRLoadPresentationProbeStatus() },
			{ "hmdMaskDiagnostics", a_upscaling.BuildVRHMDMaskDiagnosticsStatus() },
			{ "neuralRendering", NeuralRenderingStatusJson(a_upscaling) },
			{ "session", {
							 { "id", session.sessionID },
							 { "active", session.active },
							 { "startFrame", session.startFrame },
							 { "endFrame", session.endFrame },
							 { "retainedEvents", session.count },
							 { "overwrittenEvents", session.overwrittenEvents },
							 { "coalescedDuplicateCount", session.coalescedDuplicateCount },
						 } },
			{ "controller", {
								{ "state", Upscaling::GetVRRenderScaleTransitionStateName(controller.state) },
								{ "physicalPhase", GetPhysicalPhaseName(controller.physicalPhase) },
								{ "physicalPhaseValue", static_cast<uint32_t>(controller.physicalPhase) },
								{ "presentationPhase", GetPresentationPhaseName(controller.presentationPhase) },
								{ "presentationPhaseValue", static_cast<uint32_t>(controller.presentationPhase) },
								{ "desiredOwner", {
													  { "transitionEpoch", controller.desiredOwner.transitionEpoch },
													  { "contractGeneration", controller.desiredOwner.contractGeneration },
													  { "loadingSerial", controller.desiredOwner.loadingSerial },
												  } },
								{ "physicalOwner", {
													   { "transitionEpoch", controller.physicalOwner.transitionEpoch },
													   { "contractGeneration", controller.physicalOwner.contractGeneration },
													   { "loadingSerial", controller.physicalOwner.loadingSerial },
												   } },
								{ "presentationOwner", {
														   { "transitionEpoch", controller.presentationOwner.transitionEpoch },
														   { "contractGeneration", controller.presentationOwner.contractGeneration },
														   { "loadingSerial", controller.presentationOwner.loadingSerial },
													   } },
								{ "targetEpoch", controller.targetEpoch },
								{ "revision", controller.revision },
								{ "unresolvedPhysicalMutationEpoch", a_upscaling.vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire) },
								{ "unresolvedPhysicalMutationStartTickMs", a_upscaling.vrRenderScaleUnresolvedPhysicalMutationStartTickMs.load(std::memory_order_acquire) },
								{ "postMutationEmergencyAttemptConsumed", a_upscaling.vrRenderScalePostMutationEmergencyAttemptConsumed.load(std::memory_order_acquire) },
								{ "presentationRecoveryStage", magic_enum::enum_name(a_upscaling.vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire)) },
								{ "nativeFallbackAttemptConsumed", a_upscaling.vrRenderScaleNativeFallbackAttemptConsumed.load(std::memory_order_acquire) },
								{ "emergencyRecoveryRequested", a_upscaling.vrRenderScaleEmergencyRecoveryRequested.load(std::memory_order_acquire) },
								{ "terminalFailureSignaled", a_upscaling.vrRenderScaleTerminalFailureSignaled.load(std::memory_order_acquire) },
								{ "terminalDeviceLossSignaled", a_upscaling.vrRenderScaleTerminalFailureSignaled.load(std::memory_order_acquire) && a_upscaling.submitStageDeviceLost.load(std::memory_order_acquire) },
								{ "requested", ProfileJson(controller.requested) },
								{ "applying", ProfileJson(controller.applying) },
								{ "applied", ProfileJson(controller.applied) },
								{ "stable", ProfileJson(controller.stable) },
								{ "memory", {
												{ "valid", controller.memory.valid },
												{ "sampleFrame", controller.memory.sampleFrame },
												{ "usageBytes", controller.memory.currentUsageBytes },
												{ "budgetBytes", controller.memory.budgetBytes },
												{ "headroomBytes", controller.memory.headroomBytes },
												{ "usageRatio", controller.memory.usageRatio },
												{ "systemCommitValid", controller.memory.systemCommitValid },
												{ "systemCommitBytes", controller.memory.systemCommitBytes },
												{ "systemCommitLimitBytes", controller.memory.systemCommitLimitBytes },
												{ "systemCommitHeadroomBytes", controller.memory.systemCommitHeadroomBytes },
												{ "systemCommitRatio", controller.memory.systemCommitRatio },
												{ "processPrivateUsageValid", controller.memory.processPrivateUsageValid },
												{ "processPrivateUsageBytes", controller.memory.processPrivateUsageBytes },
												{ "pressure", Upscaling::GetVRRenderScaleMemoryPressureName(controller.memory.pressure) },
												{ "recoverySamples", controller.memory.recoverySamples },
											} },
								{ "resourcePlan", {
													  { "valid", controller.relatchPlan.valid },
													  { "transitionEpoch", controller.relatchPlan.transitionEpoch },
													  { "previousVendorMethod", GetUpscaleMethodName(controller.relatchPlan.previousVendorMethod) },
													  { "retainInactiveDLSSResources", controller.relatchPlan.retainInactiveDLSSResources },
													  { "memoryPressure", Upscaling::GetVRRenderScaleMemoryPressureName(controller.relatchPlan.memoryPressure) },
													  { "estimatedAdditionalBytes", controller.relatchPlan.estimatedAdditionalBytes },
													  { "projectedAdditionalBytes", controller.relatchPlan.projectedAdditionalBytes },
													  { "projectedUsageBytes", controller.relatchPlan.projectedUsageBytes },
													  { "admissionUsageLimitBytes", controller.relatchPlan.admissionUsageLimitBytes },
													  { "postTrimAdmissionUsageLimitBytes", controller.relatchPlan.postTrimAdmissionUsageLimitBytes },
													  { "projectedSystemCommitAdditionalBytes", controller.relatchPlan.projectedSystemCommitAdditionalBytes },
													  { "projectedSystemCommitBytes", controller.relatchPlan.projectedSystemCommitBytes },
													  { "systemCommitAdmissionPolicy", Upscaling::GetVRRenderScaleSystemCommitAdmissionPolicyName(controller.relatchPlan.systemCommitAdmissionPolicy) },
													  { "systemCommitLimitBytes", controller.relatchPlan.systemCommitLimitBytes },
													  { "systemCommitReserveBytes", controller.relatchPlan.systemCommitReserveBytes },
													  { "systemCommitAdmissionLimitBytes", controller.relatchPlan.systemCommitAdmissionLimitBytes },
													  { "pressureCleanupRequired", controller.relatchPlan.pressureCleanupRequired },
													  { "projectedResidencyGuardActive", controller.relatchPlan.projectedResidencyGuardActive },
													  { "projectedResidencyPostTrimRelaxed", controller.relatchPlan.projectedResidencyPostTrimRelaxed },
													  { "projectedResidencyDeferred", controller.relatchPlan.projectedResidencyDeferred },
													  { "systemCommitGuardActive", controller.relatchPlan.systemCommitGuardActive },
													  { "doorHandoffHardReserveOnly", controller.relatchPlan.doorHandoffHardReserveOnly },
													  { "systemCommitDeferred", controller.relatchPlan.systemCommitDeferred },
													  { "pressureDeferred", controller.relatchPlan.pressureDeferred },
													  { "emergencySystemCommitGuardActive", controller.relatchPlan.emergencySystemCommitGuardActive },
													  { "emergencySystemCommitProjectionMultiplier", controller.relatchPlan.emergencySystemCommitProjectionMultiplier },
													  { "emergencySystemCommitMinimumProjectionBytes", controller.relatchPlan.emergencySystemCommitMinimumProjectionBytes },
													  { "emergencySystemCommitProjectionValid", controller.relatchPlan.emergencySystemCommitProjectionValid },
													  { "emergencyProjectedSystemCommitAdditionalBytes", controller.relatchPlan.emergencyProjectedSystemCommitAdditionalBytes },
													  { "emergencyProjectedSystemCommitBytes", controller.relatchPlan.emergencyProjectedSystemCommitBytes },
													  { "emergencySystemCommitReserveBytes", controller.relatchPlan.emergencySystemCommitReserveBytes },
													  { "emergencySystemCommitAdmissionLimitBytes", controller.relatchPlan.emergencySystemCommitAdmissionLimitBytes },
													  { "emergencySystemCommitSafe", controller.relatchPlan.emergencySystemCommitSafe },
												  } },
								{ "memoryTrim", {
													{ "pending", controller.memoryTrim.pending },
													{ "reason", Upscaling::GetVRRenderScaleMemoryTrimReasonName(controller.memoryTrim.reason) },
													{ "ownerEpoch", controller.memoryTrim.ownerEpoch },
													{ "requestedFrame", controller.memoryTrim.requestedFrame },
													{ "completedFrame", controller.memoryTrim.completedFrame },
													{ "fenceFailures", controller.memoryTrim.fenceFailures },
													{ "completedCount", controller.memoryTrim.completedCount },
													{ "failures", controller.memoryTrim.failures },
													{ "lastSucceeded", controller.memoryTrim.lastSucceeded },
													{ "preRecreateDrainCount", controller.memoryTrim.preRecreateDrainCount },
													{ "preRecreateDrainFailures", controller.memoryTrim.preRecreateDrainFailures },
													{ "lastOfferedResourceCount", controller.memoryTrim.lastOfferedResourceCount },
													{ "lastOfferUsedDecommit", controller.memoryTrim.lastOfferUsedDecommit },
												} },
								{ "retirement", {
													{ "pendingSets", controller.retirement.pendingSets },
													{ "fencePending", controller.retirement.fencePending },
													{ "capacityBlocked", controller.retirement.capacityBlocked },
													{ "nextCleanupFrame", controller.retirement.nextCleanupFrame },
												} },
								{ "engineTargetRetirement", {
																{ "supported", controller.engineTargetRetirement.supported },
																{ "pending", controller.engineTargetRetirement.pending },
																{ "oldestEpoch", controller.engineTargetRetirement.oldestEpoch },
																{ "newestEpoch", controller.engineTargetRetirement.newestEpoch },
																{ "pendingGenerations", controller.engineTargetRetirement.pendingGenerations },
																{ "capturedPointerCount", controller.engineTargetRetirement.capturedPointerCount },
																{ "aliasedPointerCount", controller.engineTargetRetirement.aliasedPointerCount },
																{ "provenPointerCount", controller.engineTargetRetirement.provenPointerCount },
																{ "retainedUnprovenPointerCount", controller.engineTargetRetirement.retainedUnprovenPointerCount },
																{ "replacedPointerCount", controller.engineTargetRetirement.replacedPointerCount },
																{ "restoredPointerCount", controller.engineTargetRetirement.restoredPointerCount },
																{ "pendingReleaseCount", controller.engineTargetRetirement.pendingReleaseCount },
																{ "lastReleasedPointerCount", controller.engineTargetRetirement.lastReleasedPointerCount },
																{ "totalReleasedPointerCount", controller.engineTargetRetirement.totalReleasedPointerCount },
																{ "completedCount", controller.engineTargetRetirement.completedCount },
																{ "fenceFailures", controller.engineTargetRetirement.fenceFailures },
																{ "fencePending", controller.engineTargetRetirement.fencePending },
																{ "capacityBlocked", controller.engineTargetRetirement.capacityBlocked },
															} },
								{ "postLoadRecovery", {
														  { "active", controller.postLoadRecovery.active },
														  { "recoveryEpoch", controller.postLoadRecovery.recoveryEpoch },
														  { "transitionEpoch", controller.postLoadRecovery.transitionEpoch },
														  { "loadingSerial", controller.postLoadRecovery.loadingSerial },
														  { "settledSamples", controller.postLoadRecovery.settledSamples },
														  { "admissionWaitStartFrame", controller.postLoadRecovery.admissionWaitStartFrame },
														  { "firstSettledFrame", controller.postLoadRecovery.firstSettledFrame },
														  { "lastSettledFrame", controller.postLoadRecovery.lastSettledFrame },
														  { "settleDeadlineExpired", controller.postLoadRecovery.settleDeadlineExpired },
														  { "settleTimeoutUsed", controller.postLoadRecovery.settleTimeoutUsed },
														  { "timedAttemptConsumed", controller.postLoadRecovery.timedAttemptConsumed },
														  { "timedAttemptInProgress", controller.postLoadRecovery.timedAttemptInProgress },
														  { "timedAttemptStartTickMs", controller.postLoadRecovery.timedAttemptStartTickMs },
														  { "vendorTeardownPhase", std::string{ magic_enum::enum_name(controller.postLoadRecovery.vendorTeardownPhase) } },
														  { "vendorTeardownFallbackRequested", controller.postLoadRecovery.vendorTeardownFallbackRequested },
														  { "engineTargetCreateEntered", controller.postLoadRecovery.engineTargetCreateEntered },
														  { "baselineUsageBytes", controller.postLoadRecovery.baselineUsageBytes },
														  { "peakUsageBytes", controller.postLoadRecovery.peakUsageBytes },
														  { "baselineSystemCommitBytes", controller.postLoadRecovery.baselineSystemCommitBytes },
														  { "peakSystemCommitBytes", controller.postLoadRecovery.peakSystemCommitBytes },
														  { "baselineProcessPrivateUsageBytes", controller.postLoadRecovery.baselineProcessPrivateUsageBytes },
														  { "peakProcessPrivateUsageBytes", controller.postLoadRecovery.peakProcessPrivateUsageBytes },
														  { "peakPressure", Upscaling::GetVRRenderScaleMemoryPressureName(controller.postLoadRecovery.peakPressure) },
														  { "cleanupDrained", controller.postLoadRecovery.cleanupDrained },
														  { "trimArmed", controller.postLoadRecovery.trimArmed },
														  { "trimCompleted", controller.postLoadRecovery.trimCompleted },
														  { "trimSucceeded", controller.postLoadRecovery.trimSucceeded },
														  { "relatchAdmitted", controller.postLoadRecovery.relatchAdmitted },
													  } },
								{ "fidelity", {
												  { "active", controller.fidelity.active },
												  { "transitionEpoch", controller.fidelity.transitionEpoch },
												  { "contractGeneration", controller.fidelity.contractGeneration },
												  { "method", GetUpscaleMethodName(controller.fidelity.method) },
												  { "backend", GetBackendName(controller.fidelity.backend) },
												  { "bothEyesValid", controller.fidelity.bothEyesValid },
												  { "evaluationEyeMask", controller.fidelity.evaluationEyeMask },
												  { "invariantEyeMask", controller.fidelity.invariantEyeMask },
												  { "lastMismatchMask", controller.fidelity.lastMismatchMask },
												  { "mismatchCount", controller.fidelity.mismatchCount },
												  { "eyes", std::move(eyes) },
											  } },
								{ "presentation", {
													  { "lastBothEyesVendorFrame", controller.presentation.lastBothEyesVendorFrame },
													  { "consecutiveBothEyesVendorFrames", controller.presentation.consecutiveBothEyesVendorFrames },
													  { "lastFallbackFrame", controller.presentation.lastFallbackFrame },
													  { "maximumConsecutivePresentationStretchFrames", controller.presentation.maximumConsecutivePresentationStretchFrames },
													  { "vendorEvaluatedEyeObservations", controller.presentation.vendorEvaluatedEyeObservations },
													  { "presentationStretchEyeObservations", controller.presentation.presentationStretchEyeObservations },
													  { "vendorFailureStretchEyeObservations", controller.presentation.vendorFailureStretchEyeObservations },
													  { "boundsMismatchOriginalFallbackEyeObservations", controller.presentation.boundsMismatchOriginalFallbackEyeObservations },
													  { "sessionVendorEvaluatedEyeObservations", observationsSinceStart(controller.presentation.vendorEvaluatedEyeObservations, session.baselineVendorEvaluatedEyeObservations) },
													  { "sessionPresentationStretchEyeObservations", observationsSinceStart(controller.presentation.presentationStretchEyeObservations, session.baselinePresentationStretchEyeObservations) },
													  { "sessionVendorFailureStretchEyeObservations", observationsSinceStart(controller.presentation.vendorFailureStretchEyeObservations, session.baselineVendorFailureStretchEyeObservations) },
													  { "sessionBoundsMismatchOriginalFallbackEyeObservations", observationsSinceStart(controller.presentation.boundsMismatchOriginalFallbackEyeObservations, session.baselineBoundsMismatchOriginalFallbackEyeObservations) },
													  { "eyes", std::move(presentationEyes) },
												  } },
								{ "currentMetrics", {
														{ "valid", controller.metrics.current.valid },
														{ "transitionEpoch", controller.metrics.current.transitionEpoch },
														{ "retries", controller.metrics.current.retries },
														{ "pressureDeferrals", controller.metrics.current.pressureDeferrals },
														{ "retirementDeferrals", controller.metrics.current.retirementDeferrals },
														{ "backendDeferrals", controller.metrics.current.backendDeferrals },
														{ "readinessDeferrals", controller.metrics.current.readinessDeferrals },
														{ "failures", controller.metrics.current.failures },
														{ "fidelityMismatches", controller.metrics.current.fidelityMismatches },
														{ "memoryTrimCount", controller.metrics.current.memoryTrimCount },
														{ "memoryTrimFailures", controller.metrics.current.memoryTrimFailures },
														{ "memoryPreRecreateDrainCount", controller.metrics.current.memoryPreRecreateDrainCount },
														{ "memoryPreRecreateDrainFailures", controller.metrics.current.memoryPreRecreateDrainFailures },
													} },
								{ "dlssLifecycle", LifecycleJson(controller.dlssLifecycle) },
								{ "fsrLifecycle", LifecycleJson(controller.fsrLifecycle) },
							} },
		};
	}

	json BuildStatus(Upscaling& a_upscaling)
	{
		using namespace CSX::UpscalingAPI;
		const auto* api = QueryUpscalingService();
		Snapshot001 before;
		Snapshot001 after;
		const auto beforeStatus = api && api->GetSnapshot ?
		                              api->GetSnapshot(api->context, &before) :
		                              Status::kServiceUnavailable;
		auto result = BuildPhysicalStatus(a_upscaling);
		const auto afterStatus = api && api->GetSnapshot ?
		                             api->GetSnapshot(api->context, &after) :
		                             Status::kServiceUnavailable;
		const bool coherent = CSX::Api::IsUpscalingSnapshotBracketStable(
			beforeStatus, before, afterStatus, after);
		result["upscalingSnapshot"] = coherent ?
		                                  CSX::Api::UpscalingDevBenchBridge::BuildSnapshotJson(after) :
		                                  json(nullptr);
		const auto loadingStatus = a_upscaling.GetVRLoadingStatus();
		result["loadingStatus"] = {
			{ "stage", VRLoadingStatusPolicy::GetStageName(loadingStatus.stage) },
			{ "message", VRLoadingStatusPolicy::GetMessage(loadingStatus.stage) },
			{ "visible", loadingStatus.IsVisible() },
			{ "elapsedMs", loadingStatus.elapsedMilliseconds },
			{ "displayDelayMs", VRLoadingStatusPolicy::kDisplayDelayMilliseconds },
			{ "coverEpoch", loadingStatus.coverEpoch },
		};
		result["upscalingCorrelation"] = {
			{ "authority", "csx.upscaling.stateRevision" },
			{ "method", "native-api-bracket-around-physical-status" },
			{ "coherent", coherent },
			{ "beforeStatus", static_cast<std::uint32_t>(beforeStatus) },
			{ "afterStatus", static_cast<std::uint32_t>(afterStatus) },
			{ "beforeRevision", beforeStatus == Status::kSuccess ? json(before.stateRevision) : json(nullptr) },
			{ "afterRevision", afterStatus == Status::kSuccess ? json(after.stateRevision) : json(nullptr) },
			{ "beforeCapabilityRevision", beforeStatus == Status::kSuccess ? json(before.capabilityRevision) : json(nullptr) },
			{ "afterCapabilityRevision", afterStatus == Status::kSuccess ? json(after.capabilityRevision) : json(nullptr) },
			{ "atomicEngineSnapshot", false },
		};
		return result;
	}

	json BuildGPUPerformanceStatus(Upscaling& a_upscaling)
	{
		using Counter = Upscaling::VRRenderScaleGPUPerformanceCounter;
		const auto counters = a_upscaling.GetVRRenderScaleGPUPerformanceSnapshot();
		const auto value = [&](Counter a_counter) {
			return counters[static_cast<std::size_t>(a_counter)];
		};
		const uint64_t activeInputPixels = value(Counter::FSRActiveInputPixels);
		const uint64_t avoidedInputPixels = value(Counter::FSRAvoidedInputPixels);
		const uint64_t potentialInputPixels = activeInputPixels + avoidedInputPixels;
		const uint64_t croppedHistoryPixels = value(Counter::PeripheryTAAHistoryPixels);
		const uint64_t fullHistoryPixels = value(Counter::PeripheryTAAFullEyePixels);
		const uint32_t frame = globals::state ? globals::state->frameCount : 0u;
		const uint64_t startFrame = value(Counter::WindowStartFrame);

		return {
			{ "active", a_upscaling.IsVRRenderScaleGPUPerformanceTelemetryActive() },
			{ "startFrame", startFrame },
			{ "currentFrame", frame },
			{ "observedFrames", frame >= startFrame ? frame - startFrame : 0u },
			{ "item5ActiveFSRCopies", {
										  { "copyCalls", value(Counter::FSRActiveInputCopyCalls) },
										  { "activePixels", activeInputPixels },
										  { "avoidedPixels", avoidedInputPixels },
										  { "activePixelRatio", potentialInputPixels ? static_cast<double>(activeInputPixels) / potentialInputPixels : 0.0 },
									  } },
			{ "runtimeFSRSharedGuides", {
											{ "enabled", a_upscaling.fidelityFX.AreRuntimeSharedGuideInputsEnabled() },
											{ "directGuideInputs", value(Counter::FSRDirectGuideInputs) },
											{ "directGuidePixels", value(Counter::FSRDirectGuidePixels) },
											{ "fallbackGuideCopies", value(Counter::FSRGuideCopyFallbacks) },
											{ "importFailures", value(Counter::FSRGuideImportFailures) },
										} },
			{ "item6RuntimeFSRStereo", {
										   { "batchAttempts", value(Counter::RuntimeFSRStereoBatchAttempts) },
										   { "batchReuses", value(Counter::RuntimeFSRStereoBatchReuses) },
										   { "batchSuccesses", value(Counter::RuntimeFSRStereoBatchSuccesses) },
										   { "batchNotHandled", value(Counter::RuntimeFSRStereoBatchNotHandled) },
										   { "batchFailures", value(Counter::RuntimeFSRStereoBatchFailures) },
										   { "interopTransactionsAvoided", value(Counter::RuntimeFSRStereoBatchSuccesses) },
									   } },
			{ "item7EarlyHAM", {
								   { "protectedPostProcessInputs", value(Counter::EarlyHAMProtectedInputs) },
								   { "directOutputSkips", value(Counter::EarlyHAMDirectOutputSkips) },
								   { "executedClears", value(Counter::EarlyHAMClearExecutions) },
							   } },
			{ "item8MirrorWriteback", {
										  { "consumerEyeObservations", value(Counter::MirrorConsumerRequests) },
										  { "skippedEyeObservations", value(Counter::MirrorConsumerSkips) },
										  { "copyPairs", value(Counter::MirrorCopyPairs) },
										  { "blitPairs", value(Counter::MirrorBlitPairs) },
									  } },
			{ "item9SpatialComposite", {
										   { "dispatches", value(Counter::SpatialCompositeDispatches) },
										   { "fullEyePixels", value(Counter::SpatialCompositePixels) },
										   { "centerRectPixels", value(Counter::SpatialCenterPixels) },
									   } },
			{ "item10PeripheryTAAHistory", {
											   { "dispatches", value(Counter::PeripheryTAAHistoryDispatches) },
											   { "croppedPixels", croppedHistoryPixels },
											   { "fullEyePixels", fullHistoryPixels },
											   { "pixelRatio", fullHistoryPixels ? static_cast<double>(croppedHistoryPixels) / fullHistoryPixels : 0.0 },
											   { "avoidedPixelRatio", fullHistoryPixels ? 1.0 - static_cast<double>(croppedHistoryPixels) / fullHistoryPixels : 0.0 },
										   } },
		};
	}

	const char* GetDLSSDevBenchTraceStageName(Streamline::DLSSDevBenchTraceStage a_stage)
	{
		switch (a_stage) {
		case Streamline::DLSSDevBenchTraceStage::ConstantsCacheReuse:
			return "constants_cache_reuse";
		case Streamline::DLSSDevBenchTraceStage::SetConstants:
			return "set_constants";
		case Streamline::DLSSDevBenchTraceStage::Evaluate:
			return "evaluate";
		default:
			return "unknown";
		}
	}

	json DLSSDevBenchChangedFieldsJson(uint64_t a_mask)
	{
		json fields = json::array();
		using Field = Streamline::DLSSDevBenchTraceSignatureField;
		for (uint8_t index = 0; index < static_cast<uint8_t>(Field::Count); ++index) {
			if ((a_mask & (uint64_t{ 1 } << index)) != 0)
				fields.push_back(std::string(magic_enum::enum_name(static_cast<Field>(index))));
		}
		return fields;
	}

	std::string DLSSDevBenchHex64(uint64_t a_value)
	{
		return std::format("0x{:016X}", a_value);
	}

	json DLSSDevBenchTraceSignatureJson(const Streamline::DLSSDevBenchTraceSignature& a_signature)
	{
		const auto quantized = [](int32_t a_value) {
			return json{
				{ "value", static_cast<double>(a_value) / 1000000.0 },
				{ "quantized", a_value },
			};
		};
		return {
			{ "traceSessionID", a_signature.traceSessionID },
			{ "frame", a_signature.frame },
			{ "frameToken", a_signature.frameToken },
			{ "frameTokenAddress", DLSSDevBenchHex64(a_signature.frameTokenAddress) },
			{ "requestedViewport", a_signature.requestedViewport },
			{ "resolvedViewport", a_signature.resolvedViewport },
			{ "eye", a_signature.eyeIndex },
			{ "viewportRole", std::string(magic_enum::enum_name(static_cast<Streamline::DLSSViewportRole>(a_signature.viewportRole))) },
			{ "viewportRoleValue", a_signature.viewportRole },
			{ "output", { { "width", a_signature.outputWidth }, { "height", a_signature.outputHeight } } },
			{ "qualityMode", a_signature.qualityMode },
			{ "dlssPreset", a_signature.dlssPreset },
			{ "extentIn", {
							  { "left", a_signature.extentInLeft },
							  { "top", a_signature.extentInTop },
							  { "width", a_signature.extentInWidth },
							  { "height", a_signature.extentInHeight },
						  } },
			{ "extentOut", {
							   { "left", a_signature.extentOutLeft },
							   { "top", a_signature.extentOutTop },
							   { "width", a_signature.extentOutWidth },
							   { "height", a_signature.extentOutHeight },
						   } },
			{ "viewportScale", { { "x", quantized(a_signature.viewportScaleXQ) }, { "y", quantized(a_signature.viewportScaleYQ) } } },
			{ "pinholeOffset", { { "x", quantized(a_signature.pinholeOffsetXQ) }, { "y", quantized(a_signature.pinholeOffsetYQ) } } },
			{ "jitter", { { "x", quantized(a_signature.jitterXQ) }, { "y", quantized(a_signature.jitterYQ) } } },
			{ "historyReset", a_signature.historyResetRequested },
			{ "colorBuffersHDR", a_signature.colorBuffersHDR },
			{ "submitStageVR", a_signature.submitStageVRDLSS },
			{ "streamlineConstants", {
										 { "encoding", "IEEE-754 binary32 bit patterns; Boolean fields use sl::Boolean values" },
										 { "cameraViewToClip", a_signature.constants.cameraViewToClip },
										 { "clipToCameraView", a_signature.constants.clipToCameraView },
										 { "clipToLensClip", a_signature.constants.clipToLensClip },
										 { "clipToPrevClip", a_signature.constants.clipToPrevClip },
										 { "prevClipToClip", a_signature.constants.prevClipToClip },
										 { "jitterOffset", a_signature.constants.jitterOffset },
										 { "motionVectorScale", a_signature.constants.motionVectorScale },
										 { "cameraPinholeOffset", a_signature.constants.cameraPinholeOffset },
										 { "cameraPosition", a_signature.constants.cameraPosition },
										 { "cameraUp", a_signature.constants.cameraUp },
										 { "cameraRight", a_signature.constants.cameraRight },
										 { "cameraForward", a_signature.constants.cameraForward },
										 { "cameraNear", a_signature.constants.cameraNear },
										 { "cameraFar", a_signature.constants.cameraFar },
										 { "cameraFOV", a_signature.constants.cameraFOV },
										 { "cameraAspectRatio", a_signature.constants.cameraAspectRatio },
										 { "motionVectorsInvalidValue", a_signature.constants.motionVectorsInvalidValue },
										 { "minRelativeLinearDepthObjectSeparation", a_signature.constants.minRelativeLinearDepthObjectSeparation },
										 { "depthInverted", a_signature.constants.depthInverted },
										 { "cameraMotionIncluded", a_signature.constants.cameraMotionIncluded },
										 { "motionVectors3D", a_signature.constants.motionVectors3D },
										 { "reset", a_signature.constants.reset },
										 { "orthographicProjection", a_signature.constants.orthographicProjection },
										 { "motionVectorsDilated", a_signature.constants.motionVectorsDilated },
										 { "motionVectorsJittered", a_signature.constants.motionVectorsJittered },
									 } },
			{ "resources", {
							   { "colorIn", DLSSDevBenchHex64(a_signature.colorIn) },
							   { "colorOut", DLSSDevBenchHex64(a_signature.colorOut) },
							   { "depth", DLSSDevBenchHex64(a_signature.depth) },
							   { "motionVectors", DLSSDevBenchHex64(a_signature.motionVectors) },
							   { "reactiveMask", DLSSDevBenchHex64(a_signature.reactiveMask) },
							   { "transparencyMask", DLSSDevBenchHex64(a_signature.transparencyMask) },
						   } },
		};
	}

	json DLSSDevBenchTraceSummaryJson(const Streamline::DLSSDevBenchTraceSnapshot& a_snapshot)
	{
		return {
			{ "active", a_snapshot.active },
			{ "sessionID", a_snapshot.sessionID },
			{ "capacity", Streamline::kDLSSDevBenchTraceCapacity },
			{ "timestampQPCFrequency", a_snapshot.timestampQPCFrequency },
			{ "retainedRecords", a_snapshot.retainedRecords },
			{ "totalRecords", a_snapshot.totalRecords },
			{ "overwrittenRecords", a_snapshot.overwrittenRecords },
			{ "droppedRecords", a_snapshot.droppedRecords },
			{ "constantsCacheReuses", a_snapshot.constantsCacheReuses },
			{ "setConstantsCalls", a_snapshot.setConstantsCalls },
			{ "evaluateCalls", a_snapshot.evaluateCalls },
			{ "duplicatedConstantsFailures", a_snapshot.duplicatedConstantsFailures },
			{ "evaluateFailures", a_snapshot.evaluateFailures },
			{ "lastDuplicatedConstantsFailureFound", a_snapshot.lastDuplicatedConstantsFailureFound },
			{ "lastDuplicatedConstantsFailureSequence", a_snapshot.lastDuplicatedConstantsFailureSequence },
			{ "lastEvaluateFailureFound", a_snapshot.lastEvaluateFailureFound },
			{ "lastEvaluateFailureSequence", a_snapshot.lastEvaluateFailureSequence },
		};
	}

	json DLSSDevBenchTraceCallJson(const Streamline::DLSSDevBenchTraceCall& a_call)
	{
		return {
			{ "sequence", a_call.sequence },
			{ "timestampQPC", a_call.timestampQPC },
			{ "stage", GetDLSSDevBenchTraceStageName(a_call.stage) },
			{ "resultCode", a_call.resultCode },
			{ "result", std::string(magic_enum::enum_name(static_cast<sl::Result>(a_call.resultCode))) },
			{ "label", std::string(a_call.label.data()) },
			{ "threadID", a_call.threadID },
			{ "compositorCycle", a_call.compositorCycleToken },
			{ "compositorCycleExact", std::to_string(a_call.compositorCycleToken) },
			{ "signature", DLSSDevBenchTraceSignatureJson(a_call.signature) },
		};
	}

	json DLSSDevBenchTraceRecordJson(const Streamline::DLSSDevBenchTraceRecord& a_record)
	{
		json output{
			{ "current", DLSSDevBenchTraceCallJson(a_record.current) },
			{ "previousConstantsFound", a_record.previousConstantsFound },
			{ "constantsChangedFieldMask", a_record.constantsChangedFieldMask },
			{ "constantsChangedFieldMaskExact", DLSSDevBenchHex64(a_record.constantsChangedFieldMask) },
			{ "constantsChangedFields", DLSSDevBenchChangedFieldsJson(a_record.constantsChangedFieldMask) },
			{ "previousEvaluationFound", a_record.previousEvaluationFound },
			{ "evaluationChangedFieldMask", a_record.evaluationChangedFieldMask },
			{ "evaluationChangedFieldMaskExact", DLSSDevBenchHex64(a_record.evaluationChangedFieldMask) },
			{ "evaluationChangedFields", DLSSDevBenchChangedFieldsJson(a_record.evaluationChangedFieldMask) },
		};
		if (a_record.previousConstantsFound)
			output["previousConstants"] = DLSSDevBenchTraceCallJson(a_record.previousConstants);
		if (a_record.previousEvaluationFound)
			output["previousEvaluation"] = DLSSDevBenchTraceCallJson(a_record.previousEvaluation);
		return output;
	}

	bool TryGetNonNegativeInteger(const json& a_value, uint64_t& a_result)
	{
		if (a_value.is_number_unsigned()) {
			a_result = a_value.get<uint64_t>();
			return true;
		}
		if (!a_value.is_number_integer())
			return false;
		const int64_t value = a_value.get<int64_t>();
		if (value < 0)
			return false;
		a_result = static_cast<uint64_t>(value);
		return true;
	}

	uint64_t OptionalNonNegativeIntegerOrZero(
		const json& a_object,
		const char* a_name) noexcept
	{
		try {
			const auto value = a_object.find(a_name);
			uint64_t result = 0;
			return value != a_object.end() &&
			               TryGetNonNegativeInteger(*value, result) ?
			           result :
			           0;
		} catch (...) {
			return 0;
		}
	}

	json DLSSDevBenchTraceReadJson(
		const Streamline::DLSSDevBenchTraceSnapshot& a_snapshot,
		uint64_t a_afterSequence,
		std::size_t a_limit)
	{
		json records = json::array();
		uint64_t lastReturnedSequence = a_afterSequence;
		for (const auto& record : a_snapshot.records) {
			if (record.current.sequence <= a_afterSequence)
				continue;
			if (records.size() >= a_limit)
				break;
			records.push_back(DLSSDevBenchTraceRecordJson(record));
			lastReturnedSequence = record.current.sequence;
		}
		const uint64_t availableFromSequence = a_snapshot.records.empty() ? 0u : a_snapshot.records.front().current.sequence;
		const uint64_t latestSequence = a_snapshot.records.empty() ? 0u : a_snapshot.records.back().current.sequence;
		const bool requestedSequenceOverwritten =
			availableFromSequence > 0 && a_afterSequence < availableFromSequence - 1u;
		json output{
			{ "summary", DLSSDevBenchTraceSummaryJson(a_snapshot) },
			{ "afterSequence", a_afterSequence },
			{ "limit", a_limit },
			{ "availableFromSequence", availableFromSequence },
			{ "requestedSequenceOverwritten", requestedSequenceOverwritten },
			{ "latestSequence", latestSequence },
			{ "lastReturnedSequence", lastReturnedSequence },
			{ "moreAvailable", lastReturnedSequence < latestSequence },
			{ "records", std::move(records) },
		};
		if (a_snapshot.lastDuplicatedConstantsFailureFound) {
			output["lastDuplicatedConstantsFailure"] =
				DLSSDevBenchTraceRecordJson(a_snapshot.lastDuplicatedConstantsFailure);
		}
		if (a_snapshot.lastEvaluateFailureFound)
			output["lastEvaluateFailure"] = DLSSDevBenchTraceRecordJson(a_snapshot.lastEvaluateFailure);
		return output;
	}

	namespace QualificationPolicy = VRRenderScaleQualificationPolicy;
	using QualificationTarget = QualificationPolicy::TargetProfile;
	using QualificationMilestone = QualificationPolicy::Milestone;

	struct QualificationExpectedCell
	{
		std::optional<uint32_t> formID;
		std::optional<std::string> editorID;
	};

	struct QualificationFoveationTarget
	{
		bool foveatedVendorDispatch = false;
		double foveatedCenterArea = 0.0;
		bool peripheryTAAEnable = false;
		double peripheryTAACenterArea = 0.0;
		double peripheryTAAOuterScale = 0.0;
	};

	struct QualificationDiagnostics
	{
		uint64_t stressNextSequence = 0;
		uint64_t stressRetryEvents = 0;
		uint64_t stressFailureEvents = 0;
		uint64_t stressOverwrittenEvents = 0;
		uint64_t stressCoalescedEvents = 0;
		uint64_t vendorEvaluatedEyeObservations = 0;
		uint64_t presentationStretchEyeObservations = 0;
		uint64_t vendorFailureStretchEyeObservations = 0;
		uint64_t boundsMismatchFallbackEyeObservations = 0;
		uint64_t presentationStretchEpisodes = 0;
		uint64_t presentationStretchCompletedEpisodes = 0;
		uint64_t presentationStretchTimedCompletedEpisodes = 0;
		uint64_t presentationStretchCompletedFrames = 0;
		uint64_t presentationStretchCompletedQpcTicks = 0;
		bool presentationStretchEpisodeActive = false;
		uint64_t presentationStretchActiveFrames = 0;
		uint64_t presentationStretchActiveQpcTicks = 0;
		bool presentationStretchActiveQpcTimingAvailable = false;
		uint64_t maximumPresentationStretchFrames = 0;
		uint64_t maximumPresentationStretchQpcTicks = 0;
		uint64_t presentationStretchQpcFrequency = 0;
		uint64_t fidelityTransitionEpoch = 0;
		uint32_t fidelityContractGeneration = 0;
		uint64_t fidelityMismatches = 0;
		uint64_t transitionFailures = 0;
		uint64_t outOfMemoryFailures = 0;
		uint64_t deviceLostFailures = 0;
		uint64_t dlssLifecycleFailures = 0;
		uint64_t fsrLifecycleFailures = 0;
		uint64_t memoryTrimFailures = 0;
		uint64_t retirementFenceFailures = 0;
		uint64_t dlssTraceRecords = 0;
		uint64_t dlssTraceDroppedRecords = 0;
		uint64_t dlssTraceConstantsFailures = 0;
		uint64_t dlssTraceEvaluateFailures = 0;
		bool dlssTraceActive = false;
		uint64_t dlssTraceSessionID = 0;
	};

	struct QualificationBaseline
	{
		uint64_t beginTick = 0;
		uint64_t tickFrequency = 0;
		uint32_t beginFrame = 0;
		uint32_t sourceCellFormID = 0;
		std::string sourceCellEditorID;
		uint64_t stressSessionID = 0;
		uint64_t apiStateRevision = 0;
		uint64_t controllerRevision = 0;
		CSX::UpscalingAPI::Snapshot001 apiSnapshot{};
		Upscaling::VRRenderScaleProfileSnapshot applied{};
		Upscaling::VRRenderScaleProfileSnapshot stable{};
		QualificationFoveationTarget foveationSettings{};
		QualificationDiagnostics diagnostics{};
	};

	struct QualificationTransition
	{
		uint64_t transitionID = 0;
		uint64_t ownershipToken = 0;
		std::string ownerID;
		bool ready = false;
		uint64_t dispatchTick = 0;
		uint32_t dispatchFrame = 0;
		std::optional<std::string> cocCellEditorID;
		QualificationMilestone milestone = QualificationMilestone::Strict;
		QualificationPolicy::FirstObservation presentationStable{};
		QualificationPolicy::FirstObservation cleanupDrained{};
		QualificationPolicy::FirstObservation strictSatisfied{};
		json dispatchPresentationEvidence = nullptr;
		json lastPreMutationEvidence = nullptr;
		json blockedPreMutationEvidence = nullptr;
		json firstPhysicalMutationEvidence = nullptr;
		json firstPostMutationEvidence = nullptr;
		json firstNewGenerationProvenEvidence = nullptr;
		json mutationNotRequiredTerminalProofEvidence = nullptr;
		std::optional<QualificationTarget> expectedTarget;
		uint64_t expectedReplacementRequestID = 0;
		uint64_t expectedReplacementTransitionEpoch = 0;
		uint32_t expectedReplacementContractGeneration = 0;
		uintptr_t expectedReplacementDeviceIdentity = 0;
		ReplacementTelemetry::MutationExpectation mutationExpectation =
			ReplacementTelemetry::MutationExpectation::Unknown;
		std::string mutationExpectationReason = "replacement_not_observed";
		ReplacementTelemetry::AuditState presentationAudit{};
		bool waitInProgress = false;
		QualificationBaseline baseline{};
		std::shared_ptr<std::atomic_bool> cancelled =
			std::make_shared<std::atomic_bool>(false);
	};

	QualificationPolicy::Profile QualificationProfile(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile);

	void MergeQualificationMutationExpectation(
		QualificationTransition& a_transition,
		ReplacementTelemetry::MutationExpectation a_expectation,
		std::string_view a_reason)
	{
		const auto merged = ReplacementTelemetry::MergeMutationExpectation(
			a_transition.mutationExpectation, a_expectation);
		if (merged == a_transition.mutationExpectation)
			return;
		a_transition.mutationExpectation = merged;
		a_transition.mutationExpectationReason = a_reason;
	}

	void SeedNativeTargetMutationExpectation(
		QualificationTransition& a_transition,
		const QualificationTarget& a_target,
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller)
	{
		const auto& baseline = a_transition.baseline;
		const auto& current = baseline.stable.valid ?
		                          baseline.stable :
		                          baseline.applied;
		const json proof =
			a_transition.dispatchPresentationEvidence.is_object() &&
					a_transition.dispatchPresentationEvidence.contains("presentationProof") ?
				a_transition.dispatchPresentationEvidence["presentationProof"] :
				json(nullptr);
		const bool exactNativePresentation = proof.is_object() &&
		                                     proof.value("proven", false) &&
		                                     proof.value("kind", std::string{}) == "exact_native_presentation";
		const bool currentPhysicalContractActive =
			current.active || current.renderScaleModeEnabled ||
			current.resources.active;

		const auto* replacement = [&]() -> const Upscaling::VRRenderScaleProfileSnapshot* {
			for (const auto* profile : {
					 std::addressof(a_controller.requested),
					 std::addressof(a_controller.applying) }) {
				if (profile->valid && profile->transitionEpoch != 0 &&
					profile->transitionEpoch == a_controller.targetEpoch &&
					QualificationPolicy::MatchesTarget(
						QualificationProfile(*profile), a_target)) {
					return profile;
				}
			}
			return nullptr;
		}();
		const bool relatchDecisionKnown = replacement &&
		                                  a_controller.relatchPlan.valid &&
		                                  a_controller.relatchPlan.transitionEpoch ==
		                                      replacement->transitionEpoch;
		using Action = Upscaling::VRRenderScaleRelatchAction;
		constexpr uint32_t engineMutationActions =
			static_cast<uint32_t>(Action::RecreateRenderTargets);
		constexpr uint32_t providerInvalidationActions =
			static_cast<uint32_t>(Action::ResetDLSS) |
			static_cast<uint32_t>(Action::ResetFSR) |
			static_cast<uint32_t>(Action::RecreateFSR) |
			static_cast<uint32_t>(Action::RefreshPresentation);
		const bool currentVendorPresentation = proof.is_object() &&
		                                       proof.value("proven", false) &&
		                                       proof.value("kind", std::string{}) == "exact_vendor_evaluation";
		const bool relatchRequiresMutation = relatchDecisionKnown &&
		                                     ((a_controller.relatchPlan.actionMask & engineMutationActions) != 0 ||
												 (currentVendorPresentation &&
													 (a_controller.relatchPlan.actionMask &
														 providerInvalidationActions) != 0));
		const bool physicalMutationRecorded =
			!a_transition.firstPhysicalMutationEvidence.is_null();
		const auto expectation =
			ReplacementTelemetry::DetermineNativeTargetMutationExpectation({
				.targetRenderScaleMode = a_target.renderScaleMode,
				.currentContractKnown = current.valid || exactNativePresentation,
				.currentPhysicalContractActive = currentPhysicalContractActive,
				.relatchDecisionKnown = relatchDecisionKnown,
				.relatchRequiresMutation = relatchRequiresMutation,
				.physicalMutationRecorded = physicalMutationRecorded,
			});
		const std::string reason =
			expectation == ReplacementTelemetry::MutationExpectation::Required ?
				physicalMutationRecorded      ? a_transition.mutationExpectationReason :
				currentPhysicalContractActive ? "scaled_contract_retirement" :
												"physical_relatch_plan" :
			expectation == ReplacementTelemetry::MutationExpectation::NotRequired ?
				relatchDecisionKnown ? "compatible_contract_reuse" :
									   "native_contract_reuse" :
				"replacement_not_observed";
		MergeQualificationMutationExpectation(
			a_transition, expectation, reason);
	}

	struct QualificationStore
	{
		std::mutex mutex;
		std::optional<QualificationTransition> active;
		json lastEvidence = nullptr;
		uint64_t nextOwnershipToken = 1;
	};

	QualificationStore& GetQualificationStore()
	{
		static QualificationStore store;
		return store;
	}

	OwnedMutationBoundary ReadOwnedMutationBoundary(
		uint64_t a_transitionID,
		uint64_t a_ownershipToken)
	{
		OwnedMutationBoundary boundary{};
		auto& store = GetQualificationStore();
		std::lock_guard lock(store.mutex);
		if (!store.active ||
			!QualificationPolicy::OwnsTransitionInstance(
				store.active->transitionID,
				store.active->ownershipToken,
				a_transitionID,
				a_ownershipToken) ||
			!store.active->firstPhysicalMutationEvidence.is_object()) {
			return boundary;
		}

		const auto& evidence = store.active->firstPhysicalMutationEvidence;
		boundary.stressSessionID =
			OptionalNonNegativeIntegerOrZero(evidence, "stressSessionId");
		boundary.transitionID =
			OptionalNonNegativeIntegerOrZero(evidence, "qualificationTransitionId");
		boundary.ownershipToken =
			OptionalNonNegativeIntegerOrZero(evidence, "ownershipToken");
		boundary.requestID =
			OptionalNonNegativeIntegerOrZero(evidence, "replacementRequestId");
		boundary.transitionEpoch =
			OptionalNonNegativeIntegerOrZero(evidence, "replacementTransitionEpoch");
		boundary.contractGeneration = static_cast<uint32_t>(
			OptionalNonNegativeIntegerOrZero(
				evidence, "replacementContractGeneration"));
		boundary.deviceIdentity = static_cast<uintptr_t>(
			OptionalNonNegativeIntegerOrZero(evidence, "replacementDeviceIdentity"));
		boundary.frame = static_cast<uint32_t>(
			OptionalNonNegativeIntegerOrZero(evidence, "frame"));
		boundary.tick = OptionalNonNegativeIntegerOrZero(evidence, "tick");
		boundary.source = evidence.value("physicalMutationSource", std::string{});
		boundary.valid = boundary.stressSessionID != 0 &&
		                 boundary.stressSessionID ==
		                     store.active->baseline.stressSessionID &&
		                 boundary.transitionID == a_transitionID &&
		                 boundary.ownershipToken == a_ownershipToken &&
		                 boundary.requestID != 0 &&
		                 boundary.transitionEpoch != 0 &&
		                 boundary.deviceIdentity != 0 &&
		                 boundary.frame != 0 && boundary.tick != 0 &&
		                 !boundary.source.empty();
		return boundary;
	}

	uint64_t AllocateQualificationOwnershipTokenLocked(
		QualificationStore& a_store) noexcept
	{
		const uint64_t token = a_store.nextOwnershipToken;
		a_store.nextOwnershipToken =
			token == std::numeric_limits<uint64_t>::max() ? 1 : token + 1;
		return token;
	}

	uint64_t QueryQualificationTick()
	{
		LARGE_INTEGER value{};
		return QueryPerformanceCounter(&value) ?
		           static_cast<uint64_t>(value.QuadPart) :
		           0;
	}

	uint64_t GetQualificationTickFrequency()
	{
		static const uint64_t frequency = [] {
			LARGE_INTEGER value{};
			return QueryPerformanceFrequency(&value) ?
			           static_cast<uint64_t>(value.QuadPart) :
			           0;
		}();
		return frequency;
	}

	ReplacementTelemetry::PresentationDisposition ToAuditDisposition(
		Upscaling::VRRenderScalePresentationPath a_path)
	{
		using Disposition = ReplacementTelemetry::PresentationDisposition;
		switch (a_path) {
		case Upscaling::VRRenderScalePresentationPath::VendorEvaluated:
			return Disposition::ExactVendor;
		case Upscaling::VRRenderScalePresentationPath::NativeOriginal:
			return Disposition::ExactNative;
		case Upscaling::VRRenderScalePresentationPath::ValidatedPresentationHold:
			return Disposition::CompletedOutputHold;
		case Upscaling::VRRenderScalePresentationPath::PresentationStretch:
			return Disposition::PresentationStretch;
		case Upscaling::VRRenderScalePresentationPath::VendorFailureStretch:
			return Disposition::VendorFailureStretch;
		case Upscaling::VRRenderScalePresentationPath::BoundsMismatchOriginalFallback:
			return Disposition::BoundsMismatchOriginal;
		default:
			return Disposition::None;
		}
	}

	json AuditCycleJson(const ReplacementTelemetry::CompleteCycle& a_cycle)
	{
		if (!a_cycle.valid)
			return nullptr;
		return {
			{ "frame", a_cycle.frame },
			{ "qpcTick", a_cycle.qpcTick },
			{ "leftFrame", a_cycle.leftFrame },
			{ "leftQpcTick", a_cycle.leftQpcTick },
			{ "rightFrame", a_cycle.rightFrame },
			{ "rightQpcTick", a_cycle.rightQpcTick },
			{ "compositorCycleToken", a_cycle.compositorCycleToken },
			{ "requestId", a_cycle.requestID },
			{ "transitionEpoch", a_cycle.transitionEpoch },
			{ "contractGeneration", a_cycle.contractGeneration },
			{ "providerRuntimeGeneration", a_cycle.providerGeneration },
			{ "resourcePublicationGeneration", a_cycle.publicationGeneration },
			{ "resourceRevision", a_cycle.resourceRevision },
			{ "deviceIdentity", static_cast<uint64_t>(a_cycle.deviceIdentity) },
			{ "renderWidth", a_cycle.renderWidth },
			{ "renderHeight", a_cycle.renderHeight },
			{ "displayWidth", a_cycle.displayWidth },
			{ "displayHeight", a_cycle.displayHeight },
			{ "methodValue", a_cycle.method },
			{ "qualityMode", a_cycle.qualityMode },
			{ "renderScaleMode", a_cycle.renderScaleMode },
			{ "backendValue", a_cycle.backend },
			{ "leftVendorDispatchFrame", a_cycle.leftVendorDispatchFrame },
			{ "leftVendorDispatchSerial", a_cycle.leftVendorDispatchSerial },
			{ "rightVendorDispatchFrame", a_cycle.rightVendorDispatchFrame },
			{ "rightVendorDispatchSerial", a_cycle.rightVendorDispatchSerial },
			{ "vendorRuntimeFallback", a_cycle.vendorRuntimeFallback },
			{ "vendorDispatchProven", a_cycle.vendorDispatchProven },
			{ "sharedVendorDispatchRequired",
				a_cycle.sharedVendorDispatchRequired },
			{ "disposition", ReplacementTelemetry::GetDispositionName(
								 a_cycle.disposition) },
			{ "submitted", a_cycle.submitted },
			{ "coherent", a_cycle.coherent },
			{ "beforeMutation", a_cycle.beforeMutation },
			{ "afterMutation", a_cycle.afterMutation },
			{ "boundarySpanning", a_cycle.boundarySpanning },
			{ "exactCurrent", a_cycle.exactCurrent },
			{ "exactCurrentPresentationAvailable",
				a_cycle.exactCurrentPresentationAvailable },
			{ "exactReplacement", a_cycle.exactReplacement },
			{ "blockedPreMutation", a_cycle.blockedPreMutation },
			{ "loadingOrMenuContext", a_cycle.loadingOrMenuContext },
			{ "transitionCooldown", a_cycle.transitionCooldown },
		};
	}

	json PresentationAuditJson(const ReplacementTelemetry::AuditState& a_state)
	{
		const auto& counters = a_state.counters;
		const std::uint64_t incompleteStereoCycles =
			ReplacementTelemetry::CountIncompleteStereoCycles(a_state);
		json beforeDispositions = json::object();
		json afterDispositions = json::object();
		for (std::size_t index = 0;
			index < counters.dispositionsBeforeMutation.size(); ++index) {
			const auto disposition = static_cast<
				ReplacementTelemetry::PresentationDisposition>(index);
			beforeDispositions[std::string(
				ReplacementTelemetry::GetDispositionName(disposition))] =
				counters.dispositionsBeforeMutation[index];
			afterDispositions[std::string(
				ReplacementTelemetry::GetDispositionName(disposition))] =
				counters.dispositionsAfterMutation[index];
		}
		const auto offender = [](const ReplacementTelemetry::FirstOffender& a_value) {
			return a_value.valid ? AuditCycleJson(a_value.cycle) : json(nullptr);
		};
		return {
			{ "active", a_state.active },
			{ "evidenceComplete", a_state.evidenceComplete },
			{ "retentionOverflow", a_state.retentionOverflow },
			{ "physicalMutationObserved", a_state.physicalMutationObserved },
			{ "ownerTransitionId", a_state.ownerTransitionID },
			{ "ownerToken", a_state.ownerToken },
			{ "eyeObservations", counters.eyeObservations },
			{ "partialEyeObservations", incompleteStereoCycles },
			{ "incompleteStereoCycles", incompleteStereoCycles },
			{ "completeStereoCyclesBeforeMutation", counters.completeStereoCyclesBeforeMutation },
			{ "blockedPreMutationCycles", counters.blockedPreMutationCycles },
			{ "exactPreviousGenerationCycles", counters.exactPreviousGenerationCycles },
			{ "suppressedExactPreviousGenerationCycles", counters.suppressedExactPreviousGenerationCycles },
			{ "presentationStretchCyclesBeforeMutation", counters.presentationStretchCyclesBeforeMutation },
			{ "blackKeepaliveCyclesBeforeMutation", counters.blackKeepaliveCyclesBeforeMutation },
			{ "quarantineCyclesBeforeMutation", counters.quarantineCyclesBeforeMutation },
			{ "completeStereoCyclesAfterMutation", counters.completeStereoCyclesAfterMutation },
			{ "boundarySpanningStereoCycles", counters.boundarySpanningStereoCycles },
			{ "oldGenerationEvaluationsAfterMutation", counters.oldGenerationEvaluationsAfterMutation },
			{ "oldGenerationCompletedOutputReuseAfterMutation", counters.oldGenerationCompletedOutputReuseAfterMutation },
			{ "mixedOrUnprovenStereoPairsSubmitted", counters.mixedOrUnprovenStereoPairsSubmitted },
			{ "firstExactNewGenerationCycles", counters.firstExactNewGenerationCycles },
			{ "dispositionCounts", {
									   { "beforeMutation", std::move(beforeDispositions) },
									   { "afterMutation", std::move(afterDispositions) },
								   } },
			{ "violations", {
								{ "preMutationExactPresentationSuppressed", counters.preMutationExactPresentationSuppressed },
								{ "preMutationStretchWithoutMutation", counters.preMutationStretchWithoutMutation },
								{ "postMutationOldGenerationPresented", counters.postMutationOldGenerationPresented },
								{ "postMutationUnprovenStereoSubmitted", counters.postMutationUnprovenStereoSubmitted },
								{ "firstPreMutationExactPresentationSuppressed", offender(counters.firstPreMutationExactPresentationSuppressed) },
								{ "firstPreMutationStretchWithoutMutation", offender(counters.firstPreMutationStretchWithoutMutation) },
								{ "firstPostMutationOldGenerationPresented", offender(counters.firstPostMutationOldGenerationPresented) },
								{ "firstPostMutationUnprovenStereoSubmitted", offender(counters.firstPostMutationUnprovenStereoSubmitted) },
							} },
		};
	}

	std::string NormalizeEditorID(std::string_view a_editorID)
	{
		std::string normalized;
		normalized.reserve(a_editorID.size());
		for (const unsigned char character : a_editorID)
			normalized.push_back(static_cast<char>(std::tolower(character)));
		return normalized;
	}

	bool EditorIDsEqual(std::string_view a_left, std::string_view a_right)
	{
		return NormalizeEditorID(a_left) == NormalizeEditorID(a_right);
	}

	QualificationPolicy::Method ToQualificationMethod(
		CSX::UpscalingAPI::Method a_method)
	{
		switch (a_method) {
		case CSX::UpscalingAPI::Method::kNone:
			return QualificationPolicy::Method::None;
		case CSX::UpscalingAPI::Method::kTAA:
			return QualificationPolicy::Method::TAA;
		case CSX::UpscalingAPI::Method::kDLSS:
			return QualificationPolicy::Method::DLSS;
		case CSX::UpscalingAPI::Method::kFSR:
			return QualificationPolicy::Method::FSR;
		default:
			return QualificationPolicy::Method::Unknown;
		}
	}

	QualificationPolicy::Method ToQualificationMethod(
		Upscaling::UpscaleMethod a_method)
	{
		switch (a_method) {
		case Upscaling::UpscaleMethod::kNONE:
			return QualificationPolicy::Method::None;
		case Upscaling::UpscaleMethod::kTAA:
			return QualificationPolicy::Method::TAA;
		case Upscaling::UpscaleMethod::kDLSS:
			return QualificationPolicy::Method::DLSS;
		case Upscaling::UpscaleMethod::kFSR:
			return QualificationPolicy::Method::FSR;
		default:
			return QualificationPolicy::Method::Unknown;
		}
	}

	const char* GetQualificationMethodName(QualificationPolicy::Method a_method)
	{
		switch (a_method) {
		case QualificationPolicy::Method::None:
			return "none";
		case QualificationPolicy::Method::TAA:
			return "taa";
		case QualificationPolicy::Method::DLSS:
			return "dlss";
		case QualificationPolicy::Method::FSR:
			return "fsr";
		default:
			return "unknown";
		}
	}

	const char* GetDLSSProfileName(uint32_t a_profile)
	{
		static constexpr std::array<const char*, 6> names{ "J", "K", "L", "M", "F", "E" };
		return a_profile < names.size() ? names[a_profile] : "unknown";
	}

	json QualificationTargetJson(const QualificationTarget& a_target)
	{
		json output{
			{ "method", GetQualificationMethodName(a_target.method) },
			{ "qualityMode", a_target.qualityMode },
			{ "renderScaleMode", a_target.renderScaleMode },
		};
		if (a_target.matchDLSSProfile)
			output["dlssProfile"] = GetDLSSProfileName(a_target.dlssProfile);
		if (a_target.matchFSRRuntime)
			output["fsrRuntime"] = a_target.fsr4Runtime ? "fsr4" : "fsr3";
		return output;
	}

	bool TryParseQualificationMilestone(
		const json& a_args,
		QualificationMilestone& a_milestone,
		json& a_error)
	{
		a_milestone = QualificationMilestone::Strict;
		if (!a_args.contains("milestone"))
			return true;
		if (!a_args["milestone"].is_string() ||
			!QualificationPolicy::TryParseMilestone(
				a_args["milestone"].get<std::string>(), a_milestone)) {
			a_error = {
				{ "error", "milestone must be strict, presentation, or cleanup" },
				{ "errorCode", "invalid_milestone" },
			};
			return false;
		}
		return true;
	}

	bool TryParseQualificationTarget(
		const json& a_args,
		std::optional<QualificationTarget>& a_target,
		json& a_error)
	{
		if (!a_args.contains("target")) {
			a_target.reset();
			return true;
		}
		if (!a_args["target"].is_object()) {
			a_error = { { "error", "qualification_wait target must be an object when supplied" },
				{ "errorCode", "invalid_target" } };
			return false;
		}
		a_target.emplace();
		const auto& target = a_args["target"];
		for (const auto& [name, value] : target.items()) {
			(void)value;
			if (!QualificationPolicy::IsTargetPropertyAllowed(name)) {
				a_error = { { "error", std::format("unknown target property '{}'", name) },
					{ "errorCode", "unknown_target_property" } };
				return false;
			}
		}
		if (!target.contains("method") || !target["method"].is_string() ||
			!target.contains("qualityMode") || !target["qualityMode"].is_number_integer() ||
			!target.contains("renderScaleMode") || !target["renderScaleMode"].is_boolean()) {
			a_error = { { "error", "target requires method, qualityMode, and renderScaleMode" },
				{ "errorCode", "invalid_target" } };
			return false;
		}

		const std::string method = target["method"].get<std::string>();
		if (method == "none")
			a_target->method = QualificationPolicy::Method::None;
		else if (method == "taa")
			a_target->method = QualificationPolicy::Method::TAA;
		else if (method == "dlss")
			a_target->method = QualificationPolicy::Method::DLSS;
		else if (method == "fsr")
			a_target->method = QualificationPolicy::Method::FSR;
		else {
			a_error = { { "error", "target.method must be 'none', 'taa', 'dlss', or 'fsr'" },
				{ "errorCode", "invalid_target_method" } };
			return false;
		}

		uint64_t qualityMode = 0;
		if (!TryGetNonNegativeInteger(target["qualityMode"], qualityMode) ||
			qualityMode > QualificationPolicy::kMaximumQualityMode) {
			a_error = { { "error", "target.qualityMode is outside 0..6" },
				{ "errorCode", "invalid_target_quality" } };
			return false;
		}
		a_target->qualityMode = static_cast<uint32_t>(qualityMode);
		a_target->renderScaleMode = target["renderScaleMode"].get<bool>();

		if (target.contains("dlssProfile")) {
			if (a_target->method != QualificationPolicy::Method::DLSS ||
				!target["dlssProfile"].is_string()) {
				a_error = { { "error", "target.dlssProfile is valid only for DLSS" },
					{ "errorCode", "invalid_dlss_profile" } };
				return false;
			}
			const std::string profile = target["dlssProfile"].get<std::string>();
			static constexpr std::array<std::string_view, 6> names{ "J", "K", "L", "M", "F", "E" };
			const auto found = std::find(names.begin(), names.end(), profile);
			if (found == names.end()) {
				a_error = { { "error", "target.dlssProfile must be J, K, L, M, F, or E" },
					{ "errorCode", "invalid_dlss_profile" } };
				return false;
			}
			a_target->matchDLSSProfile = true;
			a_target->dlssProfile = static_cast<uint32_t>(std::distance(names.begin(), found));
		}

		if (target.contains("fsrRuntime")) {
			if (a_target->method != QualificationPolicy::Method::FSR ||
				!target["fsrRuntime"].is_string()) {
				a_error = { { "error", "target.fsrRuntime is valid only for FSR" },
					{ "errorCode", "invalid_fsr_runtime" } };
				return false;
			}
			const std::string runtime = target["fsrRuntime"].get<std::string>();
			if (runtime != "fsr3" && runtime != "auto" && runtime != "fsr4") {
				a_error = { { "error", "target.fsrRuntime must be 'fsr3', 'auto', or legacy 'fsr4'" },
					{ "errorCode", "invalid_fsr_runtime" } };
				return false;
			}
			a_target->matchFSRRuntime = true;
			a_target->fsr4Runtime = runtime != "fsr3";
		}

		if (!QualificationPolicy::IsValidTarget(*a_target)) {
			a_error = { { "error", "target.renderScaleMode must be true exactly when target.qualityMode is 1..6" },
				{ "errorCode", "invalid_target" } };
			return false;
		}
		return true;
	}

	json QualificationFoveationTargetJson(
		const QualificationFoveationTarget& a_target)
	{
		return {
			{ "foveatedVendorDispatch", a_target.foveatedVendorDispatch },
			{ "foveatedCenterArea", a_target.foveatedCenterArea },
			{ "peripheryTAAEnable", a_target.peripheryTAAEnable },
			{ "peripheryTAACenterArea", a_target.peripheryTAACenterArea },
			{ "peripheryTAAOuterScale", a_target.peripheryTAAOuterScale },
			{ "floatTolerance", kQualificationFoveationFloatTolerance },
		};
	}

	QualificationFoveationTarget CaptureQualificationFoveationSettings(
		const Upscaling::Settings& a_settings)
	{
		return {
			.foveatedVendorDispatch = a_settings.foveatedVendorDispatch,
			.foveatedCenterArea = a_settings.foveatedCenterArea,
			.peripheryTAAEnable = a_settings.periphery_taa_enable,
			.peripheryTAACenterArea = a_settings.periphery_taa_center_area,
			.peripheryTAAOuterScale = a_settings.periphery_taa_outer_scale,
		};
	}

	bool QualificationFoveationValuesMatch(
		const QualificationFoveationTarget& a_observed,
		const QualificationFoveationTarget& a_target)
	{
		const auto close = [](double a_left, double a_right) {
			return std::abs(a_left - a_right) <=
			       kQualificationFoveationFloatTolerance;
		};
		return a_observed.foveatedVendorDispatch == a_target.foveatedVendorDispatch &&
		       close(a_observed.foveatedCenterArea, a_target.foveatedCenterArea) &&
		       a_observed.peripheryTAAEnable == a_target.peripheryTAAEnable &&
		       close(a_observed.peripheryTAACenterArea, a_target.peripheryTAACenterArea) &&
		       close(a_observed.peripheryTAAOuterScale, a_target.peripheryTAAOuterScale);
	}

	bool TryParseQualificationFoveationTarget(
		const json& a_args,
		std::optional<QualificationFoveationTarget>& a_target,
		json& a_error)
	{
		if (!a_args.contains("foveation"))
			return true;
		if (!a_args["foveation"].is_object()) {
			a_error = { { "error", "foveation must be an object" },
				{ "errorCode", "invalid_foveation_target" } };
			return false;
		}
		const auto& value = a_args["foveation"];
		for (const auto& [name, property] : value.items()) {
			(void)property;
			if (!QualificationPolicy::IsFoveationPropertyAllowed(name)) {
				a_error = { { "error", std::format("unknown foveation property '{}'", name) },
					{ "errorCode", "unknown_foveation_property" } };
				return false;
			}
		}
		static constexpr std::array<const char*, 5> required{
			"foveatedVendorDispatch",
			"foveatedCenterArea",
			"peripheryTAAEnable",
			"peripheryTAACenterArea",
			"peripheryTAAOuterScale",
		};
		for (const char* name : required) {
			if (!value.contains(name)) {
				a_error = { { "error", std::format("foveation requires '{}'", name) },
					{ "errorCode", "invalid_foveation_target" } };
				return false;
			}
		}
		if (!value["foveatedVendorDispatch"].is_boolean() ||
			!value["peripheryTAAEnable"].is_boolean() ||
			!value["foveatedCenterArea"].is_number() ||
			!value["peripheryTAACenterArea"].is_number() ||
			!value["peripheryTAAOuterScale"].is_number()) {
			a_error = { { "error", "foveation boolean and numeric field types are invalid" },
				{ "errorCode", "invalid_foveation_target" } };
			return false;
		}
		QualificationFoveationTarget parsed{
			.foveatedVendorDispatch = value["foveatedVendorDispatch"].get<bool>(),
			.foveatedCenterArea = value["foveatedCenterArea"].get<double>(),
			.peripheryTAAEnable = value["peripheryTAAEnable"].get<bool>(),
			.peripheryTAACenterArea = value["peripheryTAACenterArea"].get<double>(),
			.peripheryTAAOuterScale = value["peripheryTAAOuterScale"].get<double>(),
		};
		const auto validScale = [](double a_scale) {
			return std::isfinite(a_scale) && a_scale >= 0.0 && a_scale <= 1.0;
		};
		if (!validScale(parsed.foveatedCenterArea) ||
			!validScale(parsed.peripheryTAACenterArea) ||
			!validScale(parsed.peripheryTAAOuterScale)) {
			a_error = { { "error", "foveation numeric fields must be finite values in 0..1" },
				{ "errorCode", "invalid_foveation_target" } };
			return false;
		}
		a_target = parsed;
		return true;
	}

	bool TryParsePositiveInteger(
		const json& a_args,
		const char* a_name,
		uint64_t a_maximum,
		uint64_t& a_output,
		json& a_error)
	{
		if (!a_args.contains(a_name) || !TryGetNonNegativeInteger(a_args[a_name], a_output) ||
			a_output == 0 || a_output > a_maximum) {
			a_error = {
				{ "error", std::format("{} must be an integer in 1..{}", a_name, a_maximum) },
				{ "errorCode", std::format("invalid_{}", a_name) },
			};
			return false;
		}
		return true;
	}

	bool TryParseOptionalIntegerExpectation(
		const json& a_args,
		const char* a_name,
		uint64_t a_minimum,
		const char* a_errorCode,
		std::optional<uint64_t>& a_output,
		json& a_error)
	{
		if (!a_args.contains(a_name))
			return true;

		uint64_t value = 0;
		if (!TryGetNonNegativeInteger(a_args[a_name], value) || value < a_minimum) {
			a_error = {
				{ "error", std::format("{} must be an integer greater than or equal to {}", a_name, a_minimum) },
				{ "errorCode", a_errorCode },
			};
			return false;
		}
		a_output = value;
		return true;
	}

	bool TryParseQualificationOwnerID(
		const json& a_args,
		std::string& a_output,
		json& a_error)
	{
		if (!a_args.contains("ownerId") || !a_args["ownerId"].is_string()) {
			a_error = {
				{ "error", "ownerId must be a string containing 1..128 bytes" },
				{ "errorCode", "invalid_owner_id" },
			};
			return false;
		}
		a_output = a_args["ownerId"].get<std::string>();
		if (a_output.empty() || a_output.size() > 128) {
			a_error = {
				{ "error", "ownerId must be a string containing 1..128 bytes" },
				{ "errorCode", "invalid_owner_id" },
			};
			return false;
		}
		return true;
	}

	bool QualificationEvidenceOwnedBy(
		const json& a_evidence,
		uint64_t a_transitionID,
		std::string_view a_ownerID)
	{
		if (!a_evidence.is_object())
			return false;
		const auto transition = a_evidence.find("transitionId");
		const auto owner = a_evidence.find("ownerId");
		uint64_t evidenceTransitionID = 0;
		return transition != a_evidence.end() &&
		       TryGetNonNegativeInteger(*transition, evidenceTransitionID) &&
		       evidenceTransitionID == a_transitionID &&
		       owner != a_evidence.end() && owner->is_string() &&
		       std::string_view(owner->get_ref<const std::string&>()) == a_ownerID;
	}

	bool TryParseExpectedCell(
		const json& a_args,
		QualificationExpectedCell& a_expected,
		json& a_error)
	{
		if (a_args.contains("expectedCell")) {
			uint64_t value = 0;
			if (!TryGetNonNegativeInteger(a_args["expectedCell"], value) ||
				value == 0 || value > std::numeric_limits<uint32_t>::max()) {
				a_error = { { "error", "expectedCell must be a nonzero uint32 form ID" },
					{ "errorCode", "invalid_expected_cell" } };
				return false;
			}
			a_expected.formID = static_cast<uint32_t>(value);
		}
		if (a_args.contains("expectedCellEditorId")) {
			if (!a_args["expectedCellEditorId"].is_string()) {
				a_error = { { "error", "expectedCellEditorId must be a string" },
					{ "errorCode", "invalid_expected_cell_editor_id" } };
				return false;
			}
			a_expected.editorID = a_args["expectedCellEditorId"].get<std::string>();
			if (a_expected.editorID->empty() || a_expected.editorID->size() > 128) {
				a_error = { { "error", "expectedCellEditorId must contain 1..128 bytes" },
					{ "errorCode", "invalid_expected_cell_editor_id" } };
				return false;
			}
		}
		if (!a_expected.formID && !a_expected.editorID) {
			a_error = { { "error", "qualification_wait requires expectedCellEditorId or expectedCell" },
				{ "errorCode", "missing_expected_cell" } };
			return false;
		}
		return true;
	}

	bool TryParseQualificationCocCellEditorID(
		const json& a_args,
		std::optional<std::string>& a_output,
		json& a_error)
	{
		if (!a_args.contains("cocCellEditorId"))
			return true;
		if (!a_args["cocCellEditorId"].is_string()) {
			a_error = {
				{ "error", "cocCellEditorId must be a string" },
				{ "errorCode", "invalid_coc_cell_editor_id" },
			};
			return false;
		}
		const auto value = a_args["cocCellEditorId"].get<std::string>();
		if (value.empty() || value.size() > 128 ||
			!std::all_of(value.begin(), value.end(), [](unsigned char a_character) {
				return std::isalnum(a_character) || a_character == '_';
			})) {
			a_error = {
				{ "error", "cocCellEditorId must contain 1..128 ASCII letters, digits, or underscores" },
				{ "errorCode", "invalid_coc_cell_editor_id" },
			};
			return false;
		}
		a_output = value;
		return true;
	}

	QualificationPolicy::Profile QualificationProfile(
		const CSX::UpscalingAPI::Profile001& a_profile,
		bool a_valid)
	{
		return {
			.valid = a_valid,
			.method = ToQualificationMethod(a_profile.method),
			.qualityMode = static_cast<uint32_t>(a_profile.qualityMode),
			.renderScaleMode = a_profile.renderScaleMode != 0,
			.dlssProfile = static_cast<uint32_t>(a_profile.dlssProfile),
			.fsr4Runtime = a_profile.fsrRuntime == CSX::UpscalingAPI::FSRRuntime::kFSR4,
		};
	}

	QualificationPolicy::Profile QualificationProfile(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile)
	{
		return {
			.valid = a_profile.valid,
			.method = ToQualificationMethod(a_profile.method),
			.qualityMode = a_profile.qualityMode,
			.renderScaleMode = a_profile.renderScaleModeEnabled,
			.dlssProfile = a_profile.dlssPreset,
			.fsr4Runtime = a_profile.fsr4RuntimeEnabled,
		};
	}

	json APIProfileJson(const CSX::UpscalingAPI::Profile001& a_profile)
	{
		return {
			{ "method", GetQualificationMethodName(ToQualificationMethod(a_profile.method)) },
			{ "methodValue", static_cast<uint32_t>(a_profile.method) },
			{ "qualityMode", static_cast<uint32_t>(a_profile.qualityMode) },
			{ "renderScaleMode", a_profile.renderScaleMode != 0 },
			{ "dlssProfile", GetDLSSProfileName(static_cast<uint32_t>(a_profile.dlssProfile)) },
			{ "fsrRuntime", a_profile.fsrRuntime == CSX::UpscalingAPI::FSRRuntime::kFSR4 ? "fsr4" : "fsr3" },
		};
	}

	json APISnapshotJson(const CSX::UpscalingAPI::Snapshot001& a_snapshot)
	{
		return {
			{ "stateRevision", a_snapshot.stateRevision },
			{ "capabilityRevision", a_snapshot.capabilityRevision },
			{ "profilePresence", a_snapshot.profilePresence },
			{ "flags", a_snapshot.flags },
			{ "observedConditions", a_snapshot.observedConditions },
			{ "transitionState", static_cast<uint32_t>(a_snapshot.transitionState) },
			{ "renderScaleStatus", static_cast<uint32_t>(a_snapshot.renderScaleStatus) },
			{ "activeOperationId", a_snapshot.activeOperationId },
			{ "requested", APIProfileJson(a_snapshot.requested) },
			{ "effective", APIProfileJson(a_snapshot.effective) },
			{ "stable", APIProfileJson(a_snapshot.stable) },
			{ "dimensions", {
								{ "displayEyeWidth", a_snapshot.displayEyeWidth },
								{ "displayEyeHeight", a_snapshot.displayEyeHeight },
								{ "renderEyeWidth", a_snapshot.renderEyeWidth },
								{ "renderEyeHeight", a_snapshot.renderEyeHeight },
							} },
		};
	}

	const CSX::UpscalingAPI::Interface001* QueryUpscalingService()
	{
		const auto* registry = CSX::Api::GetNativeServiceRegistry001();
		if (!registry || !registry->QueryService)
			return nullptr;
		CSX::ServiceAPI::ServiceQuery001 query;
		query.name = CSX::UpscalingAPI::ServiceName;
		query.major = CSX::UpscalingAPI::ServiceMajor;
		query.minimumMinor = CSX::UpscalingAPI::ServiceMinor;
		query.maximumMinor = CSX::UpscalingAPI::ServiceMinor;
		query.requiredCapabilities = CSX::ServiceAPI::kCapabilityInspection;
		const void* service = nullptr;
		if (registry->QueryService(registry->context, &query, &service, nullptr) !=
			CSX::ServiceAPI::Status::kSuccess) {
			return nullptr;
		}
		return static_cast<const CSX::UpscalingAPI::Interface001*>(service);
	}

	uint64_t CounterDelta(uint64_t a_current, uint64_t a_baseline)
	{
		return QualificationPolicy::MonotonicCounterDelta(a_current, a_baseline);
	}

	json QualificationMonotonicRegressionsJson(
		const QualificationDiagnostics& a_current,
		const QualificationDiagnostics& a_baseline,
		bool a_dlssLifecycleRelevant,
		bool a_traceRelevant)
	{
		json output = json::array();
		const auto add = [&output](
							 std::string_view a_counter, uint64_t a_current, uint64_t a_baseline) {
			if (QualificationPolicy::CounterRegressed(a_current, a_baseline)) {
				output.push_back({
					{ "counter", a_counter },
					{ "baseline", a_baseline },
					{ "current", a_current },
				});
			}
		};
		const auto addGenerationCounter = [&output](
											  std::string_view a_counter,
											  uint64_t a_current,
											  uint64_t a_baseline,
											  uint64_t a_currentEpoch,
											  uint32_t a_currentGeneration,
											  uint64_t a_baselineEpoch,
											  uint32_t a_baselineGeneration) {
			if (QualificationPolicy::GenerationCounterRegressed(
					a_current,
					a_baseline,
					a_currentEpoch,
					a_currentGeneration,
					a_baselineEpoch,
					a_baselineGeneration)) {
				output.push_back({
					{ "counter", a_counter },
					{ "baseline", a_baseline },
					{ "current", a_current },
					{ "baselineEpoch", a_baselineEpoch },
					{ "baselineGeneration", a_baselineGeneration },
					{ "currentEpoch", a_currentEpoch },
					{ "currentGeneration", a_currentGeneration },
				});
			}
		};
		add("stress.nextSequence", a_current.stressNextSequence, a_baseline.stressNextSequence);
		add("stress.retryEvents", a_current.stressRetryEvents, a_baseline.stressRetryEvents);
		add("stress.failureEvents", a_current.stressFailureEvents, a_baseline.stressFailureEvents);
		add("stress.overwrittenEvents", a_current.stressOverwrittenEvents, a_baseline.stressOverwrittenEvents);
		add("stress.coalescedEvents", a_current.stressCoalescedEvents, a_baseline.stressCoalescedEvents);
		add("presentation.vendorEvaluatedEyeObservations", a_current.vendorEvaluatedEyeObservations, a_baseline.vendorEvaluatedEyeObservations);
		add("presentation.stretchEyeObservations", a_current.presentationStretchEyeObservations, a_baseline.presentationStretchEyeObservations);
		add("presentation.vendorFailureStretchEyeObservations", a_current.vendorFailureStretchEyeObservations, a_baseline.vendorFailureStretchEyeObservations);
		add("presentation.boundsMismatchFallbackEyeObservations", a_current.boundsMismatchFallbackEyeObservations, a_baseline.boundsMismatchFallbackEyeObservations);
		add("presentation.stretchEpisodes", a_current.presentationStretchEpisodes, a_baseline.presentationStretchEpisodes);
		add("presentation.stretchCompletedEpisodes", a_current.presentationStretchCompletedEpisodes, a_baseline.presentationStretchCompletedEpisodes);
		add("presentation.stretchTimedCompletedEpisodes", a_current.presentationStretchTimedCompletedEpisodes, a_baseline.presentationStretchTimedCompletedEpisodes);
		add("presentation.stretchCompletedFrames", a_current.presentationStretchCompletedFrames, a_baseline.presentationStretchCompletedFrames);
		add("presentation.stretchCompletedQpcTicks", a_current.presentationStretchCompletedQpcTicks, a_baseline.presentationStretchCompletedQpcTicks);
		add("presentation.maximumStretchFrames", a_current.maximumPresentationStretchFrames, a_baseline.maximumPresentationStretchFrames);
		add("presentation.maximumStretchQpcTicks", a_current.maximumPresentationStretchQpcTicks, a_baseline.maximumPresentationStretchQpcTicks);
		addGenerationCounter(
			"failures.fidelityMismatches",
			a_current.fidelityMismatches,
			a_baseline.fidelityMismatches,
			a_current.fidelityTransitionEpoch,
			a_current.fidelityContractGeneration,
			a_baseline.fidelityTransitionEpoch,
			a_baseline.fidelityContractGeneration);
		add("failures.transition", a_current.transitionFailures, a_baseline.transitionFailures);
		add("failures.outOfMemory", a_current.outOfMemoryFailures, a_baseline.outOfMemoryFailures);
		add("failures.deviceLost", a_current.deviceLostFailures, a_baseline.deviceLostFailures);
		if (a_dlssLifecycleRelevant) {
			add("failures.dlssLifecycle", a_current.dlssLifecycleFailures, a_baseline.dlssLifecycleFailures);
		} else {
			add("failures.fsrLifecycle", a_current.fsrLifecycleFailures, a_baseline.fsrLifecycleFailures);
		}
		add("failures.memoryTrim", a_current.memoryTrimFailures, a_baseline.memoryTrimFailures);
		add("failures.retirementFence", a_current.retirementFenceFailures, a_baseline.retirementFenceFailures);
		if (a_traceRelevant) {
			add("dlssTrace.records", a_current.dlssTraceRecords, a_baseline.dlssTraceRecords);
			add("dlssTrace.droppedRecords", a_current.dlssTraceDroppedRecords, a_baseline.dlssTraceDroppedRecords);
			add("dlssTrace.duplicatedConstantsFailures", a_current.dlssTraceConstantsFailures, a_baseline.dlssTraceConstantsFailures);
			add("dlssTrace.evaluateFailures", a_current.dlssTraceEvaluateFailures, a_baseline.dlssTraceEvaluateFailures);
		}
		return output;
	}

	QualificationDiagnostics CaptureQualificationDiagnostics(
		Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const Upscaling::VRRenderScaleStressSessionSnapshot& a_session)
	{
		QualificationDiagnostics output;
		output.stressNextSequence = a_session.nextSequence;
		output.stressOverwrittenEvents = a_session.overwrittenEvents;
		output.stressCoalescedEvents = a_session.coalescedDuplicateCount;
		for (const auto& event : a_session.events) {
			if (event.sequence == 0 || event.sessionID != a_session.sessionID)
				continue;
			if (event.type == Upscaling::VRRenderScaleStressEventType::Retry)
				output.stressRetryEvents += event.occurrences;
			else if (event.type == Upscaling::VRRenderScaleStressEventType::Failure)
				output.stressFailureEvents += event.occurrences;
		}
		output.vendorEvaluatedEyeObservations =
			a_controller.presentation.vendorEvaluatedEyeObservations;
		output.presentationStretchEyeObservations =
			a_controller.presentation.presentationStretchEyeObservations;
		output.vendorFailureStretchEyeObservations =
			a_controller.presentation.vendorFailureStretchEyeObservations;
		output.boundsMismatchFallbackEyeObservations =
			a_controller.presentation.boundsMismatchOriginalFallbackEyeObservations;
		output.presentationStretchEpisodes = a_session.presentationStretchEpisodes;
		output.presentationStretchCompletedEpisodes =
			a_session.presentationStretchCompletedEpisodes;
		output.presentationStretchTimedCompletedEpisodes =
			a_session.presentationStretchTimedCompletedEpisodes;
		output.presentationStretchCompletedFrames =
			a_session.presentationStretchCompletedFrames;
		output.presentationStretchCompletedQpcTicks =
			a_session.presentationStretchCompletedQpcTicks;
		output.presentationStretchEpisodeActive =
			a_session.presentationStretchEpisodeActive;
		output.presentationStretchActiveFrames =
			a_session.presentationStretchActiveFrames;
		output.presentationStretchActiveQpcTicks =
			a_session.presentationStretchActiveQpcTicks;
		output.presentationStretchActiveQpcTimingAvailable =
			a_session.presentationStretchActiveQpcTimingAvailable;
		output.maximumPresentationStretchFrames =
			a_session.maximumPresentationStretchFrames;
		output.maximumPresentationStretchQpcTicks =
			a_session.maximumPresentationStretchQpcTicks;
		output.presentationStretchQpcFrequency =
			a_session.presentationStretchQpcFrequency;
		output.fidelityTransitionEpoch = a_controller.fidelity.transitionEpoch;
		output.fidelityContractGeneration = a_controller.fidelity.contractGeneration;
		output.fidelityMismatches = a_controller.fidelity.mismatchCount;
		output.transitionFailures = a_controller.metrics.current.failures;
		output.outOfMemoryFailures = a_controller.metrics.current.outOfMemoryFailures;
		output.deviceLostFailures = a_controller.metrics.current.deviceLostFailures;
		output.dlssLifecycleFailures = a_controller.dlssLifecycle.failures;
		output.fsrLifecycleFailures = a_controller.fsrLifecycle.failures;
		output.memoryTrimFailures = a_controller.memoryTrim.failures +
		                            a_controller.memoryTrim.preRecreateDrainFailures;
		output.retirementFenceFailures =
			a_controller.engineTargetRetirement.fenceFailures;
		const auto trace = a_upscaling.streamline.GetDLSSDevBenchTraceSnapshot(false);
		output.dlssTraceActive = trace.active;
		output.dlssTraceSessionID = trace.sessionID;
		output.dlssTraceRecords = trace.totalRecords;
		output.dlssTraceDroppedRecords = trace.droppedRecords;
		output.dlssTraceConstantsFailures = trace.duplicatedConstantsFailures;
		output.dlssTraceEvaluateFailures = trace.evaluateFailures;
		return output;
	}

	json QualificationDiagnosticsJson(const QualificationDiagnostics& a_value)
	{
		return {
			{ "stress", {
							{ "nextSequence", a_value.stressNextSequence },
							{ "retryEvents", a_value.stressRetryEvents },
							{ "failureEvents", a_value.stressFailureEvents },
							{ "overwrittenEvents", a_value.stressOverwrittenEvents },
							{ "coalescedEvents", a_value.stressCoalescedEvents },
						} },
			{ "presentation", {
								  { "vendorEvaluatedEyeObservations", a_value.vendorEvaluatedEyeObservations },
								  { "stretchEyeObservations", a_value.presentationStretchEyeObservations },
								  { "vendorFailureStretchEyeObservations", a_value.vendorFailureStretchEyeObservations },
								  { "boundsMismatchFallbackEyeObservations", a_value.boundsMismatchFallbackEyeObservations },
								  { "stretchEpisodes", a_value.presentationStretchEpisodes },
								  { "stretchCompletedEpisodes", a_value.presentationStretchCompletedEpisodes },
								  { "stretchTimedCompletedEpisodes", a_value.presentationStretchTimedCompletedEpisodes },
								  { "stretchCompletedFrames", a_value.presentationStretchCompletedFrames },
								  { "stretchCompletedQpcTicks", a_value.presentationStretchCompletedQpcTicks },
								  { "stretchEpisodeActive", a_value.presentationStretchEpisodeActive },
								  { "stretchActiveFrames", a_value.presentationStretchActiveFrames },
								  { "stretchActiveQpcTicks", a_value.presentationStretchActiveQpcTicks },
								  { "stretchActiveQpcTimingAvailable", a_value.presentationStretchActiveQpcTimingAvailable },
								  { "maximumStretchFrames", a_value.maximumPresentationStretchFrames },
								  { "maximumStretchQpcTicks", a_value.maximumPresentationStretchQpcTicks },
								  { "stretchQpcFrequency", a_value.presentationStretchQpcFrequency },
							  } },
			{ "failures", {
							  { "fidelityMismatches", a_value.fidelityMismatches },
							  { "transition", a_value.transitionFailures },
							  { "outOfMemory", a_value.outOfMemoryFailures },
							  { "deviceLost", a_value.deviceLostFailures },
							  { "dlssLifecycle", a_value.dlssLifecycleFailures },
							  { "fsrLifecycle", a_value.fsrLifecycleFailures },
							  { "memoryTrim", a_value.memoryTrimFailures },
							  { "retirementFence", a_value.retirementFenceFailures },
						  } },
			{ "counterScopes", {
								   { "fidelity", {
													 { "transitionEpoch", a_value.fidelityTransitionEpoch },
													 { "contractGeneration", a_value.fidelityContractGeneration },
												 } },
							   } },
			{ "dlssTrace", {
							   { "active", a_value.dlssTraceActive },
							   { "sessionID", a_value.dlssTraceSessionID },
							   { "records", a_value.dlssTraceRecords },
							   { "droppedRecords", a_value.dlssTraceDroppedRecords },
							   { "duplicatedConstantsFailures", a_value.dlssTraceConstantsFailures },
							   { "evaluateFailures", a_value.dlssTraceEvaluateFailures },
						   } },
		};
	}

	QualificationDiagnostics QualificationDiagnosticsDelta(
		const QualificationDiagnostics& a_current,
		const QualificationDiagnostics& a_baseline)
	{
		QualificationDiagnostics output;
#	define QUALIFICATION_DELTA(field) output.field = CounterDelta(a_current.field, a_baseline.field)
		QUALIFICATION_DELTA(stressNextSequence);
		QUALIFICATION_DELTA(stressRetryEvents);
		QUALIFICATION_DELTA(stressFailureEvents);
		QUALIFICATION_DELTA(stressOverwrittenEvents);
		QUALIFICATION_DELTA(stressCoalescedEvents);
		QUALIFICATION_DELTA(vendorEvaluatedEyeObservations);
		QUALIFICATION_DELTA(presentationStretchEyeObservations);
		QUALIFICATION_DELTA(vendorFailureStretchEyeObservations);
		QUALIFICATION_DELTA(boundsMismatchFallbackEyeObservations);
		QUALIFICATION_DELTA(presentationStretchEpisodes);
		QUALIFICATION_DELTA(presentationStretchCompletedEpisodes);
		QUALIFICATION_DELTA(presentationStretchTimedCompletedEpisodes);
		QUALIFICATION_DELTA(presentationStretchCompletedFrames);
		QUALIFICATION_DELTA(presentationStretchCompletedQpcTicks);
		output.fidelityMismatches = QualificationPolicy::GenerationCounterDelta(
			a_current.fidelityMismatches,
			a_baseline.fidelityMismatches,
			a_current.fidelityTransitionEpoch,
			a_current.fidelityContractGeneration,
			a_baseline.fidelityTransitionEpoch,
			a_baseline.fidelityContractGeneration);
		QUALIFICATION_DELTA(transitionFailures);
		QUALIFICATION_DELTA(outOfMemoryFailures);
		QUALIFICATION_DELTA(deviceLostFailures);
		QUALIFICATION_DELTA(dlssLifecycleFailures);
		QUALIFICATION_DELTA(fsrLifecycleFailures);
		QUALIFICATION_DELTA(memoryTrimFailures);
		QUALIFICATION_DELTA(retirementFenceFailures);
		QUALIFICATION_DELTA(dlssTraceRecords);
		QUALIFICATION_DELTA(dlssTraceDroppedRecords);
		QUALIFICATION_DELTA(dlssTraceConstantsFailures);
		QUALIFICATION_DELTA(dlssTraceEvaluateFailures);
#	undef QUALIFICATION_DELTA
		output.dlssTraceActive = a_current.dlssTraceActive;
		output.dlssTraceSessionID = a_current.dlssTraceSessionID;
		output.fidelityTransitionEpoch = a_current.fidelityTransitionEpoch;
		output.fidelityContractGeneration = a_current.fidelityContractGeneration;
		output.presentationStretchEpisodeActive =
			a_current.presentationStretchEpisodeActive;
		output.presentationStretchActiveFrames =
			a_current.presentationStretchActiveFrames;
		output.presentationStretchActiveQpcTicks =
			a_current.presentationStretchActiveQpcTicks;
		output.presentationStretchActiveQpcTimingAvailable =
			a_current.presentationStretchActiveQpcTimingAvailable;
		output.maximumPresentationStretchFrames =
			a_current.maximumPresentationStretchFrames;
		output.maximumPresentationStretchQpcTicks =
			a_current.maximumPresentationStretchQpcTicks;
		output.presentationStretchQpcFrequency =
			a_current.presentationStretchQpcFrequency;
		return output;
	}

	json QualificationDiagnosticsDeltaJson(
		const QualificationDiagnostics& a_current,
		const QualificationDiagnostics& a_baseline)
	{
		auto output = QualificationDiagnosticsJson(
			QualificationDiagnosticsDelta(a_current, a_baseline));
		output["presentation"].erase("maximumStretchFrames");
		output["presentation"].erase("maximumStretchQpcTicks");
		output["presentation"].erase("stretchEpisodeActive");
		output["presentation"].erase("stretchActiveFrames");
		output["presentation"].erase("stretchActiveQpcTicks");
		output["presentation"].erase("stretchActiveQpcTimingAvailable");
		output["presentation"].erase("stretchQpcFrequency");
		output["presentation"]["maximumStretchFramesBaseline"] =
			a_baseline.maximumPresentationStretchFrames;
		output["presentation"]["maximumStretchFramesCurrent"] =
			a_current.maximumPresentationStretchFrames;
		output["presentation"]["maximumStretchQpcTicksBaseline"] =
			a_baseline.maximumPresentationStretchQpcTicks;
		output["presentation"]["maximumStretchQpcTicksCurrent"] =
			a_current.maximumPresentationStretchQpcTicks;
		output["presentation"]["activeBaseline"] = {
			{ "active", a_baseline.presentationStretchEpisodeActive },
			{ "frames", a_baseline.presentationStretchActiveFrames },
			{ "qpcTicks", a_baseline.presentationStretchActiveQpcTicks },
			{ "qpcTimingAvailable", a_baseline.presentationStretchActiveQpcTimingAvailable },
		};
		output["presentation"]["activeCurrent"] = {
			{ "active", a_current.presentationStretchEpisodeActive },
			{ "frames", a_current.presentationStretchActiveFrames },
			{ "qpcTicks", a_current.presentationStretchActiveQpcTicks },
			{ "qpcTimingAvailable", a_current.presentationStretchActiveQpcTimingAvailable },
		};
		output["presentation"]["qpcFrequencyBaseline"] =
			a_baseline.presentationStretchQpcFrequency;
		output["presentation"]["qpcFrequencyCurrent"] =
			a_current.presentationStretchQpcFrequency;
		return output;
	}

	json QualificationBaselineJson(const QualificationBaseline& a_baseline)
	{
		return {
			{ "timing", {
							{ "clock", "query_performance_counter" },
							{ "beginTick", a_baseline.beginTick },
							{ "tickFrequency", a_baseline.tickFrequency },
						} },
			{ "frame", a_baseline.beginFrame },
			{ "sourceCell", a_baseline.sourceCellFormID },
			{ "sourceCellEditorId", a_baseline.sourceCellEditorID },
			{ "stressSessionId", a_baseline.stressSessionID },
			{ "apiStateRevision", a_baseline.apiStateRevision },
			{ "controllerRevision", a_baseline.controllerRevision },
			{ "profiles", {
							  { "api", APISnapshotJson(a_baseline.apiSnapshot) },
							  { "appliedPhysical", ProfileJson(a_baseline.applied) },
							  { "stablePhysical", ProfileJson(a_baseline.stable) },
						  } },
			{ "foveationSettings", QualificationFoveationTargetJson(a_baseline.foveationSettings) },
			{ "diagnostics", QualificationDiagnosticsJson(a_baseline.diagnostics) },
		};
	}

	json QualificationFirstObservationJson(
		const QualificationPolicy::FirstObservation& a_observation)
	{
		return {
			{ "observed", a_observation.Observed() },
			{ "tick", a_observation.Observed() ?
						  json(a_observation.tick) :
						  json(nullptr) },
			{ "frame", a_observation.Observed() ?
						   json(a_observation.frame) :
						   json(nullptr) },
		};
	}

	json QualificationStateJson()
	{
		auto& store = GetQualificationStore();
		std::lock_guard lock(store.mutex);
		json output{
			{ "active", store.active.has_value() },
			{ "lastEvidence", store.lastEvidence },
		};
		if (store.active) {
			output["transitionId"] = store.active->transitionID;
			output["ownerId"] = store.active->ownerID;
			output["milestone"] = QualificationPolicy::GetMilestoneName(
				store.active->milestone);
			output["phase"] = store.active->ready ?
			                      (store.active->waitInProgress ? "waiting" :
																  (store.active->dispatchTick != 0 ? "dispatched" : "armed")) :
			                      "beginning";
			if (store.active->ready) {
				output["baseline"] = QualificationBaselineJson(store.active->baseline);
				output["dispatch"] = {
					{ "marked", store.active->dispatchTick != 0 },
					{ "tick", store.active->dispatchTick != 0 ?
								  json(store.active->dispatchTick) :
								  json(nullptr) },
					{ "frame", store.active->dispatchTick != 0 ?
								   json(store.active->dispatchFrame) :
								   json(nullptr) },
				};
				output["milestones"] = {
					{ "presentationStable", QualificationFirstObservationJson(
												store.active->presentationStable) },
					{ "cleanupDrained", QualificationFirstObservationJson(
											store.active->cleanupDrained) },
					{ "strictSatisfied", QualificationFirstObservationJson(
											 store.active->strictSatisfied) },
				};
				output["replacementTimeline"] = {
					{ "dispatch", store.active->dispatchPresentationEvidence },
					{ "lastPreMutation", store.active->lastPreMutationEvidence },
					{ "blockedPreMutation", store.active->blockedPreMutationEvidence },
					{ "firstPhysicalMutation", store.active->firstPhysicalMutationEvidence },
					{ "firstPostMutation", store.active->firstPostMutationEvidence },
					{ "firstNewGenerationProven",
						store.active->firstNewGenerationProvenEvidence },
					{ "mutationNotRequiredTerminalProof",
						store.active->mutationNotRequiredTerminalProofEvidence },
					{ "mutationExpectation",
						ReplacementTelemetry::GetMutationExpectationName(
							store.active->mutationExpectation) },
					{ "mutationExpectationReason",
						store.active->mutationExpectationReason },
				};
				output["presentationCycleAudit"] =
					PresentationAuditJson(store.active->presentationAudit);
			}
		}
		return output;
	}

	void FinishQualification(
		uint64_t a_transitionID,
		uint64_t a_ownershipToken,
		const json& a_evidence)
	{
		json retainedEvidence = a_evidence;
		auto& store = GetQualificationStore();
		std::lock_guard lock(store.mutex);
		if (!store.active ||
			!QualificationPolicy::OwnsTransitionInstance(
				store.active->transitionID,
				store.active->ownershipToken,
				a_transitionID,
				a_ownershipToken)) {
			return;
		}
		store.lastEvidence = std::move(retainedEvidence);
		store.active.reset();
	}

	void ClearQualificationOwnership(
		uint64_t a_transitionID,
		uint64_t a_ownershipToken) noexcept
	{
		try {
			auto& store = GetQualificationStore();
			std::lock_guard lock(store.mutex);
			if (store.active &&
				QualificationPolicy::OwnsTransitionInstance(
					store.active->transitionID,
					store.active->ownershipToken,
					a_transitionID,
					a_ownershipToken)) {
				store.active.reset();
			}
		} catch (const std::exception& e) {
			logger::error("[VRRenderScale][DevBench] Failed to clear qualification ownership: {}", e.what());
		} catch (...) {
			logger::error("[VRRenderScale][DevBench] Failed to clear qualification ownership");
		}
	}

	void ReleaseQualificationWait(
		uint64_t a_transitionID,
		uint64_t a_ownershipToken) noexcept
	{
		try {
			auto& store = GetQualificationStore();
			std::lock_guard lock(store.mutex);
			if (store.active &&
				QualificationPolicy::OwnsTransitionInstance(
					store.active->transitionID,
					store.active->ownershipToken,
					a_transitionID,
					a_ownershipToken)) {
				store.active->waitInProgress = false;
			}
		} catch (const std::exception& e) {
			logger::error("[VRRenderScale][DevBench] Failed to release qualification waiter: {}", e.what());
		} catch (...) {
			logger::error("[VRRenderScale][DevBench] Failed to release qualification waiter");
		}
	}

	void RecordQualificationMilestones(
		QualificationTransition& a_transition,
		bool a_presentationStable,
		bool a_cleanupDrained,
		bool a_strictSatisfied,
		uint64_t a_tick,
		uint32_t a_frame)
	{
		const auto record = [&](QualificationTransition& a_value) {
			QualificationPolicy::RecordFirstObservation(
				a_presentationStable,
				a_tick,
				a_frame,
				a_value.presentationStable);
			QualificationPolicy::RecordFirstObservation(
				a_cleanupDrained,
				a_tick,
				a_frame,
				a_value.cleanupDrained);
			QualificationPolicy::RecordFirstObservation(
				a_strictSatisfied,
				a_tick,
				a_frame,
				a_value.strictSatisfied);
		};
		record(a_transition);

		auto& store = GetQualificationStore();
		std::lock_guard lock(store.mutex);
		if (store.active &&
			QualificationPolicy::OwnsTransitionInstance(
				store.active->transitionID,
				store.active->ownershipToken,
				a_transition.transitionID,
				a_transition.ownershipToken)) {
			record(*store.active);
		}
	}

	bool HasExactTargetCorrelatedPresentationProof(
		const json& a_evidence,
		const QualificationTransition& a_transition)
	{
		if (!a_transition.expectedTarget)
			return false;
		const auto& target = *a_transition.expectedTarget;
		if (!a_evidence.is_object() ||
			!a_evidence.contains("presentationProof") ||
			!a_evidence["presentationProof"].is_object()) {
			return false;
		}
		const auto& proof = a_evidence["presentationProof"];
		const bool vendorTarget =
			target.method == QualificationPolicy::Method::DLSS ||
			target.method == QualificationPolicy::Method::FSR;
		const auto proofKind =
			proof.value("kind", std::string{}) == "exact_vendor_evaluation" ?
				ReplacementTelemetry::PresentationProofKind::ExactVendorEvaluation :
			proof.value("kind", std::string{}) == "exact_native_presentation" ?
				ReplacementTelemetry::PresentationProofKind::ExactNativePresentation :
				ReplacementTelemetry::PresentationProofKind::None;
		if (!proof.value("proven", false) ||
			!ReplacementTelemetry::IsExactTargetProofKind(
				proofKind, vendorTarget) ||
			proof.value("method", std::string{}) !=
				GetQualificationMethodName(target.method) ||
			OptionalNonNegativeIntegerOrZero(proof, "qualityMode") !=
				target.qualityMode ||
			!proof.contains("renderScaleMode") ||
			!proof["renderScaleMode"].is_boolean() ||
			proof["renderScaleMode"].get<bool>() != target.renderScaleMode) {
			return false;
		}

		const uint64_t requestID =
			OptionalNonNegativeIntegerOrZero(proof, "requestId");
		const uint64_t transitionEpoch =
			OptionalNonNegativeIntegerOrZero(proof, "transitionEpoch");
		const uint64_t contractGeneration =
			OptionalNonNegativeIntegerOrZero(proof, "contractGeneration");
		const uint64_t publicationGeneration =
			OptionalNonNegativeIntegerOrZero(
				proof, "resourcePublicationGeneration");
		const uint64_t resourceRevision =
			OptionalNonNegativeIntegerOrZero(proof, "resourceRevision");
		const uint64_t deviceIdentity =
			OptionalNonNegativeIntegerOrZero(proof, "deviceIdentity");
		const uint64_t renderWidth =
			OptionalNonNegativeIntegerOrZero(proof, "renderWidth");
		const uint64_t renderHeight =
			OptionalNonNegativeIntegerOrZero(proof, "renderHeight");
		const uint64_t displayWidth =
			OptionalNonNegativeIntegerOrZero(proof, "displayWidth");
		const uint64_t displayHeight =
			OptionalNonNegativeIntegerOrZero(proof, "displayHeight");
		if (requestID == 0 ||
			requestID != a_transition.expectedReplacementRequestID ||
			transitionEpoch == 0 ||
			transitionEpoch != a_transition.expectedReplacementTransitionEpoch ||
			!ReplacementTelemetry::MatchesTargetContractGeneration(
				target.renderScaleMode,
				static_cast<uint32_t>(contractGeneration),
				a_transition.expectedReplacementContractGeneration) ||
			publicationGeneration == 0 ||
			resourceRevision == 0 || deviceIdentity == 0 ||
			deviceIdentity != a_transition.expectedReplacementDeviceIdentity ||
			renderWidth == 0 || renderHeight == 0 || displayWidth == 0 ||
			displayHeight == 0) {
			return false;
		}
		return target.renderScaleMode ?
		           renderWidth < displayWidth && renderHeight < displayHeight :
		           renderWidth == displayWidth && renderHeight == displayHeight;
	}

	void RecordQualificationReplacementTimeline(
		QualificationTransition& a_transition,
		const json& a_observation)
	{
		if (!a_observation.is_object() ||
			!a_observation.contains("replacementPresentation") ||
			!a_observation["replacementPresentation"].is_object()) {
			return;
		}
		json evidence = a_observation["replacementPresentation"];
		evidence["tick"] = OptionalNonNegativeIntegerOrZero(a_observation, "tick");
		evidence["frame"] = OptionalNonNegativeIntegerOrZero(a_observation, "frame");
		const bool mutationStarted =
			evidence.value("physicalMutationStarted", false);
		const bool hasReplacement =
			OptionalNonNegativeIntegerOrZero(evidence, "replacementRequestId") != 0 &&
			OptionalNonNegativeIntegerOrZero(evidence, "replacementTransitionEpoch") != 0;

		const auto record = [&](QualificationTransition& a_value) {
			const uint64_t replacementRequestID =
				OptionalNonNegativeIntegerOrZero(
					evidence, "replacementRequestId");
			const uint64_t replacementTransitionEpoch =
				OptionalNonNegativeIntegerOrZero(
					evidence, "replacementTransitionEpoch");
			const uint32_t replacementContractGeneration =
				static_cast<uint32_t>(OptionalNonNegativeIntegerOrZero(
					evidence, "replacementContractGeneration"));
			const uintptr_t replacementDeviceIdentity =
				static_cast<uintptr_t>(OptionalNonNegativeIntegerOrZero(
					evidence, "replacementDeviceIdentity"));
			if (a_value.expectedReplacementRequestID == 0 &&
				replacementRequestID != 0 && replacementTransitionEpoch != 0 &&
				replacementDeviceIdentity != 0) {
				a_value.expectedReplacementRequestID = replacementRequestID;
				a_value.expectedReplacementTransitionEpoch =
					replacementTransitionEpoch;
				a_value.expectedReplacementContractGeneration =
					replacementContractGeneration;
				a_value.expectedReplacementDeviceIdentity =
					replacementDeviceIdentity;
			} else if (a_value.expectedReplacementRequestID ==
						   replacementRequestID &&
					   a_value.expectedReplacementTransitionEpoch ==
						   replacementTransitionEpoch &&
					   a_value.expectedReplacementDeviceIdentity ==
						   replacementDeviceIdentity &&
					   a_value.expectedReplacementContractGeneration == 0 &&
					   replacementContractGeneration != 0) {
				a_value.expectedReplacementContractGeneration =
					replacementContractGeneration;
			}
			const bool firstMutationRecorded =
				!a_value.firstPhysicalMutationEvidence.is_null();
			if (ReplacementTelemetry::ShouldUpdateLastPreMutation(
					hasReplacement,
					mutationStarted,
					firstMutationRecorded)) {
				a_value.lastPreMutationEvidence = evidence;
				if (evidence.value("replacementAdmissionBlocked", false) &&
					a_value.blockedPreMutationEvidence.is_null()) {
					a_value.blockedPreMutationEvidence = evidence;
				}
			}
			if (!a_value.firstPhysicalMutationEvidence.is_null() &&
				a_value.firstPostMutationEvidence.is_null() &&
				mutationStarted &&
				OptionalNonNegativeIntegerOrZero(evidence, "tick") >=
					OptionalNonNegativeIntegerOrZero(
						a_value.firstPhysicalMutationEvidence, "tick") &&
				OptionalNonNegativeIntegerOrZero(evidence, "frame") >=
					OptionalNonNegativeIntegerOrZero(
						a_value.firstPhysicalMutationEvidence, "frame")) {
				a_value.firstPostMutationEvidence = evidence;
			}
			if (evidence.contains("mutationExpectation") &&
				evidence["mutationExpectation"].is_string()) {
				const auto expectation =
					evidence["mutationExpectation"].get<std::string>();
				auto observedExpectation =
					ReplacementTelemetry::MutationExpectation::Unknown;
				if (expectation == "required") {
					observedExpectation =
						ReplacementTelemetry::MutationExpectation::Required;
				} else if (expectation == "not_required") {
					observedExpectation =
						ReplacementTelemetry::MutationExpectation::NotRequired;
				}
				if (observedExpectation !=
						ReplacementTelemetry::MutationExpectation::Unknown &&
					evidence.contains("mutationExpectationReason") &&
					evidence["mutationExpectationReason"].is_string()) {
					MergeQualificationMutationExpectation(
						a_value,
						observedExpectation,
						evidence["mutationExpectationReason"].get<std::string>());
				}
			}
			const auto proof = evidence.find("presentationProof");
			const auto dispatchProof =
				a_value.dispatchPresentationEvidence.is_object() ?
					a_value.dispatchPresentationEvidence.find("presentationProof") :
					a_value.dispatchPresentationEvidence.end();
			const auto proofValueChanged = [&](const char* a_name) {
				if (proof == evidence.end() || !proof->is_object() ||
					dispatchProof == a_value.dispatchPresentationEvidence.end() ||
					!dispatchProof->is_object()) {
					return false;
				}
				const uint64_t before =
					OptionalNonNegativeIntegerOrZero(*dispatchProof, a_name);
				const uint64_t after =
					OptionalNonNegativeIntegerOrZero(*proof, a_name);
				return before != 0 && after != 0 && before != after;
			};
			const bool dimensionsReplaced =
				proofValueChanged("renderWidth") ||
				proofValueChanged("renderHeight") ||
				proofValueChanged("displayWidth") ||
				proofValueChanged("displayHeight");
			const bool publicationReplaced =
				proofValueChanged("resourcePublicationGeneration");
			if (dimensionsReplaced || publicationReplaced) {
				MergeQualificationMutationExpectation(
					a_value,
					ReplacementTelemetry::MutationExpectation::Required,
					dimensionsReplaced ? "physical_dimensions_replaced" :
										 "publication_generation_replaced");
			}
			if (a_value.mutationExpectation ==
					ReplacementTelemetry::MutationExpectation::NotRequired &&
				a_value.expectedTarget &&
				a_value.mutationNotRequiredTerminalProofEvidence.is_null() &&
				HasExactTargetCorrelatedPresentationProof(
					evidence, a_value)) {
				a_value.mutationNotRequiredTerminalProofEvidence = evidence;
				a_value.mutationNotRequiredTerminalProofEvidence["stressSessionId"] =
					a_value.baseline.stressSessionID;
				a_value.mutationNotRequiredTerminalProofEvidence
					["qualificationTransitionId"] = a_value.transitionID;
				a_value.mutationNotRequiredTerminalProofEvidence["ownershipToken"] =
					a_value.ownershipToken;
			}
		};
		record(a_transition);

		auto& store = GetQualificationStore();
		std::lock_guard lock(store.mutex);
		if (store.active &&
			QualificationPolicy::OwnsTransitionInstance(
				store.active->transitionID,
				store.active->ownershipToken,
				a_transition.transitionID,
				a_transition.ownershipToken)) {
			record(*store.active);
		}
	}

	void TryRecordQualificationReplacementTimeline(
		QualificationTransition& a_transition,
		const json& a_observation,
		bool& a_failureReported) noexcept
	{
		try {
			RecordQualificationReplacementTimeline(a_transition, a_observation);
		} catch (const std::exception& e) {
			if (!a_failureReported) {
				logger::error(
					"[VRRenderScale][DevBench] Replacement timeline observation was incomplete: {}",
					e.what());
				a_failureReported = true;
			}
		} catch (...) {
			if (!a_failureReported) {
				logger::error(
					"[VRRenderScale][DevBench] Replacement timeline observation was incomplete");
				a_failureReported = true;
			}
		}
	}

	void ImportQualificationReplacementTimeline(
		QualificationTransition& a_transition)
	{
		auto& store = GetQualificationStore();
		std::lock_guard lock(store.mutex);
		if (!store.active ||
			!QualificationPolicy::OwnsTransitionInstance(
				store.active->transitionID,
				store.active->ownershipToken,
				a_transition.transitionID,
				a_transition.ownershipToken)) {
			return;
		}
		a_transition.lastPreMutationEvidence =
			store.active->lastPreMutationEvidence;
		a_transition.blockedPreMutationEvidence =
			store.active->blockedPreMutationEvidence;
		a_transition.firstPhysicalMutationEvidence =
			store.active->firstPhysicalMutationEvidence;
		a_transition.firstPostMutationEvidence =
			store.active->firstPostMutationEvidence;
		a_transition.firstNewGenerationProvenEvidence =
			store.active->firstNewGenerationProvenEvidence;
		a_transition.mutationNotRequiredTerminalProofEvidence =
			store.active->mutationNotRequiredTerminalProofEvidence;
		a_transition.mutationExpectation =
			store.active->mutationExpectation;
		a_transition.mutationExpectationReason =
			store.active->mutationExpectationReason;
	}

	json QualificationFailureReasonsJson(uint64_t a_failures)
	{
		struct NamedReason
		{
			QualificationPolicy::FailureReason reason;
			const char* code;
			const char* category;
		};
		static constexpr std::array reasons{
			NamedReason{ QualificationPolicy::kFailureStressSession, "stress_session_changed", "ownership" },
			NamedReason{ QualificationPolicy::kFailureExactCell, "expected_cell_not_current", "destination" },
			NamedReason{ QualificationPolicy::kFailureLoadedInWorld, "player_not_loaded_in_world", "destination" },
			NamedReason{ QualificationPolicy::kFailureFreshObservation, "stale_source_observation", "destination" },
			NamedReason{ QualificationPolicy::kFailurePublicSnapshot, "upscaling_service_unavailable", "api" },
			NamedReason{ QualificationPolicy::kFailureProvider, "provider_not_ready", "api" },
			NamedReason{ QualificationPolicy::kFailureProfiles, "profile_mismatch", "profile" },
			NamedReason{ QualificationPolicy::kFailureDimensions, "invalid_dimensions", "physical" },
			NamedReason{ QualificationPolicy::kFailureAPIOperation, "api_operation_active", "api" },
			NamedReason{ QualificationPolicy::kFailureAPIConditions, "api_conditions_blocking", "api" },
			NamedReason{ QualificationPolicy::kFailureController, "controller_not_settled", "controller" },
			NamedReason{ QualificationPolicy::kFailureWorkGate, "vendor_work_gate_active", "controller" },
			NamedReason{ QualificationPolicy::kFailureRelatch, "relatch_pending", "controller" },
			NamedReason{ QualificationPolicy::kFailureRecovery, "recovery_pending", "controller" },
			NamedReason{ QualificationPolicy::kFailureMemoryTrim, "memory_trim_pending", "controller" },
			NamedReason{ QualificationPolicy::kFailureRetirement, "resource_retirement_pending", "controller" },
			NamedReason{ QualificationPolicy::kFailurePhysicalMutation, "physical_mutation_unresolved", "controller" },
			NamedReason{ QualificationPolicy::kFailureTerminal, "terminal_or_device_loss", "controller" },
			NamedReason{ QualificationPolicy::kFailureFoveationSettings, "foveation_settings_mismatch", "settings" },
			NamedReason{ QualificationPolicy::kFailureDiagnosticDelta, "terminal_diagnostic_delta", "diagnostics" },
			NamedReason{ QualificationPolicy::kFailureAPIActiveContract, "api_active_contract_mismatch", "active" },
			NamedReason{ QualificationPolicy::kFailurePhysicalActiveContract, "physical_active_contract_mismatch", "active" },
			NamedReason{ QualificationPolicy::kFailurePresentationPhase, "presentation_phase_not_stable", "active" },
			NamedReason{ QualificationPolicy::kFailureFidelity, "both_eye_fidelity_not_stable", "active" },
			NamedReason{ QualificationPolicy::kFailureVendorPresentation, "vendor_presentation_not_stable", "active" },
			NamedReason{ QualificationPolicy::kFailureLifecycle, "vendor_lifecycle_not_clean", "active" },
			NamedReason{ QualificationPolicy::kFailureFSRDispatch, "fsr_dispatch_not_stable", "active" },
			NamedReason{ QualificationPolicy::kFailureShaderCompilation, "shader_compilation_active", "active" },
			NamedReason{ QualificationPolicy::kFailureAPINativeContract, "api_native_contract_mismatch", "native" },
			NamedReason{ QualificationPolicy::kFailurePhysicalNativeContract, "physical_native_contract_mismatch", "native" },
			NamedReason{ QualificationPolicy::kFailureNativePresentation, "native_presentation_not_stable", "native" },
			NamedReason{ QualificationPolicy::kFailureResourcePublication, "resource_publication_not_current", "physical" },
			NamedReason{ QualificationPolicy::kFailureProviderTerminal, "provider_terminal_failure", "provider" },
		};
		json output = json::array();
		for (const auto& reason : reasons) {
			if ((a_failures & static_cast<uint64_t>(reason.reason)) != 0) {
				output.push_back({
					{ "code", reason.code },
					{ "category", reason.category },
				});
			}
		}
		return output;
	}

	json QualificationTerminalDiagnosticReasonsJson(
		const QualificationPolicy::TerminalDiagnosticDeltas& a_delta)
	{
		json output = json::array();
		const auto add = [&output](std::string_view a_code, uint64_t a_count) {
			if (a_count != 0) {
				output.push_back({
					{ "code", a_code },
					{ "category", "diagnostics" },
					{ "count", a_count },
				});
			}
		};
		add("stress_failure_event", a_delta.stressFailureEvents);
		add("stress_evidence_overwritten", a_delta.stressOverwrittenEvents);
		add("vendor_failure_stretch", a_delta.vendorFailureStretchEyeObservations);
		add("bounds_mismatch_fallback", a_delta.boundsMismatchFallbackEyeObservations);
		add("fidelity_mismatch", a_delta.fidelityMismatches);
		add("transition_failure", a_delta.transitionFailures);
		add("out_of_memory_failure", a_delta.outOfMemoryFailures);
		add("device_lost_failure", a_delta.deviceLostFailures);
		add("vendor_lifecycle_failure", a_delta.relevantLifecycleFailures);
		add("memory_trim_failure", a_delta.memoryTrimFailures);
		add("retirement_fence_failure", a_delta.retirementFenceFailures);
		if (a_delta.monotonicCounterRegression) {
			output.push_back({
				{ "code", "monotonic_diagnostic_counter_regressed" },
				{ "category", "diagnostics" },
			});
		}
		if (a_delta.traceApplicable) {
			if (a_delta.traceSessionLost) {
				output.push_back({
					{ "code", "dlss_trace_session_lost" },
					{ "category", "diagnostics" },
				});
			}
			add("dlss_trace_records_dropped", a_delta.traceDroppedRecords);
			add("dlss_trace_constants_failure", a_delta.traceConstantsFailures);
			add("dlss_trace_evaluate_failure", a_delta.traceEvaluateFailures);
		}
		return output;
	}

	bool ResourceKeysAgree(
		const Upscaling::VRRenderScaleResourceKey& a_left,
		const Upscaling::VRRenderScaleResourceKey& a_right)
	{
		return a_left.valid == a_right.valid &&
		       a_left.active == a_right.active &&
		       a_left.method == a_right.method &&
		       a_left.backend == a_right.backend &&
		       a_left.qualityMode == a_right.qualityMode &&
		       (a_left.method != Upscaling::UpscaleMethod::kDLSS ||
				   a_left.dlssPreset == a_right.dlssPreset) &&
		       a_left.displayEyeWidth == a_right.displayEyeWidth &&
		       a_left.displayEyeHeight == a_right.displayEyeHeight &&
		       a_left.renderEyeWidth == a_right.renderEyeWidth &&
		       a_left.renderEyeHeight == a_right.renderEyeHeight &&
		       a_left.contextCount == a_right.contextCount &&
		       a_left.foveatedVendorDispatch == a_right.foveatedVendorDispatch &&
		       a_left.peripheryTAA == a_right.peripheryTAA;
	}

	bool PhysicalProfilesAgree(
		const Upscaling::VRRenderScaleProfileSnapshot& a_left,
		const Upscaling::VRRenderScaleProfileSnapshot& a_right)
	{
		return QualificationPolicy::ProfilesAgree(
				   QualificationProfile(a_left), QualificationProfile(a_right)) &&
		       a_left.active == a_right.active &&
		       a_left.displayEyeWidth == a_right.displayEyeWidth &&
		       a_left.displayEyeHeight == a_right.displayEyeHeight &&
		       a_left.renderEyeWidth == a_right.renderEyeWidth &&
		       a_left.renderEyeHeight == a_right.renderEyeHeight &&
		       ResourceKeysAgree(a_left.resources, a_right.resources);
	}

	QualificationPolicy::PhysicalBackend ToQualificationPhysicalBackend(
		Upscaling::VRRenderScaleBackendKind a_backend)
	{
		switch (a_backend) {
		case Upscaling::VRRenderScaleBackendKind::DLSS:
			return QualificationPolicy::PhysicalBackend::DLSS;
		case Upscaling::VRRenderScaleBackendKind::FSRHost:
			return QualificationPolicy::PhysicalBackend::FSRHost;
		case Upscaling::VRRenderScaleBackendKind::FSRRuntime:
			return QualificationPolicy::PhysicalBackend::FSRRuntime;
		case Upscaling::VRRenderScaleBackendKind::FSR4Runtime:
			return QualificationPolicy::PhysicalBackend::FSR4Runtime;
		default:
			return QualificationPolicy::PhysicalBackend::None;
		}
	}

	bool PhysicalProfileMatchesTarget(
		const Upscaling::VRRenderScaleProfileSnapshot& a_profile,
		const QualificationTarget& a_target,
		const CSX::UpscalingAPI::Snapshot001& a_api,
		bool a_active)
	{
		if (!QualificationPolicy::MatchesTarget(QualificationProfile(a_profile), a_target) ||
			!a_profile.valid || a_profile.active != a_active ||
			a_profile.displayEyeWidth != a_api.displayEyeWidth ||
			a_profile.displayEyeHeight != a_api.displayEyeHeight ||
			a_profile.renderEyeWidth != a_api.renderEyeWidth ||
			a_profile.renderEyeHeight != a_api.renderEyeHeight) {
			return false;
		}
		const auto& resources = a_profile.resources;
		if (!resources.valid || resources.active != a_active ||
			resources.method != a_profile.method ||
			resources.qualityMode != a_profile.qualityMode ||
			resources.displayEyeWidth != a_api.displayEyeWidth ||
			resources.displayEyeHeight != a_api.displayEyeHeight ||
			resources.renderEyeWidth != a_api.renderEyeWidth ||
			resources.renderEyeHeight != a_api.renderEyeHeight ||
			resources.contextCount < 2) {
			return false;
		}
		if (a_target.method == QualificationPolicy::Method::DLSS &&
			a_target.matchDLSSProfile && resources.dlssPreset != a_target.dlssProfile) {
			return false;
		}
		return a_active ?
		           QualificationPolicy::MatchesActivePhysicalBackend(
					   a_target.method,
					   ToQualificationPhysicalBackend(resources.backend)) :
		           resources.backend == Upscaling::VRRenderScaleBackendKind::None;
	}

	bool FoveationSettingsMatch(
		const Upscaling::Settings& a_settings,
		const std::optional<QualificationFoveationTarget>& a_target)
	{
		if (!a_target)
			return true;
		return QualificationFoveationValuesMatch(
			CaptureQualificationFoveationSettings(a_settings), *a_target);
	}

	json ObservedFoveationJson(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleProfileSnapshot& a_stable)
	{
		const auto method = a_upscaling.GetRuntimeUpscaleMethod();
		return {
			{ "settings", {
							  { "foveatedVendorDispatch", a_upscaling.settings.foveatedVendorDispatch },
							  { "foveatedCenterArea", a_upscaling.settings.foveatedCenterArea },
							  { "peripheryTAAEnable", a_upscaling.settings.periphery_taa_enable },
							  { "peripheryTAACenterArea", a_upscaling.settings.periphery_taa_center_area },
							  { "peripheryTAAOuterScale", a_upscaling.settings.periphery_taa_outer_scale },
						  } },
			{ "physical", {
							  { "valid", a_stable.resources.valid },
							  { "foveatedVendorDispatch", a_stable.resources.foveatedVendorDispatch },
							  { "peripheryTAA", a_stable.resources.peripheryTAA },
						  } },
			{ "liveExecution", {
								   { "foveatedVendorDispatch", a_upscaling.IsFoveatedVendorDispatchEnabled(method) },
								   { "peripheryTAA", a_upscaling.IsPeripheryTAAEnabled(method) },
							   } },
			{ "floatTolerance", kQualificationFoveationFloatTolerance },
		};
	}

	bool ActivePhysicalContractStable(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const CSX::UpscalingAPI::Snapshot001& a_api,
		const QualificationTarget& a_target,
		const std::optional<QualificationFoveationTarget>& a_foveation)
	{
		const auto& applied = a_controller.applied;
		const auto& stable = a_controller.stable;
		// Publication is transient; owner keys and stable profiles are durable.
		if (a_controller.state != Upscaling::VRRenderScaleTransitionState::Active ||
			a_controller.physicalOwner.transitionEpoch != a_controller.stable.transitionEpoch ||
			a_controller.physicalOwner.contractGeneration != a_controller.stable.contractGeneration ||
			a_controller.presentationOwner.transitionEpoch != a_controller.stable.transitionEpoch ||
			a_controller.presentationOwner.contractGeneration != a_controller.stable.contractGeneration ||
			!PhysicalProfileMatchesTarget(applied, a_target, a_api, true) ||
			!PhysicalProfileMatchesTarget(stable, a_target, a_api, true) ||
			!PhysicalProfilesAgree(applied, stable) ||
			(a_target.renderScaleMode ?
					(a_api.renderEyeWidth >= a_api.displayEyeWidth ||
						a_api.renderEyeHeight >= a_api.displayEyeHeight) :
					(a_api.renderEyeWidth != a_api.displayEyeWidth ||
						a_api.renderEyeHeight != a_api.displayEyeHeight))) {
			return false;
		}
		if (a_foveation &&
			(a_upscaling.IsFoveatedVendorDispatchEnabled(stable.method) !=
					a_foveation->foveatedVendorDispatch ||
				a_upscaling.IsPeripheryTAAEnabled(stable.method) !=
					a_foveation->peripheryTAAEnable)) {
			return false;
		}
		return true;
	}

	bool NativePhysicalContractStable(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const CSX::UpscalingAPI::Snapshot001& a_api,
		const QualificationTarget& a_target,
		const std::optional<QualificationFoveationTarget>& a_foveation)
	{
		const bool nativePipelineTarget =
			a_target.method == QualificationPolicy::Method::None ||
			a_target.method == QualificationPolicy::Method::TAA;
		if (nativePipelineTarget) {
			const bool statesAgree =
				(a_api.transitionState == CSX::UpscalingAPI::TransitionState::kIdle &&
					a_controller.state == Upscaling::VRRenderScaleTransitionState::Idle) ||
				(a_api.transitionState == CSX::UpscalingAPI::TransitionState::kActive &&
					a_controller.state == Upscaling::VRRenderScaleTransitionState::Active);
			const auto inactive = [](const Upscaling::VRRenderScaleProfileSnapshot& a_profile) {
				return !a_profile.active &&
				       (!a_profile.resources.valid ||
						   (!a_profile.resources.active &&
							   a_profile.resources.backend ==
								   Upscaling::VRRenderScaleBackendKind::None)) &&
				       !a_profile.resources.foveatedVendorDispatch &&
				       !a_profile.resources.peripheryTAA;
			};
			return statesAgree && inactive(a_controller.applied) &&
			       inactive(a_controller.stable) &&
			       a_api.renderEyeWidth == a_api.displayEyeWidth &&
			       a_api.renderEyeHeight == a_api.displayEyeHeight;
		}
		if (a_controller.state != Upscaling::VRRenderScaleTransitionState::Idle &&
			a_controller.state != Upscaling::VRRenderScaleTransitionState::Active) {
			return false;
		}
		const bool vendorTarget = QualificationPolicy::UsesVendorEvaluation(a_target);
		if (vendorTarget &&
			a_upscaling.GetRuntimeUpscaleMethod() != a_controller.stable.method) {
			return false;
		}
		if (vendorTarget && a_foveation &&
			(a_upscaling.IsFoveatedVendorDispatchEnabled(a_controller.stable.method) !=
					a_foveation->foveatedVendorDispatch ||
				a_upscaling.IsPeripheryTAAEnabled(a_controller.stable.method) !=
					a_foveation->peripheryTAAEnable)) {
			return false;
		}
		return PhysicalProfileMatchesTarget(a_controller.applied, a_target, a_api, false) &&
		       PhysicalProfileMatchesTarget(a_controller.stable, a_target, a_api, false) &&
		       PhysicalProfilesAgree(a_controller.applied, a_controller.stable) &&
		       !a_controller.applied.resources.foveatedVendorDispatch &&
		       !a_controller.applied.resources.peripheryTAA &&
		       !a_controller.stable.resources.foveatedVendorDispatch &&
		       !a_controller.stable.resources.peripheryTAA &&
		       a_api.renderEyeWidth == a_api.displayEyeWidth &&
		       a_api.renderEyeHeight == a_api.displayEyeHeight;
	}

	bool ActiveFidelityStable(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		uint32_t a_beginFrame)
	{
		const auto& stable = a_controller.stable;
		const auto& fidelity = a_controller.fidelity;
		if (!fidelity.active || !fidelity.bothEyesValid ||
			(fidelity.evaluationEyeMask & 0x3u) != 0x3u ||
			(fidelity.invariantEyeMask & 0x3u) != 0x3u ||
			fidelity.lastMismatchMask != 0 ||
			fidelity.method != stable.method ||
			fidelity.backend != stable.resources.backend ||
			fidelity.transitionEpoch != stable.transitionEpoch ||
			fidelity.contractGeneration != stable.contractGeneration) {
			return false;
		}
		const auto& left = fidelity.eyes[0];
		const auto& right = fidelity.eyes[1];
		return left.evaluated && left.valid && right.evaluated && right.valid &&
		       left.frame == right.frame &&
		       QualificationPolicy::FrameAdvanced(a_beginFrame, left.frame) &&
		       left.generation == stable.contractGeneration &&
		       right.generation == stable.contractGeneration &&
		       left.inputWidth == stable.renderEyeWidth &&
		       right.inputWidth == stable.renderEyeWidth &&
		       left.inputHeight == stable.renderEyeHeight &&
		       right.inputHeight == stable.renderEyeHeight &&
		       left.outputWidth == stable.displayEyeWidth &&
		       right.outputWidth == stable.displayEyeWidth &&
		       left.outputHeight == stable.displayEyeHeight &&
		       right.outputHeight == stable.displayEyeHeight;
	}

	bool PresentationEyesStable(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		Upscaling::VRRenderScalePresentationPath a_path,
		uint32_t a_beginFrame)
	{
		const auto& stable = a_controller.stable;
		const auto& presentation = a_controller.presentation;
		const auto& left = presentation.eyes[0];
		const auto& right = presentation.eyes[1];
		const bool vendorPresentation =
			a_path == Upscaling::VRRenderScalePresentationPath::VendorEvaluated;
		const bool common =
			left.valid && right.valid && left.path == a_path && right.path == a_path &&
			QualificationPolicy::HasCoherentPresentationFrames(
				vendorPresentation,
				a_beginFrame,
				left.frame,
				right.frame,
				left.compositorCycleToken,
				right.compositorCycleToken,
				presentation.lastBothEyesVendorFrame,
				presentation.lastBothEyesVendorCycle) &&
			left.transitionEpoch == stable.transitionEpoch &&
			right.transitionEpoch == stable.transitionEpoch &&
			left.contractGeneration == stable.contractGeneration &&
			right.contractGeneration == stable.contractGeneration &&
			left.method == stable.method && right.method == stable.method &&
			!left.loadingOrMenuContext && !right.loadingOrMenuContext &&
			!left.transitionCooldown && !right.transitionCooldown;
		if (!common)
			return false;
		if (!QualificationPolicy::HasRequiredPresentationHistory(
				vendorPresentation,
				left.consecutiveFrames,
				right.consecutiveFrames,
				presentation.consecutiveBothEyesVendorFrames)) {
			return false;
		}
		if (vendorPresentation) {
			if (left.inputWidth != stable.renderEyeWidth ||
				right.inputWidth != stable.renderEyeWidth ||
				left.inputHeight != stable.renderEyeHeight ||
				right.inputHeight != stable.renderEyeHeight ||
				left.expectedInputWidth != stable.renderEyeWidth ||
				right.expectedInputWidth != stable.renderEyeWidth ||
				left.expectedInputHeight != stable.renderEyeHeight ||
				right.expectedInputHeight != stable.renderEyeHeight ||
				left.outputWidth != stable.displayEyeWidth ||
				right.outputWidth != stable.displayEyeWidth ||
				left.outputHeight != stable.displayEyeHeight ||
				right.outputHeight != stable.displayEyeHeight) {
				return false;
			}
		} else if (left.inputWidth != stable.displayEyeWidth ||
				   right.inputWidth != stable.displayEyeWidth ||
				   left.inputHeight != stable.displayEyeHeight ||
				   right.inputHeight != stable.displayEyeHeight ||
				   left.expectedInputWidth != stable.displayEyeWidth ||
				   right.expectedInputWidth != stable.displayEyeWidth ||
				   left.expectedInputHeight != stable.displayEyeHeight ||
				   right.expectedInputHeight != stable.displayEyeHeight ||
				   left.outputWidth != stable.displayEyeWidth ||
				   right.outputWidth != stable.displayEyeWidth ||
				   left.outputHeight != stable.displayEyeHeight ||
				   right.outputHeight != stable.displayEyeHeight) {
			return false;
		}
		return true;
	}

	QualificationPolicy::NativeVendorEyeEvidence BuildNativeVendorEyeEvidence(
		const Upscaling::VRRenderScalePresentationEyeSnapshot& a_eye)
	{
		return {
			.valid = a_eye.valid &&
			         a_eye.path ==
			             Upscaling::VRRenderScalePresentationPath::NativeOriginal,
			.presentationFrame = a_eye.frame,
			.dispatchFrame = a_eye.vendorDispatchFrame,
			.backend = ToQualificationPhysicalBackend(a_eye.vendorBackend),
			.dispatchSerial = a_eye.vendorDispatchSerial,
			.runtimeFallback = a_eye.vendorRuntimeFallback,
		};
	}

	bool NativeVendorPresentationStable(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const QualificationTarget& a_target,
		uint32_t a_beginFrame)
	{
		return QualificationPolicy::HasCoherentNativeVendorEvaluation(
			a_target,
			a_beginFrame,
			BuildNativeVendorEyeEvidence(a_controller.presentation.eyes[0]),
			BuildNativeVendorEyeEvidence(a_controller.presentation.eyes[1]));
	}

	json NativeVendorExecutionJson(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const QualificationTarget* a_target,
		uint32_t a_beginFrame)
	{
		const auto& left = a_controller.presentation.eyes[0];
		const auto& right = a_controller.presentation.eyes[1];
		const bool required = a_target &&
		                      QualificationPolicy::UsesNativeVendorEvaluation(
								  *a_target);
		const bool coherent = required && NativeVendorPresentationStable(
											  a_controller,
											  *a_target,
											  a_beginFrame);
		const bool backendConverged =
			left.vendorBackend != Upscaling::VRRenderScaleBackendKind::None &&
			left.vendorBackend == right.vendorBackend;
		const char* actualBackend = backendConverged ?
		                                GetBackendName(left.vendorBackend) :
		                            left.vendorBackend != right.vendorBackend ?
		                                "mixed" :
		                                "none";
		const auto eyeJson = [](const Upscaling::VRRenderScalePresentationEyeSnapshot& a_eye) {
			return json{
				{ "valid", a_eye.valid },
				{ "presentationFrame", a_eye.frame },
				{ "dispatchFrame", a_eye.vendorDispatchFrame },
				{ "backend", GetBackendName(a_eye.vendorBackend) },
				{ "dispatchSerial", a_eye.vendorDispatchSerial },
				{ "runtimeFallback", a_eye.vendorRuntimeFallback },
			};
		};
		return {
			{ "required", required },
			{ "sameFrameBothEyesValid", coherent },
			{ "actualBackend", actualBackend },
			{ "actualRuntimeFallbackObserved",
				left.vendorRuntimeFallback || right.vendorRuntimeFallback },
			{ "dispatchFrame", coherent ? left.vendorDispatchFrame : 0u },
			{ "left", eyeJson(left) },
			{ "right", eyeJson(right) },
		};
	}

	bool LifecycleStable(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const QualificationTarget& a_target)
	{
		const auto& stable = a_controller.stable;
		const auto& lifecycle = a_target.method == QualificationPolicy::Method::DLSS ?
		                            a_controller.dlssLifecycle :
		                            a_controller.fsrLifecycle;
		return lifecycle.phase == Upscaling::VRVendorRuntimeLifecyclePhase::Ready &&
		       lifecycle.resourcesPresent && lifecycle.readyForContract &&
		       lifecycle.method == stable.method &&
		       lifecycle.backend == stable.resources.backend &&
		       lifecycle.transitionEpoch == stable.transitionEpoch &&
		       lifecycle.requestedGeneration == stable.contractGeneration &&
		       lifecycle.runtimeGeneration == stable.contractGeneration;
	}

	bool FSRDispatchStable(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller)
	{
		const auto& left = a_controller.fidelity.eyes[0];
		const auto& right = a_controller.fidelity.eyes[1];
		return left.fsrDispatchPathValid && right.fsrDispatchPathValid &&
		       left.fsrDispatchSerial != 0 && right.fsrDispatchSerial != 0 &&
		       left.fsrDispatchSerial != right.fsrDispatchSerial &&
		       left.frame == right.frame &&
		       left.fsrDispatchBackend == a_controller.stable.resources.backend &&
		       right.fsrDispatchBackend == a_controller.stable.resources.backend &&
		       !left.fsrRuntimeFallback && !right.fsrRuntimeFallback;
	}

	bool APIProfileStateChanged(
		const CSX::UpscalingAPI::Snapshot001& a_current,
		const CSX::UpscalingAPI::Snapshot001& a_baseline)
	{
		using namespace CSX::UpscalingAPI;
		constexpr uint32_t relevantPresence =
			kProfileRequested | kProfileApplying | kProfileEffective | kProfileStable;
		if ((a_current.profilePresence & relevantPresence) !=
			(a_baseline.profilePresence & relevantPresence)) {
			return true;
		}
		const auto changed = [](const Profile001& a_left, const Profile001& a_right) {
			return !QualificationPolicy::ProfilesAgree(
				QualificationProfile(a_left, true), QualificationProfile(a_right, true));
		};
		return changed(a_current.requested, a_baseline.requested) ||
		       changed(a_current.applying, a_baseline.applying) ||
		       changed(a_current.effective, a_baseline.effective) ||
		       changed(a_current.stable, a_baseline.stable);
	}

	json QualificationCleanupDebtJson(
		const Upscaling::VRRenderScaleTransitionSnapshot& a_controller,
		const Upscaling::VRVendorWorkGateSnapshot& a_gate,
		uint64_t a_physicalMutationEpoch,
		uint64_t a_physicalSerializationEpoch,
		bool a_emergencyRecoveryRequested,
		bool a_shaderCompilationActive)
	{
		return {
			{ "controller", {
								{ "state", Upscaling::GetVRRenderScaleTransitionStateName(
											   a_controller.state) },
								{ "targetEpoch", a_controller.targetEpoch },
								{ "stateFrame", a_controller.stateFrame },
							} },
			{ "workGate", VendorWorkGateJson(a_gate) },
			{ "memoryTrim", {
								{ "pending", a_controller.memoryTrim.pending },
								{ "reason", Upscaling::GetVRRenderScaleMemoryTrimReasonName(a_controller.memoryTrim.reason) },
								{ "ownerEpoch", a_controller.memoryTrim.ownerEpoch },
								{ "requestedFrame", a_controller.memoryTrim.requestedFrame },
								{ "fenceFailures", a_controller.memoryTrim.fenceFailures },
							} },
			{ "intermediateRetirement", {
											{ "pendingSets", a_controller.retirement.pendingSets },
											{ "oldestEpoch", a_controller.retirement.oldestEpoch },
											{ "newestEpoch", a_controller.retirement.newestEpoch },
											{ "nextCleanupFrame", a_controller.retirement.nextCleanupFrame },
											{ "fencePending", a_controller.retirement.fencePending },
											{ "capacityBlocked", a_controller.retirement.capacityBlocked },
										} },
			{ "engineTargetRetirement", {
											{ "pending", a_controller.engineTargetRetirement.pending },
											{ "oldestEpoch", a_controller.engineTargetRetirement.oldestEpoch },
											{ "newestEpoch", a_controller.engineTargetRetirement.newestEpoch },
											{ "pendingGenerations", a_controller.engineTargetRetirement.pendingGenerations },
											{ "pendingReleaseCount", a_controller.engineTargetRetirement.pendingReleaseCount },
											{ "fencePending", a_controller.engineTargetRetirement.fencePending },
											{ "capacityBlocked", a_controller.engineTargetRetirement.capacityBlocked },
										} },
			{ "postLoadRecovery", {
									  { "active", a_controller.postLoadRecovery.active },
									  { "recoveryEpoch", a_controller.postLoadRecovery.recoveryEpoch },
									  { "cleanupArmed", a_controller.postLoadRecovery.cleanupArmed },
									  { "cleanupDrained", a_controller.postLoadRecovery.cleanupDrained },
									  { "trimArmed", a_controller.postLoadRecovery.trimArmed },
									  { "trimCompleted", a_controller.postLoadRecovery.trimCompleted },
									  { "timedAttemptInProgress", a_controller.postLoadRecovery.timedAttemptInProgress },
								  } },
			{ "physicalMutation", {
									  { "epoch", a_physicalMutationEpoch },
									  { "serializationEpoch", a_physicalSerializationEpoch },
									  { "emergencyRecoveryRequested", a_emergencyRecoveryRequested },
								  } },
			{ "shaderCompilationActive", a_shaderCompilationActive },
		};
	}

	json CaptureQualificationObservation(
		const QualificationTransition& a_transition,
		const QualificationExpectedCell& a_expectedCell,
		const std::optional<QualificationTarget>& a_expectedTarget,
		const std::optional<QualificationFoveationTarget>& a_foveation)
	{
		using namespace CSX::UpscalingAPI;
		auto& upscaling = globals::features::upscaling;
		const auto controller = upscaling.GetVRRenderScaleTransitionSnapshot();
		const auto session = upscaling.GetVRRenderScaleStressSessionSnapshot();
		const auto gate = upscaling.GetVRVendorWorkGateSnapshot();
		const uint64_t physicalMutationEpoch =
			upscaling.vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire);
		const uint64_t physicalSerializationEpoch =
			upscaling.vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire);
		const bool emergencyRecoveryRequested =
			upscaling.vrRenderScaleEmergencyRecoveryRequested.load(std::memory_order_acquire);
		const uint32_t frame = globals::state ? globals::state->frameCount : 0;
		const uint64_t tick = QueryQualificationTick();
		const auto mutationBoundary = ReadOwnedMutationBoundary(
			a_transition.transitionID,
			a_transition.ownershipToken);
		const auto replacementPresentationEvidence =
			ReplacementPresentationEvidenceJson(
				upscaling,
				controller,
				mutationBoundary,
				physicalMutationEpoch,
				physicalSerializationEpoch,
				tick,
				frame);
		const auto diagnostics =
			CaptureQualificationDiagnostics(upscaling, controller, session);
		const auto delta = QualificationDiagnosticsDelta(
			diagnostics, a_transition.baseline.diagnostics);

		Snapshot001 apiSnapshot{};
		const auto* api = QueryUpscalingService();
		const auto apiStatus = api && api->GetSnapshot ?
		                           api->GetSnapshot(api->context, &apiSnapshot) :
		                           Status::kServiceUnavailable;
		const bool apiAvailable = apiStatus == Status::kSuccess;
		QualificationTarget target = a_expectedTarget.value_or(QualificationTarget{});
		if (!a_expectedTarget && apiAvailable &&
			(apiSnapshot.profilePresence & kProfileStable) != 0) {
			target = QualificationPolicy::ExactObservationTarget(
				QualificationProfile(apiSnapshot.stable, true));
		}
		const bool targetAvailable = QualificationPolicy::IsValidTarget(target);

		const auto* player = RE::PlayerCharacter::GetSingleton();
		const auto* cell = player ? player->GetParentCell() : nullptr;
		const uint32_t currentCellFormID = cell ? cell->GetFormID() : 0;
		const std::string currentCellEditorID = cell ? Util::GetFormEditorID(cell) : "";
		const bool formIDMatches =
			!a_expectedCell.formID || currentCellFormID == *a_expectedCell.formID;
		const bool editorIDMatches = !a_expectedCell.editorID ||
		                             EditorIDsEqual(currentCellEditorID, *a_expectedCell.editorID);
		const bool exactCell = formIDMatches && editorIDMatches;
		const bool destinationDiffersFromSource =
			(a_expectedCell.formID &&
				*a_expectedCell.formID != a_transition.baseline.sourceCellFormID) ||
			(a_expectedCell.editorID &&
				!EditorIDsEqual(*a_expectedCell.editorID,
					a_transition.baseline.sourceCellEditorID));
		const bool profileStateChanged = apiAvailable &&
		                                 APIProfileStateChanged(apiSnapshot, a_transition.baseline.apiSnapshot);

		QualificationPolicy::StabilityFacts facts;
		facts.providerTerminalClear = true;
		facts.stressSession = session.active &&
		                      session.sessionID == a_transition.baseline.stressSessionID;
		facts.exactCell = exactCell;
		facts.loadedInWorld = player && player->Get3D() && cell &&
		                      gate.completedWorldFrame &&
		                      gate.currentPlayerCellFormID == currentCellFormID &&
		                      gate.lastCompletedWorldRenderFrame != 0;
		facts.freshObservation = QualificationPolicy::IsFreshTransition(
									 exactCell,
									 destinationDiffersFromSource,
									 a_transition.dispatchFrame,
									 frame,
									 profileStateChanged) &&
		                         (a_expectedTarget.has_value() || profileStateChanged);
		facts.publicSnapshot = apiAvailable;

		if (apiAvailable) {
			constexpr uint32_t requiredProfiles =
				kProfileRequested | kProfileEffective | kProfileStable;
			const bool profilesPresent =
				(apiSnapshot.profilePresence & requiredProfiles) == requiredProfiles;
			const bool effectiveProfilePresent =
				(apiSnapshot.profilePresence & kProfileEffective) != 0;
			const bool requestedProfilePresent =
				(apiSnapshot.profilePresence & kProfileRequested) != 0;
			const bool stableProfilePresent =
				(apiSnapshot.profilePresence & kProfileStable) != 0;
			const auto requested = QualificationProfile(
				apiSnapshot.requested, requestedProfilePresent);
			const auto effective = QualificationProfile(
				apiSnapshot.effective, effectiveProfilePresent);
			const auto stable = QualificationProfile(
				apiSnapshot.stable, stableProfilePresent);
			facts.providerReady =
				(apiSnapshot.flags & kSnapshotProviderCheckComplete) != 0;
			facts.profilesAgree = targetAvailable && profilesPresent &&
			                      QualificationPolicy::MatchesTarget(requested, target) &&
			                      QualificationPolicy::MatchesTarget(effective, target) &&
			                      QualificationPolicy::MatchesTarget(stable, target) &&
			                      QualificationPolicy::ProfilesAgree(requested, effective) &&
			                      QualificationPolicy::ProfilesAgree(effective, stable);
			facts.dimensionsPositive = apiSnapshot.displayEyeWidth != 0 &&
			                           apiSnapshot.displayEyeHeight != 0 &&
			                           apiSnapshot.renderEyeWidth != 0 &&
			                           apiSnapshot.renderEyeHeight != 0;
			facts.apiOperationClear = apiSnapshot.activeOperationId == 0 &&
			                          (apiSnapshot.flags & kSnapshotTransitionActive) == 0;
			constexpr uint64_t blockingConditions =
				kConditionRaceSexMenu |
				kConditionRaceSexStartupTail |
				kConditionLoadingTransition |
				kConditionRelatchPending |
				kConditionTransitionPending |
				kConditionOpenCompositeUpscaling |
				kConditionFirstWorldFramePending |
				kConditionPostLoadRecovery |
				kConditionProviderCheckPending |
				kConditionProviderUnavailable |
				kConditionRestartRequired |
				kConditionResourceRecovery;
			facts.apiConditionsClear =
				(apiSnapshot.observedConditions & blockingConditions) == kConditionNone &&
				(apiSnapshot.flags & kSnapshotRestartRequired) == 0;
			const bool providerUnavailable = targetAvailable &&
			                                 QualificationPolicy::UsesVendorEvaluation(target) &&
			                                 (apiSnapshot.flags &
												 kSnapshotProviderCheckComplete) != 0 &&
			                                 (apiSnapshot.observedConditions &
												 kConditionProviderUnavailable) != 0;
			facts.providerTerminalClear = !providerUnavailable;

			constexpr uint64_t renderScaleFlags =
				kSnapshotRenderScaleRequested |
				kSnapshotRenderScaleLatched |
				kSnapshotRenderScaleActive;
			facts.apiActiveContract =
				(apiSnapshot.flags & renderScaleFlags) == renderScaleFlags &&
				apiSnapshot.renderScaleStatus == RenderScaleStatus::kActive &&
				apiSnapshot.transitionState == TransitionState::kActive;
			facts.apiNativeContract =
				(apiSnapshot.flags & renderScaleFlags) == 0 &&
				apiSnapshot.renderScaleStatus == RenderScaleStatus::kDisabled &&
				(apiSnapshot.transitionState == TransitionState::kIdle ||
					apiSnapshot.transitionState == TransitionState::kActive);
		}

		facts.controllerSettled =
			controller.state == Upscaling::VRRenderScaleTransitionState::Idle ||
			controller.state == Upscaling::VRRenderScaleTransitionState::Active;
		facts.workGateClear = !gate.active && gate.activeMask == 0 &&
		                      gate.effectiveLifecycleMask == 0 &&
		                      !gate.lifecycleMutationDeferred &&
		                      !gate.loadingTransitionSerialOpen;
		facts.relatchClear = !gate.relatchQueued && !gate.relatchInProgress &&
		                     !gate.relatchFramePending && !gate.relatchPostLoadSettle &&
		                     !gate.relatchPending && !gate.profileTransitionPending;
		facts.recoveryClear = !gate.recoveryPending && !gate.postLoadResetPending &&
		                      !controller.postLoadRecovery.active &&
		                      !controller.postLoadRecovery.timedAttemptInProgress &&
		                      !emergencyRecoveryRequested;
		facts.memoryTrimClear = !controller.memoryTrim.pending;
		facts.retirementClear = controller.retirement.pendingSets == 0 &&
		                        !controller.retirement.fencePending &&
		                        !controller.retirement.capacityBlocked &&
		                        controller.retirement.nextCleanupFrame == 0 &&
		                        !controller.engineTargetRetirement.pending &&
		                        !controller.engineTargetRetirement.fencePending &&
		                        !controller.engineTargetRetirement.capacityBlocked;
		facts.physicalMutationClear = physicalMutationEpoch == 0 &&
		                              physicalSerializationEpoch == 0 &&
		                              !emergencyRecoveryRequested;
		facts.terminalClear =
			!upscaling.vrRenderScaleTerminalFailureSignaled.load(std::memory_order_acquire) &&
			!upscaling.submitStageDeviceLost.load(std::memory_order_acquire);
		facts.foveationSettingsMatch =
			FoveationSettingsMatch(upscaling.settings, a_foveation) &&
			(!a_foveation || QualificationFoveationValuesMatch(
								 *a_foveation, a_transition.baseline.foveationSettings));
		State::RenderTargetResourcePublicationDiagnostics resourcePublication{
			.expectedWidth = 0,
			.expectedHeight = 0,
		};
		if (apiAvailable) {
			facts.physicalActiveContract = targetAvailable && ActivePhysicalContractStable(
																  upscaling, controller, apiSnapshot, target, a_foveation);
			facts.physicalNativeContract = targetAvailable && NativePhysicalContractStable(
																  upscaling, controller, apiSnapshot, target, a_foveation);
			if (globals::state) {
				resourcePublication =
					globals::state->GetCurrentMainRenderTargetResourcePublicationDiagnostics();
				facts.resourcePublicationCurrent = resourcePublication.current;
			}
		}
		facts.presentationPhaseStable =
			controller.presentationPhase == Upscaling::VRRenderScalePresentationPhase::StereoProven ||
			controller.presentationPhase == Upscaling::VRRenderScalePresentationPhase::Released;
		facts.fidelityStable =
			ActiveFidelityStable(controller, a_transition.dispatchFrame);
		facts.vendorPresentationStable = PresentationEyesStable(
			controller,
			Upscaling::VRRenderScalePresentationPath::VendorEvaluated,
			a_transition.dispatchFrame);
		facts.lifecycleStable = targetAvailable && LifecycleStable(controller, target);
		if (targetAvailable && QualificationPolicy::UsesVendorEvaluation(target)) {
			const auto& lifecycle = target.method == QualificationPolicy::Method::DLSS ?
			                            controller.dlssLifecycle :
			                            controller.fsrLifecycle;
			facts.providerTerminalClear = facts.providerTerminalClear &&
			                              lifecycle.phase !=
			                                  Upscaling::VRVendorRuntimeLifecyclePhase::Failed;
		}
		facts.fsrDispatchStable = FSRDispatchStable(controller);
		const bool shaderCompilationActive =
			globals::shaderCache && globals::shaderCache->IsCompiling();
		facts.shaderCompilationIdle = !shaderCompilationActive;
		facts.nativePresentationStable = PresentationEyesStable(
											 controller,
											 Upscaling::VRRenderScalePresentationPath::NativeOriginal,
											 a_transition.dispatchFrame) &&
		                                 (!targetAvailable ||
											 !QualificationPolicy::UsesNativeVendorEvaluation(target) ||
											 NativeVendorPresentationStable(
												 controller,
												 target,
												 a_transition.dispatchFrame));
		const bool vendorContractStable = targetAvailable &&
		                                  (target.renderScaleMode ?
												  (facts.physicalActiveContract && facts.vendorPresentationStable) :
												  (facts.physicalNativeContract && facts.nativePresentationStable));
		facts.requiredShaderCompilationComplete =
			!targetAvailable || !QualificationPolicy::UsesVendorEvaluation(target) ||
			target.method != QualificationPolicy::Method::FSR ||
			facts.shaderCompilationIdle ||
			(vendorContractStable && facts.fsrDispatchStable);
		const bool dlssLifecycleRelevant = targetAvailable &&
		                                   target.method == QualificationPolicy::Method::DLSS;
		const bool traceApplicable = dlssLifecycleRelevant &&
		                             (a_transition.baseline.diagnostics.dlssTraceActive ||
										 diagnostics.dlssTraceActive);
		auto monotonicCounterRegressions = QualificationMonotonicRegressionsJson(
			diagnostics,
			a_transition.baseline.diagnostics,
			dlssLifecycleRelevant,
			traceApplicable);
		QualificationPolicy::TerminalDiagnosticDeltas terminalDeltas{
			.stressFailureEvents = delta.stressFailureEvents,
			.stressOverwrittenEvents = delta.stressOverwrittenEvents,
			.presentationStretchEyeObservations = delta.presentationStretchEyeObservations,
			.vendorFailureStretchEyeObservations = delta.vendorFailureStretchEyeObservations,
			.boundsMismatchFallbackEyeObservations = delta.boundsMismatchFallbackEyeObservations,
			.fidelityMismatches = delta.fidelityMismatches,
			.transitionFailures = delta.transitionFailures,
			.outOfMemoryFailures = delta.outOfMemoryFailures,
			.deviceLostFailures = delta.deviceLostFailures,
			.relevantLifecycleFailures = dlssLifecycleRelevant ?
			                                 delta.dlssLifecycleFailures :
			                                 delta.fsrLifecycleFailures,
			.memoryTrimFailures = delta.memoryTrimFailures,
			.retirementFenceFailures = delta.retirementFenceFailures,
			.monotonicCounterRegression = !monotonicCounterRegressions.empty(),
			.traceApplicable = traceApplicable,
			.traceSessionLost = a_transition.baseline.diagnostics.dlssTraceActive &&
			                    (!diagnostics.dlssTraceActive ||
									diagnostics.dlssTraceSessionID !=
										a_transition.baseline.diagnostics.dlssTraceSessionID),
			.traceDroppedRecords = delta.dlssTraceDroppedRecords,
			.traceConstantsFailures = delta.dlssTraceConstantsFailures,
			.traceEvaluateFailures = delta.dlssTraceEvaluateFailures,
		};
		facts.diagnosticsClear =
			!QualificationPolicy::HasTerminalDiagnosticFailure(terminalDeltas);
		const auto milestoneEvaluation =
			QualificationPolicy::EvaluateMilestones(target, facts);
		const bool presentationStable = milestoneEvaluation.PresentationStable();
		const bool cleanupDrained = milestoneEvaluation.CleanupDrained();
		const bool strictSatisfied = milestoneEvaluation.StrictSatisfied();
		const bool terminalError = !facts.stressSession || !facts.publicSnapshot ||
		                           !facts.terminalClear ||
		                           !facts.providerTerminalClear ||
		                           QualificationPolicy::HasQualificationControlFailure(
									   terminalDeltas) ||
		                           QualificationPolicy::IsFoveationInvariantViolation(
									   a_foveation.has_value(),
									   facts.foveationSettingsMatch);

		json expectedCell = json::object();
		if (a_expectedCell.formID)
			expectedCell["formId"] = *a_expectedCell.formID;
		if (a_expectedCell.editorID)
			expectedCell["editorId"] = *a_expectedCell.editorID;
		auto terminalDiagnosticReasons =
			QualificationTerminalDiagnosticReasonsJson(terminalDeltas);
		const auto reasonsFor = [&](uint64_t a_failureMask) {
			auto reasons = QualificationFailureReasonsJson(a_failureMask);
			if ((a_failureMask & static_cast<uint64_t>(
									 QualificationPolicy::kFailureDiagnosticDelta)) != 0) {
				for (const auto& reason : terminalDiagnosticReasons)
					reasons.push_back(reason);
			}
			return reasons;
		};
		auto presentationFailureReasons =
			reasonsFor(milestoneEvaluation.presentationFailures);
		auto cleanupFailureReasons =
			reasonsFor(milestoneEvaluation.cleanupFailures);
		auto strictFailureReasons =
			reasonsFor(milestoneEvaluation.strictFailures);
		json output{
			{ "targetMode", a_expectedTarget ? "expected" : "externally_owned_observation" },
			{ "satisfied", strictSatisfied },
			{ "terminalError", terminalError },
			{ "failureMask", milestoneEvaluation.strictFailures },
			{ "failureReasons", strictFailureReasons },
			{ "presentationStable", presentationStable },
			{ "presentationFailureMask", milestoneEvaluation.presentationFailures },
			{ "presentationFailureReasons", std::move(presentationFailureReasons) },
			{ "cleanupDrained", cleanupDrained },
			{ "cleanupFailureMask", milestoneEvaluation.cleanupFailures },
			{ "cleanupFailureReasons", std::move(cleanupFailureReasons) },
			{ "strictSatisfied", strictSatisfied },
			{ "strictFailureMask", milestoneEvaluation.strictFailures },
			{ "strictFailureReasons", std::move(strictFailureReasons) },
			{ "terminalDiagnosticReasons", std::move(terminalDiagnosticReasons) },
			{ "monotonicCounterRegressions", std::move(monotonicCounterRegressions) },
			{ "tick", tick },
			{ "frame", frame },
			{ "expectedCell", std::move(expectedCell) },
			{ "currentCell", {
								 { "formId", currentCellFormID },
								 { "editorId", currentCellEditorID },
							 } },
			{ "destinationDiffersFromSource", destinationDiffersFromSource },
			{ "profileStateChanged", profileStateChanged },
			{ "facts", {
						   { "stressSession", facts.stressSession },
						   { "exactCell", facts.exactCell },
						   { "loadedInWorld", facts.loadedInWorld },
						   { "freshObservation", facts.freshObservation },
						   { "publicSnapshot", facts.publicSnapshot },
						   { "providerReady", facts.providerReady },
						   { "profilesAgree", facts.profilesAgree },
						   { "dimensionsPositive", facts.dimensionsPositive },
						   { "apiOperationClear", facts.apiOperationClear },
						   { "apiConditionsClear", facts.apiConditionsClear },
						   { "controllerSettled", facts.controllerSettled },
						   { "workGateClear", facts.workGateClear },
						   { "relatchClear", facts.relatchClear },
						   { "recoveryClear", facts.recoveryClear },
						   { "memoryTrimClear", facts.memoryTrimClear },
						   { "retirementClear", facts.retirementClear },
						   { "physicalMutationClear", facts.physicalMutationClear },
						   { "terminalClear", facts.terminalClear },
						   { "foveationSettingsMatch", facts.foveationSettingsMatch },
						   { "diagnosticsClear", facts.diagnosticsClear },
						   { "apiActiveContract", facts.apiActiveContract },
						   { "physicalActiveContract", facts.physicalActiveContract },
						   { "presentationPhaseStable", facts.presentationPhaseStable },
						   { "fidelityStable", facts.fidelityStable },
						   { "vendorPresentationStable", facts.vendorPresentationStable },
						   { "lifecycleStable", facts.lifecycleStable },
						   { "fsrDispatchStable", facts.fsrDispatchStable },
						   { "shaderCompilationIdle", facts.shaderCompilationIdle },
						   { "apiNativeContract", facts.apiNativeContract },
						   { "physicalNativeContract", facts.physicalNativeContract },
						   { "nativePresentationStable", facts.nativePresentationStable },
						   { "resourcePublicationCurrent", facts.resourcePublicationCurrent },
						   { "providerTerminalClear", facts.providerTerminalClear },
						   { "requiredShaderCompilationComplete", facts.requiredShaderCompilationComplete },
					   } },
			{ "resourcePublication", {
										 { "current", resourcePublication.current },
										 { "evaluated", resourcePublication.evaluated },
										 { "currentGeneration", resourcePublication.currentGeneration },
										 { "completedGeneration", resourcePublication.completedGeneration },
										 { "publishedGeneration", resourcePublication.publishedGeneration },
										 { "expectedWidth", resourcePublication.expectedWidth },
										 { "expectedHeight", resourcePublication.expectedHeight },
										 { "publishedWidth", resourcePublication.publishedWidth },
										 { "publishedHeight", resourcePublication.publishedHeight },
										 { "loadedFeatureSetupCount", resourcePublication.loadedFeatureSetupCount },
										 { "present", resourcePublication.present },
										 { "complete", resourcePublication.complete },
										 { "deferredSetupAcknowledged", resourcePublication.deferredSetupAcknowledged },
										 { "generationMatchesCurrent", resourcePublication.generationMatchesCurrent },
										 { "generationMatchesCompleted", resourcePublication.generationMatchesCompleted },
										 { "dimensionsMatch", resourcePublication.dimensionsMatch },
										 { "deviceMatches", resourcePublication.deviceMatches },
										 { "contextMatches", resourcePublication.contextMatches },
									 } },
			{ "apiStatus", static_cast<uint32_t>(apiStatus) },
			{ "upscalingSnapshot", APISnapshotJson(apiSnapshot) },
			{ "physical", {
							  { "state", Upscaling::GetVRRenderScaleTransitionStateName(controller.state) },
							  { "physicalPhase", GetPhysicalPhaseName(controller.physicalPhase) },
							  { "presentationPhase", GetPresentationPhaseName(controller.presentationPhase) },
							  { "applied", ProfileJson(controller.applied) },
							  { "stable", ProfileJson(controller.stable) },
							  { "fidelity", {
												{ "bothEyesValid", controller.fidelity.bothEyesValid },
												{ "evaluationEyeMask", controller.fidelity.evaluationEyeMask },
												{ "invariantEyeMask", controller.fidelity.invariantEyeMask },
												{ "lastMismatchMask", controller.fidelity.lastMismatchMask },
												{ "leftFrame", controller.fidelity.eyes[0].frame },
												{ "rightFrame", controller.fidelity.eyes[1].frame },
											} },
							  { "presentation", {
													{ "consecutiveBothEyesVendorFrames", controller.presentation.consecutiveBothEyesVendorFrames },
													{ "leftPath", Upscaling::GetVRRenderScalePresentationPathName(controller.presentation.eyes[0].path) },
													{ "rightPath", Upscaling::GetVRRenderScalePresentationPathName(controller.presentation.eyes[1].path) },
													{ "leftFrame", controller.presentation.eyes[0].frame },
													{ "rightFrame", controller.presentation.eyes[1].frame },
													{ "leftDeviceIdentity", static_cast<uint64_t>(controller.presentation.eyes[0].deviceIdentity) },
													{ "rightDeviceIdentity", static_cast<uint64_t>(controller.presentation.eyes[1].deviceIdentity) },
													{ "leftResourceRevision", controller.presentation.eyes[0].resourceRevision },
													{ "rightResourceRevision", controller.presentation.eyes[1].resourceRevision },
												} },
							  { "dlssLifecycle", LifecycleJson(controller.dlssLifecycle) },
							  { "fsrLifecycle", LifecycleJson(controller.fsrLifecycle) },
						  } },
			{ "nativeVendorExecution", NativeVendorExecutionJson(controller, targetAvailable ? &target : nullptr, a_transition.dispatchFrame) },
			{ "replacementPresentation", replacementPresentationEvidence },
			{ "foveation", ObservedFoveationJson(upscaling, controller.stable) },
			{ "cleanupDebt", QualificationCleanupDebtJson(controller, gate, physicalMutationEpoch, physicalSerializationEpoch, emergencyRecoveryRequested, shaderCompilationActive) },
			{ "diagnostics", {
								 { "baseline", QualificationDiagnosticsJson(a_transition.baseline.diagnostics) },
								 { "current", QualificationDiagnosticsJson(diagnostics) },
								 { "delta", QualificationDiagnosticsDeltaJson(diagnostics, a_transition.baseline.diagnostics) },
							 } },
		};
		if (targetAvailable)
			output["observedTarget"] = QualificationTargetJson(target);
		if (a_expectedTarget)
			output["expectedTarget"] = QualificationTargetJson(*a_expectedTarget);
		if (a_foveation)
			output["foveation"]["target"] = QualificationFoveationTargetJson(*a_foveation);
		if (presentationStable) {
			output["stereoEvidenceClass"] =
				target.renderScaleMode ?
					"render_scale_vendor_frames" :
				QualificationPolicy::UsesNativeVendorEvaluation(target) ?
					"native_vendor_frames" :
					"native_pipeline_frames";
			output["status"] = BuildStatus(upscaling);
		}
		return output;
	}

	json RenderScaleActions()
	{
		return json::array({ "status",
			"nvidia_binding_workaround",
			"nr_readiness",
			"nr_crop_diagnostics",
			"nr_status",
			"nr_toggle",
			"nr_configure",
			"nr_crop_calibrate",
			"nr_cycle_modes",
			"nr_shader_invalidate",
			"nr_reconstruction_compare",
			"nr_peripheral_compare",
			"nr_reset",
			"nr_memory_recovery",
			"nr_stall_recovery",
			"foveation_configure",
			"foveation_cycle",

			"set_render_scale_link",
			"qualification_status",
			"qualification_begin",
			"qualification_dispatch",
			"qualification_wait",
			"qualification_cancel",
			"cpu_performance_status",
			"cpu_performance_start",
			"cpu_performance_stop",
			"cpu_performance_reset",
			"fsr_shared_guides",
			"gpu_performance_status",
			"gpu_performance_start",
			"gpu_performance_stop",
			"gpu_performance_reset",
			"dlss_trace_status",
			"dlss_trace_start",
			"dlss_trace_read",
			"dlss_trace_stop",
			"dlss_trace_reset",
			"record",
			"start",
			"apply",
			"stop",
			"reset",
			"probe_start",
			"probe_stop",
			"probe_record",
			"probe_reset",
			"ham_status",
			"ham_reset",
			"trim",
			"texture_lifetime_start",
			"texture_lifetime_status",
			"texture_lifetime_checkpoint",
			"texture_lifetime_stop",
			"texture_lifetime_reset",
			"graphics_context_status" });
	}

	void RunHandler(
		json (*a_build)(const json&),
		const char* a_argsJson,
		void* a_sink,
		DevBenchAPI::WriteFn a_write) noexcept
	{
		json output;
		try {
			json args = json::object();
			if (a_argsJson && *a_argsJson)
				args = json::parse(a_argsJson);
			if (!args.is_object())
				throw std::runtime_error("arguments must be a JSON object");
			if (auto mismatch = BuildProvenance::ValidateExpectedBuild(args))
				output = std::move(*mismatch);
			else {
				args.erase("expectedBuildId");
				output = a_build(args);
			}
		} catch (const std::exception& e) {
			output = { { "error", "invalid request" }, { "detail", e.what() } };
		} catch (...) {
			output = { { "error", "unknown handler error" } };
		}

		if (output.contains("error")) {
			output["ok"] = false;
			if (output.contains("errorCode"))
				output["code"] = output["errorCode"];
		}
		BuildProvenance::AttachProducer(output);
		try {
			const std::string serialized = CSX::Api::DumpForDevBench(output);
			a_write(a_sink, serialized.c_str());
		} catch (...) {
			const char* fallback = R"({"error":"response serialization failed"})";
			a_write(a_sink, fallback);
		}
	}

	json RunOnMainThread(
		std::function<json()> a_run,
		std::chrono::milliseconds a_timeout = kMainThreadTimeout)
	{
		auto* taskInterface = SKSE::GetTaskInterface();
		if (!taskInterface)
			return { { "error", "SKSE task interface unavailable" } };

		auto promise = std::make_shared<std::promise<json>>();
		auto claim = std::make_shared<CSX::Api::MainThreadDispatchClaim>();
		auto future = promise->get_future();
		taskInterface->AddTask([promise, claim, run = std::move(a_run)]() mutable {
			CSX::Api::EnterRuntimeMainThreadTask();
			if (!claim->TryClaim())
				return;
			try {
				promise->set_value(run());
			} catch (const std::exception& e) {
				promise->set_value(json{ { "error", "main-thread task failed" }, { "detail", e.what() } });
			} catch (...) {
				promise->set_value(json{ { "error", "main-thread task failed" } });
			}
			claim->Complete();
		});

		if (future.wait_for(a_timeout) != std::future_status::ready) {
			if (!claim->TryCancel()) {
				return {
					{ "status", "in_progress" },
					{ "errorCode", "main_thread_in_progress" },
					{ "timeoutMs", a_timeout.count() },
				};
			}
			return {
				{ "error", "main thread did not run before the request deadline" },
				{ "errorCode", "main_thread_timeout" },
				{ "timeoutMs", a_timeout.count() },
			};
		}
		return future.get();
	}

	struct RendererCommand
	{
		CSX::Api::MainThreadDispatchState<json> completion;
		std::function<json()> run;
	};
	std::mutex g_rendererCommandMutex;
	std::shared_ptr<RendererCommand> g_rendererCommand;
	std::atomic_bool g_rendererCommandPending{ false };

	json RendererCommandRejection(const char* a_code, const char* a_message)
	{
		return { { "ok", false }, { "error", a_message },
			{ "errorCode", a_code }, { "mutationApplied", false } };
	}

	void ProcessRendererCommand()
	{
		if (!g_rendererCommandPending.load(std::memory_order_acquire))
			return;
		std::shared_ptr<RendererCommand> command;
		{
			std::lock_guard lock(g_rendererCommandMutex);
			command = g_rendererCommand;
		}
		if (!command)
			return;
		auto* rendererLock = Util::GetRendererContextLock(globals::game::renderer, globals::d3d::context);
		const Util::RendererOwnership ownership(rendererLock);
		if (rendererLock && !ownership)
			return;
		// Claim only at the frame boundary under ownership; expired requests cannot run late.
		if (!command->completion.TryBegin())
			return;
		try {
			command->completion.Complete(ownership ? command->run() :
													 RendererCommandRejection("renderer_unavailable", "renderer context ownership is unavailable"));
		} catch (...) {
			command->completion.Fail(std::current_exception());
		}
	}

	json RunWithRendererOwnership(std::function<json()> a_run)
	{
		auto command = std::make_shared<RendererCommand>();
		command->run = std::move(a_run);
		const SKSE::stl::scope_exit release([&]() noexcept {
			std::lock_guard lock(g_rendererCommandMutex);
			if (g_rendererCommand == command) {
				g_rendererCommandPending.store(false, std::memory_order_release);
				g_rendererCommand.reset();
			}
		});
		{
			std::lock_guard lock(g_rendererCommandMutex);
			if (g_rendererCommand)
				return RendererCommandRejection("renderer_command_busy", "another renderer command is pending; command was not applied");
			g_rendererCommand = command;
			g_rendererCommandPending.store(true, std::memory_order_release);
		}
		using Completion = CSX::Api::MainThreadDispatchState<json>;
		const auto deadline = std::chrono::steady_clock::now() + kMainThreadTimeout;
		if (command->completion.WaitUntil(deadline) == Completion::Phase::queued &&
			command->completion.CancelIfQueued()) {
			return RendererCommandRejection("renderer_command_timeout", "renderer did not admit the command before its deadline; command was cancelled");
		}
		try {
			// Once admitted, report the actual result instead of an ambiguous retryable timeout.
			return command->completion.WaitForCompletion();
		} catch (const std::exception& e) {
			return { { "ok", false }, { "error", "renderer command failed" },
				{ "errorCode", "renderer_command_failed" }, { "detail", e.what() }, { "mutationApplied", nullptr } };
		} catch (...) {
			return { { "ok", false }, { "error", "renderer command failed" },
				{ "errorCode", "renderer_command_failed" }, { "mutationApplied", nullptr } };
		}
	}

	json BuildQualificationReceipt(
		QualificationTransition& a_transition,
		std::string_view a_outcome,
		const QualificationExpectedCell* a_expectedCell,
		const QualificationTarget* a_target,
		const std::optional<QualificationFoveationTarget>* a_foveation,
		uint64_t a_terminalTick,
		uint32_t a_terminalFrame,
		json a_observation,
		std::optional<std::string_view> a_terminalReason = std::nullopt)
	{
		ImportQualificationReplacementTimeline(a_transition);
		const bool satisfied = a_outcome == "stable" ||
		                       a_outcome == "presentation_stable" ||
		                       a_outcome == "cleanup_drained";
		const bool dispatched = a_transition.dispatchTick != 0;
		const std::string milestoneName{
			QualificationPolicy::GetMilestoneName(a_transition.milestone)
		};
		const char* requestedFailureReasonsField =
			a_transition.milestone == QualificationMilestone::Presentation ?
				"presentationFailureReasons" :
			a_transition.milestone == QualificationMilestone::Cleanup ?
				"cleanupFailureReasons" :
				"strictFailureReasons";
		json reasons = a_observation.is_object() &&
		                       a_observation.contains(requestedFailureReasonsField) ?
		                   a_observation[requestedFailureReasonsField] :
		                   json::array();
		if (!reasons.is_array())
			reasons = json::array();
		if (a_terminalReason) {
			reasons.push_back({
				{ "code", *a_terminalReason },
				{ "category", "qualification" },
			});
		}
		const auto elapsedMilliseconds = [&](const QualificationPolicy::FirstObservation& a_value) {
			return dispatched && a_value.Observed() ?
			           json(QualificationPolicy::ElapsedMilliseconds(
						   a_transition.dispatchTick,
						   a_value.tick,
						   a_transition.baseline.tickFrequency)) :
			           json(nullptr);
		};
		const auto elapsedFrames = [&](const QualificationPolicy::FirstObservation& a_value) {
			return dispatched && a_value.Observed() ?
			           json(QualificationPolicy::ElapsedFrames(
						   a_transition.dispatchFrame,
						   a_value.frame)) :
			           json(nullptr);
		};
		const auto milestoneJson = [&](const QualificationPolicy::FirstObservation& a_value) {
			return json{
				{ "observed", a_value.Observed() },
				{ "tick", a_value.Observed() ? json(a_value.tick) : json(nullptr) },
				{ "frame", a_value.Observed() ? json(a_value.frame) : json(nullptr) },
				{ "elapsedMs", elapsedMilliseconds(a_value) },
				{ "elapsedFrames", elapsedFrames(a_value) },
			};
		};
		const bool presentationAndCleanupObserved =
			a_transition.presentationStable.Observed() &&
			a_transition.cleanupDrained.Observed();
		const auto presentationToCleanupMilliseconds = [&]() -> json {
			if (!presentationAndCleanupObserved ||
				a_transition.baseline.tickFrequency == 0) {
				return nullptr;
			}
			const auto& presentation = a_transition.presentationStable;
			const auto& cleanup = a_transition.cleanupDrained;
			const long double ticks = cleanup.tick >= presentation.tick ?
			                              static_cast<long double>(cleanup.tick - presentation.tick) :
			                              -static_cast<long double>(presentation.tick - cleanup.tick);
			return static_cast<double>(
				(ticks * 1000.0L) /
				static_cast<long double>(a_transition.baseline.tickFrequency));
		};
		const auto presentationToCleanupFrames = [&]() -> json {
			if (!presentationAndCleanupObserved)
				return nullptr;
			return static_cast<int64_t>(a_transition.cleanupDrained.frame) -
			       static_cast<int64_t>(a_transition.presentationStable.frame);
		};
		const json cleanupDeltaMs = presentationToCleanupMilliseconds();
		const json cleanupDeltaFrames = presentationToCleanupFrames();
		const json cleanupTailMs = cleanupDeltaMs.is_number() ?
		                               json(std::max(0.0, cleanupDeltaMs.get<double>())) :
		                               json(nullptr);
		const json cleanupTailFrames = cleanupDeltaFrames.is_number_integer() ?
		                                   json(std::max<int64_t>(0, cleanupDeltaFrames.get<int64_t>())) :
		                                   json(nullptr);
		const bool milestonesShareObservation =
			presentationAndCleanupObserved &&
			a_transition.presentationStable.tick == a_transition.cleanupDrained.tick &&
			a_transition.presentationStable.frame == a_transition.cleanupDrained.frame;
		const auto observationValue = [&](std::string_view a_name, json a_default) {
			const std::string key{ a_name };
			return a_observation.is_object() && a_observation.contains(key) ?
			           a_observation[key] :
			           std::move(a_default);
		};
		const auto evidenceTick = [](const json& a_value) -> uint64_t {
			return a_value.is_object() ?
			           OptionalNonNegativeIntegerOrZero(a_value, "tick") :
			           0;
		};
		const auto phaseMilliseconds = [&](uint64_t a_begin, uint64_t a_end) -> json {
			if (a_begin == 0 || a_end == 0 || a_end < a_begin ||
				a_transition.baseline.tickFrequency == 0) {
				return nullptr;
			}
			return QualificationPolicy::ElapsedMilliseconds(
				a_begin, a_end, a_transition.baseline.tickFrequency);
		};
		json terminalPresentationEvidence =
			a_observation.is_object() &&
					a_observation.contains("replacementPresentation") ?
				a_observation["replacementPresentation"] :
				json(nullptr);
		if (terminalPresentationEvidence.is_object()) {
			terminalPresentationEvidence["tick"] =
				OptionalNonNegativeIntegerOrZero(a_observation, "tick");
			terminalPresentationEvidence["frame"] =
				OptionalNonNegativeIntegerOrZero(a_observation, "frame");
		}
		auto auditSnapshot = a_transition.presentationAudit;
		{
			auto& store = GetQualificationStore();
			std::lock_guard lock(store.mutex);
			if (store.active &&
				QualificationPolicy::OwnsTransitionInstance(
					store.active->transitionID,
					store.active->ownershipToken,
					a_transition.transitionID,
					a_transition.ownershipToken)) {
				auditSnapshot = store.active->presentationAudit;
			}
		}
		const uint64_t blockedTick = evidenceTick(
			a_transition.blockedPreMutationEvidence.is_null() ?
				a_transition.lastPreMutationEvidence :
				a_transition.blockedPreMutationEvidence);
		const uint64_t firstMutationTick = evidenceTick(
			a_transition.firstPhysicalMutationEvidence);
		const uint64_t firstNewGenerationTick = evidenceTick(
			a_transition.firstNewGenerationProvenEvidence);

		json receipt{
			{ "schemaRevision", 15 },
			{ "action", "qualification_wait" },
			{ "transitionId", a_transition.transitionID },
			{ "ownerId", a_transition.ownerID },
			{ "milestone", milestoneName },
			{ "targetMode", a_target ? "expected" : "externally_owned_observation" },
			{ "satisfied", satisfied },
			{ "outcome", a_outcome },
			{ "presentationStable", a_transition.presentationStable.Observed() },
			{ "presentationFailureMask", observationValue(
											 "presentationFailureMask", json(nullptr)) },
			{ "presentationFailureReasons", observationValue(
												"presentationFailureReasons", json::array()) },
			{ "presentationElapsedMs", elapsedMilliseconds(
										   a_transition.presentationStable) },
			{ "presentationElapsedFrames", elapsedFrames(
											   a_transition.presentationStable) },
			{ "cleanupDrained", a_transition.cleanupDrained.Observed() },
			{ "cleanupFailureMask", observationValue(
										"cleanupFailureMask", json(nullptr)) },
			{ "cleanupFailureReasons", observationValue(
										   "cleanupFailureReasons", json::array()) },
			{ "cleanupElapsedMs", elapsedMilliseconds(a_transition.cleanupDrained) },
			{ "cleanupElapsedFrames", elapsedFrames(a_transition.cleanupDrained) },
			{ "strictSatisfied", a_transition.strictSatisfied.Observed() },
			{ "strictFailureMask", observationValue(
									   "strictFailureMask", json(nullptr)) },
			{ "strictFailureReasons", observationValue(
										  "strictFailureReasons", json::array()) },
			{ "strictElapsedMs", elapsedMilliseconds(a_transition.strictSatisfied) },
			{ "strictElapsedFrames", elapsedFrames(a_transition.strictSatisfied) },
			{ "milestoneTimings", {
									  { "presentation", milestoneJson(a_transition.presentationStable) },
									  { "cleanup", milestoneJson(a_transition.cleanupDrained) },
									  { "strict", milestoneJson(a_transition.strictSatisfied) },
									  { "presentationToCleanupMs", cleanupDeltaMs },
									  { "presentationToCleanupFrames", cleanupDeltaFrames },
									  { "cleanupTailMs", cleanupTailMs },
									  { "cleanupTailFrames", cleanupTailFrames },
									  { "sameObservation", milestonesShareObservation },
									  { "cleanupPrecededPresentation",
										  cleanupDeltaMs.is_number() && cleanupDeltaMs.get<double>() < 0.0 },
								  } },
			{ "replacementTimeline", {
										 { "dispatch", a_transition.dispatchPresentationEvidence },
										 { "lastPreMutation", a_transition.lastPreMutationEvidence },
										 { "blockedPreMutation", a_transition.blockedPreMutationEvidence },
										 { "firstPhysicalMutation", a_transition.firstPhysicalMutationEvidence },
										 { "firstPostMutation", a_transition.firstPostMutationEvidence },
										 { "firstNewGenerationProven", a_transition.firstNewGenerationProvenEvidence },
										 { "mutationNotRequiredTerminalProof", a_transition.mutationNotRequiredTerminalProofEvidence },
										 { "terminal", terminalPresentationEvidence },
										 { "mutationExpectation", ReplacementTelemetry::GetMutationExpectationName(a_transition.mutationExpectation) },
										 { "mutationExpectationReason", a_transition.mutationExpectationReason },
									 } },
			{ "presentationCycleAudit", PresentationAuditJson(auditSnapshot) },
			{ "phaseDurations", {
									{ "dispatchToBlockedOrPreparationMs", phaseMilliseconds(a_transition.dispatchTick, blockedTick) },
									{ "blockedOrPreparationToFirstPhysicalMutationMs", phaseMilliseconds(blockedTick, firstMutationTick) },
									{ "firstPhysicalMutationToFirstNewGenerationMs", phaseMilliseconds(firstMutationTick, firstNewGenerationTick) },
									{ "firstNewGenerationToCleanupDrainedMs", phaseMilliseconds(firstNewGenerationTick, a_transition.cleanupDrained.Observed() ? a_transition.cleanupDrained.tick : 0) },
									{ "presentationToStrictCompletionMs", phaseMilliseconds(a_transition.presentationStable.Observed() ? a_transition.presentationStable.tick : 0, a_transition.strictSatisfied.Observed() ? a_transition.strictSatisfied.tick : 0) },
								} },
			{ "outstandingCleanupDebt", observationValue("cleanupDebt", json(nullptr)) },
			{ "baseline", a_transition.ready ? QualificationBaselineJson(a_transition.baseline) : json(nullptr) },
			{ "timing", {
							{ "clock", "query_performance_counter" },
							{ "elapsedOrigin", a_transition.cocCellEditorID ? "coc_command" : "qualification_dispatch" },
							{ "tickFrequency", a_transition.baseline.tickFrequency },
							{ "beginTick", a_transition.ready ? json(a_transition.baseline.beginTick) : json(nullptr) },
							{ "dispatchTick", dispatched ? json(a_transition.dispatchTick) : json(nullptr) },
							{ "presentationStableTick", a_transition.presentationStable.Observed() ? json(a_transition.presentationStable.tick) : json(nullptr) },
							{ "cleanupDrainedTick", a_transition.cleanupDrained.Observed() ? json(a_transition.cleanupDrained.tick) : json(nullptr) },
							{ "strictSatisfiedTick", a_transition.strictSatisfied.Observed() ? json(a_transition.strictSatisfied.tick) : json(nullptr) },
							{ satisfied ? "stableTick" : "terminalTick", a_terminalTick },
							{ QualificationPolicy::kElapsedMillisecondsReceiptField.data(), dispatched ? json(QualificationPolicy::ElapsedMilliseconds(a_transition.dispatchTick, a_terminalTick, a_transition.baseline.tickFrequency)) : json(nullptr) },
							{ QualificationPolicy::kElapsedFramesReceiptField.data(), dispatched ? json(QualificationPolicy::ElapsedFrames(a_transition.dispatchFrame, a_terminalFrame)) : json(nullptr) },
						} },
			{ "frames", {
							{ "begin", a_transition.ready ? json(a_transition.baseline.beginFrame) : json(nullptr) },
							{ "dispatch", dispatched ? json(a_transition.dispatchFrame) : json(nullptr) },
							{ "presentationStable", a_transition.presentationStable.Observed() ? json(a_transition.presentationStable.frame) : json(nullptr) },
							{ "cleanupDrained", a_transition.cleanupDrained.Observed() ? json(a_transition.cleanupDrained.frame) : json(nullptr) },
							{ "strictSatisfied", a_transition.strictSatisfied.Observed() ? json(a_transition.strictSatisfied.frame) : json(nullptr) },
							{ satisfied ? "stable" : "terminal", a_transition.ready ? json(a_terminalFrame) : json(nullptr) },
						} },
			{ "failureReasons", std::move(reasons) },
			{ "observation", std::move(a_observation) },
		};
		if (a_outcome == "timeout")
			receipt["timedOutMilestone"] = milestoneName;
		if (a_expectedCell) {
			json expected = json::object();
			if (a_expectedCell->formID)
				expected["formId"] = *a_expectedCell->formID;
			if (a_expectedCell->editorID)
				expected["editorId"] = *a_expectedCell->editorID;
			receipt["expectedCell"] = std::move(expected);
		}
		if (a_transition.cocCellEditorID)
			receipt["cocCellEditorId"] = *a_transition.cocCellEditorID;
		if (a_target)
			receipt["target"] = QualificationTargetJson(*a_target);
		if (a_foveation && *a_foveation)
			receipt["foveationTarget"] = QualificationFoveationTargetJson(**a_foveation);
		if (receipt["observation"].is_object()) {
			const auto& observation = receipt["observation"];
			if (!a_target && observation.contains("observedTarget"))
				receipt["observedTarget"] = observation["observedTarget"];
			if (observation.contains("stereoEvidenceClass"))
				receipt["stereoEvidenceClass"] = observation["stereoEvidenceClass"];
			if (observation.contains("currentCell"))
				receipt["currentCell"] = observation["currentCell"];
			if (observation.contains("upscalingSnapshot"))
				receipt["upscalingSnapshot"] = observation["upscalingSnapshot"];
			if (observation.contains("physical"))
				receipt["renderScaleHealth"] = observation["physical"];
			if (observation.contains("diagnostics"))
				receipt["diagnostics"] = observation["diagnostics"];
			if (observation.contains("foveation"))
				receipt["foveation"] = observation["foveation"];
			if (observation.contains("nativeVendorExecution"))
				receipt["nativeVendorExecution"] = observation["nativeVendorExecution"];
			if (observation.contains("status"))
				receipt["status"] = observation["status"];
		}
		return receipt;
	}

	std::chrono::milliseconds QualificationDispatchTimeout(
		uint64_t a_now,
		uint64_t a_deadline,
		uint64_t a_frequency)
	{
		if (a_frequency == 0 || a_now >= a_deadline)
			return std::chrono::milliseconds(1);
		const double remaining = QualificationPolicy::ElapsedMilliseconds(
			a_now, a_deadline, a_frequency);
		const auto rounded = static_cast<int64_t>(std::ceil(remaining));
		return std::chrono::milliseconds(
			std::clamp<int64_t>(rounded, 1, kMainThreadTimeout.count()));
	}

	json EnsureFoveationMutationEnvelope(
		json a_response,
		std::string_view a_action,
		std::optional<std::string_view> a_control = std::nullopt)
	{
		if (!a_response.is_object()) {
			a_response = {
				{ "error", "invalid main-thread response" },
				{ "errorCode", "main_thread_response_invalid" },
			};
		}
		if (!a_response.contains("action"))
			a_response["action"] = std::string(a_action);
		if (a_control && !a_response.contains("control"))
			a_response["control"] = std::string(*a_control);
		if (!a_response.contains("mutationFrame"))
			a_response["mutationFrame"] = nullptr;
		a_response["executionClaimed"] = false;
		return a_response;
	}

	template <std::size_t N>
	bool TryValidateActionFields(
		const json& a_args,
		const std::array<std::string_view, N>& a_allowedFields,
		std::string_view a_actionName,
		std::string_view a_errorCode,
		json& a_error)
	{
		for (const auto& item : a_args.items()) {
			const auto found = std::find(
				a_allowedFields.begin(),
				a_allowedFields.end(),
				std::string_view(item.key()));
			if (found != a_allowedFields.end())
				continue;

			a_error = {
				{ "error", std::format("{} is not valid for {}", item.key(), a_actionName) },
				{ "errorCode", std::string(a_errorCode) },
				{ "field", item.key() },
			};
			return false;
		}
		return true;
	}

	constexpr std::array kNeuralRenderingConfigureFields{
		std::string_view{ "action" },
		std::string_view{ "expectedConfigurationFingerprint" },
		std::string_view{ "enabled" },
		std::string_view{ "mode" },
		std::string_view{ "fovOnly" },
		std::string_view{ "renderscaleFov" },
		std::string_view{ "modelResolutionPercent" },
		std::string_view{ "guidedReconstruction" },
		std::string_view{ "guidedConfidenceRejectionPercent" },
		std::string_view{ "experimentalShadowTransferPercent" },
		std::string_view{ "faceDetailProtectionPercent" },
		std::string_view{ "experimentalFaceDetailProtectionPercent" },
		std::string_view{ "experimentalFootprintSubdivisions" },
		std::string_view{ "experimentalPerChannelClamping" },
		std::string_view{ "experimentalDepthSampleMotion" },
		std::string_view{ "peripheralCompression" },
		std::string_view{ "peripheralCompressionPercent" },
		std::string_view{ "pauseInCombat" },
		std::string_view{ "pressureResolutionEnabled" },
		std::string_view{ "prewarmEnabled" },
		std::string_view{ "parallelEyes" },
		std::string_view{ "centralAreaPercent" },
		std::string_view{ "centralFeatherPixels" },
		std::string_view{ "insertionPoint" },
		std::string_view{ "preset" },
		std::string_view{ "intensity" },
		std::string_view{ "localToneStrength" },
		std::string_view{ "localStructureStrength" },
		std::string_view{ "skinStructureStrength" },
		std::string_view{ "style" },
		std::string_view{ "network" },
		std::string_view{ "batchedStereo" },
		std::string_view{ "directCommit" },
		std::string_view{ "implementation" },
		std::string_view{ "optimizedStereoPath" },
		std::string_view{ "useAutoMask" },
		std::string_view{ "uiCorrection" },
		std::string_view{ "singleSubrectScale" },
		std::string_view{ "characterEnabled" },
		std::string_view{ "characterSceneStrengthsEnabled" },
		std::string_view{ "characterVisualIsolationEnabled" },
		std::string_view{ "experimentalCurrentContext" },
		std::string_view{ "experimentalGpuMaskSupport" },
		std::string_view{ "characterFaces" },
		std::string_view{ "characterSkin" },
		std::string_view{ "characterHair" },
		std::string_view{ "characterHumans" },
		std::string_view{ "characterOtherHumanoids" },
		std::string_view{ "characterCreatures" },
		std::string_view{ "characterAnimals" },
		std::string_view{ "characterOtherActors" },
		std::string_view{ "characterArmor" },
		std::string_view{ "characterWeapons" },
		std::string_view{ "characterProviderBlending" },
		std::string_view{ "characterPackedCrops" },
		std::string_view{ "characterFaceStrength" },
		std::string_view{ "characterSkinStrength" },
		std::string_view{ "characterHairStrength" },
		std::string_view{ "characterArmorStrength" },
		std::string_view{ "characterWeaponsStrength" },
		std::string_view{ "characterMaximumDistanceMeters" },
		std::string_view{ "characterAdaptiveRoiSelection" },
		std::string_view{ "characterFocusScale" },
		std::string_view{ "characterMinimumFacePixelSize" },
		std::string_view{ "characterCropMode" },
		std::string_view{ "characterRoiMargin" },
		std::string_view{ "characterRoiHoldFrames" },
		std::string_view{ "characterDepthAwareFeather" },
		std::string_view{ "characterVisibilityDepthTest" },
		std::string_view{ "characterFeatherRadius" },
		std::string_view{ "characterFeatherDepthThreshold" },
		std::string_view{ "characterDebugView" },
		std::string_view{ "characterMaskTestMode" },
	};

	struct NeuralRenderingConfigurationRequest
	{
		std::optional<std::string> expectedConfigurationFingerprint;
		std::optional<bool> enabled;
		std::optional<NeuralRendering::RenderingMode> mode;
		std::optional<bool> fovOnly;
		std::optional<bool> renderscaleFov;
		std::optional<uint32_t> modelResolutionPercent;
		std::optional<bool> guidedReconstruction;
		std::optional<std::uint32_t> guidedConfidenceRejectionPercent;
		std::optional<std::uint32_t> experimentalShadowTransferPercent;
		std::optional<std::uint32_t> faceDetailProtectionPercent;
		std::optional<std::uint32_t> experimentalFootprintSubdivisions;
		std::optional<bool> experimentalPerChannelClamping;
		std::optional<bool> experimentalDepthSampleMotion;
		std::optional<bool> peripheralCompression;
		std::optional<std::uint32_t> peripheralCompressionPercent;
		std::optional<bool> pauseInCombat;
		std::optional<bool> pressureResolutionEnabled;
		std::optional<bool> prewarmEnabled;
		std::optional<bool> parallelEyes;
		std::optional<uint32_t> centralAreaPercent, centralFeatherPixels;
		std::optional<NeuralRendering::InsertionPoint> insertionPoint;
		std::optional<uint32_t> preset;
		std::optional<float> intensity;
		std::optional<float> localToneStrength;
		std::optional<float> localStructureStrength;
		std::optional<float> skinStructureStrength;
		std::optional<uint32_t> style;
		std::optional<uint32_t> network;
		std::optional<bool> batchedStereo;
		std::optional<bool> directCommit;
		std::optional<std::string> implementation;
		std::optional<bool> legacyOptimizedStereoPath;
		std::optional<bool> useAutoMask;
		std::optional<bool> uiCorrection;
		std::optional<float> singleSubrectScale;
		std::optional<bool> characterEnabled;
		std::optional<bool> characterSceneStrengthsEnabled;
		std::optional<bool> characterVisualIsolationEnabled;
		std::optional<bool> experimentalCurrentContext;
		std::optional<bool> experimentalGpuMaskSupport;
		std::optional<bool> characterFaces;
		std::optional<bool> characterSkin;
		std::optional<bool> characterHair;
		std::optional<bool> characterHumans;
		std::optional<bool> characterOtherHumanoids;
		std::optional<bool> characterCreatures;
		std::optional<bool> characterAnimals;
		std::optional<bool> characterOtherActors;
		std::optional<bool> characterArmor;
		std::optional<bool> characterWeapons;
		std::optional<bool> characterProviderBlending;
		std::optional<bool> characterPackedCrops;
		std::optional<float> characterFaceStrength;
		std::optional<float> characterSkinStrength;
		std::optional<float> characterHairStrength;
		std::optional<float> characterArmorStrength;
		std::optional<float> characterWeaponsStrength;
		std::optional<float> characterMaximumDistanceMeters;
		std::optional<bool> characterAdaptiveRoiSelection;
		std::optional<float> characterFocusScale;
		std::optional<std::uint32_t> characterMinimumFacePixelSize;
		std::optional<std::uint32_t> characterCropMode;
		std::optional<float> characterRoiMargin;
		std::optional<std::uint32_t> characterRoiHoldFrames;
		std::optional<bool> characterDepthAwareFeather;
		std::optional<bool> characterVisibilityDepthTest;
		std::optional<std::uint32_t> characterFeatherRadius;
		std::optional<float> characterFeatherDepthThreshold;
		std::optional<NeuralRendering::CharacterDebugView> characterDebugView;
		std::optional<NeuralRendering::CharacterMaskTestMode> characterMaskTestMode;

		[[nodiscard]] bool HasImageTuningOverrides() const noexcept
		{
			return intensity || localToneStrength || localStructureStrength ||
			       skinStructureStrength || style;
		}

		[[nodiscard]] bool HasCharacterControls() const noexcept
		{
			return characterEnabled || characterSceneStrengthsEnabled || characterVisualIsolationEnabled || experimentalCurrentContext || experimentalGpuMaskSupport ||
			       characterFaces || characterSkin ||
			       characterHair || characterHumans || characterOtherHumanoids || characterCreatures || characterAnimals || characterOtherActors || characterArmor || characterWeapons || characterProviderBlending || characterPackedCrops || characterFaceStrength ||
			       characterSkinStrength || characterHairStrength || characterArmorStrength || characterWeaponsStrength ||
			       characterMaximumDistanceMeters ||
			       characterAdaptiveRoiSelection || characterFocusScale ||
			       characterMinimumFacePixelSize || characterCropMode || characterRoiMargin ||
			       characterRoiHoldFrames ||
			       characterDepthAwareFeather || characterVisibilityDepthTest ||
			       characterFeatherRadius ||
			       characterFeatherDepthThreshold ||
			       characterDebugView || characterMaskTestMode;
		}

		[[nodiscard]] bool HasAnyControl() const noexcept
		{
			return experimentalShadowTransferPercent || faceDetailProtectionPercent || experimentalFootprintSubdivisions || experimentalPerChannelClamping || experimentalDepthSampleMotion ||
			       enabled || mode || fovOnly || renderscaleFov || modelResolutionPercent || guidedReconstruction || guidedConfidenceRejectionPercent || peripheralCompression || peripheralCompressionPercent || pauseInCombat || pressureResolutionEnabled || prewarmEnabled || parallelEyes || centralAreaPercent || centralFeatherPixels || insertionPoint || preset || network || HasImageTuningOverrides() ||
			       batchedStereo || directCommit || implementation ||
			       legacyOptimizedStereoPath || useAutoMask || uiCorrection ||
			       singleSubrectScale ||
			       HasCharacterControls();
		}
	};

	bool TryParseNeuralRenderingConfiguration(
		const json& a_args,
		NeuralRenderingConfigurationRequest& a_request,
		json& a_error,
		NeuralRendering::TuningLimits runtimeLimits = NeuralRendering::Runtime::Instance().GetTuningLimits(),
		std::uint32_t currentNetwork = NeuralRendering::kNetworkDefault,
		bool networkSelectionSupported = NeuralRendering::Runtime::Instance().SupportsNetworkSelection())
	{
		if (!TryValidateActionFields(
				a_args,
				kNeuralRenderingConfigureFields,
				"nr_configure",
				"nr_request_field_unknown",
				a_error)) {
			return false;
		}

		if (const auto expected = a_args.find("expectedConfigurationFingerprint"); expected != a_args.end()) {
			if (!expected->is_string() || expected->get_ref<const std::string&>().size() != 32 ||
				expected->get_ref<const std::string&>().find_first_not_of("0123456789abcdef") != std::string::npos) {
				a_error = { { "error", "expectedConfigurationFingerprint must be a lowercase 32-digit hex identity" } };
				return false;
			}
			a_request.expectedConfigurationFingerprint = expected->get<std::string>();
		}
		if (const auto enabled = a_args.find("enabled"); enabled != a_args.end()) {
			if (!enabled->is_boolean()) {
				a_error = { { "error", "enabled must be a boolean" } };
				return false;
			}
			a_request.enabled = enabled->get<bool>();
		}

		if (const auto value = a_args.find("mode"); value != a_args.end()) {
			if (value->is_string()) {
				a_request.mode = NeuralRendering::ParseRenderingModeName(value->get_ref<const std::string&>());
			} else if (value->is_number_integer() && *value >= 0 && *value <= 2) {
				a_request.mode = NeuralRendering::ConfiguredRenderingMode(value->get<uint32_t>());
			}
			if (a_request.mode)
				a_request.mode = NeuralRendering::ConfiguredRenderingMode(static_cast<uint32_t>(*a_request.mode));
			if (!a_request.mode) {
				a_error = { { "error", "mode must be full_resolution (0) or reduced_resolution (2); legacy foveated/1 maps to full_resolution" },
					{ "errorCode", "nr_mode_invalid" }, { "field", "mode" } };
				return false;
			}
		}
		if (const auto value = a_args.find("fovOnly"); value != a_args.end()) {
			if (!value->is_boolean()) {
				a_error = { { "error", "fovOnly must be a boolean" }, { "errorCode", "nr_fov_only_invalid" }, { "field", "fovOnly" } };
				return false;
			}
			a_request.fovOnly = value->get<bool>();
		}
		if (const auto value = a_args.find("renderscaleFov"); value != a_args.end()) {
			if (!value->is_boolean()) {
				a_error = { { "error", "renderscaleFov must be a boolean" }, { "errorCode", "nr_renderscale_fov_invalid" }, { "field", "renderscaleFov" } };
				return false;
			}
			a_request.renderscaleFov = value->get<bool>();
		}

		if (const auto value = a_args.find("guidedReconstruction"); value != a_args.end()) {
			if (!value->is_boolean()) {
				a_error = { { "error", "guidedReconstruction must be a boolean" }, { "errorCode", "nr_guided_reconstruction_invalid" }, { "field", "guidedReconstruction" } };
				return false;
			}
			a_request.guidedReconstruction = value->get<bool>();
		}
		for (const auto& [name, destination, maximum] : {
				 std::tuple{ "experimentalShadowTransferPercent", &a_request.experimentalShadowTransferPercent, NeuralRendering::kMaximumShadowTransferPercent },
				 std::tuple{ "experimentalFootprintSubdivisions", &a_request.experimentalFootprintSubdivisions, NeuralRendering::kReconstructionFootprintSubdivisions.back() } }) {
			if (const auto value = a_args.find(name); value != a_args.end()) {
				const auto parsed = NeuralRendering::ParseBoundedInteger(*value, 0u, maximum);
				if (!parsed || (destination == &a_request.experimentalFootprintSubdivisions && !NeuralRendering::ReconstructionTuning::ValidFootprint(*parsed))) {
					a_error = { { "error", "invalid reconstruction experiment range or subdivision" },
						{ "errorCode", "nr_reconstruction_tuning_invalid" }, { "field", name } };
					return false;
				}
				*destination = *parsed;
			}
		}
		if (const auto value = a_args.find("guidedConfidenceRejectionPercent"); value != a_args.end()) {
			const auto percent = NeuralRendering::ParseBoundedInteger(*value, 0u, NeuralRendering::kMaximumGuidedConfidenceRejectionPercent);
			if (!percent) {
				a_error = { { "error", "guidedConfidenceRejectionPercent must be an integer from 0 to 100" },
					{ "errorCode", "nr_guided_confidence_rejection_invalid" }, { "field", "guidedConfidenceRejectionPercent" } };
				return false;
			}
			a_request.guidedConfidenceRejectionPercent = *percent;
		}
		const bool faceAlias = a_args.contains("experimentalFaceDetailProtectionPercent");
		const char* faceField = faceAlias ? "experimentalFaceDetailProtectionPercent" : "faceDetailProtectionPercent";
		if (const auto value = a_args.find(faceField); value != a_args.end()) {
			const auto percent = NeuralRendering::ParseBoundedInteger(*value, 0u, NeuralRendering::kMaximumFaceDetailProtectionPercent);
			if (!percent || (faceAlias && a_args.contains("faceDetailProtectionPercent"))) {
				a_error = { { "error", "faceDetailProtectionPercent must be an integer from 0 to 100; use only one face-protection field" },
					{ "errorCode", "nr_face_detail_protection_invalid" }, { "field", faceField } };
				return false;
			}
			a_request.faceDetailProtectionPercent = *percent;
		}
		if (const auto value = a_args.find("peripheralCompressionPercent"); value != a_args.end()) {
			const auto percent = NeuralRendering::ParseBoundedInteger(*value, 0u, NeuralRendering::kMaximumPeripheralCompressionPercent);
			if (!percent || a_args.contains("peripheralCompression")) {
				a_error = { { "error", "peripheralCompressionPercent must be an integer from 0 to 100 and cannot be combined with peripheralCompression" },
					{ "errorCode", "nr_peripheral_compression_invalid" }, { "field", "peripheralCompressionPercent" } };
				return false;
			}
			a_request.peripheralCompressionPercent = *percent;
		}
		if (const auto value = a_args.find("peripheralCompression"); value != a_args.end()) {
			if (!value->is_boolean()) {
				a_error = { { "error", "peripheralCompression must be a boolean" }, { "errorCode", "nr_peripheral_compression_invalid" }, { "field", "peripheralCompression" } };
				return false;
			}
			a_request.peripheralCompression = value->get<bool>();
		}
		if (const auto value = a_args.find("pauseInCombat"); value != a_args.end()) {
			if (!value->is_boolean()) {
				a_error = { { "error", "pauseInCombat must be a boolean" }, { "errorCode", "nr_pause_in_combat_invalid" }, { "field", "pauseInCombat" } };
				return false;
			}
			a_request.pauseInCombat = value->get<bool>();
		}
		if (const auto value = a_args.find("modelResolutionPercent"); value != a_args.end()) {
			a_request.modelResolutionPercent = NeuralRendering::ParseModelResolutionPercent(*value);
			if (!a_request.modelResolutionPercent) {
				a_error = { { "error", "modelResolutionPercent must be an integer from 30 to 100" },
					{ "errorCode", "nr_model_resolution_invalid" }, { "field", "modelResolutionPercent" } };
				return false;
			}
		}

		for (const auto& [field, minimum, maximum, destination] : {
				 std::tuple{ "centralAreaPercent", NeuralRendering::kMinimumCentralAreaPercent, NeuralRendering::kMaximumCentralAreaPercent, &a_request.centralAreaPercent },
				 std::tuple{ "centralFeatherPixels", 0u, NeuralRendering::kMaximumCentralFeatherPixels, &a_request.centralFeatherPixels } }) {
			if (const auto value = a_args.find(field); value != a_args.end()) {
				*destination = NeuralRendering::ParseBoundedInteger(*value, minimum, maximum);
				if (!*destination) {
					a_error = { { "error", std::format("{} must be an integer from {} to {}", field, minimum, maximum) },
						{ "errorCode", "nr_central_area_invalid" }, { "field", field } };
					return false;
				}
			}
		}

		if (const auto insertionPoint = a_args.find("insertionPoint");
			insertionPoint != a_args.end()) {
			if (!insertionPoint->is_string()) {
				a_error = {
					{ "error", "insertionPoint must be a string" },
					{ "errorCode", "nr_insertion_point_type_invalid" },
					{ "field", "insertionPoint" },
				};
				return false;
			}
			const auto requested = insertionPoint->get<std::string>();
			const auto parsed = NeuralRendering::ParseInsertionPointName(requested);
			if (!parsed) {
				a_error = {
					{ "error", "insertionPoint is not a supported Neural Rendering insertion point" },
					{ "errorCode", "nr_insertion_point_unknown" },
					{ "field", "insertionPoint" },
					{ "requested", requested },
				};
				return false;
			}
			a_request.insertionPoint = *parsed;
		}

		if (const auto preset = a_args.find("preset"); preset != a_args.end()) {
			if (preset->is_number_unsigned()) {
				const auto requested = preset->get<uint64_t>();
				if (requested > 4u) {
					a_error = {
						{ "error", "preset is outside 0..4" },
						{ "errorCode", "nr_preset_out_of_range" },
						{ "field", "preset" },
						{ "requested", requested },
					};
					return false;
				}
				a_request.preset = static_cast<uint32_t>(requested);
			} else if (preset->is_number_integer()) {
				const auto requested = preset->get<int64_t>();
				if (requested < 0 || requested > 4) {
					a_error = {
						{ "error", "preset is outside 0..4" },
						{ "errorCode", "nr_preset_out_of_range" },
						{ "field", "preset" },
						{ "requested", requested },
					};
					return false;
				}
				a_request.preset = static_cast<uint32_t>(requested);
			} else {
				a_error = {
					{ "error", "preset must be an integer" },
					{ "errorCode", "nr_preset_type_invalid" },
					{ "field", "preset" },
				};
				return false;
			}
		}

		if (const auto network = a_args.find("network"); network != a_args.end()) {
			a_request.network = NeuralRendering::ParseBoundedInteger(*network, NeuralRendering::kNetworkDefault, NeuralRendering::kNetworkNewer);
			if (!a_request.network) {
				a_error = {
					{ "error", "network must be an integer in 0..2" },
					{ "errorCode", "nr_network_invalid" },
					{ "field", "network" },
				};
				return false;
			}
		}

		const auto tuningLimits = NeuralRendering::GetTuningLimitsForNetwork(runtimeLimits,
			NeuralRendering::ResolveNetworkPreset(a_request.network.value_or(currentNetwork), networkSelectionSupported));
		const auto parseStrength =
			[&](const char* a_name, std::optional<float>& a_output, float maximum) {
				const auto value = a_args.find(a_name);
				if (value == a_args.end())
					return true;
				if (!value->is_number()) {
					a_error = {
						{ "error", std::format("{} must be a number", a_name) },
						{ "errorCode", "nr_tuning_type_invalid" },
						{ "field", a_name },
					};
					return false;
				}
				const double requested = value->get<double>();
				if (!std::isfinite(requested)) {
					a_error = {
						{ "error", std::format("{} must be finite", a_name) },
						{ "errorCode", "nr_tuning_non_finite" },
						{ "field", a_name },
					};
					return false;
				}
				if (requested < 0.0 || requested > maximum) {
					a_error = {
						{ "error", std::format("{} is outside 0..{} for the selected NR network", a_name, maximum) },
						{ "errorCode", "nr_tuning_out_of_range" },
						{ "field", a_name },
						{ "requested", requested },
						{ "maximum", maximum },
					};
					return false;
				}
				a_output = static_cast<float>(requested);
				return true;
			};
		if (!parseStrength("intensity", a_request.intensity, tuningLimits.intensity) ||
			!parseStrength("localToneStrength", a_request.localToneStrength, tuningLimits.localToneStrength) ||
			!parseStrength("localStructureStrength", a_request.localStructureStrength, tuningLimits.localStructureStrength) ||
			!parseStrength("skinStructureStrength", a_request.skinStructureStrength, tuningLimits.skinStructureStrength)) {
			return false;
		}

		if (const auto value = a_args.find("singleSubrectScale");
			value != a_args.end()) {
			if (!value->is_number()) {
				a_error = {
					{ "error", "singleSubrectScale must be a number" },
					{ "errorCode", "nr_single_subrect_scale_type_invalid" },
					{ "field", "singleSubrectScale" },
				};
				return false;
			}
			const double requested = value->get<double>();
			if (!std::isfinite(requested) || requested < 0.25 || requested > 1.0) {
				a_error = {
					{ "error", "singleSubrectScale is outside 0.25..1" },
					{ "errorCode", "nr_single_subrect_scale_out_of_range" },
					{ "field", "singleSubrectScale" },
					{ "requested", requested },
				};
				return false;
			}
			a_request.singleSubrectScale = static_cast<float>(requested);
		}

		if (const auto style = a_args.find("style"); style != a_args.end()) {
			if (style->is_number_unsigned()) {
				const auto requested = style->get<uint64_t>();
				if (requested > NeuralRendering::kMaximumStyle) {
					a_error = {
						{ "error", "style is outside 0..2 (0 Standard, 1 Natural, 2 Cinematic)" },
						{ "errorCode", "nr_style_out_of_range" },
						{ "field", "style" },
						{ "requested", requested },
					};
					return false;
				}
				a_request.style = static_cast<uint32_t>(requested);
			} else if (style->is_number_integer()) {
				const auto requested = style->get<int64_t>();
				if (requested < 0 || requested > NeuralRendering::kMaximumStyle) {
					a_error = {
						{ "error", "style is outside 0..2 (0 Standard, 1 Natural, 2 Cinematic)" },
						{ "errorCode", "nr_style_out_of_range" },
						{ "field", "style" },
						{ "requested", requested },
					};
					return false;
				}
				a_request.style = static_cast<uint32_t>(requested);
			} else {
				a_error = {
					{ "error", "style must be an integer" },
					{ "errorCode", "nr_style_type_invalid" },
					{ "field", "style" },
				};
				return false;
			}
		}

		const auto parseBoolean =
			[&](const char* a_name, std::optional<bool>& a_output) {
				const auto value = a_args.find(a_name);
				if (value == a_args.end())
					return true;
				if (!value->is_boolean()) {
					a_error = { { "error", std::format("{} must be a boolean", a_name) } };
					return false;
				}
				a_output = value->get<bool>();
				return true;
			};
		if (!parseBoolean("parallelEyes", a_request.parallelEyes) ||
			!parseBoolean("prewarmEnabled", a_request.prewarmEnabled) ||
			!parseBoolean("pressureResolutionEnabled", a_request.pressureResolutionEnabled) ||
			!parseBoolean("batchedStereo", a_request.batchedStereo) ||
			!parseBoolean("directCommit", a_request.directCommit) ||
			!parseBoolean("optimizedStereoPath", a_request.legacyOptimizedStereoPath) ||
			!parseBoolean("useAutoMask", a_request.useAutoMask) ||
			!parseBoolean("experimentalPerChannelClamping", a_request.experimentalPerChannelClamping) ||
			!parseBoolean("experimentalDepthSampleMotion", a_request.experimentalDepthSampleMotion) ||
			!parseBoolean("uiCorrection", a_request.uiCorrection) ||
			!parseBoolean("characterEnabled", a_request.characterEnabled) ||
			!parseBoolean("characterSceneStrengthsEnabled", a_request.characterSceneStrengthsEnabled) ||
			!parseBoolean("experimentalCurrentContext", a_request.experimentalCurrentContext) ||
			!parseBoolean("experimentalGpuMaskSupport", a_request.experimentalGpuMaskSupport) ||
			!parseBoolean(
				"characterVisualIsolationEnabled",
				a_request.characterVisualIsolationEnabled) ||
			!parseBoolean("characterFaces", a_request.characterFaces) ||
			!parseBoolean("characterSkin", a_request.characterSkin) ||
			!parseBoolean("characterHair", a_request.characterHair) ||
			!parseBoolean("characterHumans", a_request.characterHumans) ||
			!parseBoolean("characterOtherHumanoids", a_request.characterOtherHumanoids) ||
			!parseBoolean("characterCreatures", a_request.characterCreatures) ||
			!parseBoolean("characterAnimals", a_request.characterAnimals) ||
			!parseBoolean("characterOtherActors", a_request.characterOtherActors) ||
			!parseBoolean("characterArmor", a_request.characterArmor) ||
			!parseBoolean("characterWeapons", a_request.characterWeapons) ||
			!parseBoolean("characterProviderBlending", a_request.characterProviderBlending) ||
			!parseBoolean("characterPackedCrops", a_request.characterPackedCrops) ||
			!parseBoolean(
				"characterAdaptiveRoiSelection",
				a_request.characterAdaptiveRoiSelection) ||
			!parseBoolean(
				"characterDepthAwareFeather",
				a_request.characterDepthAwareFeather) ||
			!parseBoolean(
				"characterVisibilityDepthTest",
				a_request.characterVisibilityDepthTest)) {
			return false;
		}

		const auto parseCharacterFloat =
			[&](
				const char* a_name,
				double a_minimum,
				double a_maximum,
				std::optional<float>& a_output) {
				const auto value = a_args.find(a_name);
				if (value == a_args.end())
					return true;
				if (!value->is_number()) {
					a_error = {
						{ "error", std::format("{} must be a number", a_name) },
						{ "errorCode", "nr_character_number_type_invalid" },
						{ "field", a_name },
					};
					return false;
				}
				const double requested = value->get<double>();
				if (!std::isfinite(requested)) {
					a_error = {
						{ "error", std::format("{} must be finite", a_name) },
						{ "errorCode", "nr_character_number_non_finite" },
						{ "field", a_name },
					};
					return false;
				}
				if (requested < a_minimum || requested > a_maximum) {
					a_error = {
						{ "error", std::format("{} is outside {}..{}", a_name, a_minimum, a_maximum) },
						{ "errorCode", "nr_character_number_out_of_range" },
						{ "field", a_name },
						{ "requested", requested },
						{ "minimum", a_minimum },
						{ "maximum", a_maximum },
					};
					return false;
				}
				a_output = static_cast<float>(requested);
				return true;
			};
		const auto parseCharacterUint =
			[&](
				const char* a_name,
				std::uint32_t a_minimum,
				std::uint32_t a_maximum,
				std::optional<std::uint32_t>& a_output) {
				const auto value = a_args.find(a_name);
				if (value == a_args.end())
					return true;
				std::uint64_t requested = 0;
				if (value->is_number_unsigned()) {
					requested = value->get<std::uint64_t>();
				} else if (value->is_number_integer()) {
					const auto signedValue = value->get<std::int64_t>();
					if (signedValue < 0) {
						a_error = {
							{ "error", std::format("{} is outside {}..{}", a_name, a_minimum, a_maximum) },
							{ "errorCode", "nr_character_integer_out_of_range" },
							{ "field", a_name },
							{ "requested", signedValue },
							{ "minimum", a_minimum },
							{ "maximum", a_maximum },
						};
						return false;
					}
					requested = static_cast<std::uint64_t>(signedValue);
				} else {
					a_error = {
						{ "error", std::format("{} must be an integer", a_name) },
						{ "errorCode", "nr_character_integer_type_invalid" },
						{ "field", a_name },
					};
					return false;
				}
				if (requested < a_minimum || requested > a_maximum) {
					a_error = {
						{ "error", std::format("{} is outside {}..{}", a_name, a_minimum, a_maximum) },
						{ "errorCode", "nr_character_integer_out_of_range" },
						{ "field", a_name },
						{ "requested", requested },
						{ "minimum", a_minimum },
						{ "maximum", a_maximum },
					};
					return false;
				}
				a_output = static_cast<std::uint32_t>(requested);
				return true;
			};

		if (!parseCharacterFloat("characterFocusScale", FoveatedCommon::kCenterScaleMin, FoveatedCommon::kCenterScaleMax, a_request.characterFocusScale) ||
			!parseCharacterFloat(
				"characterFaceStrength",
				NeuralRendering::CharacterPolicy::kMinimumStrength,
				NeuralRendering::CharacterPolicy::kMaximumStrength,
				a_request.characterFaceStrength) ||
			!parseCharacterFloat(
				"characterSkinStrength",
				NeuralRendering::CharacterPolicy::kMinimumStrength,
				NeuralRendering::CharacterPolicy::kMaximumStrength,
				a_request.characterSkinStrength) ||
			!parseCharacterFloat(
				"characterHairStrength",
				NeuralRendering::CharacterPolicy::kMinimumStrength,
				NeuralRendering::CharacterPolicy::kMaximumStrength,
				a_request.characterHairStrength) ||
			!parseCharacterFloat(
				"characterArmorStrength",
				NeuralRendering::CharacterPolicy::kMinimumStrength,
				NeuralRendering::CharacterPolicy::kMaximumStrength,
				a_request.characterArmorStrength) ||
			!parseCharacterFloat(
				"characterWeaponsStrength",
				NeuralRendering::CharacterPolicy::kMinimumStrength,
				NeuralRendering::CharacterPolicy::kMaximumStrength,
				a_request.characterWeaponsStrength) ||
			!parseCharacterFloat(
				"characterMaximumDistanceMeters",
				NeuralRendering::CharacterPolicy::kMinimumDistanceMeters,
				NeuralRendering::CharacterPolicy::kMaximumDistanceMeters,
				a_request.characterMaximumDistanceMeters) ||
			!parseCharacterFloat(
				"characterRoiMargin",
				NeuralRendering::CharacterPolicy::kMinimumRoiMargin,
				NeuralRendering::CharacterPolicy::kMaximumRoiMargin,
				a_request.characterRoiMargin) ||
			!parseCharacterFloat(
				"characterFeatherDepthThreshold", 0.0,
				NeuralRendering::CharacterPolicy::kMaximumFeatherDepthThreshold,
				a_request.characterFeatherDepthThreshold) ||
			!parseCharacterUint("characterCropMode", 0, 2, a_request.characterCropMode) ||
			!parseCharacterUint(
				"characterMinimumFacePixelSize",
				NeuralRendering::CharacterPolicy::kMinimumFacePixelSize,
				NeuralRendering::CharacterPolicy::kMaximumFacePixelSize,
				a_request.characterMinimumFacePixelSize) ||
			!parseCharacterUint(
				"characterRoiHoldFrames", 0u,
				NeuralRendering::CharacterPolicy::kMaximumRoiHoldFrames,
				a_request.characterRoiHoldFrames) ||
			!parseCharacterUint(
				"characterFeatherRadius", 0u,
				NeuralRendering::CharacterPolicy::kMaximumFeatherRadius,
				a_request.characterFeatherRadius)) {
			return false;
		}

		if (const auto debugView = a_args.find("characterDebugView");
			debugView != a_args.end()) {
			if (!debugView->is_string()) {
				a_error = {
					{ "error", "characterDebugView must be a string" },
					{ "errorCode", "nr_character_debug_view_type_invalid" },
					{ "field", "characterDebugView" },
				};
				return false;
			}
			const auto requested = debugView->get<std::string>();
			if (requested == "off") {
				a_request.characterDebugView = NeuralRendering::CharacterDebugView::Off;
			} else if (requested == "character_mask") {
				a_request.characterDebugView =
					NeuralRendering::CharacterDebugView::CharacterMask;
			} else if (requested == "roi_rectangles") {
				a_request.characterDebugView =
					NeuralRendering::CharacterDebugView::RoiRectangles;
			} else if (requested == "dlss5_output") {
				a_request.characterDebugView =
					NeuralRendering::CharacterDebugView::Dlss5Output;
			} else {
				a_error = {
					{ "error", "characterDebugView is not supported" },
					{ "errorCode", "nr_character_debug_view_unknown" },
					{ "field", "characterDebugView" },
					{ "requested", requested },
				};
				return false;
			}
		}

		if (const auto maskTestMode = a_args.find("characterMaskTestMode");
			maskTestMode != a_args.end()) {
			if (!maskTestMode->is_string()) {
				a_error = {
					{ "error", "characterMaskTestMode must be a string" },
					{ "errorCode", "nr_character_mask_test_mode_type_invalid" },
					{ "field", "characterMaskTestMode" },
				};
				return false;
			}
			const auto requested = maskTestMode->get<std::string>();
			if (requested == "authored") {
				a_request.characterMaskTestMode =
					NeuralRendering::CharacterMaskTestMode::Authored;
			} else if (requested == "force_zero") {
				a_request.characterMaskTestMode =
					NeuralRendering::CharacterMaskTestMode::ForceZero;
			} else if (requested == "force_one") {
				a_request.characterMaskTestMode =
					NeuralRendering::CharacterMaskTestMode::ForceOne;
			} else if (requested == "force_half") {
				a_request.characterMaskTestMode =
					NeuralRendering::CharacterMaskTestMode::ForceHalf;
			} else if (requested == "invert_authored") {
				a_request.characterMaskTestMode =
					NeuralRendering::CharacterMaskTestMode::InvertAuthored;
			} else if (requested == "authored_without_visibility_depth") {
				a_request.characterMaskTestMode =
					NeuralRendering::CharacterMaskTestMode::AuthoredWithoutVisibilityDepth;
			} else {
				a_error = {
					{ "error", "characterMaskTestMode is not supported" },
					{ "errorCode", "nr_character_mask_test_mode_unknown" },
					{ "field", "characterMaskTestMode" },
					{ "requested", requested },
				};
				return false;
			}
		}

		if (const auto implementation = a_args.find("implementation");
			implementation != a_args.end()) {
			if (!implementation->is_string()) {
				a_error = { { "error", "implementation must be a string" } };
				return false;
			}
			a_request.implementation = implementation->get<std::string>();
			const auto parsed =
				NeuralRendering::ParseImplementationName(*a_request.implementation);
			if (!parsed) {
				a_error = {
					{ "error", "implementation is not a supported Neural Rendering lane" },
					{ "errorCode", "nr_implementation_unknown" },
				};
				return false;
			}
			a_request.batchedStereo = parsed->batchedStereo;
			a_request.directCommit = parsed->directCommit;
		}
		if (a_request.implementation &&
			(a_args.contains("batchedStereo") ||
				a_args.contains("directCommit") ||
				a_args.contains("optimizedStereoPath"))) {
			a_error = {
				{ "error", "implementation cannot be combined with batchedStereo, directCommit, or optimizedStereoPath" },
				{ "errorCode", "nr_implementation_controls_ambiguous" },
			};
			return false;
		}
		if (a_request.legacyOptimizedStereoPath &&
			(a_request.batchedStereo || a_request.directCommit)) {
			a_error = {
				{ "error", "optimizedStereoPath cannot be combined with batchedStereo or directCommit" },
				{ "errorCode", "nr_implementation_controls_ambiguous" },
			};
			return false;
		}
		if (a_request.uiCorrection && *a_request.uiCorrection) {
			a_error = {
				{ "error", "neural UI correction requires unimplemented UI resources" },
				{ "errorCode", "nr_ui_correction_unsupported" },
			};
			return false;
		}
		if (!a_request.HasAnyControl()) {
			a_error = {
				{ "error", "nr_configure requires at least one Neural Rendering control" },
				{ "errorCode", "nr_configure_empty" },
			};
			return false;
		}
		return true;
	}

	bool TryValidateNeuralRenderingPlacement(const NeuralRenderingConfigurationRequest& request,
		NeuralRendering::RenderingMode mode, json& error)
	{
		const auto required = NeuralRendering::ResolveInsertionPoint(mode);
		if (!request.insertionPoint || *request.insertionPoint == required)
			return true;
		error = { { "ok", false }, { "error", "Insertion point is fixed by the Neural Rendering mode" },
			{ "errorCode", "nr_insertion_point_conflict" }, { "action", "nr_configure" },
			{ "field", "insertionPoint" }, { "requiredValue", NeuralRendering::GetInsertionPointName(required) },
			{ "settingsChanged", false } };
		return false;
	}

	bool TryValidateNeuralRenderingCoverage(const NeuralRenderingConfigurationRequest& request, bool sharedMask, json& error)
	{
		if ((request.fovOnly && *request.fovOnly != sharedMask) ||
			(request.renderscaleFov && *request.renderscaleFov != sharedMask)) {
			error = { { "ok", false }, { "mutationApplied", false }, { "settingsChanged", false },
				{ "errorCode", "nr_coverage_inherited" },
				{ "error", "NR coverage follows VR FOV. Use foveation_configure to change the shared mask; fovOnly and renderscaleFov are compatibility assertions." } };
			return false;
		}
		return true;
	}

	struct FoveationConfigurationRequest
	{
		std::optional<bool> foveatedEnabled;
		std::optional<bool> peripheryTaaEnabled;
		std::optional<float> fovOnlyCenterScale;
		std::optional<float> fovOnlyOuterFeather;
		std::optional<bool> disableOuterFeather;
		std::optional<float> peripheryTaaCenterScale;
		std::optional<float> peripheryTaaOuterScale;
		std::optional<float> centerHorizontalScale;
		std::optional<float> leftEyeOffsetX;
		std::optional<float> leftEyeOffsetY;
		std::optional<float> rightEyeOffsetX;
		std::optional<float> rightEyeOffsetY;
		std::optional<float> peripheryTaaBlendFeather;
		std::optional<float> neuralFinalLdrBlendFeather;
		std::optional<bool> maskVisualization;
		std::optional<bool> maskBinocularGapVisualization;
		std::optional<bool> calibrateMasks;
		std::optional<bool> maskSetupFinished;
		std::optional<bool> automaticHeadsetSetup;
		std::optional<float> automaticMaskScaling;

		[[nodiscard]] bool HasSettingsControl() const noexcept
		{
			return foveatedEnabled || peripheryTaaEnabled || fovOnlyCenterScale || fovOnlyOuterFeather || disableOuterFeather ||
			       peripheryTaaCenterScale || peripheryTaaOuterScale ||
			       centerHorizontalScale ||
			       leftEyeOffsetX || leftEyeOffsetY || rightEyeOffsetX ||
			       rightEyeOffsetY || peripheryTaaBlendFeather || neuralFinalLdrBlendFeather ||
			       maskVisualization || maskSetupFinished || calibrateMasks || automaticHeadsetSetup || automaticMaskScaling;
		}

		[[nodiscard]] bool HasAnyControl() const noexcept
		{
			return HasSettingsControl() || maskBinocularGapVisualization.has_value();
		}
	};

	constexpr std::array kFoveationConfigureFields{
		std::string_view{ "action" },
		std::string_view{ "foveatedEnabled" },
		std::string_view{ "peripheryTaaEnabled" },
		std::string_view{ "fovOnlyCenterScale" },
		std::string_view{ "fovOnlyOuterFeather" },
		std::string_view{ "disableOuterFeather" },
		std::string_view{ "peripheryTaaCenterScale" },
		std::string_view{ "peripheryTaaOuterScale" },
		std::string_view{ "centerHorizontalScale" },
		std::string_view{ "leftEyeOffsetX" },
		std::string_view{ "leftEyeOffsetY" },
		std::string_view{ "rightEyeOffsetX" },
		std::string_view{ "rightEyeOffsetY" },
		std::string_view{ "peripheryTaaBlendFeather" },
		std::string_view{ "neuralFinalLdrBlendFeather" },
		std::string_view{ "maskVisualization" },
		std::string_view{ "maskBinocularGapVisualization" },
		std::string_view{ "calibrateMasks" },
		std::string_view{ "maskSetupFinished" },
		std::string_view{ "automaticHeadsetSetup" },
		std::string_view{ "automaticMaskScaling" },
	};
	constexpr std::array kFoveationCycleFields{
		std::string_view{ "action" },
		std::string_view{ "control" },
		std::string_view{ "valueIndex" },
	};

	template <std::size_t N>
	bool TryValidateFoveationActionFields(
		const json& a_args,
		const std::array<std::string_view, N>& a_allowedFields,
		json& a_error)
	{
		return TryValidateActionFields(
			a_args,
			a_allowedFields,
			"this foveation action",
			"foveation_request_field_unknown",
			a_error);
	}

	bool TryParseFoveationBoolean(
		const json& a_args,
		const char* a_name,
		std::optional<bool>& a_output,
		json& a_error)
	{
		const auto value = a_args.find(a_name);
		if (value == a_args.end())
			return true;
		if (!value->is_boolean()) {
			a_error = {
				{ "error", std::format("{} must be a boolean", a_name) },
				{ "errorCode", "foveation_boolean_type_invalid" },
				{ "field", a_name },
			};
			return false;
		}
		a_output = value->get<bool>();
		return true;
	}

	bool TryParseFoveationFloat(
		const json& a_args,
		const char* a_name,
		double a_minimum,
		double a_maximum,
		std::optional<float>& a_output,
		json& a_error)
	{
		const auto value = a_args.find(a_name);
		if (value == a_args.end())
			return true;
		if (!value->is_number()) {
			a_error = {
				{ "error", std::format("{} must be a number", a_name) },
				{ "errorCode", "foveation_number_type_invalid" },
				{ "field", a_name },
			};
			return false;
		}

		const double requested = value->get<double>();
		if (!std::isfinite(requested)) {
			a_error = {
				{ "error", std::format("{} must be finite", a_name) },
				{ "errorCode", "foveation_number_non_finite" },
				{ "field", a_name },
			};
			return false;
		}
		if (requested < a_minimum || requested > a_maximum) {
			a_error = {
				{ "error", std::format("{} is outside {}..{}", a_name, a_minimum, a_maximum) },
				{ "errorCode", "foveation_number_out_of_range" },
				{ "field", a_name },
				{ "requested", requested },
				{ "minimum", a_minimum },
				{ "maximum", a_maximum },
			};
			return false;
		}

		a_output = static_cast<float>(requested);
		return true;
	}

	bool TryParseFoveationConfiguration(
		const json& a_args,
		FoveationConfigurationRequest& a_request,
		json& a_error)
	{
		if (!TryValidateFoveationActionFields(
				a_args, kFoveationConfigureFields, a_error) ||
			!TryParseFoveationBoolean(a_args, "foveatedEnabled", a_request.foveatedEnabled, a_error) ||
			!TryParseFoveationBoolean(a_args, "peripheryTaaEnabled", a_request.peripheryTaaEnabled, a_error) ||
			!TryParseFoveationFloat(a_args, "fovOnlyCenterScale", kCenterScaleRequestMin, kCenterScaleRequestMax, a_request.fovOnlyCenterScale, a_error) ||
			!TryParseFoveationFloat(a_args, "fovOnlyOuterFeather", kBlendFeatherRequestMin, kBlendFeatherRequestMax, a_request.fovOnlyOuterFeather, a_error) ||
			!TryParseFoveationBoolean(a_args, "disableOuterFeather", a_request.disableOuterFeather, a_error) ||
			!TryParseFoveationFloat(a_args, "peripheryTaaCenterScale", kCenterScaleRequestMin, kCenterScaleRequestMax, a_request.peripheryTaaCenterScale, a_error) ||
			!TryParseFoveationFloat(a_args, "peripheryTaaOuterScale", kPeripheryTAAOuterScaleRequestMin, kPeripheryTAAOuterScaleRequestMax, a_request.peripheryTaaOuterScale, a_error) ||
			!TryParseFoveationFloat(a_args, "centerHorizontalScale", kCenterHorizontalScaleRequestMin, kCenterHorizontalScaleRequestMax, a_request.centerHorizontalScale, a_error) ||
			!TryParseFoveationFloat(a_args, "leftEyeOffsetX", kManualOffsetRequestMin, kManualOffsetRequestMax, a_request.leftEyeOffsetX, a_error) ||
			!TryParseFoveationFloat(a_args, "leftEyeOffsetY", kManualOffsetRequestMin, kManualOffsetRequestMax, a_request.leftEyeOffsetY, a_error) ||
			!TryParseFoveationFloat(a_args, "rightEyeOffsetX", kManualOffsetRequestMin, kManualOffsetRequestMax, a_request.rightEyeOffsetX, a_error) ||
			!TryParseFoveationFloat(a_args, "rightEyeOffsetY", kManualOffsetRequestMin, kManualOffsetRequestMax, a_request.rightEyeOffsetY, a_error) ||
			!TryParseFoveationFloat(a_args, "peripheryTaaBlendFeather", kBlendFeatherRequestMin, kBlendFeatherRequestMax, a_request.peripheryTaaBlendFeather, a_error) ||
			!TryParseFoveationFloat(a_args, "neuralFinalLdrBlendFeather", kBlendFeatherRequestMin, kBlendFeatherRequestMax, a_request.neuralFinalLdrBlendFeather, a_error) ||
			!TryParseFoveationBoolean(a_args, "maskVisualization", a_request.maskVisualization, a_error) ||
			!TryParseFoveationBoolean(a_args, "maskBinocularGapVisualization", a_request.maskBinocularGapVisualization, a_error) ||
			!TryParseFoveationBoolean(a_args, "maskSetupFinished", a_request.maskSetupFinished, a_error) ||
			!TryParseFoveationBoolean(a_args, "calibrateMasks", a_request.calibrateMasks, a_error) ||
			!TryParseFoveationBoolean(a_args, "automaticHeadsetSetup", a_request.automaticHeadsetSetup, a_error) ||
			!TryParseFoveationFloat(a_args, "automaticMaskScaling", FoveatedMaskCalibration::kMinimumPercent,
				FoveatedMaskCalibration::kMaximumPercent, a_request.automaticMaskScaling, a_error)) {
			return false;
		}

		if (a_request.maskSetupFinished && (!*a_request.maskSetupFinished || a_args.size() != (a_args.contains("expectedBuildId") ? 3u : 2u))) {
			a_error = { { "error", "Use maskSetupFinished=true as a separate confirmation after checking FOV-only coverage" },
				{ "errorCode", "foveation_confirmation_control_conflict" } };
			return false;
		}
		if ((a_request.automaticHeadsetSetup && (!*a_request.automaticHeadsetSetup || a_request.calibrateMasks || a_request.automaticMaskScaling ||
													a_request.peripheryTaaEnabled || a_request.fovOnlyCenterScale || a_request.peripheryTaaCenterScale || a_request.peripheryTaaOuterScale ||
													a_request.centerHorizontalScale || a_request.leftEyeOffsetX || a_request.leftEyeOffsetY || a_request.rightEyeOffsetX ||
													a_request.rightEyeOffsetY || a_request.peripheryTaaBlendFeather)) ||
			(a_request.calibrateMasks && (!*a_request.calibrateMasks || a_request.automaticMaskScaling)) ||
			(a_request.automaticMaskScaling && (a_request.fovOnlyCenterScale || a_request.fovOnlyOuterFeather || a_request.disableOuterFeather || a_request.peripheryTaaCenterScale ||
												   a_request.peripheryTaaOuterScale || a_request.centerHorizontalScale || a_request.leftEyeOffsetX ||
												   a_request.leftEyeOffsetY || a_request.rightEyeOffsetX || a_request.rightEyeOffsetY || a_request.peripheryTaaBlendFeather))) {
			a_error = { { "error", "Use automaticHeadsetSetup=true, calibrateMasks=true or automaticMaskScaling separately; headset setup and scaling cannot combine with manual geometry edits" },
				{ "errorCode", "foveation_calibration_control_conflict" } };
			return false;
		}
		if (!a_request.HasAnyControl()) {
			a_error = {
				{ "error", "foveation_configure requires at least one foveation control" },
				{ "errorCode", "foveation_configure_empty" },
			};
			return false;
		}
		return true;
	}

	void ApplyFoveationRequest(
		Upscaling::Settings& a_settings,
		const FoveationConfigurationRequest& a_request)
	{
		if (a_request.foveatedEnabled)
			a_settings.foveatedVendorDispatch = *a_request.foveatedEnabled;
		if (a_request.peripheryTaaEnabled)
			a_settings.periphery_taa_enable = *a_request.peripheryTaaEnabled;
		if (a_request.fovOnlyCenterScale)
			a_settings.foveatedCenterArea = *a_request.fovOnlyCenterScale;
		if (a_request.fovOnlyOuterFeather)
			a_settings.foveatedOuterBlendFeather = *a_request.fovOnlyOuterFeather;
		if (a_request.disableOuterFeather)
			a_settings.foveatedDisableOuterFeather = *a_request.disableOuterFeather;
		if (a_request.peripheryTaaCenterScale)
			a_settings.periphery_taa_center_area = *a_request.peripheryTaaCenterScale;
		if (a_request.peripheryTaaOuterScale)
			a_settings.periphery_taa_outer_scale = *a_request.peripheryTaaOuterScale;
		if (a_request.centerHorizontalScale)
			a_settings.foveatedCenterHorizontalScale = *a_request.centerHorizontalScale;
		if (a_request.leftEyeOffsetX)
			a_settings.foveatedLeftEyeMaskOffsetX = *a_request.leftEyeOffsetX;
		if (a_request.leftEyeOffsetY)
			a_settings.foveatedLeftEyeMaskOffsetY = *a_request.leftEyeOffsetY;
		if (a_request.rightEyeOffsetX)
			a_settings.foveatedRightEyeMaskOffsetX = *a_request.rightEyeOffsetX;
		if (a_request.rightEyeOffsetY)
			a_settings.foveatedRightEyeMaskOffsetY = *a_request.rightEyeOffsetY;
		if (a_request.peripheryTaaBlendFeather)
			a_settings.periphery_taa_center_blend_feather = *a_request.peripheryTaaBlendFeather;
		if (a_request.neuralFinalLdrBlendFeather)
			a_settings.neuralRenderingBlendFeather = *a_request.neuralFinalLdrBlendFeather;
		if (a_request.maskVisualization)
			a_settings.foveatedPeripheryMaskVisualization = *a_request.maskVisualization;
	}

	bool HasSameFoveationControls(
		const Upscaling::Settings& a_left,
		const Upscaling::Settings& a_right)
	{
		return a_left.foveatedVendorDispatch == a_right.foveatedVendorDispatch &&
		       a_left.periphery_taa_enable == a_right.periphery_taa_enable &&
		       a_left.foveatedCenterArea == a_right.foveatedCenterArea &&
		       a_left.foveatedOuterBlendFeather == a_right.foveatedOuterBlendFeather &&
		       a_left.foveatedDisableOuterFeather == a_right.foveatedDisableOuterFeather &&
		       a_left.periphery_taa_center_area == a_right.periphery_taa_center_area &&
		       a_left.periphery_taa_outer_scale == a_right.periphery_taa_outer_scale &&
		       a_left.foveatedCenterHorizontalScale == a_right.foveatedCenterHorizontalScale &&
		       a_left.foveatedLeftEyeMaskOffsetX == a_right.foveatedLeftEyeMaskOffsetX &&
		       a_left.foveatedLeftEyeMaskOffsetY == a_right.foveatedLeftEyeMaskOffsetY &&
		       a_left.foveatedRightEyeMaskOffsetX == a_right.foveatedRightEyeMaskOffsetX &&
		       a_left.foveatedRightEyeMaskOffsetY == a_right.foveatedRightEyeMaskOffsetY &&
		       a_left.periphery_taa_center_blend_feather == a_right.periphery_taa_center_blend_feather &&
		       a_left.neuralRenderingBlendFeather == a_right.neuralRenderingBlendFeather &&
		       a_left.foveatedPeripheryMaskVisualization == a_right.foveatedPeripheryMaskVisualization &&
		       a_left.foveatedCalibrationReference == a_right.foveatedCalibrationReference &&
		       a_left.foveatedMaskSetup == a_right.foveatedMaskSetup &&
		       a_left.foveatedAutomaticMaskScaling == a_right.foveatedAutomaticMaskScaling;
	}

	json ApplyFoveationConfiguration(
		Upscaling& a_upscaling,
		const FoveationConfigurationRequest& a_request,
		const char* a_action,
		bool a_rejectNoOp,
		json a_response = json::object())
	{
		const auto previousSettings = a_upscaling.settings;
		auto requestedSettings = previousSettings;
		if (a_request.HasSettingsControl()) {
			auto reject = [&](const char* code, const char* message) {
				a_response["action"] = a_action;
				a_response["ok"] = false;
				a_response["settingsChanged"] = false;
				a_response["mutationApplied"] = false;
				a_response["errorCode"] = code;
				a_response["error"] = message;
				return a_response;
			};
			if (Upscaling::IsNeuralRenderingEnabled(previousSettings) && a_request.peripheryTaaEnabled.value_or(false)) {
				return reject("foveation_taa_incompatible_with_nr", "NR requires FOV centre without TAA; set both eye masks precisely");
			}
			if (a_request.peripheryTaaEnabled.value_or(previousSettings.periphery_taa_enable) &&
				(a_request.fovOnlyCenterScale || a_request.fovOnlyOuterFeather || a_request.centerHorizontalScale ||
					a_request.leftEyeOffsetX || a_request.leftEyeOffsetY || a_request.rightEyeOffsetX || a_request.rightEyeOffsetY ||
					a_request.automaticHeadsetSetup || a_request.calibrateMasks || a_request.automaticMaskScaling)) {
				return reject("foveation_outer_mask_locked", "Return to FOV only before changing the confirmed outer mask");
			}
			ApplyFoveationRequest(requestedSettings, a_request);
			if (requestedSettings.periphery_taa_enable && FoveatedMaskCalibration::HasLegacyTaaProfile(previousSettings) &&
				!FoveatedMaskCalibration::HasLegacyTaaProfile(requestedSettings))
				return reject("foveation_legacy_profile_locked", "The saved legacy TAA profile is preserved. Select FOV only and finish mask setup before changing its geometry.");
			Upscaling::ApplyNeuralRenderingFovConstraint(requestedSettings);
			if (a_request.automaticHeadsetSetup.value_or(false) || a_request.calibrateMasks.value_or(false) || a_request.automaticMaskScaling) {
				std::string error;
				const auto captureMode = a_request.automaticHeadsetSetup.value_or(false) ? FoveatedMaskCalibration::CaptureMode::Headset :
				                         a_request.calibrateMasks.value_or(false)        ? FoveatedMaskCalibration::CaptureMode::Manual :
				                                                                           FoveatedMaskCalibration::CaptureMode::Reuse;
				if (!a_upscaling.PrepareFoveatedMaskCalibration(requestedSettings, captureMode,
						a_request.automaticMaskScaling.value_or(captureMode == FoveatedMaskCalibration::CaptureMode::Headset ?
																	100.0f :
																	requestedSettings.foveatedAutomaticMaskScaling),
						error)) {
					return reject("foveation_calibration_failed", error.c_str());
				}
			}
			if (a_request.maskSetupFinished.value_or(false)) {
				std::string error;
				if (!a_upscaling.ConfirmFoveatedMaskSetup(requestedSettings, error))
					return reject("foveation_confirmation_failed", error.c_str());
			}
			if (requestedSettings.periphery_taa_enable && !FoveatedMaskCalibration::HasPeripheryTaaSetup(requestedSettings))
				return reject("foveation_fov_only_setup_required", "Fit FOV only, then explicitly confirm maskSetupFinished=true before enabling FOV + TAA.");
			const float minimumInner = FoveatedMaskCalibration::MinimumInnerScale(requestedSettings);
			if (a_request.peripheryTaaCenterScale && !FoveatedMaskCalibration::HasLegacyTaaProfile(requestedSettings) &&
				(*a_request.peripheryTaaCenterScale < minimumInner || *a_request.peripheryTaaCenterScale > requestedSettings.foveatedCenterArea))
				return reject("foveation_inner_scale_out_of_range", "TAA inner size must fit inside the inherited FOV-only boundary and preserve its feather support.");
			FoveatedMaskCalibration::InheritFovOnlyBoundary(requestedSettings);
			if (a_request.peripheryTaaOuterScale && std::abs(*a_request.peripheryTaaOuterScale - requestedSettings.periphery_taa_outer_scale) > 1e-6f)
				return reject("foveation_inherited_control", "TAA outer scale is inherited from the confirmed FOV-only mask; adjust only centre size and inner feather.");
			NeuralRendering::NormalizeRenderingCoverage(requestedSettings, globals::game::isVR);
		}
		const bool requestedSettingsChanged = !HasSameFoveationControls(
			previousSettings, requestedSettings);
		const bool requestedBinocularGapVisualization = a_request.maskBinocularGapVisualization.value_or(a_upscaling.foveatedMaskBinocularGapVisualization);
		const bool requestedPreviewChanged = requestedBinocularGapVisualization != a_upscaling.foveatedMaskBinocularGapVisualization;
		const uint32_t mutationFrame = globals::state ?
		                                   globals::state->frameCount :
		                                   0u;
		const uint32_t measurementSafeFromFrame = mutationFrame ==
		                                                  std::numeric_limits<uint32_t>::max() ?
		                                              mutationFrame :
		                                              mutationFrame + 1u;

		a_response["action"] = a_action;
		a_response["mutationFrame"] = mutationFrame;
		a_response["executionClaimed"] = false;
		a_response["requestedSettingsChanged"] = requestedSettingsChanged;
		a_response["settingsChanged"] = false;
		a_response["requestedPreviewChanged"] = requestedPreviewChanged;
		a_response["previewChanged"] = false;
		a_response["noOp"] = !requestedSettingsChanged && !requestedPreviewChanged;
		a_response["historyResetRequested"] = false;
		a_response["frameScopedStateInvalidated"] = false;
		a_response["effectiveNotBeforeFrame"] = nullptr;
		a_response["measurementSafeFromFrame"] = nullptr;

		if (!requestedSettingsChanged && !requestedPreviewChanged) {
			if (a_rejectNoOp) {
				a_response["error"] = "requested foveation settings already match the active settings";
				a_response["errorCode"] = "foveation_configure_noop";
			}
			a_response["neuralSettingsTransitionAttempted"] = false;
			a_response["transitionSucceeded"] = true;
			a_response["neuralRendering"] = NeuralRenderingStatusJson(a_upscaling);
			return a_response;
		}

		const bool neuralSettingsChanged = requestedSettingsChanged &&
		                                   !Upscaling::HasSameNeuralRenderingSettingsKey(
											   previousSettings, requestedSettings);
		if (requestedSettingsChanged) {
			a_upscaling.settings = requestedSettings;
			a_upscaling.InvalidateFrameScopedUpscalingState();
			a_upscaling.RequestHistoryReset();
		}
		a_response["settingsChanged"] = requestedSettingsChanged;
		a_response["historyResetRequested"] = requestedSettingsChanged;
		a_response["frameScopedStateInvalidated"] = requestedSettingsChanged;
		a_response["effectiveNotBeforeFrame"] = mutationFrame;
		a_response["measurementSafeFromFrame"] = measurementSafeFromFrame;
		const bool transitionSucceeded = !neuralSettingsChanged ||
		                                 a_upscaling.HandleNeuralRenderingSettingsTransition(
											 previousSettings,
											 "DevBench foveation configuration");
		a_response["neuralSettingsTransitionAttempted"] = neuralSettingsChanged;
		a_response["transitionSucceeded"] = transitionSucceeded;
		a_response["ok"] = transitionSucceeded;
		a_response["mutationApplied"] = transitionSucceeded;
		if (transitionSucceeded) {
			a_upscaling.foveatedMaskBinocularGapVisualization = requestedBinocularGapVisualization;
			a_response["previewChanged"] = requestedPreviewChanged;
		} else {
			a_upscaling.settings = previousSettings;
			a_response["settingsChanged"] = false;
			a_response["effectiveNotBeforeFrame"] = nullptr;
			a_response["measurementSafeFromFrame"] = nullptr;
			a_response["error"] = "NR could not switch FOV coverage; previous settings retained";
			a_response["errorCode"] = "foveation_neural_transition_failed";
		}
		a_response["neuralRendering"] = NeuralRenderingStatusJson(a_upscaling);
		return a_response;
	}

	template <class T, std::size_t N>
	bool SelectExactCycleValue(
		const T& a_current,
		const std::array<T, N>& a_values,
		const std::optional<uint32_t>& a_requestedIndex,
		T& a_selected,
		uint32_t& a_selectedIndex,
		json& a_error)
	{
		if (a_requestedIndex && *a_requestedIndex >= N) {
			a_error = {
				{ "error", std::format("valueIndex is outside 0..{}", N - 1u) },
				{ "errorCode", "foveation_cycle_index_out_of_range" },
				{ "requested", *a_requestedIndex },
				{ "maximum", N - 1u },
			};
			return false;
		}

		if (a_requestedIndex) {
			a_selectedIndex = *a_requestedIndex;
		} else {
			std::size_t currentIndex = N;
			for (std::size_t index = 0; index < N; ++index) {
				if (a_values[index] == a_current) {
					currentIndex = index;
					break;
				}
			}
			a_selectedIndex = currentIndex < N ?
			                      static_cast<uint32_t>((currentIndex + 1u) % N) :
			                      0u;
		}
		a_selected = a_values[a_selectedIndex];
		return true;
	}

	template <class TValues>
	bool SelectFloatCycleValue(
		float a_current,
		const TValues& a_values,
		const std::optional<uint32_t>& a_requestedIndex,
		float& a_selected,
		uint32_t& a_selectedIndex,
		json& a_error)
	{
		const std::size_t valueCount = a_values.size();
		if (valueCount == 0u) {
			a_error = {
				{ "error", "foveation cycle has no values" },
				{ "errorCode", "foveation_cycle_values_empty" },
			};
			return false;
		}
		if (a_requestedIndex && *a_requestedIndex >= valueCount) {
			a_error = {
				{ "error", std::format("valueIndex is outside 0..{}", valueCount - 1u) },
				{ "errorCode", "foveation_cycle_index_out_of_range" },
				{ "requested", *a_requestedIndex },
				{ "maximum", valueCount - 1u },
			};
			return false;
		}

		if (a_requestedIndex) {
			a_selectedIndex = *a_requestedIndex;
		} else {
			std::size_t currentIndex = valueCount;
			for (std::size_t index = 0; index < valueCount; ++index) {
				if (std::abs(a_values[index] - a_current) <= 1.0e-6f) {
					currentIndex = index;
					break;
				}
			}
			if (currentIndex < valueCount) {
				a_selectedIndex = static_cast<uint32_t>(
					(currentIndex + 1u) % valueCount);
			} else {
				a_selectedIndex = 0u;
				for (std::size_t index = 0; index < valueCount; ++index) {
					if (a_values[index] > a_current) {
						a_selectedIndex = static_cast<uint32_t>(index);
						break;
					}
				}
			}
		}
		a_selected = a_values[a_selectedIndex];
		return true;
	}

	bool TryParseFoveationCycleRequest(
		const json& a_args,
		FoveationCycleControl& a_control,
		std::optional<uint32_t>& a_valueIndex,
		json& a_error)
	{
		if (!TryValidateFoveationActionFields(
				a_args, kFoveationCycleFields, a_error)) {
			return false;
		}
		const auto control = a_args.find("control");
		if (control == a_args.end() || !control->is_string()) {
			a_error = {
				{ "error", "control must be a supported foveation control name" },
				{ "errorCode", "foveation_cycle_control_invalid" },
				{ "field", "control" },
			};
			return false;
		}
		const auto parsedControl = ParseFoveationCycleControl(
			control->get<std::string>());
		if (!parsedControl) {
			a_error = {
				{ "error", "control is not a supported foveation cycle axis" },
				{ "errorCode", "foveation_cycle_control_unknown" },
				{ "field", "control" },
				{ "requested", control->get<std::string>() },
			};
			return false;
		}
		a_control = *parsedControl;

		const auto valueIndex = a_args.find("valueIndex");
		if (valueIndex == a_args.end())
			return true;
		uint64_t requested = 0;
		if (valueIndex->is_number_unsigned()) {
			requested = valueIndex->get<uint64_t>();
		} else if (valueIndex->is_number_integer()) {
			const auto signedIndex = valueIndex->get<int64_t>();
			if (signedIndex < 0) {
				a_error = {
					{ "error", "valueIndex must be a non-negative integer" },
					{ "errorCode", "foveation_cycle_index_invalid" },
					{ "field", "valueIndex" },
				};
				return false;
			}
			requested = static_cast<uint64_t>(signedIndex);
		} else {
			a_error = {
				{ "error", "valueIndex must be a non-negative integer" },
				{ "errorCode", "foveation_cycle_index_invalid" },
				{ "field", "valueIndex" },
			};
			return false;
		}
		if (requested > std::numeric_limits<uint32_t>::max()) {
			a_error = {
				{ "error", "valueIndex is too large" },
				{ "errorCode", "foveation_cycle_index_invalid" },
				{ "field", "valueIndex" },
			};
			return false;
		}
		a_valueIndex = static_cast<uint32_t>(requested);
		return true;
	}

	json ApplyFoveationCycle(
		Upscaling& a_upscaling,
		FoveationCycleControl a_control,
		const std::optional<uint32_t>& a_requestedIndex)
	{
		const auto& settings = a_upscaling.settings;
		FoveationConfigurationRequest request;
		json response{
			{ "control", GetFoveationCycleControlName(a_control) },
		};
		json error;
		uint32_t selectedIndex = 0;
		uint32_t matrixSize = 0;
		auto recordSelection =
			[&](json a_previousValue, json a_selectedValue, uint32_t a_size) {
				matrixSize = a_size;
				response["previousValue"] = std::move(a_previousValue);
				response["currentValue"] = std::move(a_selectedValue);
			};

		switch (a_control) {
		case FoveationCycleControl::Master:
			{
				constexpr std::array values{ false, true };
				bool selected = false;
				if (!SelectExactCycleValue(
						settings.foveatedVendorDispatch,
						values,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				request.foveatedEnabled = selected;
				recordSelection(
					settings.foveatedVendorDispatch, selected,
					static_cast<uint32_t>(values.size()));
				break;
			}
		case FoveationCycleControl::PeripheryTAA:
			{
				constexpr std::array values{ false, true };
				bool selected = false;
				if (!SelectExactCycleValue(
						settings.periphery_taa_enable,
						values,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				request.peripheryTaaEnabled = selected;
				recordSelection(
					settings.periphery_taa_enable, selected,
					static_cast<uint32_t>(values.size()));
				break;
			}
		case FoveationCycleControl::FovOnlyCenterScale:
			{
				float selected = 0.0f;
				if (!SelectFloatCycleValue(
						settings.foveatedCenterArea,
						kCenterScaleCycleValues,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				request.fovOnlyCenterScale = selected;
				recordSelection(
					settings.foveatedCenterArea, selected,
					static_cast<uint32_t>(kCenterScaleCycleValues.size()));
				break;
			}
		case FoveationCycleControl::PeripheryTAACenterScale:
			{
				const auto values = GetPeripheryTAACenterScaleCycleValues(settings);
				float selected = 0.0f;
				if (!SelectFloatCycleValue(settings.periphery_taa_center_area, values, a_requestedIndex,
						selected, selectedIndex, error))
					break;
				request.peripheryTaaCenterScale = selected;
				recordSelection(settings.periphery_taa_center_area, selected, static_cast<uint32_t>(values.size()));
				break;
			}
		case FoveationCycleControl::CenterHorizontalScale:
			{
				float selected = 0.0f;
				if (!SelectFloatCycleValue(
						settings.foveatedCenterHorizontalScale,
						kHorizontalScaleCycleValues,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				request.centerHorizontalScale = selected;
				recordSelection(
					settings.foveatedCenterHorizontalScale, selected,
					static_cast<uint32_t>(kHorizontalScaleCycleValues.size()));
				break;
			}
		case FoveationCycleControl::LeftEyeOffsetX:
		case FoveationCycleControl::LeftEyeOffsetY:
		case FoveationCycleControl::RightEyeOffsetX:
		case FoveationCycleControl::RightEyeOffsetY:
			{
				float current = 0.0f;
				switch (a_control) {
				case FoveationCycleControl::LeftEyeOffsetX:
					current = settings.foveatedLeftEyeMaskOffsetX;
					break;
				case FoveationCycleControl::LeftEyeOffsetY:
					current = settings.foveatedLeftEyeMaskOffsetY;
					break;
				case FoveationCycleControl::RightEyeOffsetX:
					current = settings.foveatedRightEyeMaskOffsetX;
					break;
				case FoveationCycleControl::RightEyeOffsetY:
					current = settings.foveatedRightEyeMaskOffsetY;
					break;
				default:
					break;
				}
				float selected = 0.0f;
				if (!SelectFloatCycleValue(
						current,
						kManualOffsetCycleValues,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				switch (a_control) {
				case FoveationCycleControl::LeftEyeOffsetX:
					request.leftEyeOffsetX = selected;
					break;
				case FoveationCycleControl::LeftEyeOffsetY:
					request.leftEyeOffsetY = selected;
					break;
				case FoveationCycleControl::RightEyeOffsetX:
					request.rightEyeOffsetX = selected;
					break;
				case FoveationCycleControl::RightEyeOffsetY:
					request.rightEyeOffsetY = selected;
					break;
				default:
					break;
				}
				recordSelection(
					current, selected,
					static_cast<uint32_t>(kManualOffsetCycleValues.size()));
				break;
			}
		case FoveationCycleControl::NeuralFinalLdrBlendFeather:
			{
				const float current = settings.neuralRenderingBlendFeather;
				float selected = 0.0f;
				if (!SelectFloatCycleValue(
						current,
						kBlendFeatherCycleValues,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				request.neuralFinalLdrBlendFeather = selected;
				recordSelection(
					current, selected,
					static_cast<uint32_t>(kBlendFeatherCycleValues.size()));
				break;
			}
		case FoveationCycleControl::MaskVisualization:
			{
				constexpr std::array values{ false, true };
				bool selected = false;
				if (!SelectExactCycleValue(
						settings.foveatedPeripheryMaskVisualization,
						values,
						a_requestedIndex,
						selected,
						selectedIndex,
						error)) {
					break;
				}
				request.maskVisualization = selected;
				recordSelection(
					settings.foveatedPeripheryMaskVisualization, selected,
					static_cast<uint32_t>(values.size()));
				break;
			}
		default:
			error = {
				{ "error", "control is not a supported foveation cycle axis" },
				{ "errorCode", "foveation_cycle_control_unknown" },
			};
			break;
		}

		if (!error.empty()) {
			error["action"] = "foveation_cycle";
			error["control"] = GetFoveationCycleControlName(a_control);
			error["mutationFrame"] = globals::state ? globals::state->frameCount : 0u;
			error["executionClaimed"] = false;
			return error;
		}
		if (!request.HasAnyControl() || matrixSize == 0) {
			return {
				{ "error", "foveation cycle did not select a value" },
				{ "errorCode", "foveation_cycle_selection_failed" },
				{ "action", "foveation_cycle" },
				{ "control", GetFoveationCycleControlName(a_control) },
				{ "mutationFrame", globals::state ? globals::state->frameCount : 0u },
				{ "executionClaimed", false },
			};
		}

		response["currentIndex"] = selectedIndex;
		response["nextIndex"] = (selectedIndex + 1u) % matrixSize;
		response["matrixSize"] = matrixSize;
		return ApplyFoveationConfiguration(
			a_upscaling,
			request,
			"foveation_cycle",
			false,
			std::move(response));
	}

	json BuildRenderScaleResult(const json& a_args)
	{
		const std::string action = a_args.value("action", std::string("status"));
		if (a_args.contains("bindingRefresh") && action != "nvidia_binding_workaround")
			return json{ { "error", "bindingRefresh requires nvidia_binding_workaround" } };
		if (action == "nvidia_binding_workaround") {
			for (const auto& [name, value] : a_args.items())
				if (name != "action" && name != "expectedBuildId" && name != "bindingRefresh")
					return json{ { "error", "unexpected nvidia_binding_workaround argument" } };
			if (a_args.contains("bindingRefresh") && !a_args.at("bindingRefresh").is_boolean())
				return json{ { "error", "bindingRefresh must be a boolean" } };
			bool accepted = true;
			if (a_args.contains("bindingRefresh"))
				accepted = Util::NvidiaBindingWorkaround::Select(a_args.at("bindingRefresh").get<bool>());
			const auto status = Util::NvidiaBindingWorkaround::Status();
			return json{ { "action", action }, { "accepted", accepted }, { "workaround", { { "compiled", status.compiled }, { "installed", status.installed }, { "enabled", status.enabled }, { "refresh", status.refresh }, { "locked", status.locked }, { "reason", status.reason }, { "candidates", status.candidates }, { "applied", status.applied }, { "rejected", status.rejected }, { "skipped", status.skipped }, { "lastSkipped", status.lastSkipped }, { "recordsLimited", status.recordsLimited }, { "loggingFailures", status.loggingFailures }, { "installationError", status.installationError }, { "gpuExecutionVerified", false } } } };
		}
		if (action == "nr_readiness") {
			if (a_args.size() != 1)
				return json{ { "ok", false }, { "error", "nr_readiness accepts only action" } };
			return RunOnMainThread([]() {
				auto& upscaling = globals::features::upscaling;
				const auto snapshot = upscaling.GetVRRenderScaleTransitionSnapshot();
				json reasons = json::array();
				const auto require = [&](bool condition, const char* reason) {
					if (!condition)
						reasons.push_back(reason);
				};
				require(NeuralRendering::IsRenderingConfigurationSupported(globals::game::isVR,
							upscaling.GetNeuralRenderingMode()),
					"rendering_configuration_unsupported_runtime");
				require(!NeuralRendering::RequiresFoveatedMask(upscaling.GetNeuralRenderingMode(), upscaling.settings.neuralRenderingFovOnly, globals::game::isVR, upscaling.settings.neuralRenderingRenderscaleFov) ||
							upscaling.IsNeuralRenderingFovConfigurationAvailable(),
					"fov_not_configured");
				require(globals::state && !globals::state->IsWorldLoadTransitionActive() &&
							!globals::state->pendingPostLoadRuntimeReset && !globals::state->isLoadingMenuOpen,
					"world_load_pending");
				require(globals::shaderCache && !globals::shaderCache->IsCompiling(), "shaders_compiling");
				require(!upscaling.IsSubmitStageDeviceLost(), "device_lost");
				if (upscaling.IsNeuralRenderingRequested()) {
					const auto renderer = NeuralRendering::Renderer::Instance().GetSnapshot();
					require(!renderer.failureLatched && !renderer.quarantined, "nr_backend_faulted");
					require(renderer.memoryRecovery.phase == NeuralRendering::MemoryRecoveryPhase::Ready,
						"nr_memory_recovery_pending");
				}
				require((globals::state ? globals::state->GetCompletedRenderTargetResourcePublicationGeneration() : 0u) != 0, "targets_not_published");
				require(!snapshot.metrics.current.valid && !snapshot.postLoadRecovery.active &&
							!snapshot.memoryTrim.pending && !snapshot.retirement.fencePending &&
							!snapshot.retirement.capacityBlocked && !snapshot.engineTargetRetirement.fencePending &&
							!snapshot.engineTargetRetirement.capacityBlocked,
					"resource_transition_pending");
				const bool scaled = upscaling.IsVRRenderScaleModeLatched();
				require(upscaling.GetVRRenderScaleModeRequested() == scaled, "mode_relatch_pending");
				if (scaled) {
					require(snapshot.state == Upscaling::VRRenderScaleTransitionState::Active,
						"scaled_controller_not_active");
					require(snapshot.requested.valid && snapshot.applied.valid && snapshot.stable.valid &&
								snapshot.requested.requestID == snapshot.applied.requestID &&
								snapshot.applied.requestID == snapshot.stable.requestID &&
								snapshot.applied.contractGeneration == snapshot.stable.contractGeneration,
						"profiles_not_settled");
					require(snapshot.fidelity.bothEyesValid && snapshot.fidelity.lastMismatchMask == 0,
						"stereo_fidelity_unavailable");
				} else if (globals::game::isVR) {
					require(snapshot.state == Upscaling::VRRenderScaleTransitionState::Idle ||
								snapshot.state == Upscaling::VRRenderScaleTransitionState::Active,
						"native_controller_not_settled");
				}
				return json{ { "ok", true }, { "action", "nr_readiness" }, { "readinessVersion", 1 },
					{ "ready", reasons.empty() }, { "reasons", reasons },
					{ "status", globals::game::isVR ? BuildStatus(upscaling) : json{ { "neuralRendering", NeuralRenderingStatusJson(upscaling) } } },
					{ "targetGeneration", (globals::state ? globals::state->GetCompletedRenderTargetResourcePublicationGeneration() : 0u) },
					{ "scope", "prepared_nr_scene_quiescence" }, { "presentationQualified", false } };
			});
		}
		if (action == "foveation_configure") {
			FoveationConfigurationRequest request;
			json error;
			if (!TryParseFoveationConfiguration(a_args, request, error)) {
				error["action"] = "foveation_configure";
				error["mutationFrame"] = nullptr;
				error["executionClaimed"] = false;
				return error;
			}

			return EnsureFoveationMutationEnvelope(
				RunWithRendererOwnership([request]() {
					if (!globals::game::isVR) {
						return json{
							{ "error", "foveation configuration requires Skyrim VR" },
							{ "errorCode", "unsupported_runtime" },
							{ "action", "foveation_configure" },
							{ "mutationFrame", globals::state ? globals::state->frameCount : 0u },
							{ "executionClaimed", false },
						};
					}
					return ApplyFoveationConfiguration(
						globals::features::upscaling,
						request,
						"foveation_configure",
						true);
				}),
				"foveation_configure");
		}

		if (action == "foveation_cycle") {
			FoveationCycleControl control{};
			std::optional<uint32_t> requestedIndex;
			json error;
			if (!TryParseFoveationCycleRequest(
					a_args, control, requestedIndex, error)) {
				error["action"] = "foveation_cycle";
				error["mutationFrame"] = nullptr;
				error["executionClaimed"] = false;
				return error;
			}

			return EnsureFoveationMutationEnvelope(
				RunWithRendererOwnership([control, requestedIndex]() {
					if (!globals::game::isVR) {
						return json{
							{ "error", "foveation cycling requires Skyrim VR" },
							{ "errorCode", "unsupported_runtime" },
							{ "action", "foveation_cycle" },
							{ "control", GetFoveationCycleControlName(control) },
							{ "mutationFrame", globals::state ? globals::state->frameCount : 0u },
							{ "executionClaimed", false },
						};
					}
					return ApplyFoveationCycle(
						globals::features::upscaling, control, requestedIndex);
				}),
				"foveation_cycle",
				GetFoveationCycleControlName(control));
		}

		if (action == "nr_crop_diagnostics") {
			const auto reject = [&](const char* message) {
				auto response = RendererCommandRejection("invalid_nr_crop_diagnostics", message);
				response["action"] = action;
				return response;
			};
			for (const auto& [name, value] : a_args.items()) {
				if (name != "action" && name != "expectedBuildId" && name != "enabled" && name != "clear")
					return reject("unknown crop diagnostics argument");
				if ((name == "enabled" || name == "clear") && !value.is_boolean())
					return reject("enabled and clear must be booleans");
			}
			const auto enabled = a_args.contains("enabled") ? std::optional(a_args.at("enabled").get<bool>()) : std::nullopt;
			const bool clear = a_args.value("clear", false);
			const auto query = []() {
				return json{ { "action", "nr_crop_diagnostics" }, { "ok", true },
					{ "diagnostics", NeuralRendering::Renderer::Instance().GetPackedCropDiagnostics() } };
			};
			if (!enabled && !clear)
				return RunOnMainThread(query);
			return RunWithRendererOwnership([enabled, clear, query]() {
				NeuralRendering::Renderer::Instance().ConfigurePackedCropDiagnostics(enabled, clear);
				return query();
			});
		}

		if (action == "nr_status") {
			return RunOnMainThread([]() {
				auto& upscaling = globals::features::upscaling;
				return json{
					{ "action", "nr_status" },
					{ "ok", true },
					{ "neuralRendering", NeuralRenderingStatusJson(upscaling) },
				};
			});
		}

		if (action == "nr_crop_calibrate") {
			try {
				for (const auto& [name, value] : a_args.items())
					if (name != "action" && name != "calibration" && name != "expectedBuildId")
						throw std::invalid_argument("unknown crop calibration argument");
				const auto& input = a_args.at("calibration");
				if (!input.is_object() || input.size() != 5)
					throw std::invalid_argument("crop calibration requires exactly five fields");
				std::vector<std::uint64_t> keys;
				const auto& inputKeys = input.at("keys");
				if (!inputKeys.is_array() || inputKeys.empty() || inputKeys.size() > 2)
					throw std::invalid_argument("one or two crop keys required");
				for (const auto& item : inputKeys) {
					const auto key = item.get<std::string>();
					if (key.empty() || key.size() > 20 || key.find_first_not_of("0123456789") != std::string::npos)
						throw std::invalid_argument("invalid decimal crop key");
					keys.push_back(std::stoull(key));
				}
				NeuralRendering::CharacterCropCalibration calibration;
				calibration.qualityQualified = input.at("qualityQualified").get<bool>();
				calibration.switchCostMs = input.at("switchCostMs").get<double>();
				const auto readWindows = [](const json& source, auto& destination) {
					if (!source.is_array() || source.size() != destination.size())
						throw std::invalid_argument("exactly three matched windows required");
					for (std::size_t i = 0; i < destination.size(); ++i) {
						const auto& window = source.at(i);
						if (!window.is_object() || window.size() != 5 || !window.at("frames").is_number_unsigned())
							throw std::invalid_argument("invalid crop timing window");
						const auto frames = window.at("frames").get<std::uint64_t>();
						if (frames > 100000)
							throw std::invalid_argument("crop sample count out of range");
						destination[i] = { window.at("frameMs").get<double>(), window.at("cpuMs").get<double>(),
							window.at("gpuMs").get<double>(), window.at("noiseMs").get<double>(), static_cast<std::uint32_t>(frames) };
					}
				};
				readWindows(input.at("cropped"), calibration.cropped);
				readWindows(input.at("uncropped"), calibration.uncropped);
				return RunWithRendererOwnership([keys, calibration]() {
					const bool accepted = globals::state && NeuralRendering::CharacterRendering::Instance().QualifyCrop(
																keys, globals::state->frameCount, calibration);
					return json{ { "ok", accepted }, { "action", "nr_crop_calibrate" },
						{ "reason", accepted ? "qualified_for_current_session" : "unqualified_or_stale_context" } };
				});
			} catch (const std::exception& error) {
				return json{ { "ok", false }, { "action", "nr_crop_calibrate" }, { "error", error.what() } };
			}
		}

		if (action == "nr_reconstruction_compare") {
			const auto request = NeuralRendering::ParseReconstructionComparison(a_args);
			if (!request)
				return { { "ok", false }, { "error", "invalid bounded reconstruction comparison request" }, { "errorCode", "nr_reconstruction_compare_invalid" }, { "mutationApplied", false } };
			return RunWithRendererOwnership([request = *request]() {
				auto& renderer = NeuralRendering::Renderer::Instance();
				const bool applied = renderer.ConfigureReconstructionOverride(request.mode, request.frames, request.expectedRevision);
				const auto status = renderer.GetSnapshot().reconstructionOverride;
				return json{ { "ok", applied }, { "action", "nr_reconstruction_compare" }, { "mutationApplied", applied },
					{ "reason", applied ? "comparison_lease_updated" : "override_revision_conflict" },
					{ "historyResetPending", status.historyResetPending }, { "mode", NeuralRendering::GetGuidedReconstructionOverrideName(status.mode) },
					{ "revision", status.revision }, { "remainingFrames", status.remainingFrames } };
			});
		}

		if (action == "nr_peripheral_compare") {
			const auto request = NeuralRendering::ParsePeripheralComparison(a_args);
			if (!request)
				return { { "ok", false }, { "error", "invalid bounded reconstruction comparison request" }, { "errorCode", "nr_peripheral_compare_invalid" }, { "mutationApplied", false } };
			return RunWithRendererOwnership([request = *request]() {
				auto& renderer = NeuralRendering::Renderer::Instance();
				const bool applied = renderer.ConfigurePeripheralOverride(request.mode, request.frames, request.expectedRevision);
				const auto status = renderer.GetSnapshot().peripheralOverride;
				return json{ { "ok", applied }, { "action", "nr_peripheral_compare" }, { "mutationApplied", applied },
					{ "reason", applied ? "comparison_lease_updated" : "override_revision_conflict" },
					{ "historyResetPending", status.historyResetPending }, { "mode", NeuralRendering::GetPeripheralCompressionOverrideName(status.mode) },
					{ "revision", status.revision }, { "remainingFrames", status.remainingFrames } };
			});
		}

		if (action == "nr_toggle") {
			for (const auto& [name, value] : a_args.items())
				if (name != "action" && name != "expectedBuildId")
					return { { "ok", false }, { "error", "unknown nr_toggle argument" }, { "mutationApplied", false } };
			return RunWithRendererOwnership([]() {
				auto& upscaling = globals::features::upscaling;
				std::string error;
				const bool applied = upscaling.ToggleNeuralRendering(&error);
				if (!applied)
					return json{ { "ok", false }, { "action", "nr_toggle" }, { "mutationApplied", false },
						{ "enabled", upscaling.settings.neuralRenderingEnabled },
						{ "errorCode", "nr_toggle_rejected" }, { "error", std::move(error) } };
				return json{ { "ok", applied }, { "action", "nr_toggle" }, { "mutationApplied", applied },
					{ "enabled", upscaling.settings.neuralRenderingEnabled } };
			});
		}

		if (action == "nr_configure") {
			return RunWithRendererOwnership([a_args]() {
				auto& upscaling = globals::features::upscaling;
				NeuralRenderingConfigurationRequest request;
				json error;
				if (!TryParseNeuralRenderingConfiguration(a_args, request, error,
						NeuralRendering::Runtime::Instance().GetTuningLimits(), upscaling.settings.neuralRenderingNetwork))
					return error;
				if (request.expectedConfigurationFingerprint &&
					*request.expectedConfigurationFingerprint != upscaling.GetNeuralRequestedConfigurationFingerprint()) {
					return json{ { "ok", false }, { "error", "configuration changed before nr_configure" },
						{ "errorCode", "nr_configuration_conflict" } };
				}
				auto& settings = upscaling.settings;
				const auto previousSettings = settings;
				auto requestedSettings = previousSettings;
				if (request.enabled)
					requestedSettings.neuralRenderingEnabled = *request.enabled;
				if (request.mode)
					requestedSettings.neuralRenderingMode = static_cast<uint32_t>(*request.mode);
				NeuralRendering::NormalizeRenderingCoverage(requestedSettings, globals::game::isVR);
				json coverageError;
				if (!TryValidateNeuralRenderingCoverage(request, requestedSettings.neuralRenderingFovOnly, coverageError))
					return coverageError;
				if (request.faceDetailProtectionPercent)
					requestedSettings.neuralRenderingFaceDetailProtectionPercent = *request.faceDetailProtectionPercent;
				if (request.experimentalShadowTransferPercent)
					requestedSettings.neuralReconstructionTuning.shadowTransferPercent = *request.experimentalShadowTransferPercent;
				if (request.experimentalFootprintSubdivisions)
					requestedSettings.neuralReconstructionTuning.footprintSubdivisions = *request.experimentalFootprintSubdivisions;
				if (request.experimentalPerChannelClamping)
					requestedSettings.neuralReconstructionTuning.perChannelClamping = *request.experimentalPerChannelClamping;
				if (request.experimentalDepthSampleMotion)
					requestedSettings.neuralReconstructionTuning.depthSampleMotion = *request.experimentalDepthSampleMotion;
				if (request.guidedReconstruction)
					requestedSettings.neuralRenderingGuidedReconstruction = *request.guidedReconstruction;
				if (request.guidedConfidenceRejectionPercent)
					requestedSettings.neuralRenderingConfidenceRejectionPercent = *request.guidedConfidenceRejectionPercent;
				if (request.peripheralCompression)
					requestedSettings.neuralRenderingPeripheralCompressionPercent = *request.peripheralCompression ? NeuralRendering::kLegacyPeripheralCompressionPercent : 0u;
				if (request.peripheralCompressionPercent)
					requestedSettings.neuralRenderingPeripheralCompressionPercent = *request.peripheralCompressionPercent;
				if (request.pauseInCombat)
					requestedSettings.neuralRenderingPauseInCombat = *request.pauseInCombat;
				if (request.modelResolutionPercent)
					requestedSettings.neuralRenderingModelResolutionPercent = *request.modelResolutionPercent;
				if (request.parallelEyes)
					requestedSettings.neuralRenderingParallelEyes = *request.parallelEyes;
				if (request.prewarmEnabled)
					requestedSettings.neuralRenderingPrewarmEnabled = *request.prewarmEnabled;
				if (request.pressureResolutionEnabled)
					requestedSettings.neuralRenderingPressureResolutionEnabled = *request.pressureResolutionEnabled;
				if (request.centralAreaPercent)
					requestedSettings.neuralRenderingCentralAreaPercent = *request.centralAreaPercent;
				if (request.centralFeatherPixels)
					requestedSettings.neuralRenderingCentralFeatherPixels = *request.centralFeatherPixels;
				json placementError;
				if (!TryValidateNeuralRenderingPlacement(request,
						NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode), placementError))
					return placementError;
				requestedSettings.neuralRenderingInsertionPoint = static_cast<uint32_t>(
					NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode)));
				if (request.network) {
					if (*request.network != NeuralRendering::kNetworkDefault && !NeuralRendering::Runtime::Instance().SupportsNetworkSelection())
						return json{ { "ok", false }, { "error", "explicit NR networks require the 310.9 runtime" },
							{ "errorCode", "nr_network_unsupported" }, { "field", "network" }, { "mutationApplied", false } };
					requestedSettings.neuralRenderingNetwork = *request.network;
				}
				if (request.preset)
					(void)Upscaling::ApplyNeuralRenderingPreset(requestedSettings, *request.preset);
				if (request.legacyOptimizedStereoPath) {
					requestedSettings.neuralRenderingBatchedStereo =
						*request.legacyOptimizedStereoPath;
					requestedSettings.neuralRenderingDirectCommit =
						*request.legacyOptimizedStereoPath;
				}
				if (request.batchedStereo)
					requestedSettings.neuralRenderingBatchedStereo = *request.batchedStereo;
				if (request.directCommit)
					requestedSettings.neuralRenderingDirectCommit = *request.directCommit;
				if (request.intensity)
					requestedSettings.neuralRenderingIntensity = *request.intensity;
				if (request.localToneStrength)
					requestedSettings.neuralRenderingLocalTone = *request.localToneStrength;
				if (request.localStructureStrength)
					requestedSettings.neuralRenderingLocalStructure = *request.localStructureStrength;
				if (request.skinStructureStrength)
					requestedSettings.neuralRenderingSkinStructure = *request.skinStructureStrength;
				if (request.style)
					requestedSettings.neuralRenderingStyle = *request.style;
				if (request.useAutoMask)
					requestedSettings.neuralRenderingAutoMask = *request.useAutoMask;
				if (request.uiCorrection)
					requestedSettings.neuralRenderingUICorrection = *request.uiCorrection;
				if (request.singleSubrectScale) {
					requestedSettings.neuralRenderingSingleSubrectScale =
						*request.singleSubrectScale;
				}
				if (request.characterSceneStrengthsEnabled)
					requestedSettings.neuralCharacterSceneStrengthsEnabled = *request.characterSceneStrengthsEnabled;
				if (request.characterEnabled)
					requestedSettings.neuralCharacterRenderingEnabled = *request.characterEnabled;
				if (request.experimentalCurrentContext)
					requestedSettings.neuralCharacterCurrentContextEnabled = *request.experimentalCurrentContext;
				if (request.experimentalGpuMaskSupport)
					requestedSettings.neuralCharacterGpuMaskSupportEnabled = *request.experimentalGpuMaskSupport;
				if (request.characterVisualIsolationEnabled) {
					requestedSettings.neuralCharacterVisualIsolationEnabled =
						*request.characterVisualIsolationEnabled;
				}
				if (request.characterFaces)
					requestedSettings.neuralCharacterFacesEnabled = *request.characterFaces;
				if (request.characterSkin)
					requestedSettings.neuralCharacterSkinEnabled = *request.characterSkin;
				if (request.characterHair)
					requestedSettings.neuralCharacterHairEnabled = *request.characterHair;
				if (request.characterHumans)
					requestedSettings.neuralCharacterHumansEnabled = *request.characterHumans;
				if (request.characterOtherHumanoids)
					requestedSettings.neuralCharacterOtherHumanoidsEnabled = *request.characterOtherHumanoids;
				if (request.characterCreatures)
					requestedSettings.neuralCharacterCreaturesEnabled = *request.characterCreatures;
				if (request.characterAnimals)
					requestedSettings.neuralCharacterAnimalsEnabled = *request.characterAnimals;
				if (request.characterOtherActors)
					requestedSettings.neuralCharacterOtherActorsEnabled = *request.characterOtherActors;
				if (request.characterArmor)
					requestedSettings.neuralCharacterArmorEnabled = *request.characterArmor;
				if (request.characterWeapons)
					requestedSettings.neuralCharacterWeaponsEnabled = *request.characterWeapons;
				if (request.characterProviderBlending)
					requestedSettings.neuralCharacterProviderBlending = *request.characterProviderBlending;
				if (request.characterPackedCrops)
					requestedSettings.neuralCharacterPackedCrops = *request.characterPackedCrops;
				if (request.characterFaceStrength)
					requestedSettings.neuralCharacterFaceStrength = *request.characterFaceStrength;
				if (request.characterSkinStrength)
					requestedSettings.neuralCharacterSkinStrength = *request.characterSkinStrength;
				if (request.characterHairStrength)
					requestedSettings.neuralCharacterHairStrength = *request.characterHairStrength;
				if (request.characterArmorStrength)
					requestedSettings.neuralCharacterArmorStrength = *request.characterArmorStrength;
				if (request.characterWeaponsStrength)
					requestedSettings.neuralCharacterWeaponsStrength = *request.characterWeaponsStrength;
				if (request.characterMaximumDistanceMeters) {
					requestedSettings.neuralCharacterMaximumDistanceMeters =
						*request.characterMaximumDistanceMeters;
				}
				if (request.characterFocusScale)
					requestedSettings.neuralCharacterFocusScale = *request.characterFocusScale;
				if (request.characterAdaptiveRoiSelection) {
					requestedSettings.neuralCharacterAdaptiveRoiSelectionEnabled =
						*request.characterAdaptiveRoiSelection;
				}
				if (request.characterMinimumFacePixelSize) {
					requestedSettings.neuralCharacterMinimumFacePixelSize =
						*request.characterMinimumFacePixelSize;
				}
				if (request.characterCropMode)
					requestedSettings.neuralCharacterCropMode = *request.characterCropMode;
				if (request.characterRoiMargin)
					requestedSettings.neuralCharacterRoiMargin = *request.characterRoiMargin;
				if (request.characterRoiHoldFrames) {
					requestedSettings.neuralCharacterRoiHoldFrames =
						*request.characterRoiHoldFrames;
				}
				if (request.characterDepthAwareFeather) {
					requestedSettings.neuralCharacterDepthAwareFeatherEnabled =
						*request.characterDepthAwareFeather;
				}
				if (request.characterVisibilityDepthTest) {
					requestedSettings.neuralCharacterVisibilityDepthTestEnabled =
						*request.characterVisibilityDepthTest;
				}
				if (request.characterFeatherRadius) {
					requestedSettings.neuralCharacterFeatherRadius =
						*request.characterFeatherRadius;
				}
				if (request.characterFeatherDepthThreshold) {
					requestedSettings.neuralCharacterDepthThreshold =
						*request.characterFeatherDepthThreshold;
				}
				if (request.characterDebugView) {
					requestedSettings.neuralCharacterDebugView =
						static_cast<std::uint32_t>(*request.characterDebugView);
				}
				if (request.characterMaskTestMode) {
					requestedSettings.neuralCharacterMaskTestMode =
						static_cast<std::uint32_t>(*request.characterMaskTestMode);
				}
				if (request.HasImageTuningOverrides())
					requestedSettings.neuralRenderingPreset = 0;
				NeuralRendering::Runtime::Instance().GetTuningLimits(requestedSettings.neuralRenderingNetwork).Sanitize(requestedSettings);
				if (requestedSettings.neuralRenderingEnabled && !globals::features::upscaling.IsNeuralRenderingHardwareSupported()) {
					return json{
						{ "ok", false },
						{ "mutationApplied", false },
						{ "settingsChanged", false },
						{ "action", "nr_configure" },
						{ "errorCode", "nr_unsupported_gpu" },
						{ "error", NeuralRendering::Runtime::kUnsupportedHardwareNotice },
					};
				}
				if (requestedSettings.neuralRenderingEnabled && !previousSettings.neuralRenderingEnabled &&
					NeuralRendering::Runtime::GetDriverSupport().RequiresUpdate()) {
					return json{
						{ "ok", false },
						{ "mutationApplied", false },
						{ "settingsChanged", false },
						{ "action", "nr_configure" },
						{ "errorCode", "nr_driver_update_required" },
						{ "error", NeuralRendering::Runtime::GetDriverSupport().Message() },
					};
				}
				if (requestedSettings.neuralRenderingEnabled &&
					!NeuralRendering::IsRenderingConfigurationSupported(globals::game::isVR,
						NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode))) {
					return json{
						{ "error", "Foveated rendering requires Skyrim VR; full-resolution, reduced-resolution and character selection support SE/AE/VR" },
						{ "errorCode", "unsupported_runtime" },
						{ "action", "nr_configure" },
						{ "settingsChanged", false },
					};
				}

				if (requestedSettings.neuralRenderingEnabled &&
					(!previousSettings.neuralRenderingEnabled || requestedSettings.neuralRenderingMode != previousSettings.neuralRenderingMode ||
						requestedSettings.neuralRenderingFovOnly != previousSettings.neuralRenderingFovOnly) &&
					!globals::features::upscaling.IsNeuralRenderingUpscalingAvailable(
						NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode))) {
					return json{
						{ "ok", false },
						{ "mutationApplied", false },
						{ "settingsChanged", false },
						{ "action", "nr_configure" },
						{ "errorCode", NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode) == NeuralRendering::RenderingMode::ReducedResolution ? "nr_renderscale_unavailable" : "nr_upscaling_incompatible" },
						{ "error", "Before-DLSS NR requires scaled DLSS and active Render Scale in VR; after-upscaling NR remains independent of Render Scale" },
					};
				}
				const bool fovTaaDisabled = Upscaling::ApplyNeuralRenderingFovConstraint(requestedSettings);
				const bool requiredAutoMask = true;
				if (request.useAutoMask &&
					*request.useAutoMask != requiredAutoMask) {
					return json{
						{ "error", "Feature 18 automatic masking is required; character isolation is applied by the CSX output composite" },
						{ "errorCode", "nr_automatic_mask_required" },
						{ "action", "nr_configure" },
						{ "field", "useAutoMask" },
						{ "requiredValue", requiredAutoMask },
						{ "characterEnabled", requestedSettings.neuralCharacterRenderingEnabled },
						{ "characterSceneStrengthsEnabled", requestedSettings.neuralCharacterSceneStrengthsEnabled },
					};
				}
				requestedSettings.neuralRenderingAutoMask = requiredAutoMask;

				const bool runtimeSettingsChanged = fovTaaDisabled ||
				                                    !Upscaling::HasSameNeuralRenderingSettingsKey(
														previousSettings, requestedSettings);

				const bool enableStateChanged =
					previousSettings.neuralRenderingEnabled !=
					requestedSettings.neuralRenderingEnabled;
				const bool insertionPointChanged =
					previousSettings.neuralRenderingMode != requestedSettings.neuralRenderingMode ||
					previousSettings.neuralRenderingFovOnly != requestedSettings.neuralRenderingFovOnly ||
					previousSettings.neuralRenderingRenderscaleFov != requestedSettings.neuralRenderingRenderscaleFov ||
					NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(previousSettings.neuralRenderingMode)) !=
						NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode));
				const bool stereoSubmissionChanged =
					previousSettings.neuralRenderingBatchedStereo !=
					requestedSettings.neuralRenderingBatchedStereo;
				const bool outputCommitChanged =
					previousSettings.neuralRenderingDirectCommit !=
					requestedSettings.neuralRenderingDirectCommit;
				const bool implementationChanged =
					stereoSubmissionChanged || outputCommitChanged;
				const bool characterMaskTestModeChanged =
					previousSettings.neuralCharacterMaskTestMode !=
					requestedSettings.neuralCharacterMaskTestMode;
				const bool characterDebugViewChanged =
					previousSettings.neuralCharacterDebugView !=
					requestedSettings.neuralCharacterDebugView;
				const bool characterVisualIsolationChanged =
					previousSettings.neuralCharacterVisualIsolationEnabled !=
					requestedSettings.neuralCharacterVisualIsolationEnabled;
				const bool characterSettingsChanged =
					previousSettings.neuralCharacterCurrentContextEnabled != requestedSettings.neuralCharacterCurrentContextEnabled ||
					previousSettings.neuralCharacterGpuMaskSupportEnabled != requestedSettings.neuralCharacterGpuMaskSupportEnabled ||
					previousSettings.neuralCharacterRenderingEnabled != requestedSettings.neuralCharacterRenderingEnabled ||
					previousSettings.neuralCharacterSceneStrengthsEnabled != requestedSettings.neuralCharacterSceneStrengthsEnabled ||
					characterVisualIsolationChanged ||
					previousSettings.neuralCharacterFacesEnabled != requestedSettings.neuralCharacterFacesEnabled ||
					previousSettings.neuralCharacterSkinEnabled != requestedSettings.neuralCharacterSkinEnabled ||
					previousSettings.neuralCharacterHairEnabled != requestedSettings.neuralCharacterHairEnabled ||
					previousSettings.neuralCharacterHumansEnabled != requestedSettings.neuralCharacterHumansEnabled ||
					previousSettings.neuralCharacterOtherHumanoidsEnabled != requestedSettings.neuralCharacterOtherHumanoidsEnabled ||
					previousSettings.neuralCharacterCreaturesEnabled != requestedSettings.neuralCharacterCreaturesEnabled ||
					previousSettings.neuralCharacterAnimalsEnabled != requestedSettings.neuralCharacterAnimalsEnabled ||
					previousSettings.neuralCharacterOtherActorsEnabled != requestedSettings.neuralCharacterOtherActorsEnabled ||
					previousSettings.neuralCharacterArmorEnabled != requestedSettings.neuralCharacterArmorEnabled ||
					previousSettings.neuralCharacterWeaponsEnabled != requestedSettings.neuralCharacterWeaponsEnabled ||
					previousSettings.neuralCharacterProviderBlending != requestedSettings.neuralCharacterProviderBlending ||
					previousSettings.neuralCharacterFaceStrength != requestedSettings.neuralCharacterFaceStrength ||
					previousSettings.neuralCharacterSkinStrength != requestedSettings.neuralCharacterSkinStrength ||
					previousSettings.neuralCharacterHairStrength != requestedSettings.neuralCharacterHairStrength ||
					previousSettings.neuralCharacterArmorStrength != requestedSettings.neuralCharacterArmorStrength ||
					previousSettings.neuralCharacterWeaponsStrength != requestedSettings.neuralCharacterWeaponsStrength ||
					previousSettings.neuralCharacterMaximumDistanceMeters != requestedSettings.neuralCharacterMaximumDistanceMeters ||
					previousSettings.neuralCharacterAdaptiveRoiSelectionEnabled != requestedSettings.neuralCharacterAdaptiveRoiSelectionEnabled ||
					previousSettings.neuralCharacterFocusScale != requestedSettings.neuralCharacterFocusScale ||
					previousSettings.neuralCharacterMinimumFacePixelSize != requestedSettings.neuralCharacterMinimumFacePixelSize ||
					previousSettings.neuralCharacterCropMode != requestedSettings.neuralCharacterCropMode ||
					previousSettings.neuralCharacterPackedCrops != requestedSettings.neuralCharacterPackedCrops ||
					previousSettings.neuralCharacterRoiMargin != requestedSettings.neuralCharacterRoiMargin ||
					previousSettings.neuralCharacterRoiHoldFrames != requestedSettings.neuralCharacterRoiHoldFrames ||
					previousSettings.neuralCharacterDepthAwareFeatherEnabled != requestedSettings.neuralCharacterDepthAwareFeatherEnabled ||
					previousSettings.neuralCharacterVisibilityDepthTestEnabled != requestedSettings.neuralCharacterVisibilityDepthTestEnabled ||
					previousSettings.neuralCharacterFeatherRadius != requestedSettings.neuralCharacterFeatherRadius ||
					previousSettings.neuralCharacterDepthThreshold != requestedSettings.neuralCharacterDepthThreshold ||
					characterDebugViewChanged || characterMaskTestModeChanged;
				const bool settingsChanged =
					previousSettings.neuralReconstructionTuning != requestedSettings.neuralReconstructionTuning ||
					previousSettings.neuralRenderingParallelEyes != requestedSettings.neuralRenderingParallelEyes ||
					previousSettings.neuralRenderingPrewarmEnabled != requestedSettings.neuralRenderingPrewarmEnabled ||
					fovTaaDisabled || previousSettings.neuralRenderingMode != requestedSettings.neuralRenderingMode ||
					previousSettings.neuralRenderingFovOnly != requestedSettings.neuralRenderingFovOnly ||
					previousSettings.neuralRenderingRenderscaleFov != requestedSettings.neuralRenderingRenderscaleFov ||
					previousSettings.neuralRenderingCentralAreaPercent != requestedSettings.neuralRenderingCentralAreaPercent ||
					previousSettings.neuralRenderingCentralFeatherPixels != requestedSettings.neuralRenderingCentralFeatherPixels ||
					previousSettings.neuralRenderingEnabled != requestedSettings.neuralRenderingEnabled ||
					previousSettings.neuralRenderingInsertionPoint != requestedSettings.neuralRenderingInsertionPoint ||
					previousSettings.neuralRenderingBatchedStereo != requestedSettings.neuralRenderingBatchedStereo ||
					previousSettings.neuralRenderingDirectCommit != requestedSettings.neuralRenderingDirectCommit ||
					previousSettings.neuralRenderingPreset != requestedSettings.neuralRenderingPreset ||
					previousSettings.neuralRenderingIntensity != requestedSettings.neuralRenderingIntensity ||
					previousSettings.neuralRenderingLocalTone != requestedSettings.neuralRenderingLocalTone ||
					previousSettings.neuralRenderingLocalStructure != requestedSettings.neuralRenderingLocalStructure ||
					previousSettings.neuralRenderingSkinStructure != requestedSettings.neuralRenderingSkinStructure ||
					previousSettings.neuralRenderingStyle != requestedSettings.neuralRenderingStyle ||
					previousSettings.neuralRenderingNetwork != requestedSettings.neuralRenderingNetwork ||
					previousSettings.neuralRenderingAutoMask != requestedSettings.neuralRenderingAutoMask ||
					previousSettings.neuralRenderingUICorrection != requestedSettings.neuralRenderingUICorrection ||
					previousSettings.neuralRenderingSingleSubrectScale != requestedSettings.neuralRenderingSingleSubrectScale ||
					previousSettings.neuralRenderingModelResolutionPercent != requestedSettings.neuralRenderingModelResolutionPercent ||
					previousSettings.neuralRenderingGuidedReconstruction != requestedSettings.neuralRenderingGuidedReconstruction ||
					previousSettings.neuralRenderingConfidenceRejectionPercent != requestedSettings.neuralRenderingConfidenceRejectionPercent ||
					previousSettings.neuralRenderingPeripheralCompressionPercent != requestedSettings.neuralRenderingPeripheralCompressionPercent ||
					previousSettings.neuralRenderingFaceDetailProtectionPercent != requestedSettings.neuralRenderingFaceDetailProtectionPercent ||
					previousSettings.neuralRenderingPauseInCombat != requestedSettings.neuralRenderingPauseInCombat ||
					previousSettings.neuralRenderingPressureResolutionEnabled != requestedSettings.neuralRenderingPressureResolutionEnabled ||
					characterSettingsChanged;
				if (!settingsChanged) {
					return json{
						{ "error", "requested Neural Rendering settings already match the active settings" },
						{ "errorCode", "nr_configure_noop" },
						{ "action", "nr_configure" },
						{ "settingsChanged", false },
						{ "runtimeSettingsChanged", false },
						{ "historyResetRequested", false },
						{ "neuralRendering", NeuralRenderingStatusJson(upscaling) },
					};
				}
				const bool characterMaskModeChanged =
					previousSettings.neuralCharacterRenderingEnabled !=
						requestedSettings.neuralCharacterRenderingEnabled ||
					previousSettings.neuralCharacterSceneStrengthsEnabled != requestedSettings.neuralCharacterSceneStrengthsEnabled;
				const char* transition =
					!runtimeSettingsChanged ?
						(characterDebugViewChanged ? "character_debug_view" : "settings_staged") :
					enableStateChanged ?
						(previousSettings.neuralRenderingEnabled ? "disable" : "enable") :
					insertionPointChanged    ? "insertion_point" :
					implementationChanged    ? "implementation" :
					characterSettingsChanged ? "character_rendering" :
											   "tuning";
				const bool resetAttempted =
					runtimeSettingsChanged &&
					NeuralRendering::RequiresBackendRetirement(
						enableStateChanged, insertionPointChanged,
						NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(previousSettings.neuralRenderingMode)) !=
								NeuralRendering::ResolveInsertionPoint(NeuralRendering::ClampRenderingMode(requestedSettings.neuralRenderingMode)) ||
							previousSettings.neuralCharacterProviderBlending != requestedSettings.neuralCharacterProviderBlending,
						NeuralRendering::Renderer::Instance().IsFailureLatched() ||
							NeuralRendering::Renderer::Instance().IsQuarantined());

				settings = requestedSettings;
				bool backendResetSucceeded = false;
				const bool transitionSucceeded =
					!runtimeSettingsChanged ||
					upscaling.HandleNeuralRenderingSettingsTransition(
						previousSettings,
						"DevBench neural-rendering configuration", &backendResetSucceeded);
				if (!transitionSucceeded)
					settings = previousSettings;
				json response{
					{ "action", "nr_configure" },
					{ "settingsChanged", transitionSucceeded },
					{ "ok", transitionSucceeded },
					{ "runtimeSettingsChanged", runtimeSettingsChanged },
					{ "insertionPointChanged", insertionPointChanged },
					{ "implementationChanged", implementationChanged },
					{ "characterSettingsChanged", characterSettingsChanged },
					{ "characterMaskModeChanged", characterMaskModeChanged },
					{ "characterMaskTestModeChanged", characterMaskTestModeChanged },
					{ "characterDebugViewChanged", characterDebugViewChanged },
					{ "characterVisualIsolationChanged", characterVisualIsolationChanged },
					{ "stereoSubmissionChanged", stereoSubmissionChanged },
					{ "outputCommitChanged", outputCommitChanged },
					{ "transition", transition },
					{ "transitionSucceeded", transitionSucceeded },
					{ "historyResetRequested", runtimeSettingsChanged },
					{ "resetAttempted", resetAttempted },
					{ "resetSucceeded", resetAttempted ? json(backendResetSucceeded) : json(nullptr) },
					{ "fovTaaDisabled", transitionSucceeded && fovTaaDisabled },
					{ "neuralRendering", NeuralRenderingStatusJson(upscaling) },
				};
				if (!transitionSucceeded) {
					response["error"] = "neural-rendering backend reset did not complete";
					response["errorCode"] = "nr_transition_reset_failed";
				}
				return response;
			});
		}

		if (action == "nr_cycle_modes") {
			std::optional<uint32_t> requestedIndex;
			if (const auto matrixIndex = a_args.find("matrixIndex");
				matrixIndex != a_args.end()) {
				uint64_t parsedIndex = 0;
				if (matrixIndex->is_number_unsigned()) {
					parsedIndex = matrixIndex->get<uint64_t>();
				} else if (matrixIndex->is_number_integer()) {
					const auto signedIndex = matrixIndex->get<int64_t>();
					if (signedIndex < 0) {
						return {
							{ "error", "matrixIndex must be an integer in range 0..3" },
							{ "errorCode", "nr_matrix_index_invalid" },
						};
					}
					parsedIndex = static_cast<uint64_t>(signedIndex);
				} else {
					return {
						{ "error", "matrixIndex must be an integer in range 0..3" },
						{ "errorCode", "nr_matrix_index_invalid" },
					};
				}
				if (parsedIndex >= NeuralRendering::kPipelineImplementations.size()) {
					return {
						{ "error", "matrixIndex must be an integer in range 0..3" },
						{ "errorCode", "nr_matrix_index_invalid" },
					};
				}
				requestedIndex = static_cast<uint32_t>(parsedIndex);
			}

			return RunWithRendererOwnership([requestedIndex]() {
				if (!globals::game::isVR) {
					return json{
						{ "error", "neural-rendering stereo implementation cycling requires Skyrim VR" },
						{ "errorCode", "unsupported_runtime" },
					};
				}
				auto& upscaling = globals::features::upscaling;
				auto& settings = upscaling.settings;
				const auto previousSettings = settings;
				const uint32_t previousIndex =
					(previousSettings.neuralRenderingBatchedStereo ? 1u : 0u) |
					(previousSettings.neuralRenderingDirectCommit ? 2u : 0u);
				const uint32_t matrixSize = static_cast<uint32_t>(
					NeuralRendering::kPipelineImplementations.size());
				const uint32_t currentIndex = requestedIndex.value_or(
					(previousIndex + 1u) % matrixSize);
				const auto implementation =
					NeuralRendering::kPipelineImplementations[currentIndex];
				auto requestedSettings = previousSettings;
				requestedSettings.neuralRenderingBatchedStereo =
					implementation.batchedStereo;
				requestedSettings.neuralRenderingDirectCommit =
					implementation.directCommit;
				const bool settingsChanged = previousIndex != currentIndex;
				if (settingsChanged)
					settings = requestedSettings;
				const bool transitionSucceeded = !settingsChanged ||
				                                 upscaling.HandleNeuralRenderingSettingsTransition(
													 previousSettings,
													 "DevBench neural-rendering matrix cycle");
				if (!transitionSucceeded)
					settings = previousSettings;
				const auto appliedIndex = transitionSucceeded ? currentIndex : previousIndex;
				const auto appliedImplementation = NeuralRendering::kPipelineImplementations[appliedIndex];
				return json{
					{ "action", "nr_cycle_modes" },
					{ "ok", transitionSucceeded },
					{ "previousIndex", previousIndex },
					{ "currentIndex", appliedIndex },
					{ "nextIndex", (appliedIndex + 1u) % matrixSize },
					{ "settingsChanged", settingsChanged && transitionSucceeded },
					{ "noOp", !settingsChanged },
					{ "transitionSucceeded", transitionSucceeded },
					{ "historyResetRequested", settingsChanged },
					{ "selectedLane", NeuralImplementationJson(
										  appliedImplementation.batchedStereo,
										  appliedImplementation.directCommit) },
					{ "executionClaimed", false },
					{ "neuralRendering", NeuralRenderingStatusJson(upscaling) },
				};
			});
		}

		if (action == "nr_stall_recovery") {
			const auto reject = [&](const char* message) {
				auto error = RendererCommandRejection("invalid_nr_stall_recovery", message);
				error["action"] = action;
				return error;
			};
			for (const auto& [name, value] : a_args.items()) {
				(void)value;
				if (name != "action" && name != "expectedBuildId" && name != "simulateTransientStall")
					return reject("unknown stall recovery argument");
			}
			if (!a_args.contains("simulateTransientStall")) {
				return RunOnMainThread([]() {
					return json{ { "action", "nr_stall_recovery" }, { "ok", true },
						{ "neuralRendering", NeuralRenderingStatusJson(globals::features::upscaling) } };
				});
			}
			const auto& simulation = a_args.at("simulateTransientStall");
			if (!simulation.is_boolean() || !simulation.get<bool>())
				return reject("simulateTransientStall must be true");
			return RunWithRendererOwnership([]() {
				auto& upscaling = globals::features::upscaling;
				auto& renderer = NeuralRendering::Renderer::Instance();
				const bool wasQuarantined = renderer.IsQuarantined();
				const bool applied = upscaling.IsNeuralRenderingRequested() && renderer.SimulateTransientStall();
				const bool mutated = applied || (!wasQuarantined && renderer.IsQuarantined());
				json response{ { "action", "nr_stall_recovery" }, { "ok", applied },
					{ "mutationApplied", mutated }, { "simulationApplied", applied }, { "simulateTransientStall", true },
					{ "neuralRendering", NeuralRenderingStatusJson(upscaling) } };
				if (!applied) {
					response["errorCode"] = "nr_stall_injection_rejected";
					response["error"] = mutated ? "logical stall injection failed; NR was quarantined" :
					                              "logical stall injection requires requested healthy NR and a remaining automatic recovery attempt";
				}
				return response;
			});
		}

		if (action == "nr_memory_recovery") {
			const auto reject = [&](const char* message) {
				auto error = RendererCommandRejection("invalid_nr_memory_recovery", message);
				error["action"] = action;
				return error;
			};
			for (const auto& [name, value] : a_args.items()) {
				(void)value;
				if (name != "action" && name != "durationMilliseconds" && name != "simulateDlssWarning" && name != "conservationOnly" && name != "expectedBuildId")
					return reject("unknown memory recovery argument");
			}
			const bool conservationOnly = a_args.contains("conservationOnly");
			if (conservationOnly && (!a_args.at("conservationOnly").is_boolean() ||
										!a_args.at("conservationOnly").get<bool>() || !a_args.contains("durationMilliseconds")))
				return reject("conservationOnly must be true and requires durationMilliseconds");
			if (a_args.contains("simulateDlssWarning")) {
				const auto& warning = a_args.at("simulateDlssWarning");
				if (!warning.is_boolean() || !warning.get<bool>() || a_args.contains("durationMilliseconds"))
					return reject("simulateDlssWarning must be true and cannot be combined with durationMilliseconds");
				return RunWithRendererOwnership([]() {
					auto& upscaling = globals::features::upscaling;
					const bool applied = upscaling.IsNeuralRenderingRequested() &&
					                     NeuralRendering::Renderer::Instance().NotifyDlssMemoryPressure();
					json response{ { "action", "nr_memory_recovery" }, { "ok", applied },
						{ "mutationApplied", applied }, { "simulationApplied", applied }, { "simulateDlssWarning", true },
						{ "neuralRendering", NeuralRenderingStatusJson(upscaling) } };
					if (!applied) {
						response["errorCode"] = "nr_warning_rejected";
						response["error"] = "DLSS warning injection requires requested NR and a healthy backend";
					}
					return response;
				});
			}
			if (!a_args.contains("durationMilliseconds")) {
				return RunOnMainThread([]() {
					return json{ { "action", "nr_memory_recovery" }, { "ok", true },
						{ "neuralRendering", NeuralRenderingStatusJson(globals::features::upscaling) } };
				});
			}
			uint64_t duration = 0;
			if (!TryGetNonNegativeInteger(a_args.at("durationMilliseconds"), duration) ||
				duration > NeuralRendering::Renderer::kMaximumMemorySimulationMilliseconds)
				return reject("durationMilliseconds must be an integer from 0 to 30000");
			return RunWithRendererOwnership([durationMs = static_cast<std::uint32_t>(duration), conservationOnly]() {
				const bool applied = NeuralRendering::Renderer::Instance().SimulateMemoryPressure(durationMs, conservationOnly);
				json response{ { "action", "nr_memory_recovery" }, { "ok", applied },
					{ "mutationApplied", applied }, { "simulationApplied", applied }, { "durationMilliseconds", durationMs }, { "conservationOnly", conservationOnly },
					{ "neuralRendering", NeuralRenderingStatusJson(globals::features::upscaling) } };
				if (!applied) {
					response["errorCode"] = "nr_backend_faulted";
					response["error"] = "memory pressure injection requires a healthy NR backend";
				}
				return response;
			});
		}

		if (action == "nr_shader_invalidate") {
			return RunOnMainThread([]() {
				NeuralRendering::Renderer::Instance().ResetShaderCache();
				return json{ { "action", "nr_shader_invalidate" }, { "ok", true },
					{ "queued", true }, { "neuralRendering", NeuralRenderingStatusJson(globals::features::upscaling) } };
			});
		}

		if (action == "nr_reset") {
			return RunWithRendererOwnership([]() {
				auto& upscaling = globals::features::upscaling;
				const bool resetSucceeded =
					NeuralRendering::Renderer::Instance().Reset(true);
				if (resetSucceeded)
					NeuralRendering::CharacterRendering::Instance().Reset();
				upscaling.RequestHistoryReset();
				json response{
					{ "action", "nr_reset" },
					{ "ok", resetSucceeded },
					{ "resetSucceeded", resetSucceeded },
					{ "characterStateReset", resetSucceeded },
					{ "historyResetRequested", true },
					{ "neuralRendering", NeuralRenderingStatusJson(upscaling) },
				};
				if (!resetSucceeded) {
					response["error"] = "neural-rendering backend reset did not complete";
					response["errorCode"] = "nr_reset_failed";
				}
				return response;
			});
		}

		if (action.starts_with("texture_lifetime_") && !globals::game::isVR) {
			return json{ { "error", "D3D11 texture-lifetime capture requires Skyrim VR" } };
		}
		if (action.starts_with("dlss_trace_") && !globals::game::isVR) {
			return json{ { "error", "DLSS dispatch tracing requires Skyrim VR" } };
		}
		if (action == "status") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale iteration control requires Skyrim VR" } };
				return json{ { "action", "status" }, { "status", BuildStatus(globals::features::upscaling) } };
			});
		}

		if (action == "set_render_scale_link") {
			if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean())
				return { { "error", "set_render_scale_link requires boolean parameter 'enabled'" } };
			return RunOnMainThread([enabled = a_args["enabled"].get<bool>()]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale linking requires Skyrim VR" } };
				if (!globals::state || !globals::state->IsDeveloperMode())
					return json{ { "error", "developer mode is required to change render-scale linking" } };
				auto& upscaling = globals::features::upscaling;
				if (!upscaling.GetVRRenderScaleStressSessionSnapshot().active)
					return json{ { "error", "start a stress capture before changing render-scale linking" } };
				const bool accepted = upscaling.SetRenderScaleLinkedToUpscaling(enabled);
				return json{
					{ "action", "set_render_scale_link" },
					{ "enabled", enabled },
					{ "accepted", accepted },
					{ "status", BuildStatus(upscaling) },
				};
			});
		}

		if (action == "qualification_status") {
			return {
				{ "action", "qualification_status" },
				{ "qualification", QualificationStateJson() },
			};
		}

		if (action == "qualification_begin") {
			uint64_t transitionID = 0;
			uint64_t ownershipToken = 0;
			std::string ownerID;
			json error;
			if (!TryParsePositiveInteger(
					a_args,
					"transitionId",
					std::numeric_limits<uint64_t>::max(),
					transitionID,
					error) ||
				!TryParseQualificationOwnerID(a_args, ownerID, error)) {
				return error;
			}
			if (!globals::game::isVR) {
				return {
					{ "error", "render-scale qualification requires Skyrim VR" },
					{ "errorCode", "unsupported_runtime" },
				};
			}

			auto& store = GetQualificationStore();
			{
				std::lock_guard lock(store.mutex);
				const uint64_t activeID = store.active ? store.active->transitionID : 0;
				if (!QualificationPolicy::CanBegin(activeID)) {
					return {
						{ "error", "a render-scale qualification transition is already active" },
						{ "errorCode", "qualification_owned" },
						{ "requestedTransitionId", transitionID },
						{ "activeTransitionId", activeID },
					};
				}
				QualificationTransition transition;
				transition.transitionID = transitionID;
				transition.ownerID = ownerID;
				transition.ownershipToken =
					AllocateQualificationOwnershipTokenLocked(store);
				ownershipToken = transition.ownershipToken;
				store.active = std::move(transition);
			}
			bool retainOwnership = false;
			const SKSE::stl::scope_exit releaseOnFailure([&]() noexcept {
				if (!retainOwnership)
					ClearQualificationOwnership(transitionID, ownershipToken);
			});

			auto response = RunOnMainThread([transitionID, ownershipToken, ownerID]() {
				auto& upscaling = globals::features::upscaling;
				QualificationBaseline baseline;
				baseline.beginTick = QueryQualificationTick();
				baseline.tickFrequency = GetQualificationTickFrequency();
				baseline.beginFrame = globals::state ? globals::state->frameCount : 0;
				if (baseline.beginTick == 0 || baseline.tickFrequency == 0) {
					return json{
						{ "error", "QueryPerformanceCounter is unavailable" },
						{ "errorCode", "monotonic_clock_unavailable" },
					};
				}

				const auto session = upscaling.GetVRRenderScaleStressSessionSnapshot();
				if (!session.active) {
					return json{
						{ "error", "start the render-scale stress session before qualification_begin" },
						{ "errorCode", "stress_session_required" },
					};
				}
				const auto* player = RE::PlayerCharacter::GetSingleton();
				const auto* cell = player ? player->GetParentCell() : nullptr;
				const auto gate = upscaling.GetVRVendorWorkGateSnapshot();
				if (!player || !player->Get3D() || !cell ||
					!gate.completedWorldFrame || gate.currentPlayerCellFormID != cell->GetFormID()) {
					return json{
						{ "error", "qualification_begin requires a loaded in-world source cell" },
						{ "errorCode", "source_scene_unavailable" },
					};
				}

				const auto* api = QueryUpscalingService();
				if (!api || !api->GetSnapshot ||
					api->GetSnapshot(api->context, &baseline.apiSnapshot) !=
						CSX::UpscalingAPI::Status::kSuccess) {
					return json{
						{ "error", "public upscaling service snapshot is unavailable" },
						{ "errorCode", "upscaling_service_unavailable" },
					};
				}

				const auto controller = upscaling.GetVRRenderScaleTransitionSnapshot();
				baseline.sourceCellFormID = cell->GetFormID();
				baseline.sourceCellEditorID = Util::GetFormEditorID(cell);
				baseline.stressSessionID = session.sessionID;
				baseline.apiStateRevision = baseline.apiSnapshot.stateRevision;
				baseline.controllerRevision = controller.revision;
				baseline.applied = controller.applied;
				baseline.stable = controller.stable;
				baseline.foveationSettings =
					CaptureQualificationFoveationSettings(upscaling.settings);
				baseline.diagnostics =
					CaptureQualificationDiagnostics(upscaling, controller, session);

				auto& qualificationStore = GetQualificationStore();
				{
					std::lock_guard lock(qualificationStore.mutex);
					if (!qualificationStore.active ||
						!QualificationPolicy::OwnsTransitionInstance(
							qualificationStore.active->transitionID,
							qualificationStore.active->ownershipToken,
							transitionID,
							ownershipToken) ||
						qualificationStore.active->cancelled->load(std::memory_order_acquire)) {
						return json{
							{ "error", "qualification ownership was cancelled during begin" },
							{ "errorCode", "qualification_cancelled" },
						};
					}
					qualificationStore.active->baseline = baseline;
					qualificationStore.active->ready = true;
				}
				return json{
					{ "action", "qualification_begin" },
					{ "transitionId", transitionID },
					{ "ownerId", ownerID },
					{ "accepted", true },
					{ "baseline", QualificationBaselineJson(baseline) },
				};
			});
			if (response.contains("error")) {
				json evidence{
					{ "action", "qualification_begin" },
					{ "transitionId", transitionID },
					{ "ownerId", ownerID },
					{ "satisfied", false },
					{ "outcome", "error" },
					{ "error", response.value("error", std::string("qualification_begin failed")) },
					{ "errorCode", response.value("errorCode", std::string("qualification_begin_failed")) },
					{ "failure", response },
				};
				FinishQualification(transitionID, ownershipToken, evidence);
				return evidence;
			}
			response["qualification"] = QualificationStateJson();
			retainOwnership = true;
			return response;
		}

		if (action == "qualification_dispatch") {
			uint64_t transitionID = 0;
			uint64_t ownershipToken = 0;
			std::string ownerID;
			std::optional<std::string> cocCellEditorID;
			bool startPerformanceTelemetry = false;
			json error;
			if (!TryParsePositiveInteger(
					a_args,
					"transitionId",
					std::numeric_limits<uint64_t>::max(),
					transitionID,
					error) ||
				!TryParseQualificationOwnerID(a_args, ownerID, error) ||
				!TryParseQualificationCocCellEditorID(
					a_args, cocCellEditorID, error)) {
				return error;
			}
			if (a_args.contains("startPerformanceTelemetry")) {
				if (!a_args["startPerformanceTelemetry"].is_boolean()) {
					return {
						{ "error", "startPerformanceTelemetry must be a boolean" },
						{ "errorCode", "invalid_start_performance_telemetry" },
					};
				}
				startPerformanceTelemetry =
					a_args["startPerformanceTelemetry"].get<bool>();
			}

			{
				auto& store = GetQualificationStore();
				std::lock_guard lock(store.mutex);
				if (!store.active || store.active->transitionID != transitionID ||
					store.active->ownerID != ownerID) {
					return {
						{ "error", "qualification_dispatch does not own the active transition" },
						{ "errorCode", "qualification_owner_mismatch" },
						{ "requestedTransitionId", transitionID },
						{ "requestedOwnerId", ownerID },
						{ "activeTransitionId", store.active ? store.active->transitionID : 0 },
						{ "activeOwnerId", store.active ? store.active->ownerID : std::string{} },
					};
				}
				if (!store.active->ready) {
					return {
						{ "error", "qualification_begin has not completed" },
						{ "errorCode", "qualification_not_armed" },
					};
				}
				if (store.active->cancelled->load(std::memory_order_acquire)) {
					return {
						{ "error", "qualification transition is being cancelled" },
						{ "errorCode", "qualification_cancelled" },
					};
				}
				if (store.active->waitInProgress || store.active->dispatchTick != 0) {
					return {
						{ "error", "qualification dispatch was already marked" },
						{ "errorCode", "qualification_dispatch_already_marked" },
					};
				}
				ownershipToken = store.active->ownershipToken;
			}

			auto response = RunOnMainThread(
				[transitionID,
					ownershipToken,
					ownerID,
					cocCellEditorID,
					startPerformanceTelemetry]() {
					const uint64_t observationTick = QueryQualificationTick();
					const uint32_t observationFrame =
						globals::state ?
							globals::state->frameCountAtomic.load(std::memory_order_relaxed) :
							0u;
					if (observationTick == 0) {
						return json{
							{ "error", "QueryPerformanceCounter is unavailable" },
							{ "errorCode", "monotonic_clock_unavailable" },
						};
					}
					auto& upscaling = globals::features::upscaling;
					const auto controller =
						upscaling.GetVRRenderScaleTransitionSnapshot();
					json dispatchPresentationEvidence =
						ReplacementPresentationEvidenceJson(
							upscaling,
							controller,
							{},
							upscaling.vrRenderScaleUnresolvedPhysicalMutationEpoch.load(
								std::memory_order_acquire),
							upscaling.vrRenderScalePostMutationSerializationEpoch.load(
								std::memory_order_acquire),
							observationTick,
							observationFrame);
					dispatchPresentationEvidence["observationTick"] = observationTick;
					dispatchPresentationEvidence["observationFrame"] = observationFrame;
					auto& store = GetQualificationStore();
					std::lock_guard lock(store.mutex);
					if (!store.active ||
						!QualificationPolicy::OwnsTransitionInstance(
							store.active->transitionID,
							store.active->ownershipToken,
							transitionID,
							ownershipToken) ||
						store.active->ownerID != ownerID ||
						store.active->cancelled->load(std::memory_order_acquire)) {
						return json{
							{ "error", "qualification ownership changed before dispatch" },
							{ "errorCode", "qualification_owner_mismatch" },
						};
					}
					if (store.active->dispatchTick != 0) {
						return json{
							{ "error", "qualification dispatch was already marked" },
							{ "errorCode", "qualification_dispatch_already_marked" },
						};
					}

					if (startPerformanceTelemetry &&
						(upscaling.IsVRRenderScaleCPUPerformanceTelemetryActive() ||
							upscaling.IsVRRenderScaleGPUPerformanceTelemetryActive())) {
						return json{
							{ "error", "qualification dispatch requires inactive CPU and GPU performance telemetry" },
							{ "errorCode", "performance_telemetry_already_active" },
							{ "cpuPerformance", CPUPerformanceJson(upscaling) },
							{ "gpuPerformance", BuildGPUPerformanceStatus(upscaling) },
						};
					}

					const uint64_t dispatchTick = QueryQualificationTick();
					const uint32_t dispatchFrame =
						globals::state ?
							globals::state->frameCountAtomic.load(std::memory_order_relaxed) :
							0u;
					if (dispatchTick == 0) {
						return json{
							{ "error", "QueryPerformanceCounter became unavailable" },
							{ "errorCode", "monotonic_clock_unavailable" },
						};
					}
					json performanceTelemetry = nullptr;
					if (startPerformanceTelemetry) {
						const uint64_t cpuSessionID =
							upscaling.StartVRRenderScaleCPUPerformanceTelemetry(
								dispatchFrame);
						if (cpuSessionID == 0) {
							return json{
								{ "error", "the CPU telemetry session ID allocator failed" },
								{ "errorCode", "cpu_performance_session_id_unavailable" },
								{ "cpuPerformance", CPUPerformanceJson(upscaling) },
							};
						}
						upscaling.StartVRRenderScaleGPUPerformanceTelemetry(
							dispatchFrame);
						const auto cpuSnapshot =
							upscaling.GetVRRenderScaleCPUPerformanceSnapshot();
						const auto gpuSnapshot =
							upscaling.GetVRRenderScaleGPUPerformanceSnapshot();
						const uint64_t cpuStartFrame = cpuSnapshot[static_cast<std::size_t>(
							Upscaling::VRRenderScaleCPUPerformanceCounter::WindowStartFrame)];
						const uint64_t gpuStartFrame = gpuSnapshot[static_cast<std::size_t>(
							Upscaling::VRRenderScaleGPUPerformanceCounter::WindowStartFrame)];
						if (cpuStartFrame != dispatchFrame ||
							gpuStartFrame != dispatchFrame) {
							upscaling.StopVRRenderScaleGPUPerformanceTelemetry();
							upscaling.StopVRRenderScaleCPUPerformanceTelemetry();
							return json{
								{ "error", "performance telemetry did not bind to the qualification dispatch frame" },
								{ "errorCode", "performance_telemetry_dispatch_frame_mismatch" },
								{ "dispatchFrame", dispatchFrame },
								{ "cpuStartFrame", cpuStartFrame },
								{ "gpuStartFrame", gpuStartFrame },
							};
						}
						performanceTelemetry = {
							{ "started", true },
							{ "dispatchFrame", dispatchFrame },
							{ "cpuPerformance", CPUPerformanceJson(upscaling) },
							{ "gpuPerformance", BuildGPUPerformanceStatus(upscaling) },
						};
					}
					dispatchPresentationEvidence["tick"] = dispatchTick;
					dispatchPresentationEvidence["frame"] = dispatchFrame;
					if (cocCellEditorID) {
						const auto command = std::format("coc {}", *cocCellEditorID);
						RE::Console::ExecuteCommand(command.c_str());
					}
					store.active->dispatchTick = dispatchTick;
					store.active->dispatchFrame = dispatchFrame;
					store.active->cocCellEditorID = cocCellEditorID;
					store.active->dispatchPresentationEvidence =
						std::move(dispatchPresentationEvidence);
					store.active->presentationAudit = {};
					store.active->presentationAudit.active = true;
					store.active->presentationAudit.ownerTransitionID = transitionID;
					store.active->presentationAudit.ownerToken = ownershipToken;
					json result{
						{ "action", "qualification_dispatch" },
						{ "transitionId", transitionID },
						{ "ownerId", ownerID },
						{ "accepted", true },
						{ "timing", {
										{ "clock", "query_performance_counter" },
										{ "elapsedOrigin", cocCellEditorID ?
															   "coc_command" :
															   "qualification_dispatch" },
										{ "dispatchTick", dispatchTick },
										{ "tickFrequency", store.active->baseline.tickFrequency },
									} },
						{ "dispatchFrame", dispatchFrame },
						{ "replacementPresentation", store.active->dispatchPresentationEvidence },
					};
					if (cocCellEditorID) {
						result["cocCellEditorId"] = *cocCellEditorID;
						result["cocIssued"] = true;
					}
					if (startPerformanceTelemetry)
						result["performanceTelemetry"] = std::move(performanceTelemetry);
					return result;
				});
			if (!response.contains("error"))
				response["qualification"] = QualificationStateJson();
			return response;
		}

		if (action == "qualification_cancel") {
			uint64_t transitionID = 0;
			std::string ownerID;
			json error;
			if (!TryParsePositiveInteger(
					a_args,
					"transitionId",
					std::numeric_limits<uint64_t>::max(),
					transitionID,
					error) ||
				!TryParseQualificationOwnerID(a_args, ownerID, error)) {
				return error;
			}

			QualificationTransition transition;
			{
				auto& store = GetQualificationStore();
				std::lock_guard lock(store.mutex);
				if (!store.active) {
					if (!QualificationEvidenceOwnedBy(
							store.lastEvidence, transitionID, ownerID)) {
						return {
							{ "error", "qualification_cancel does not own an active or retained transition" },
							{ "errorCode", "qualification_owner_mismatch" },
							{ "cancelled", false },
							{ "requestedTransitionId", transitionID },
							{ "requestedOwnerId", ownerID },
							{ "activeTransitionId", 0 },
							{ "activeOwnerId", "" },
						};
					}
					return {
						{ "action", "qualification_cancel" },
						{ "cancelled", false },
						{ "alreadyInactive", true },
						{ "transitionId", transitionID },
						{ "ownerId", ownerID },
						{ "lastEvidence", store.lastEvidence },
					};
				}
				if (transitionID != store.active->transitionID ||
					ownerID != store.active->ownerID) {
					return {
						{ "error", "qualification_cancel does not own the active transition" },
						{ "errorCode", "qualification_owner_mismatch" },
						{ "cancelled", false },
						{ "requestedTransitionId", transitionID },
						{ "requestedOwnerId", ownerID },
						{ "activeTransitionId", store.active->transitionID },
						{ "activeOwnerId", store.active->ownerID },
					};
				}
				transition = *store.active;
				transition.cancelled->store(true, std::memory_order_release);
			}
			if (transition.waitInProgress) {
				return {
					{ "action", "qualification_cancel" },
					{ "transitionId", transitionID },
					{ "ownerId", ownerID },
					{ "cancellationRequested", true },
					{ "cancelled", false },
					{ "outcome", "cancellation_requested" },
				};
			}

			bool completed = false;
			const SKSE::stl::scope_exit releaseOnFailure([&]() noexcept {
				if (!completed)
					ClearQualificationOwnership(
						transitionID, transition.ownershipToken);
			});
			const uint64_t tick = QueryQualificationTick();
			const uint32_t frame = transition.dispatchTick != 0 ?
			                           transition.dispatchFrame :
			                           transition.baseline.beginFrame;
			auto evidence = BuildQualificationReceipt(
				transition, "cancelled", nullptr, nullptr, nullptr,
				tick, frame, nullptr,
				"qualification_cancelled");
			evidence["action"] = "qualification_cancel";
			evidence["ownerId"] = ownerID;
			evidence["cancelled"] = true;
			FinishQualification(
				transitionID, transition.ownershipToken, evidence);
			completed = true;
			return evidence;
		}

		if (action == "qualification_wait") {
			uint64_t transitionID = 0;
			uint64_t timeoutMs = kQualificationMaximumTimeoutMs;
			std::string ownerID;
			QualificationMilestone milestone = QualificationMilestone::Strict;
			json error;
			if (!TryParsePositiveInteger(
					a_args,
					"transitionId",
					std::numeric_limits<uint64_t>::max(),
					transitionID,
					error) ||
				!TryParseQualificationOwnerID(a_args, ownerID, error)) {
				return error;
			}
			if (a_args.contains("timeoutMs") &&
				!TryParsePositiveInteger(
					a_args,
					"timeoutMs",
					kQualificationMaximumTimeoutMs,
					timeoutMs,
					error)) {
				return error;
			}
			QualificationExpectedCell expectedCell;
			std::optional<QualificationTarget> target;
			std::optional<QualificationFoveationTarget> foveation;
			if (!TryParseQualificationMilestone(a_args, milestone, error) ||
				!TryParseExpectedCell(a_args, expectedCell, error) ||
				!TryParseQualificationTarget(a_args, target, error) ||
				!TryParseQualificationFoveationTarget(a_args, foveation, error)) {
				return error;
			}
			const auto controllerAtWait = target ?
			                                  globals::features::upscaling.GetVRRenderScaleTransitionSnapshot() :
			                                  Upscaling::VRRenderScaleTransitionSnapshot{};

			QualificationTransition transition;
			{
				auto& store = GetQualificationStore();
				std::lock_guard lock(store.mutex);
				const uint64_t activeID = store.active ? store.active->transitionID : 0;
				if (!store.active ||
					!QualificationPolicy::OwnsTransition(activeID, transitionID) ||
					store.active->ownerID != ownerID) {
					return {
						{ "error", "qualification_wait does not own the active transition" },
						{ "errorCode", "qualification_owner_mismatch" },
						{ "requestedTransitionId", transitionID },
						{ "requestedOwnerId", ownerID },
						{ "activeTransitionId", activeID },
						{ "activeOwnerId", store.active ? store.active->ownerID : std::string{} },
						{ "lastEvidence", store.lastEvidence },
					};
				}
				if (store.active->cancelled->load(std::memory_order_acquire)) {
					return {
						{ "error", "qualification transition is being cancelled" },
						{ "errorCode", "qualification_cancelled" },
						{ "transitionId", transitionID },
					};
				}
				if (!store.active->ready) {
					return {
						{ "error", "qualification_begin has not completed" },
						{ "errorCode", "qualification_not_armed" },
					};
				}
				if (store.active->dispatchTick == 0) {
					return {
						{ "error", "qualification_dispatch has not completed" },
						{ "errorCode", "qualification_dispatch_required" },
					};
				}
				if (store.active->waitInProgress) {
					return {
						{ "error", "qualification_wait is already active for this transition" },
						{ "errorCode", "qualification_wait_active" },
					};
				}
				if (target) {
					SeedNativeTargetMutationExpectation(
						*store.active, *target, controllerAtWait);
				}
				store.active->expectedTarget = target;
				store.active->waitInProgress = true;
				store.active->milestone = milestone;
				transition = *store.active;
			}
			const SKSE::stl::scope_exit releaseWait([&]() noexcept {
				ReleaseQualificationWait(
					transitionID, transition.ownershipToken);
			});

			const uint64_t deadline = QualificationPolicy::SaturatingDeadlineTick(
				transition.dispatchTick,
				timeoutMs,
				transition.baseline.tickFrequency);
			json lastObservation = nullptr;
			bool replacementTimelineFailureReported = false;
			for (;;) {
				const uint64_t beforeTick = QueryQualificationTick();
				const uint32_t lastFrame = lastObservation.is_object() ?
				                               lastObservation.value("frame", transition.dispatchFrame) :
				                               transition.dispatchFrame;
				if (transition.cancelled->load(std::memory_order_acquire)) {
					auto receipt = BuildQualificationReceipt(
						transition, "cancelled", &expectedCell,
						target ? &*target : nullptr, &foveation,
						beforeTick, lastFrame, std::move(lastObservation),
						"qualification_cancelled");
					receipt["error"] = "qualification transition was cancelled";
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}
				if (!QualificationPolicy::IsWithinDeadline(beforeTick, deadline)) {
					auto receipt = BuildQualificationReceipt(
						transition, "timeout", &expectedCell,
						target ? &*target : nullptr, &foveation,
						beforeTick, lastFrame, std::move(lastObservation),
						"qualification_timeout");
					receipt["timing"]["timeoutMs"] = timeoutMs;
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}

				auto observation = RunOnMainThread(
					[transition, expectedCell, target, foveation]() {
						return CaptureQualificationObservation(
							transition, expectedCell, target, foveation);
					},
					QualificationDispatchTimeout(
						beforeTick, deadline, transition.baseline.tickFrequency));
				if (transition.cancelled->load(std::memory_order_acquire)) {
					const uint64_t tick = QueryQualificationTick();
					const uint32_t frame = observation.value("frame", lastFrame);
					auto receipt = BuildQualificationReceipt(
						transition, "cancelled", &expectedCell,
						target ? &*target : nullptr, &foveation,
						tick, frame, std::move(observation),
						"qualification_cancelled");
					receipt["error"] = "qualification transition was cancelled";
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}
				if (observation.contains("error")) {
					const auto errorCode = observation.value("errorCode", std::string{});
					if (QualificationPolicy::IsTransientObservationDispatchError(errorCode))
						continue;
					const uint64_t tick = QueryQualificationTick();
					auto receipt = BuildQualificationReceipt(
						transition, "error", &expectedCell,
						target ? &*target : nullptr, &foveation,
						tick, lastFrame, std::move(lastObservation),
						"qualification_observation_error");
					receipt["error"] = "qualification observation failed";
					receipt["errorCode"] = "qualification_observation_error";
					receipt["failure"] = std::move(observation);
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}

				const uint64_t observedTick = observation.value("tick", QueryQualificationTick());
				const uint32_t observedFrame = observation.value("frame", lastFrame);
				const bool withinDeadline =
					QualificationPolicy::IsWithinDeadline(observedTick, deadline);
				const QualificationPolicy::MilestoneEvaluation milestoneEvaluation{
					.presentationFailures = observation.value(
						"presentationFailureMask",
						std::numeric_limits<uint64_t>::max()),
					.cleanupFailures = observation.value(
						"cleanupFailureMask",
						std::numeric_limits<uint64_t>::max()),
					.strictFailures = observation.value(
						"strictFailureMask",
						std::numeric_limits<uint64_t>::max()),
				};
				if (withinDeadline) {
					RecordQualificationMilestones(
						transition,
						milestoneEvaluation.PresentationStable(),
						milestoneEvaluation.CleanupDrained(),
						milestoneEvaluation.StrictSatisfied(),
						observedTick,
						observedFrame);
					TryRecordQualificationReplacementTimeline(
						transition,
						observation,
						replacementTimelineFailureReported);
				}
				if (QualificationPolicy::IsMilestoneSatisfied(
						milestone, milestoneEvaluation) &&
					withinDeadline) {
					const std::string_view outcome =
						milestone == QualificationMilestone::Presentation ?
							"presentation_stable" :
						milestone == QualificationMilestone::Cleanup ?
							"cleanup_drained" :
							"stable";
					auto receipt = BuildQualificationReceipt(
						transition, outcome, &expectedCell,
						target ? &*target : nullptr, &foveation,
						observedTick, observedFrame, std::move(observation));
					receipt["timing"]["timeoutMs"] = timeoutMs;
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}
				if (observation.value("terminalError", false)) {
					auto receipt = BuildQualificationReceipt(
						transition, "error", &expectedCell,
						target ? &*target : nullptr, &foveation,
						observedTick, observedFrame, std::move(observation),
						"qualification_terminal_error");
					receipt["error"] = "qualification reached a terminal state";
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}
				if (!withinDeadline) {
					auto receipt = BuildQualificationReceipt(
						transition, "timeout", &expectedCell,
						target ? &*target : nullptr, &foveation,
						observedTick, observedFrame, std::move(observation),
						"qualification_timeout");
					receipt["timing"]["timeoutMs"] = timeoutMs;
					FinishQualification(
						transitionID, transition.ownershipToken, receipt);
					return receipt;
				}
				lastObservation = std::move(observation);
				std::this_thread::yield();
			}
		}

		if (action == "dlss_trace_status") {
			return {
				{ "action", "dlss_trace_status" },
				{ "capture", DLSSDevBenchTraceSummaryJson(globals::features::upscaling.streamline.GetDLSSDevBenchTraceSnapshot(false)) },
			};
		}

		if (action == "dlss_trace_start") {
			auto& streamline = globals::features::upscaling.streamline;
			if (!streamline.StartDLSSDevBenchTrace()) {
				return {
					{ "error", "a DLSS dispatch trace is already active" },
					{ "capture", DLSSDevBenchTraceSummaryJson(streamline.GetDLSSDevBenchTraceSnapshot(false)) },
				};
			}
			return {
				{ "action", "dlss_trace_start" },
				{ "capture", DLSSDevBenchTraceSummaryJson(streamline.GetDLSSDevBenchTraceSnapshot(false)) },
			};
		}

		if (action == "dlss_trace_read") {
			uint64_t afterSequence = 0;
			if (a_args.contains("afterSequence")) {
				if (!TryGetNonNegativeInteger(a_args["afterSequence"], afterSequence))
					return { { "error", "afterSequence must be a non-negative integer" } };
			}
			uint64_t limit = kDLSSDevBenchTraceDefaultReadLimit;
			if (a_args.contains("limit")) {
				if (!TryGetNonNegativeInteger(a_args["limit"], limit))
					return { { "error", "limit must be a non-negative integer" } };
				if (limit < 1 || limit > Streamline::kDLSSDevBenchTraceCapacity) {
					return {
						{ "error", "limit is outside the supported range" },
						{ "minimum", 1 },
						{ "maximum", Streamline::kDLSSDevBenchTraceCapacity },
					};
				}
			}
			return {
				{ "action", "dlss_trace_read" },
				{ "capture", DLSSDevBenchTraceReadJson(
								 globals::features::upscaling.streamline.GetDLSSDevBenchTraceSnapshot(),
								 afterSequence,
								 static_cast<std::size_t>(limit)) },
			};
		}

		if (action == "dlss_trace_stop") {
			std::optional<uint64_t> expectedSessionID;
			json error;
			if (!TryParseOptionalIntegerExpectation(
					a_args,
					"expectedSessionId",
					1,
					"invalid_expected_session_id",
					expectedSessionID,
					error)) {
				return error;
			}
			auto& streamline = globals::features::upscaling.streamline;
			const auto capture = streamline.GetDLSSDevBenchTraceSnapshot(false);
			if (!capture.active) {
				return {
					{ "error", "no DLSS dispatch trace is active" },
					{ "capture", DLSSDevBenchTraceSummaryJson(capture) },
				};
			}
			if (expectedSessionID && capture.sessionID != *expectedSessionID) {
				return {
					{ "error", "dlss_trace_stop does not own the active trace session" },
					{ "errorCode", "dlss_trace_session_mismatch" },
					{ "expectedSessionId", *expectedSessionID },
					{ "activeSessionId", capture.sessionID },
					{ "capture", DLSSDevBenchTraceSummaryJson(capture) },
				};
			}
			if (!streamline.StopDLSSDevBenchTrace(expectedSessionID.value_or(0))) {
				const auto current = streamline.GetDLSSDevBenchTraceSnapshot(false);
				json response{
					{ "error", "the DLSS dispatch trace changed before it could be stopped" },
					{ "capture", DLSSDevBenchTraceSummaryJson(current) },
				};
				if (expectedSessionID) {
					response["errorCode"] = "dlss_trace_session_mismatch";
					response["expectedSessionId"] = *expectedSessionID;
					response["activeSessionId"] = current.active ? current.sessionID : 0;
				}
				return response;
			}
			return {
				{ "action", "dlss_trace_stop" },
				{ "capture", DLSSDevBenchTraceSummaryJson(streamline.GetDLSSDevBenchTraceSnapshot(false)) },
			};
		}

		if (action == "dlss_trace_reset") {
			auto& streamline = globals::features::upscaling.streamline;
			if (!streamline.ResetDLSSDevBenchTrace()) {
				return {
					{ "error", "stop the active DLSS dispatch trace before resetting it" },
					{ "capture", DLSSDevBenchTraceSummaryJson(streamline.GetDLSSDevBenchTraceSnapshot(false)) },
				};
			}
			return {
				{ "action", "dlss_trace_reset" },
				{ "capture", DLSSDevBenchTraceSummaryJson(streamline.GetDLSSDevBenchTraceSnapshot(false)) },
			};
		}

		if (action == "cpu_performance_status") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale CPU telemetry requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				return json{
					{ "action", "cpu_performance_status" },
					{ "cpuPerformance", CPUPerformanceJson(upscaling) },
				};
			});
		}

		if (action == "cpu_performance_start") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale CPU telemetry requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (upscaling.IsVRRenderScaleCPUPerformanceTelemetryActive()) {
					return json{
						{ "error", "a render-scale CPU telemetry capture is already active" },
						{ "cpuPerformance", CPUPerformanceJson(upscaling) },
					};
				}
				const uint64_t sessionID =
					upscaling.StartVRRenderScaleCPUPerformanceTelemetry();
				if (sessionID == 0) {
					return json{
						{ "error", "the CPU telemetry session ID allocator failed" },
						{ "errorCode", "cpu_performance_session_id_unavailable" },
						{ "cpuPerformance", CPUPerformanceJson(upscaling) },
					};
				}
				return json{
					{ "action", "cpu_performance_start" },
					{ "cpuPerformance", CPUPerformanceJson(upscaling) },
				};
			});
		}

		if (action == "cpu_performance_stop") {
			std::optional<uint64_t> expectedSessionID;
			std::optional<uint64_t> expectedStartFrame;
			json error;
			if (!TryParseOptionalIntegerExpectation(
					a_args,
					"expectedSessionId",
					1,
					"invalid_expected_session_id",
					expectedSessionID,
					error) ||
				!TryParseOptionalIntegerExpectation(
					a_args,
					"expectedStartFrame",
					0,
					"invalid_expected_start_frame",
					expectedStartFrame,
					error)) {
				return error;
			}
			return RunOnMainThread([expectedSessionID, expectedStartFrame]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale CPU telemetry requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (!upscaling.IsVRRenderScaleCPUPerformanceTelemetryActive()) {
					return json{
						{ "error", "no render-scale CPU telemetry capture is active" },
						{ "cpuPerformance", CPUPerformanceJson(upscaling) },
					};
				}
				const uint64_t activeSessionID =
					upscaling.GetVRRenderScaleCPUPerformanceSessionID();
				if (expectedSessionID && activeSessionID != *expectedSessionID) {
					return json{
						{ "error", "cpu_performance_stop does not own the active capture session" },
						{ "errorCode", "cpu_performance_session_mismatch" },
						{ "expectedSessionId", *expectedSessionID },
						{ "activeSessionId", activeSessionID },
						{ "cpuPerformance", CPUPerformanceJson(upscaling) },
					};
				}
				const auto snapshot =
					upscaling.GetVRRenderScaleCPUPerformanceSnapshot();
				const uint64_t activeStartFrame = snapshot[static_cast<std::size_t>(
					Upscaling::VRRenderScaleCPUPerformanceCounter::WindowStartFrame)];
				if (expectedStartFrame && activeStartFrame != *expectedStartFrame) {
					return json{
						{ "error", "cpu_performance_stop does not own the active capture window" },
						{ "errorCode", "cpu_performance_start_frame_mismatch" },
						{ "expectedStartFrame", *expectedStartFrame },
						{ "activeStartFrame", activeStartFrame },
						{ "activeSessionId", activeSessionID },
						{ "cpuPerformance", CPUPerformanceJson(upscaling) },
					};
				}
				upscaling.StopVRRenderScaleCPUPerformanceTelemetry();
				return json{
					{ "action", "cpu_performance_stop" },
					{ "cpuPerformance", CPUPerformanceJson(upscaling) },
				};
			});
		}

		if (action == "cpu_performance_reset") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale CPU telemetry requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (upscaling.IsVRRenderScaleCPUPerformanceTelemetryActive()) {
					return json{
						{ "error", "stop the render-scale CPU telemetry capture before resetting it" },
						{ "cpuPerformance", CPUPerformanceJson(upscaling) },
					};
				}
				upscaling.ResetVRRenderScaleCPUPerformanceTelemetry();
				return json{
					{ "action", "cpu_performance_reset" },
					{ "cpuPerformance", CPUPerformanceJson(upscaling) },
				};
			});
		}

		if (action == "fsr_shared_guides") {
			std::optional<bool> enabled;
			if (a_args.contains("enabled")) {
				if (!a_args["enabled"].is_boolean())
					return json{ { "error", "fsr_shared_guides enabled must be a boolean" } };
				enabled = a_args["enabled"].get<bool>();
			}
			return RunOnMainThread([enabled]() {
				if (!globals::game::isVR)
					return json{ { "error", "shared guide diagnostics require Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (enabled && !upscaling.SetFSRSharedGuideInputsEnabled(*enabled))
					return json{ { "error", "stop GPU performance capture before changing shared guide mode" } };
				return json{
					{ "action", "fsr_shared_guides" },
					{ "enabled", upscaling.fidelityFX.AreRuntimeSharedGuideInputsEnabled() },
					{ "scope", "eligible full-eye runtime FSR inputs only; copied guides remain the fallback" },
				};
			});
		}

		if (action == "gpu_performance_status") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "GPU performance capture requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				return json{ { "action", "gpu_performance_status" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
			});
		}

		if (action == "gpu_performance_start") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "GPU performance capture requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (upscaling.IsVRRenderScaleGPUPerformanceTelemetryActive())
					return json{ { "error", "a GPU performance capture is already active" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
				upscaling.StartVRRenderScaleGPUPerformanceTelemetry();
				return json{ { "action", "gpu_performance_start" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
			});
		}

		if (action == "gpu_performance_stop") {
			std::optional<uint64_t> expectedStartFrame;
			json error;
			if (!TryParseOptionalIntegerExpectation(
					a_args,
					"expectedStartFrame",
					0,
					"invalid_expected_start_frame",
					expectedStartFrame,
					error)) {
				return error;
			}
			return RunOnMainThread([expectedStartFrame]() {
				if (!globals::game::isVR)
					return json{ { "error", "GPU performance capture requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (!upscaling.IsVRRenderScaleGPUPerformanceTelemetryActive())
					return json{ { "error", "no GPU performance capture is active" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
				const auto snapshot = upscaling.GetVRRenderScaleGPUPerformanceSnapshot();
				const uint64_t activeStartFrame = snapshot[static_cast<std::size_t>(
					Upscaling::VRRenderScaleGPUPerformanceCounter::WindowStartFrame)];
				if (expectedStartFrame && activeStartFrame != *expectedStartFrame) {
					return json{
						{ "error", "gpu_performance_stop does not own the active capture window" },
						{ "errorCode", "gpu_performance_start_frame_mismatch" },
						{ "expectedStartFrame", *expectedStartFrame },
						{ "activeStartFrame", activeStartFrame },
						{ "capture", BuildGPUPerformanceStatus(upscaling) },
					};
				}
				upscaling.StopVRRenderScaleGPUPerformanceTelemetry();
				return json{ { "action", "gpu_performance_stop" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
			});
		}

		if (action == "gpu_performance_reset") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "GPU performance capture requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (upscaling.IsVRRenderScaleGPUPerformanceTelemetryActive())
					return json{ { "error", "stop the GPU performance capture before resetting it" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
				upscaling.ResetVRRenderScaleGPUPerformanceTelemetry();
				return json{ { "action", "gpu_performance_reset" }, { "capture", BuildGPUPerformanceStatus(upscaling) } };
			});
		}

		if (action == "record") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale iteration control requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				return json{
					{ "action", "record" },
					{ "record", upscaling.BuildVRRenderScaleIterationRecord() },
					{ "status", BuildStatus(upscaling) },
					{ "statusRelation", "captured_after_record" },
				};
			});
		}

		if (action == "start") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale iteration control requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (upscaling.GetVRRenderScaleStressSessionSnapshot().active)
					return json{ { "error", "a stress capture is already active" }, { "status", BuildStatus(upscaling) } };
				upscaling.StartVRRenderScaleStressSession();
				return json{ { "action", "start" }, { "status", BuildStatus(upscaling) } };
			});
		}

		if (action == "stop") {
			std::optional<uint64_t> expectedSessionID;
			json error;
			if (!TryParseOptionalIntegerExpectation(
					a_args,
					"expectedSessionId",
					1,
					"invalid_expected_session_id",
					expectedSessionID,
					error)) {
				return error;
			}
			return RunOnMainThread([expectedSessionID]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale iteration control requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				const auto session = upscaling.GetVRRenderScaleStressSessionSnapshot();
				if (!session.active)
					return json{ { "error", "no stress capture is active" }, { "status", BuildStatus(upscaling) } };
				if (expectedSessionID && session.sessionID != *expectedSessionID) {
					return json{
						{ "error", "stop does not own the active stress capture" },
						{ "errorCode", "stress_session_mismatch" },
						{ "expectedSessionId", *expectedSessionID },
						{ "activeSessionId", session.sessionID },
						{ "status", BuildStatus(upscaling) },
					};
				}
				upscaling.StopVRRenderScaleStressSession();
				return json{
					{ "action", "stop" },
					{ "record", upscaling.BuildVRRenderScaleIterationRecord() },
					{ "status", BuildStatus(upscaling) },
					{ "statusRelation", "captured_after_record" },
				};
			});
		}

		if (action == "reset") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale iteration control requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				if (upscaling.GetVRRenderScaleStressSessionSnapshot().active)
					return json{ { "error", "stop the active capture before resetting it" }, { "status", BuildStatus(upscaling) } };
				upscaling.ResetVRRenderScaleStressSession();
				return json{ { "action", "reset" }, { "status", BuildStatus(upscaling) } };
			});
		}

		if (action == "probe_start") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "load presentation probing requires Skyrim VR" } };
				if (!globals::state || !globals::state->IsDeveloperMode())
					return json{ { "error", "developer mode is required to start a load presentation probe" } };
				auto& upscaling = globals::features::upscaling;
				const auto status = upscaling.BuildVRLoadPresentationProbeStatus();
				if (status.value("active", false))
					return json{ { "error", "a load presentation probe is already active" }, { "status", status } };
				if (!globals::features::vr.InstallSubmitHook(false)) {
					return json{
						{ "error", "OpenVR submit interception is not available; load presentation probe was not started" },
						{ "status", status }
					};
				}
				upscaling.StartVRLoadPresentationProbe();
				return json{ { "action", "probe_start" }, { "status", upscaling.BuildVRLoadPresentationProbeStatus() } };
			});
		}

		if (action == "probe_stop") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "load presentation probing requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				const auto status = upscaling.BuildVRLoadPresentationProbeStatus();
				if (!status.value("active", false))
					return json{ { "error", "no load presentation probe is active" }, { "status", status } };
				upscaling.StopVRLoadPresentationProbe();
				return json{ { "action", "probe_stop" }, { "status", upscaling.BuildVRLoadPresentationProbeStatus() } };
			});
		}

		if (action == "probe_record") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "load presentation probing requires Skyrim VR" } };
				return json{
					{ "action", "probe_record" },
					{ "record", globals::features::upscaling.BuildVRLoadPresentationProbeRecord() },
				};
			});
		}

		if (action == "probe_reset") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "load presentation probing requires Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				const auto status = upscaling.BuildVRLoadPresentationProbeStatus();
				if (status.value("active", false))
					return json{ { "error", "stop the load presentation probe before resetting it" }, { "status", status } };
				upscaling.ResetVRLoadPresentationProbe();
				return json{ { "action", "probe_reset" }, { "status", upscaling.BuildVRLoadPresentationProbeStatus() } };
			});
		}

		if (action == "ham_status") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "HMD-mask diagnostics require Skyrim VR" } };
				return json{
					{ "action", "ham_status" },
					{ "hamApiVersion", 3 },
					{ "status", globals::features::upscaling.BuildVRHMDMaskDiagnosticsStatus() },
				};
			});
		}

		if (action == "ham_reset") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "HMD-mask diagnostics require Skyrim VR" } };
				auto& upscaling = globals::features::upscaling;
				upscaling.ResetVRHMDMaskDiagnostics();
				return json{
					{ "action", "ham_reset" },
					{ "hamApiVersion", 3 },
					{ "status", upscaling.BuildVRHMDMaskDiagnosticsStatus() },
				};
			});
		}

		if (action == "trim") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "DXGI memory trimming requires Skyrim VR" } };
				if (!globals::state || !globals::state->IsDeveloperMode())
					return json{ { "error", "developer mode is required to request a diagnostic DXGI trim" } };

				auto& upscaling = globals::features::upscaling;
				const auto before = upscaling.GetVRRenderScaleTransitionSnapshot();
				if (before.memoryTrim.pending)
					return json{ { "error", "a GPU-fenced DXGI trim is already pending" }, { "status", BuildStatus(upscaling) } };

				uint64_t ownerEpoch = g_nextDiagnosticTrimEpoch.fetch_add(1, std::memory_order_acq_rel);
				if (ownerEpoch == 0)
					ownerEpoch = g_nextDiagnosticTrimEpoch.fetch_add(1, std::memory_order_acq_rel);
				const bool armed = upscaling.ArmVRRenderScaleMemoryTrim(
					ownerEpoch,
					Upscaling::VRRenderScaleMemoryTrimReason::Pressure);
				return json{
					{ "action", "trim" },
					{ "armed", armed },
					{ "ownerEpoch", ownerEpoch },
					{ "status", BuildStatus(upscaling) },
				};
			});
		}

		if (action == "graphics_context_status") {
			return RunOnMainThread([action]() {
				return json{ { "action", action }, { "graphicsContext", BuildGraphicsContextStatus() } };
			});
		}

		if (action == "texture_lifetime_start") {
			return RunOnMainThread([]() {
				if (!globals::game::isVR)
					return json{ { "error", "D3D11 texture-lifetime capture requires Skyrim VR" } };
				if (!Diagnostics::D3DTextureLifetimeTracker::Start())
					return json{
						{ "error", "a D3D11 texture-lifetime capture is already active" },
						{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
					};
				return json{
					{ "action", "texture_lifetime_start" },
					{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
				};
			});
		}

		if (action == "texture_lifetime_status") {
			return json{
				{ "action", "texture_lifetime_status" },
				{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
			};
		}

		if (action == "texture_lifetime_checkpoint") {
			if (!Diagnostics::D3DTextureLifetimeTracker::Checkpoint())
				return {
					{ "error", "no D3D11 texture-lifetime capture is active" },
					{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
				};
			return {
				{ "action", "texture_lifetime_checkpoint" },
				{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
			};
		}

		if (action == "texture_lifetime_stop") {
			return RunOnMainThread([]() {
				if (!Diagnostics::D3DTextureLifetimeTracker::Stop())
					return json{
						{ "error", "no D3D11 texture-lifetime capture is active" },
						{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
					};
				return json{
					{ "action", "texture_lifetime_stop" },
					{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
				};
			});
		}

		if (action == "texture_lifetime_reset") {
			if (!Diagnostics::D3DTextureLifetimeTracker::Reset())
				return {
					{ "error", "stop the active D3D11 texture-lifetime capture before resetting it" },
					{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
				};
			return {
				{ "action", "texture_lifetime_reset" },
				{ "capture", Diagnostics::D3DTextureLifetimeTracker::BuildStatus() }
			};
		}

		if (action == "apply") {
			if (!a_args.contains("method") || !a_args["method"].is_string())
				return { { "error", "apply requires string parameter 'method'" } };
			if (!a_args.contains("enabled") || !a_args["enabled"].is_boolean())
				return { { "error", "apply requires boolean parameter 'enabled'" } };
			if (!a_args.contains("qualityMode") || !a_args["qualityMode"].is_number_integer())
				return { { "error", "apply requires integer parameter 'qualityMode'" } };

			const std::string methodName = a_args["method"].get<std::string>();
			Upscaling::UpscaleMethod method = Upscaling::UpscaleMethod::kNONE;
			if (methodName == "dlss")
				method = Upscaling::UpscaleMethod::kDLSS;
			else if (methodName == "fsr")
				method = Upscaling::UpscaleMethod::kFSR;
			else
				return { { "error", "method must be 'dlss' or 'fsr'" }, { "method", methodName } };

			const bool enabled = a_args["enabled"].get<bool>();
			const int64_t qualityValue = a_args["qualityMode"].get<int64_t>();
			if (qualityValue < 0 || qualityValue > static_cast<int64_t>(Upscaling::kQualityModeMaxIndex))
				return { { "error", "qualityMode is outside 0..6" }, { "qualityMode", qualityValue } };
			if (enabled && qualityValue == 0)
				return { { "error", "enabled render scale requires qualityMode 1..6" } };

			std::optional<uint32_t> requestedPreset;
			if (a_args.contains("dlssPreset")) {
				if (!a_args["dlssPreset"].is_number_integer())
					return { { "error", "dlssPreset must be an integer" } };
				const int64_t presetValue = a_args["dlssPreset"].get<int64_t>();
				if (presetValue < 0 || presetValue > static_cast<int64_t>(Upscaling::kDLSSPresetMaxIndex))
					return { { "error", "dlssPreset is outside 0..5" }, { "dlssPreset", presetValue } };
				requestedPreset = static_cast<uint32_t>(presetValue);
			}

			return RunOnMainThread([method,
									   methodName,
									   enabled,
									   qualityMode = static_cast<uint32_t>(qualityValue),
									   requestedPreset]() {
				if (!globals::game::isVR)
					return json{ { "error", "render-scale iteration control requires Skyrim VR" } };

				auto& upscaling = globals::features::upscaling;
				const auto session = upscaling.GetVRRenderScaleStressSessionSnapshot();
				if (!session.active)
					return json{ { "error", "start a stress capture before applying an iteration profile" }, { "status", BuildStatus(upscaling) } };

				const auto before = upscaling.GetPendingVRRenderScaleDesiredProfile();
				const uint32_t dlssPreset = requestedPreset.value_or(before.dlssPreset);
				const bool directMenuEdit = true;
				const auto applied = upscaling.ApplyCSMenuUpscalingTransition(
					method,
					enabled,
					qualityMode,
					dlssPreset,
					"devbench render-scale iteration",
					Upscaling::VRUpscalingTransitionOrigin::CSMenu,
					0,
					std::nullopt,
					VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
					directMenuEdit);

				const bool accepted = applied.disposition != Upscaling::UpscalingTransitionApplyDisposition::Rejected;
				const bool asynchronous =
					applied.disposition == Upscaling::UpscalingTransitionApplyDisposition::Queued ||
					applied.disposition == Upscaling::UpscalingTransitionApplyDisposition::Deferred ||
					applied.disposition == Upscaling::UpscalingTransitionApplyDisposition::Coalesced;
				json response{
					{ "action", "apply" },
					{ "method", methodName },
					{ "enabled", enabled },
					{ "qualityMode", qualityMode },
					{ "dlssPreset", dlssPreset },
					{ "directMenuEdit", directMenuEdit },
					{ "accepted", accepted },
					{ "asynchronous", asynchronous },
					{ "disposition", GetApplyDispositionName(applied.disposition) },
					{ "rejection", GetApplyRejectionName(applied.rejection) },
					{ "requestID", applied.requestID },
					{ "transitionEpoch", applied.transitionEpoch },
					{ "status", BuildStatus(upscaling) },
				};
				return response;
			});
		}

		return {
			{ "error", "unknown action" },
			{ "action", action },
			{ "supported", RenderScaleActions() },
		};
	}

	json BuildNeuralReplayResult(const json& args)
	{
		if (!args.is_object() || !args.contains("action") || !args["action"].is_string())
			return { { "ok", false }, { "error", "action is required" } };
		const auto action = args["action"].get<std::string>();
		for (const auto& [key, value] : args.items()) {
			(void)value;
			if (key != "action" && !(action == "capture" && (key == "frames" || key == "timeoutMs")) &&
				!(action == "cancel" && key == "requestId"))
				return { { "ok", false }, { "error", "unexpected replay argument" }, { "field", key } };
		}
		return RunOnMainThread([args, action]() -> json {
			if (action == "status")
				return NeuralRendering::Replay::Status();
			if (action == "cancel") {
				if (!args.contains("requestId") || !args["requestId"].is_string())
					return { { "ok", false }, { "error", "cancel requires the capture requestId" } };
				return NeuralRendering::Replay::Cancel(args["requestId"].get<std::string>());
			}
			if (action != "capture")
				return { { "ok", false }, { "error", "unknown replay action" } };
			if (!globals::state || !globals::state->IsDeveloperMode())
				return { { "ok", false }, { "error", "native replay capture requires developer mode" } };
			const auto color = NeuralRendering::Color::Registry::Instance().Snapshot();
			if (!color.experiments.captureFrameEvidence || color.experiments.transportBypass || !color.experiments.applyModelEdit)
				return { { "ok", false }, { "error", "enable captureFrameEvidence and actual model edits, with transportBypass disabled" } };
			for (const auto* key : { "frames", "timeoutMs" }) {
				if (args.contains(key) && (!args[key].is_number_integer() || args[key] < 1 ||
											  args[key] > (std::string_view(key) == "frames" ? 32 : 30000)))
					return { { "ok", false }, { "error", "replay count or deadline is out of range" } };
			}
			const auto logPath = Util::PathHelpers::GetLogPath();
			if (logPath.empty())
				return { { "ok", false }, { "error", "SKSE evidence directory is unavailable" } };
			return NeuralRendering::Replay::Request(args.value("frames", 1u), args.value("timeoutMs", 30000u),
				logPath.parent_path() / "NRReplay");
		});
	}

	void NeuralReplayToolHandler(void*, const char* args, void* sink, DevBenchAPI::WriteFn write)
	{
		RunHandler(&BuildNeuralReplayResult, args, sink, write);
	}

	void RenderScaleToolHandler(
		void*,
		const char* a_argsJson,
		void* a_sink,
		DevBenchAPI::WriteFn a_write)
	{
		RunHandler(&BuildRenderScaleResult, a_argsJson, a_sink, a_write);
	}

	void RenderScaleInspectExtensionHandler(
		void*,
		const char*,
		void* a_sink,
		DevBenchAPI::WriteFn a_write)
	{
		json result{
			{ "registered", g_registered.load(std::memory_order_acquire) },
			{ "tool", "communityshaders.renderscale" },
			{ "usage", R"(Invoke the top-level devbench tool with {"action":"status"} when exposed. Status includes bounded, exact-owner render-scale preparation stage telemetry while a stress session is active. For a server-side transition barrier, reserve a caller-owned ID and ownerId with qualification_begin, mark the server QPC immediately before the command with qualification_dispatch, dispatch exactly one COC or apply, then call qualification_wait with the same ownership pair, exact destination, optional target profile, and bounded timeout. Omit target when an external controller owns profile selection; the waiter then requires a post-dispatch profile change and returns the first mutually coherent observed profile without mutating it. qualification_cancel requires the same ownership pair and requests a terminal cancellation receipt without releasing an active waiter early. Pass expectedSessionId to stop, dlss_trace_stop, or cpu_performance_stop to refuse cleanup when the active capture is not the caller's. Pass expectedStartFrame to gpu_performance_stop as its ownership guard; it remains a legacy optional secondary guard for CPU telemetry. CPU performance status, start, and stop responses return cpuPerformance.sessionId; stop retains it and reset clears it to zero. If dynamic tools are unavailable, use equivalent communityshaders.renderscale steps in devbench scenario.)" },
			{ "actions", RenderScaleActions() },
		};
		result["usage"] =
			"status includes vendorWorkGate.ordinarySaveRecovery with save identity, "
			"stereo recovery progress, presentation readiness and independent persistence protection. "
			"qualification_dispatch accepts optional cocCellEditorId to execute "
			"exactly one validated COC on its main-thread operation. When present, "
			"the QPC timer is read immediately before that command and "
			"startPerformanceTelemetry binds CPU/GPU counters before it. Omit "
			"target when an external controller owns profile selection. Native targets "
			"require coherent requested, effective, and stable public profiles plus "
			"an exact native presentation; "
			"qualification_wait then observes the coherent selected profile without "
			"mutating it. milestone defaults to strict for backward compatibility; "
			"presentation and cleanup expose their independent first-observed "
			"timestamps, signed presentation-to-cleanup deltas, and cleanup tail "
			"without changing strict qualification. The schema-revision-12 "
			"terminal receipt retains the immutable dispatch, blocked and last "
			"pre-mutation, first physical mutation, first post-mutation, first "
			"proven new-generation, exact owner-bound no-mutation proof, and "
			"terminal facets. It also reports the "
			"owner-bound authoritative compositor-cycle audit and independent "
			"preparation and replacement-mutation admissions.";
		BuildProvenance::AttachProducer(result);
		const auto serialized = CSX::Api::DumpForDevBench(result);
		a_write(a_sink, serialized.c_str());
	}
}

namespace VRRenderScaleDevBenchBridge
{
	nlohmann::json RunRendererCommand(std::function<nlohmann::json()> a_command)
	{
		return RunWithRendererOwnership(std::move(a_command));
	}

	void ProcessRendererCommands()
	{
		ProcessRendererCommand();
	}

	void RegisterNeuralRenderingTool()
	{
		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench)
			return;
		static const std::string descriptor = [] {
			auto result = json::parse(kNeuralRenderingDescriptor);
			result["description"] = result["description"].get<std::string>() +
			                        " nr_configure pauseInCombat pauses NR during player combat and resumes after three continuous seconds of peaceful, unpaused gameplay; map menus interrupt recovery even when their pause flag is cleared. Main-thread updates publish combat and menu inputs, and all routes and eyes share one render-frame decision. Recovery advances only with main-thread samples, retaining interruptions between render frames. Peaceful frame gaps do not start a cooldown. Ordinary upscaling stays active. "
			                        " nr_configure network keeps saved values: 0 and alias 2 select lightweight preset B; 1 selects legacy preset A within the installed DLL. "
			                        "Explicit networks require 310.9; unsupported explicit requests reject without mutation. Saved choices on "
			                        "other runtime families use native 0. Changing the effective preset retires incompatible eye features "
			                        "after GPU completion and invalidates their histories. Legacy uses 310.8 tuning ranges; Default and preset 2 "
			                        "retain the installed-DLL ranges. The saved Default explicitly selects native preset B (2); SDK Default is hint 0 and is fixed by SDK version. Switching clamps values without rescaling. "
			                        "nr_status networkSelection reports requested/effective native presets and resident slot creation presets "
			                        "(null without a valid configured feature); it does not identify the provider's internal model for native default 0.";
			result["description"] = result["description"].get<std::string>() +
			                        " Enabling reduced_resolution or switching enabled NR to it requires active scaled DLSS "
			                        "and, in VR, requested and physically active Render Scale. DLAA/native AA, TAA, FSR "
			                        "and None are unavailable for this route. Rejected nr_configure requests return "
			                        "nr_renderscale_unavailable without mutation; disabling NR remains available. "
			                        "A pending incompatible upscaling profile also blocks NR activation and mode changes. "
			                        "FSR supports full_resolution on NVIDIA GPUs, with coverage inherited from VR FOV. FSR does not support reduced_resolution with or without FOV. "
			                        "Incompatible mode changes return nr_upscaling_incompatible without mutation. "
			                        "Enabled reduced_resolution NR blocks incompatible Upscaling and Stabilizer profiles. "
			                        "Disable NR or choose another compatible NR mode before selecting them. Existing incompatible "
			                        "saved settings leave NR inactive without a full-resolution fallback. All NR modes "
			                        "require an NVIDIA rendering GPU; nr_unsupported_gpu rejects activation without mutation.";
			result["inputSchema"]["properties"]["mode"]["description"] =
				result["inputSchema"]["properties"]["mode"]["description"].get<std::string>() +
				" Enabling reduced_resolution requires active scaled DLSS and active Render Scale in VR.";
			result["inputSchema"]["properties"]["enabled"]["description"] =
				"For nr_crop_diagnostics, this controls only session diagnostic recording. Otherwise, requested NR enable state. Enabling any NR mode requires an NVIDIA rendering GPU. Enabling reduced_resolution requires active scaled DLSS and active Render Scale in VR; disabling always remains available.";
			result["description"] = result["description"].get<std::string>() + " nr_shader_invalidate queues coalesced shader-only invalidation at the completed stereo boundary, retaining native features, buffers and recovery state. nr_configure characterPackedCrops controls default-off Multi-Crop A/C actor packing, independently of parallelEyes. Completed authored-category grids propose at most four coherent crops from 16x16 occupancy, at most four source frames old. Missing or invalid proposals retain geometry crops without flushing or waiting. A current-mask GPU guard checks selected pixels and their required context; a miss retains base imagery for both eyes. This guard runs only for admitted packed layouts. characterRendering.runtime.eyes exposes tileCropStatus, tileCropSourceFrame, tileCropTileSize, tileCropOccupiedTiles, tileCropRegions and packedCropPlanning. sourceTransport.packedCropAdmission reports the exact CPU rejection stage/reason, separate context/sampling-guard/alignment settings, context-merging results, minimum native atlas side, and smallest bounded candidate/effective baseline model areas per frame and feature slot. Null areas were not examined. capacity reports the reserved atlas dimensions, allocation quantum and observed/required stable-frame counts; atlas_capacity_settling means ordinary single-region NR is used until capacity is stable. Spatially matched crops retain atlas positions while they fit; source contexts reserve 16 pixels, with 8 required plus the sampling guard, leaving motion slack. Source or mapping changes still invalidate temporal identity without resizing native models. Preserve Source lighting reconstruction clamps to each tile; it does not modify the selected colour mode. The saving gate includes empty reserved atlas space. These records use existing decisions, add no GPU work or gameplay logging, and are compiled out of production. Admission alone is not execution or GPU coverage. sourceTransport.packedCoverageGuard exposes explicit nonblocking coverage samples; modelResolution.lastRequest.packedCrops and source transport slots expose actual tile mappings. nr_configure parallelEyes controls default-on VR queue overlap without resetting history; renderer status distinguishes availability, session fallback and the actual last submission. Parallel inference timing spans both queues including barriers and join overhead; per-region timing remains individual NGX work. nr_configure prewarmEnabled controls exact native preparation during Main/Loading menus, on by default for supported configurations and inactive otherwise. Multi-Crop, Parallel Eyes and Prewarm controls are visible at Debug, and their saved preferences also apply at Info. nr_status prewarmConfiguration reports eligibility; renderer.prewarm reports stage, defer reason, lease and native reuse.";
			result["description"] = result["description"].get<std::string>() +
			                        " nr_crop_diagnostics is session-only opt-in CPU evidence, independent of profiling and captureFrameEvidence. "
			                        "enabled=true starts recording atlas admission/exit/capacity transitions; enabled=false stops and retains evidence; "
			                        "clear=true clears retained records without changing NR settings. Omit both to inspect. "
			                        "Initial observations, never-admitted rejection changes, inactive resolution changes and allocation events are retained. "
			                        "The latest 32 transitions and first rejection survive GPU resource resets. Each records previous/current "
			                        "sources, atlas capacity, baseline area, exact failed retained-capacity test, frame/source/generation/slot identity, "
			                        "and matching CPU drain, release, shared/colour-allocation and native-create/evaluate durations when reached. "
			                        "evaluations counts actual successful packed/single native calls and failed calls per eye; it does not prove GPU coverage or output commit. "
			                        "Admission uses 8 stable frames initially and 16 after rejection. At identity scale, an unpacked raw route skips model preparation while retaining cached buffers. "
			                        "Full model capacity remains allocated at the effective NR scale; the 25 percent area gate does not promise timing savings. "
			                        "Null timings mean unmeasured; retirement includes drain/release. No added GPU sampling or waits. "
			                        "Production builds omit this capture. Monotonic nanoseconds are not UTC or SteamVR timestamps.";
			result["inputSchema"]["properties"]["clear"] = { { "type", "boolean" },
				{ "description", "nr_crop_diagnostics only: explicitly clear retained CPU evidence; does not reset NR." } };
			result["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "nr_crop_diagnostics" } } } } }, { "required", { "action" } } } },
				{ "then", { { "propertyNames", { { "enum", { "action", "expectedBuildId", "enabled", "clear" } } } } } } });
			result["outputSchema"]["properties"]["diagnostics"] = {
				{ "type", "object" }, { "description", "Bounded CPU atlas transition evidence; firstRejection is pinned until clear." },
				{ "properties", { { "schemaVersion", { { "const", 1 } } }, { "enabled", { { "type", "boolean" } } },
									{ "capacity", { { "const", 32 } } }, { "totalRecords", { { "type", "integer" }, { "minimum", 0 } } },
									{ "overwrittenRecords", { { "type", "integer" }, { "minimum", 0 } } },
									{ "rejections", { { "type", "integer" }, { "minimum", 0 } } },
									{ "records", { { "type", "array" }, { "maxItems", 32 } } },
									{ "evaluations", { { "type", "array" }, { "description", "Per-eye successful packed/single and failed native calls, with evaluated pixel totals; clear resets counters." } } },
									{ "firstRejection", { { "type", { "object", "null" } } } } } }
			};
			result["inputSchema"]["properties"]["action"]["enum"] = {
				"nr_crop_diagnostics", "nr_status", "nr_toggle", "nr_configure", "nr_crop_calibrate", "nr_cycle_modes", "nr_shader_invalidate", "nr_reconstruction_compare", "nr_peripheral_compare", "nr_reset", "nr_memory_recovery", "nr_stall_recovery",
				"nr_readiness", "foveation_configure", "foveation_cycle"
			};
			const json duration = { { "type", "number" }, { "minimum", 0 }, { "maximum", 10000 } };
			const json window = { { "type", "object" }, { "additionalProperties", false },
				{ "required", { "frameMs", "cpuMs", "gpuMs", "noiseMs", "frames" } },
				{ "properties", { { "frameMs", duration }, { "cpuMs", duration }, { "gpuMs", duration }, { "noiseMs", duration },
									{ "frames", { { "type", "integer" }, { "minimum", 120 }, { "maximum", 100000 } } } } } };
			const json windows = { { "type", "array" }, { "minItems", 3 }, { "maxItems", 3 }, { "items", window } };
			auto calibration = json::parse(R"json({
                "type":"object","additionalProperties":false,
                "required":["keys","cropped","uncropped","switchCostMs","qualityQualified"],
                "properties":{
                    "keys":{"type":"array","minItems":1,"maxItems":2,
                        "items":{"type":"string","pattern":"^[0-9]{1,20}$"}},
                    "qualityQualified":{"type":"boolean"}
                },
                "description":"Session-only admission of current context keys. Supply three matched whole-frame CPU/GPU repeats including preparation, copies, waits and composition, plus independently established image qualification. Noise is the largest measured uncertainty in milliseconds across frame/CPU/GPU; switchCostMs is the measured transition cost. No native-only samples or area estimates. Every repeat must win. Profiles expire after 36000 render frames and never transfer to a new process, device, configuration or context."
            })json");
			calibration["properties"]["cropped"] = windows;
			calibration["properties"]["uncropped"] = windows;
			calibration["properties"]["switchCostMs"] = duration;
			result["inputSchema"]["properties"]["calibration"] = std::move(calibration);
			result["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "nr_crop_calibrate" } } } } }, { "required", { "action" } } } },
				{ "then", { { "required", { "calibration" } }, { "propertyNames", { { "enum", { "action", "expectedBuildId", "calibration" } } } } } } });
			return result.dump();
		}();
		devBench->RegisterTool("communityshaders.neural_rendering", descriptor.c_str(), &RenderScaleToolHandler, nullptr);
		devBench->RegisterTool("communityshaders.nr_replay", R"json({
			"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. Developer-only native NR input export for bounded offline replay. Capture 1..32 consecutive source frames, at most 512 MiB of logical staging/CPU payload reservation and 30 seconds, from successful full-rectangle auto-mask NR; preserves scaled guide grids and feature mode. Requires captureFrameEvidence, real model edits and no transport bypass. Partial/character ROI exports fail explicitly; capture a full initialized source first. Does not change rendering settings. Retains prepared colour, depth, motion and native output with source/colour/runtime evidence. This is diagnostic capture, not a performance measurement. Evidence is saved beside the SKSE log under NRReplay. Status reports the immutable bundle path or explicit failure; cancel requires its requestId. Static repeated sources require reset; temporal replay requires consecutive sources and independent initialized contexts.",
			"inputSchema":{"type":"object","required":["action"],"additionalProperties":false,
				"properties":{"action":{"type":"string","enum":["capture","status","cancel"]},
					"frames":{"type":"integer","minimum":1,"maximum":32},
					"timeoutMs":{"type":"integer","minimum":1,"maximum":30000},
					"requestId":{"type":"string","minLength":1}},
				"allOf":[{"if":{"properties":{"action":{"const":"cancel"}}},"then":{"required":["requestId"]}}]},"outputSchema":{"type":"object","description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged."}}
		)json",
			&NeuralReplayToolHandler, nullptr);
		logger::info("VRRenderScaleDevBenchBridge: registered communityshaders.neural_rendering");
	}

	void RecordSubmitBoundaryRejection(
		VRSubmitInputFreshnessPolicy::OuterBoundaryRejection a_reason) noexcept
	{
		RecordSubmitFreshnessCounter(g_submitBoundaryOutcomes, a_reason);
	}

	void RecordSubmitInputRejection(
		VRSubmitInputFreshnessPolicy::ProducerRejection a_reason,
		std::uint32_t a_method) noexcept
	{
		RecordSubmitFreshnessCounter(
			g_submitFreshnessMethods[SubmitFreshnessMethodIndex(a_method)].inputOutcomes,
			a_reason);
	}

	void RecordSubmitFreshnessWork(
		SubmitFreshnessWork a_work,
		std::uint32_t a_method,
		std::uint64_t a_amount) noexcept
	{
		RecordSubmitFreshnessCounter(
			g_submitFreshnessMethods[SubmitFreshnessMethodIndex(a_method)].work,
			a_work,
			a_amount);
	}

	void RecordPhysicalMutationBoundary(
		std::uint64_t a_transitionEpoch,
		PhysicalMutationBoundarySource a_source,
		std::uint32_t a_providerMethod) noexcept
	{
		if (a_transitionEpoch == 0)
			return;
		try {
			auto& upscaling = globals::features::upscaling;
			const auto controller =
				upscaling.GetVRRenderScaleTransitionSnapshot();
			if (controller.targetEpoch != a_transitionEpoch)
				return;
			const auto* replacement = [&]() -> const Upscaling::VRRenderScaleProfileSnapshot* {
				for (const auto* profile : {
						 std::addressof(controller.requested),
						 std::addressof(controller.applying) }) {
					if (profile->valid && profile->requestID != 0 &&
						profile->transitionEpoch == a_transitionEpoch) {
						return profile;
					}
				}
				return nullptr;
			}();
			if (!replacement)
				return;

			const auto session =
				upscaling.GetVRRenderScaleStressSessionSnapshot();
			const uint64_t tick = QueryQualificationTick();
			const uint32_t frame = globals::state ? globals::state->frameCount : 0;
			const uint64_t deviceIdentity =
				reinterpret_cast<uintptr_t>(globals::d3d::device);
			if (!session.active || tick == 0 || frame == 0 || deviceIdentity == 0)
				return;

			auto& store = GetQualificationStore();
			std::lock_guard lock(store.mutex);
			if (!store.active ||
				!store.active->firstPhysicalMutationEvidence.is_null()) {
				return;
			}
			const json dispatchProof =
				store.active->dispatchPresentationEvidence.is_object() &&
						store.active->dispatchPresentationEvidence.contains("presentationProof") ?
					store.active->dispatchPresentationEvidence["presentationProof"] :
					json(nullptr);
			if (!dispatchProof.is_object() ||
				!dispatchProof.value("proven", false) ||
				(a_source == PhysicalMutationBoundarySource::ProviderInvalidation &&
					(dispatchProof.value("kind", std::string{}) !=
							"exact_vendor_evaluation" ||
						OptionalNonNegativeIntegerOrZero(
							dispatchProof, "methodValue") != a_providerMethod)) ||
				(a_source == PhysicalMutationBoundarySource::ProviderActivation &&
					(a_providerMethod == 0 ||
						static_cast<uint32_t>(replacement->method) !=
							a_providerMethod)) ||
				!ReplacementTelemetry::OwnsMutationBoundary({
					.ownerActive = true,
					.auditActive = store.active->presentationAudit.active,
					.stressSessionMatches =
						store.active->baseline.stressSessionID == session.sessionID,
					.qualificationTransitionID = store.active->transitionID,
					.ownershipToken = store.active->ownershipToken,
					.dispatchTick = store.active->dispatchTick,
					.boundaryTick = tick,
					.dispatchTransitionEpoch =
						OptionalNonNegativeIntegerOrZero(
							dispatchProof, "transitionEpoch"),
					.controllerTargetEpoch = controller.targetEpoch,
					.boundaryTransitionEpoch = a_transitionEpoch,
					.replacementRequestID = replacement->requestID,
					.replacementTransitionEpoch = replacement->transitionEpoch,
					.replacementContractGeneration =
						replacement->contractGeneration,
					.dispatchDeviceIdentity = static_cast<uintptr_t>(
						OptionalNonNegativeIntegerOrZero(
							dispatchProof, "deviceIdentity")),
					.currentDeviceIdentity = static_cast<uintptr_t>(deviceIdentity),
				})) {
				return;
			}

			const std::string_view source =
				a_source == PhysicalMutationBoundarySource::ProviderInvalidation ?
					"provider_invalidation" :
				a_source == PhysicalMutationBoundarySource::ProviderActivation ?
					"provider_activation" :
					"engine_target_creator";
			const std::string_view reason =
				a_source == PhysicalMutationBoundarySource::ProviderInvalidation ?
					"provider_resource_invalidation" :
				a_source == PhysicalMutationBoundarySource::ProviderActivation ?
					"provider_resource_activation" :
					"engine_target_creator";
			store.active->firstPhysicalMutationEvidence = {
				{ "tick", tick },
				{ "frame", frame },
				{ "stressSessionId", session.sessionID },
				{ "qualificationTransitionId", store.active->transitionID },
				{ "ownershipToken", store.active->ownershipToken },
				{ "ownerTransitionId", store.active->transitionID },
				{ "ownerToken", store.active->ownershipToken },
				{ "replacementRequestId", replacement->requestID },
				{ "replacementTransitionEpoch", replacement->transitionEpoch },
				{ "replacementContractGeneration", replacement->contractGeneration },
				{ "replacementDeviceIdentity", deviceIdentity },
				{ "physicalMutationStarted", true },
				{ "physicalMutationSource", source },
				{ "mutationExpectation", "required" },
				{ "mutationExpectationReason", reason },
			};
			MergeQualificationMutationExpectation(
				*store.active,
				ReplacementTelemetry::MutationExpectation::Required,
				reason);
		} catch (...) {
			// Qualification evidence must not interfere with mutation ownership.
		}
	}

	void RecordPresentationAuditObservation(
		const PresentationAuditObservation& a_observation) noexcept
	{
		if (!a_observation.valid || a_observation.eyeIndex >= 2 ||
			a_observation.compositorCycleToken == 0) {
			return;
		}
		try {
			auto& upscaling = globals::features::upscaling;
			const auto controller = upscaling.GetVRRenderScaleTransitionSnapshot();
			const auto gate = upscaling.GetVRVendorWorkGateSnapshot();
			const uint64_t targetEpoch = controller.targetEpoch;
			const uint64_t observationTick = QueryQualificationTick();
			State::RenderTargetResourcePublicationDiagnostics publication{};
			if (globals::state) {
				publication = globals::state->GetCurrentMainRenderTargetResourcePublicationDiagnostics();
			}
			const auto* replacement = [&]() -> const Upscaling::VRRenderScaleProfileSnapshot* {
				for (const auto* profile : {
						 std::addressof(controller.applied),
						 std::addressof(controller.stable),
						 std::addressof(controller.applying),
						 std::addressof(controller.requested) }) {
					if (profile->valid && targetEpoch != 0 &&
						profile->transitionEpoch == targetEpoch) {
						return profile;
					}
				}
				return nullptr;
			}();
			const auto* publishedReplacement =
				controller.applied.valid && targetEpoch != 0 &&
						controller.applied.transitionEpoch == targetEpoch ?
					std::addressof(controller.applied) :
				controller.stable.valid && targetEpoch != 0 &&
						controller.stable.transitionEpoch == targetEpoch ?
					std::addressof(controller.stable) :
					nullptr;
			auto& store = GetQualificationStore();
			std::lock_guard lock(store.mutex);
			if (!store.active || store.active->dispatchTick == 0 ||
				!store.active->presentationAudit.active) {
				return;
			}
			const auto& boundaryEvidence =
				store.active->firstPhysicalMutationEvidence;
			const uint64_t boundaryStressSessionID =
				OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "stressSessionId");
			const uint64_t boundaryTransitionID =
				OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "qualificationTransitionId");
			const uint64_t boundaryOwnershipToken =
				OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "ownershipToken");
			const uint32_t boundaryFrame = static_cast<uint32_t>(
				OptionalNonNegativeIntegerOrZero(boundaryEvidence, "frame"));
			const uint64_t boundaryTick =
				OptionalNonNegativeIntegerOrZero(boundaryEvidence, "tick");
			const uint64_t boundaryRequestID =
				OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "replacementRequestId");
			const uint64_t boundaryTransitionEpoch =
				OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "replacementTransitionEpoch");
			const uint32_t boundaryContractGeneration =
				static_cast<uint32_t>(OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "replacementContractGeneration"));
			const uintptr_t boundaryDeviceIdentity =
				static_cast<uintptr_t>(OptionalNonNegativeIntegerOrZero(
					boundaryEvidence, "replacementDeviceIdentity"));
			const bool boundaryRecorded = boundaryEvidence.is_object() &&
			                              boundaryStressSessionID != 0 &&
			                              boundaryStressSessionID ==
			                                  store.active->baseline.stressSessionID &&
			                              boundaryTransitionID ==
			                                  store.active->transitionID &&
			                              boundaryOwnershipToken ==
			                                  store.active->ownershipToken &&
			                              boundaryRequestID != 0 &&
			                              boundaryTransitionEpoch != 0 &&
			                              boundaryDeviceIdentity != 0 &&
			                              boundaryFrame != 0 && boundaryTick != 0;
			const bool physicalMutationStarted =
				ReplacementTelemetry::IsAtOrAfterMutationBoundary(
					a_observation.frame,
					observationTick,
					{
						.valid = boundaryRecorded,
						.frame = boundaryFrame,
						.qpcTick = boundaryTick,
					});
			const auto& dispatchEvidence =
				store.active->dispatchPresentationEvidence;
			const json dispatchProof =
				dispatchEvidence.is_object() &&
						dispatchEvidence.contains("presentationProof") ?
					dispatchEvidence["presentationProof"] :
					json(nullptr);
			const bool dispatchProven = dispatchProof.is_object() &&
			                            dispatchProof.value("proven", false);
			const uint64_t dispatchRequestID =
				OptionalNonNegativeIntegerOrZero(dispatchProof, "requestId");
			const uint64_t dispatchTransitionEpoch =
				OptionalNonNegativeIntegerOrZero(dispatchProof, "transitionEpoch");
			const uint64_t dispatchContractGeneration =
				OptionalNonNegativeIntegerOrZero(dispatchProof, "contractGeneration");
			const uint64_t dispatchPublicationGeneration =
				OptionalNonNegativeIntegerOrZero(
					dispatchProof, "resourcePublicationGeneration");
			const uint64_t dispatchResourceRevision =
				OptionalNonNegativeIntegerOrZero(dispatchProof, "resourceRevision");
			const uint64_t dispatchDeviceIdentity =
				OptionalNonNegativeIntegerOrZero(dispatchProof, "deviceIdentity");
			const auto dispatchMethod = static_cast<uint32_t>(
				OptionalNonNegativeIntegerOrZero(dispatchProof, "methodValue"));
			const auto dispatchQualityMode = static_cast<uint32_t>(
				OptionalNonNegativeIntegerOrZero(dispatchProof, "qualityMode"));
			const bool dispatchRenderScaleMode =
				dispatchProof.contains("renderScaleMode") &&
				dispatchProof["renderScaleMode"].is_boolean() &&
				dispatchProof["renderScaleMode"].get<bool>();
			const auto dispatchBackend = static_cast<uint32_t>(
				OptionalNonNegativeIntegerOrZero(dispatchProof, "backendValue"));
			const auto observationMethod = static_cast<Upscaling::UpscaleMethod>(
				a_observation.method);
			const auto observationBackend =
				static_cast<Upscaling::VRRenderScaleBackendKind>(
					a_observation.backend);
			const bool observationVendorDispatchProven =
				HasCurrentVendorDispatch(
					observationMethod,
					observationBackend,
					a_observation.frame,
					a_observation.vendorDispatchFrame,
					a_observation.vendorDispatchSerial,
					a_observation.vendorRuntimeFallback);
			const bool sharedVendorDispatchRequired =
				observationMethod == Upscaling::UpscaleMethod::kFSR &&
				a_observation.path == static_cast<uint32_t>(
										  Upscaling::VRRenderScalePresentationPath::NativeOriginal);
			const auto exactPathMatchesTarget =
				[&](Upscaling::UpscaleMethod a_method, bool a_renderScaleMode) {
					if (a_method == Upscaling::UpscaleMethod::kDLSS ||
						a_method == Upscaling::UpscaleMethod::kFSR) {
						const auto expectedPath = a_renderScaleMode ?
					                                  Upscaling::VRRenderScalePresentationPath::VendorEvaluated :
					                                  Upscaling::VRRenderScalePresentationPath::NativeOriginal;
						return a_observation.path == static_cast<uint32_t>(expectedPath) &&
					           observationVendorDispatchProven;
					}
					return a_observation.path == static_cast<uint32_t>(
													 Upscaling::VRRenderScalePresentationPath::NativeOriginal) &&
				           observationBackend ==
				               Upscaling::VRRenderScaleBackendKind::None;
				};
			const bool selectionSuppressesCurrent =
				a_observation.selection ==
					PresentationAuditSelection::BlackKeepalive ||
				a_observation.selection ==
					PresentationAuditSelection::Quarantine;
			const bool suppressesPreviousBeforeMutation =
				selectionSuppressesCurrent && !physicalMutationStarted;
			const bool observedDispatchDimensions =
				a_observation.renderWidth != 0 &&
				a_observation.renderHeight != 0 &&
				a_observation.displayWidth != 0 &&
				a_observation.displayHeight != 0 &&
				a_observation.renderWidth ==
					OptionalNonNegativeIntegerOrZero(
						dispatchProof, "renderWidth") &&
				a_observation.renderHeight ==
					OptionalNonNegativeIntegerOrZero(
						dispatchProof, "renderHeight") &&
				a_observation.displayWidth ==
					OptionalNonNegativeIntegerOrZero(
						dispatchProof, "displayWidth") &&
				a_observation.displayHeight ==
					OptionalNonNegativeIntegerOrZero(
						dispatchProof, "displayHeight");
			const bool exactCurrent = dispatchProven &&
			                          (suppressesPreviousBeforeMutation ||
										  (a_observation.contractGeneration ==
												  dispatchContractGeneration &&
											  a_observation.transitionEpoch ==
												  dispatchTransitionEpoch &&
											  static_cast<uint64_t>(a_observation.deviceIdentity) ==
												  dispatchDeviceIdentity &&
											  a_observation.resourceRevision ==
												  dispatchResourceRevision &&
											  a_observation.backend ==
												  dispatchBackend &&
											  observedDispatchDimensions &&
											  publication.current &&
											  publication.publishedGeneration ==
												  dispatchPublicationGeneration &&
											  a_observation.method ==
												  dispatchMethod &&
											  exactPathMatchesTarget(
												  static_cast<Upscaling::UpscaleMethod>(dispatchMethod),
												  dispatchRenderScaleMode)));
			const bool differsFromDispatch = !dispatchProven ||
			                                 a_observation.transitionEpoch !=
			                                     dispatchTransitionEpoch ||
			                                 a_observation.contractGeneration !=
			                                     dispatchContractGeneration ||
			                                 a_observation.method != dispatchMethod ||
			                                 static_cast<uint64_t>(a_observation.deviceIdentity) !=
			                                     dispatchDeviceIdentity ||
			                                 a_observation.resourceRevision !=
			                                     dispatchResourceRevision;
			const auto providerGenerationForProfile =
				[&](const auto& a_profile) {
					if (a_profile.method == Upscaling::UpscaleMethod::kDLSS)
						return controller.dlssLifecycle.runtimeGeneration;
					if (a_profile.method == Upscaling::UpscaleMethod::kFSR)
						return controller.fsrLifecycle.runtimeGeneration;
					return uint32_t{ 0 };
				};
			const auto exactResourceContractMatches =
				[&](const auto& a_profile) {
					const auto& resources = a_profile.resources;
					const bool vendorProfile =
						a_profile.method == Upscaling::UpscaleMethod::kDLSS ||
						a_profile.method == Upscaling::UpscaleMethod::kFSR;
					const bool observedBackendMatchesMethod =
						a_profile.method == Upscaling::UpscaleMethod::kDLSS ?
							observationBackend ==
								Upscaling::VRRenderScaleBackendKind::DLSS :
						a_profile.method == Upscaling::UpscaleMethod::kFSR ?
							IsFSRBackend(observationBackend) :
							observationBackend ==
								Upscaling::VRRenderScaleBackendKind::None;
					return resources.valid &&
				           resources.active == a_profile.active &&
				           resources.method == a_profile.method &&
				           resources.qualityMode == a_profile.qualityMode &&
				           (a_profile.method != Upscaling::UpscaleMethod::kDLSS ||
							   resources.dlssPreset == a_profile.dlssPreset) &&
				           resources.renderEyeWidth == a_profile.renderEyeWidth &&
				           resources.renderEyeHeight == a_profile.renderEyeHeight &&
				           resources.displayEyeWidth == a_profile.displayEyeWidth &&
				           resources.displayEyeHeight == a_profile.displayEyeHeight &&
				           resources.contextCount == 2u &&
				           observedBackendMatchesMethod &&
				           (vendorProfile ?
								   (a_profile.active ?
										   resources.backend == observationBackend :
										   resources.backend == Upscaling::VRRenderScaleBackendKind::None) :
								   resources.backend == Upscaling::VRRenderScaleBackendKind::None);
				};
			const auto exactProfileMatches = [&](const auto& a_profile) {
				const bool requiresPublishedGeneration =
					a_profile.method == Upscaling::UpscaleMethod::kDLSS ||
					a_profile.method == Upscaling::UpscaleMethod::kFSR;
				return a_profile.valid &&
				       ReplacementTelemetry::MatchesTargetContractGeneration(
						   requiresPublishedGeneration,
						   a_observation.contractGeneration,
						   a_profile.contractGeneration) &&
				       a_observation.transitionEpoch == a_profile.transitionEpoch &&
				       a_observation.method == static_cast<uint32_t>(a_profile.method) &&
				       a_observation.renderWidth == a_profile.renderEyeWidth &&
				       a_observation.renderHeight == a_profile.renderEyeHeight &&
				       a_observation.displayWidth == a_profile.displayEyeWidth &&
				       a_observation.displayHeight == a_profile.displayEyeHeight &&
				       a_observation.deviceIdentity ==
				           reinterpret_cast<uintptr_t>(globals::d3d::device) &&
				       a_observation.resourceRevision != 0;
			};
			const auto boundaryMatchesProfile = [&](const auto& a_profile) {
				const bool requiresPublishedGeneration =
					a_profile.method == Upscaling::UpscaleMethod::kDLSS ||
					a_profile.method == Upscaling::UpscaleMethod::kFSR;
				return boundaryRecorded && a_profile.valid &&
				       a_profile.requestID == boundaryRequestID &&
				       a_profile.transitionEpoch == boundaryTransitionEpoch &&
				       ReplacementTelemetry::MatchesMutationBoundaryGeneration(
						   requiresPublishedGeneration,
						   boundaryContractGeneration,
						   a_profile.contractGeneration) &&
				       a_observation.deviceIdentity == boundaryDeviceIdentity;
			};
			const auto exactPathMatchesProfile = [&](const auto& a_profile) {
				return exactPathMatchesTarget(
					a_profile.method,
					a_profile.renderScaleModeEnabled);
			};
			const bool exactReplacement =
				publishedReplacement &&
				ReplacementTelemetry::IsPublishedReplacementProven({
					.physicalMutationStarted = physicalMutationStarted,
					.differsFromDispatch = differsFromDispatch,
					.observed =
						a_observation.selection ==
						PresentationAuditSelection::Observed,
					.profileMatches = exactProfileMatches(*publishedReplacement),
					.mutationBoundaryMatches =
						boundaryMatchesProfile(*publishedReplacement),
					.presentationPathMatches =
						exactPathMatchesProfile(*publishedReplacement),
					.resourceContractMatches =
						exactResourceContractMatches(*publishedReplacement),
					.providerGenerationMatches =
						(publishedReplacement->method != Upscaling::UpscaleMethod::kDLSS &&
							publishedReplacement->method != Upscaling::UpscaleMethod::kFSR) ||
						providerGenerationForProfile(*publishedReplacement) ==
							publishedReplacement->contractGeneration,
					.publicationCurrent = publication.current,
				});
			const bool dispatchUsesVendor =
				dispatchMethod == static_cast<uint32_t>(
									  Upscaling::UpscaleMethod::kDLSS) ||
				dispatchMethod == static_cast<uint32_t>(
									  Upscaling::UpscaleMethod::kFSR);
			const bool exactCurrentPresentationAvailable =
				!physicalMutationStarted && dispatchProven &&
				a_observation.transitionEpoch == dispatchTransitionEpoch &&
				a_observation.contractGeneration == dispatchContractGeneration &&
				a_observation.method == dispatchMethod &&
				static_cast<uint64_t>(a_observation.deviceIdentity) ==
					dispatchDeviceIdentity &&
				a_observation.resourceRevision == dispatchResourceRevision &&
				observedDispatchDimensions && publication.current &&
				publication.publishedGeneration ==
					dispatchPublicationGeneration &&
				(!dispatchUsesVendor || gate.existingVendorDispatchReady);
			const uint32_t identityMethod = suppressesPreviousBeforeMutation ?
			                                    dispatchMethod :
			                                    a_observation.method;
			const uint32_t identityBackend = suppressesPreviousBeforeMutation ?
			                                     dispatchBackend :
			                                     a_observation.backend;
			const auto* identityProfile =
				exactReplacement ? publishedReplacement : nullptr;
			const uint32_t identityQualityMode = exactCurrent ?
			                                         dispatchQualityMode :
			                                     identityProfile ? identityProfile->qualityMode :
			                                                       0;
			const bool identityRenderScaleMode = exactCurrent ?
			                                         dispatchRenderScaleMode :
			                                     identityProfile ?
			                                         identityProfile->renderScaleModeEnabled :
			                                         false;
			const uint32_t providerGeneration =
				identityMethod ==
						static_cast<uint32_t>(Upscaling::UpscaleMethod::kDLSS) ?
					controller.dlssLifecycle.runtimeGeneration :
				identityMethod ==
						static_cast<uint32_t>(Upscaling::UpscaleMethod::kFSR) ?
					controller.fsrLifecycle.runtimeGeneration :
					0;
			const bool blockedPreMutation = !physicalMutationStarted &&
			                                (controller.relatchPlan.projectedResidencyDeferred ||
												controller.relatchPlan.systemCommitDeferred ||
												controller.relatchPlan.pressureDeferred ||
												gate.lifecycleMutationDeferred ||
												(globals::shaderCache && globals::shaderCache->IsCompiling()));
			ReplacementTelemetry::PresentationDisposition disposition =
				ToAuditDisposition(static_cast<
					Upscaling::VRRenderScalePresentationPath>(a_observation.path));
			const bool exactVendorObservationPath =
				a_observation.path == static_cast<uint32_t>(
										  Upscaling::VRRenderScalePresentationPath::VendorEvaluated) ||
				a_observation.path == static_cast<uint32_t>(
										  Upscaling::VRRenderScalePresentationPath::NativeOriginal);
			if (observationVendorDispatchProven && exactVendorObservationPath)
				disposition =
					ReplacementTelemetry::PresentationDisposition::ExactVendor;
			if (a_observation.selection ==
				PresentationAuditSelection::BlackKeepalive) {
				disposition =
					ReplacementTelemetry::PresentationDisposition::BlackKeepalive;
			} else if (a_observation.selection ==
					   PresentationAuditSelection::Quarantine) {
				disposition =
					ReplacementTelemetry::PresentationDisposition::Quarantine;
			}
			const uint64_t identityRequestID = exactCurrent ?
			                                       dispatchRequestID :
			                                   identityProfile ?
			                                       identityProfile->requestID :
			                                   replacement ? replacement->requestID :
			                                                 controller.stable.requestID;
			const uint64_t identityTransitionEpoch = suppressesPreviousBeforeMutation ?
			                                             dispatchTransitionEpoch :
			                                             a_observation.transitionEpoch;
			const uint32_t identityContractGeneration = suppressesPreviousBeforeMutation ?
			                                                static_cast<uint32_t>(dispatchContractGeneration) :
			                                                a_observation.contractGeneration;
			const uint64_t identityPublicationGeneration = exactCurrent ?
			                                                   dispatchPublicationGeneration :
			                                                   publication.publishedGeneration;
			const uint64_t identityResourceRevision = suppressesPreviousBeforeMutation ?
			                                              dispatchResourceRevision :
			                                              a_observation.resourceRevision;
			const auto identityDevice = suppressesPreviousBeforeMutation ?
			                                static_cast<std::uintptr_t>(dispatchDeviceIdentity) :
			                                a_observation.deviceIdentity;
			const json dispatchEye = suppressesPreviousBeforeMutation &&
			                                 dispatchProof.contains(a_observation.eyeIndex == 0 ? "leftEye" : "rightEye") ?
			                             dispatchProof[a_observation.eyeIndex == 0 ? "leftEye" : "rightEye"] :
			                             json(nullptr);
			const bool identityLoadingOrMenuContext =
				suppressesPreviousBeforeMutation && dispatchEye.is_object() ?
					dispatchEye.value("loadingOrMenuContext", false) :
					a_observation.loadingOrMenuContext;
			const bool identityTransitionCooldown =
				suppressesPreviousBeforeMutation && dispatchEye.is_object() ?
					dispatchEye.value("transitionCooldown", false) :
					a_observation.transitionCooldown;
			ReplacementTelemetry::EyeObservation eye{
				.valid = true,
				.eyeIndex = a_observation.eyeIndex,
				.frame = a_observation.frame,
				.qpcTick = observationTick,
				.compositorCycleToken = a_observation.compositorCycleToken,
				.requestID = identityRequestID,
				.transitionEpoch = identityTransitionEpoch,
				.contractGeneration = identityContractGeneration,
				.providerGeneration = providerGeneration,
				.publicationGeneration = identityPublicationGeneration,
				.resourceRevision = identityResourceRevision,
				.deviceIdentity = identityDevice,
				.renderWidth = a_observation.renderWidth,
				.renderHeight = a_observation.renderHeight,
				.displayWidth = a_observation.displayWidth,
				.displayHeight = a_observation.displayHeight,
				.method = identityMethod,
				.qualityMode = identityQualityMode,
				.renderScaleMode = identityRenderScaleMode,
				.backend = identityBackend,
				.vendorDispatchFrame = a_observation.vendorDispatchFrame,
				.vendorDispatchSerial = a_observation.vendorDispatchSerial,
				.vendorRuntimeFallback = a_observation.vendorRuntimeFallback,
				.vendorDispatchProven = observationVendorDispatchProven,
				.sharedVendorDispatchRequired = sharedVendorDispatchRequired,
				.disposition = disposition,
				.loadingOrMenuContext = identityLoadingOrMenuContext,
				.transitionCooldown = identityTransitionCooldown,
				.submitted = a_observation.submitted,
				.exactCurrent = exactCurrent,
				.exactCurrentPresentationAvailable =
					exactCurrentPresentationAvailable,
				.exactReplacement = exactReplacement,
				.blockedPreMutation = blockedPreMutation,
				.physicalMutationStarted = physicalMutationStarted,
			};
			ReplacementTelemetry::CompleteCycle completed{};
			const bool cycleCompleted = ReplacementTelemetry::ObserveEye(
				store.active->presentationAudit,
				store.active->transitionID,
				store.active->ownershipToken,
				eye,
				completed);
			if (cycleCompleted && completed.afterMutation &&
				completed.coherent && completed.submitted &&
				completed.exactReplacement &&
				store.active->firstNewGenerationProvenEvidence.is_null() &&
				boundaryRequestID == completed.requestID &&
				boundaryTransitionEpoch == completed.transitionEpoch &&
				ReplacementTelemetry::MatchesMutationBoundaryGeneration(
					completed.method == static_cast<uint32_t>(
											Upscaling::UpscaleMethod::kDLSS) ||
						completed.method == static_cast<uint32_t>(
												Upscaling::UpscaleMethod::kFSR),
					boundaryContractGeneration,
					completed.contractGeneration) &&
				boundaryDeviceIdentity == completed.deviceIdentity) {
				const auto eyeEvidence = [&](uint32_t a_eyeIndex) {
					const bool leftEye = a_eyeIndex == 0;
					return json{
						{ "frame", leftEye ? completed.leftFrame : completed.rightFrame },
						{ "qpcTick", leftEye ? completed.leftQpcTick : completed.rightQpcTick },
						{ "compositorCycleToken", completed.compositorCycleToken },
						{ "transitionEpoch", completed.transitionEpoch },
						{ "generation", completed.contractGeneration },
						{ "method", GetUpscaleMethodName(
										static_cast<Upscaling::UpscaleMethod>(completed.method)) },
						{ "backend", GetBackendName(
										 static_cast<Upscaling::VRRenderScaleBackendKind>(completed.backend)) },
						{ "vendorDispatchFrame", leftEye ?
													 completed.leftVendorDispatchFrame :
													 completed.rightVendorDispatchFrame },
						{ "vendorDispatchSerial", leftEye ?
													  completed.leftVendorDispatchSerial :
													  completed.rightVendorDispatchSerial },
						{ "vendorRuntimeFallback", completed.vendorRuntimeFallback },
						{ "deviceIdentity", static_cast<uint64_t>(completed.deviceIdentity) },
						{ "resourceRevision", completed.resourceRevision },
						{ "renderWidth", completed.renderWidth },
						{ "renderHeight", completed.renderHeight },
						{ "displayWidth", completed.displayWidth },
						{ "displayHeight", completed.displayHeight },
					};
				};
				const json presentationProof{
					{ "proven", true },
					{ "kind", completed.disposition ==
									  ReplacementTelemetry::PresentationDisposition::ExactVendor ?
								  "exact_vendor_evaluation" :
								  "exact_native_presentation" },
					{ "frame", completed.frame },
					{ "qpcTick", completed.qpcTick },
					{ "requestId", completed.requestID },
					{ "transitionEpoch", completed.transitionEpoch },
					{ "contractGeneration", completed.contractGeneration },
					{ "providerRuntimeGeneration", completed.providerGeneration },
					{ "resourcePublicationGeneration", completed.publicationGeneration },
					{ "resourceRevision", completed.resourceRevision },
					{ "deviceIdentity", static_cast<uint64_t>(completed.deviceIdentity) },
					{ "renderWidth", completed.renderWidth },
					{ "renderHeight", completed.renderHeight },
					{ "displayWidth", completed.displayWidth },
					{ "displayHeight", completed.displayHeight },
					{ "method", GetUpscaleMethodName(
									static_cast<Upscaling::UpscaleMethod>(completed.method)) },
					{ "methodValue", completed.method },
					{ "qualityMode", completed.qualityMode },
					{ "renderScaleMode", completed.renderScaleMode },
					{ "backend", GetBackendName(
									 static_cast<Upscaling::VRRenderScaleBackendKind>(completed.backend)) },
					{ "backendValue", completed.backend },
					{ "vendorDispatchProven", completed.vendorDispatchProven },
					{ "sharedVendorDispatchRequired",
						completed.sharedVendorDispatchRequired },
					{ "compositorCycleToken", completed.compositorCycleToken },
					{ "leftEye", eyeEvidence(0) },
					{ "rightEye", eyeEvidence(1) },
				};
				store.active->firstNewGenerationProvenEvidence = {
					{ "tick", completed.qpcTick },
					{ "frame", completed.frame },
					{ "stressSessionId", boundaryStressSessionID },
					{ "qualificationTransitionId", store.active->transitionID },
					{ "ownershipToken", store.active->ownershipToken },
					{ "physicalMutationStarted", true },
					{ "physicalMutationSource", boundaryEvidence.value(
													"physicalMutationSource", std::string{}) },
					{ "selectedPresentationDisposition",
						ReplacementTelemetry::GetDispositionName(completed.disposition) },
					{ "presentationProof", presentationProof },
				};
			}
		} catch (...) {
			// DevBench evidence must never affect the production submit path.
		}
	}

	void Install()
	{
		g_registered.store(false, std::memory_order_release);
		auto* devBench = DevBenchAPI::GetDevBenchInterface001();
		if (!devBench) {
			logger::info("VRRenderScaleDevBenchBridge: devbench host not present; iteration tool not registered");
			return;
		}

		static constexpr const char* diagnosticDescriptor =
			R"json({"description":"Reply and event strings replace invalid UTF-8 with U+FFFD; request validation remains strict. Control and inspect CSX VR render-scale. Status attaches the genuine public upscalingSnapshot only when native API state and capability revisions remain unchanged around the physical status read; upscalingCorrelation records failed or changed brackets without equating controller revisions. Includes DevBench-only retryTelemetry schema v1 with non-coalesced causes, source locations, per-role viewport wait intervals, QPC timestamps and stabilization milestones in status and qualification receipts, plus bounded exact-owner preparation stage telemetry and a single-owner, QPC-timed server-side qualification barrier that returns the first coherent exact-cell/profile observation without menu queries or client polling. qualification_begin requires an active stress session plus caller-supplied transitionId and ownerId; qualification_dispatch freezes the latency origin immediately before the command and can atomically reset/start CPU plus GPU performance telemetry on that dispatch frame; qualification_wait accepts the same ownership pair, an exact editor ID and/or form ID, an optional target profile, an optional exact foveation fixture, and a timeout that defaults to 120000ms and cannot exceed it. None and TAA targets validate the authoritative effective profile and native presentation without requiring inactive controller projections to mirror TAA. target.fsrRuntime matches the configured preference; coherent desired, authoritative, resource, lifecycle, and eye-dispatch evidence independently validates the physical FSR backend, including capability fallback. Omit target when an external controller owns profile selection; the waiter then requires a post-dispatch profile change and validates the mutually coherent observed profile without changing it. DLSS dispatch tracing remains opt-in and non-blocking. stop, dlss_trace_stop, and cpu_performance_stop accept expectedSessionId to fail closed if capture ownership changed; gpu_performance_stop accepts expectedStartFrame as its ownership guard; expectedStartFrame remains a legacy optional secondary guard for CPU telemetry. CPU performance status, start, and stop responses expose cpuPerformance.sessionId and state; stop retains the session ID and reset clears it to zero. Every response identifies the producing DLL; expectedBuildId fails closed on a stale build.","inputSchema":{"type":"object","properties":{"action":{"type":"string","enum":["status","qualification_status","qualification_begin","qualification_dispatch","qualification_wait","qualification_cancel","cpu_performance_status","cpu_performance_start","cpu_performance_stop","cpu_performance_reset","gpu_performance_status","gpu_performance_start","gpu_performance_stop","gpu_performance_reset","dlss_trace_status","dlss_trace_start","dlss_trace_read","dlss_trace_stop","dlss_trace_reset","record","start","apply","stop","reset","probe_start","probe_stop","probe_record","probe_reset","ham_status","ham_reset","trim","texture_lifetime_start","texture_lifetime_status","texture_lifetime_checkpoint","texture_lifetime_stop","texture_lifetime_reset"]},"method":{"type":"string","enum":["dlss","fsr"]},"enabled":{"type":"boolean"},"qualityMode":{"type":"integer","minimum":0,"maximum":6},"dlssPreset":{"type":"integer","minimum":0,"maximum":5},"transitionId":{"type":"integer","minimum":1,"description":"Caller-owned nonzero qualification transition ID. Begin, dispatch, wait, and cancel must present it."},"ownerId":{"type":"string","minLength":1,"maxLength":128,"description":"Caller-generated qualification owner identity. Begin, dispatch, wait, and cancel must present the same value."},"startPerformanceTelemetry":{"type":"boolean","default":false,"description":"qualification_dispatch only: require inactive CPU and GPU captures, reset/start both on the dispatch frame, and return their ownership receipts."},"expectedCell":{"type":"integer","minimum":1,"maximum":4294967295,"description":"Optional exact destination cell form ID. qualification_wait requires this or expectedCellEditorId; when both are supplied both must match."},"expectedCellEditorId":{"type":"string","minLength":1,"maxLength":128,"description":"Preferred stable exact destination cell editor ID for qualification_wait."},"timeoutMs":{"type":"integer","minimum":1,"maximum":120000,"default":120000,"description":"Maximum qualification deadline measured from qualification_dispatch on the server QPC clock; the waiter returns immediately when the requested milestone is satisfied."},"target":{"type":"object","additionalProperties":false,"properties":{"method":{"type":"string","enum":["none","taa","dlss","fsr"]},"qualityMode":{"type":"integer","minimum":0,"maximum":6},"renderScaleMode":{"type":"boolean"},"dlssProfile":{"type":"string","enum":["J","K","L","M","F","E"]},"fsrRuntime":{"type":"string","enum":["fsr3","auto","fsr4"],"description":"Configured FSR preference only: auto selects an unpinned runtime provider; fsr4 is its legacy alias. Physical backend fallback is validated independently. Actual provider identity is reported by communityshaders.fsr_temporal_tuning status."}},"required":["method","qualityMode","renderScaleMode"],"description":"Optional exact expected profile for a runner-owned selection. None and TAA require qualityMode 0 and renderScaleMode false. Omit it for an externally owned selection; the waiter observes and returns the exact coherent profile without mutating upscaling state."},"foveation":{"type":"object","additionalProperties":false,"properties":{"foveatedVendorDispatch":{"type":"boolean"},"foveatedCenterArea":{"type":"number","minimum":0,"maximum":1},"peripheryTAAEnable":{"type":"boolean"},"peripheryTAACenterArea":{"type":"number","minimum":0,"maximum":1},"peripheryTAAOuterScale":{"type":"number","minimum":0,"maximum":1}},"required":["foveatedVendorDispatch","foveatedCenterArea","peripheryTAAEnable","peripheryTAACenterArea","peripheryTAAOuterScale"],"description":"Optional exact settings fixture. Float comparisons use the tolerance returned in each receipt; active physical flags must agree with the requested enable states."},"afterSequence":{"type":"integer","minimum":0,"description":"For dlss_trace_read, return records after this sequence."},"limit":{"type":"integer","minimum":1,"maximum":256,"description":"Maximum ring records returned by dlss_trace_read; defaults to 32 and pinned failures are returned separately."},"expectedSessionId":{"type":"integer","minimum":1,"description":"Optional ownership guard for stop, dlss_trace_stop, and cpu_performance_stop. The corresponding active session must match before it is stopped."},"expectedStartFrame":{"type":"integer","minimum":0,"description":"Optional ownership guard for gpu_performance_stop and legacy secondary guard for cpu_performance_stop. When present, the active capture window start frame must match before it is stopped."},"expectedBuildId":{"type":"string","description":"Exact 64-character CSX Build ID required for this operation."}},"required":["action"]},"outputSchema":{"type":"object","description":"Invalid UTF-8 in output strings is replaced with U+FFFD; valid UTF-8 output is unchanged."}})json";
		static const std::string runtimeDiagnosticDescriptor = [&] {
			auto descriptor = json::parse(diagnosticDescriptor);
			descriptor["outputSchema"]["properties"]["status"]["properties"]["loadingStatus"] = {
				{ "type", "object" },
				{ "properties", {
									{ "stage", { { "type", "string" }, { "enum", { "hidden", "render_scale", "scene" } } } },
									{ "message", { { "type", "string" } } },
									{ "visible", { { "type", "boolean" } } },
									{ "elapsedMs", { { "type", "integer" }, { "minimum", 0 } } },
									{ "displayDelayMs", { { "type", "integer" }, { "minimum", 0 } } },
									{ "coverEpoch", { { "type", "integer" }, { "minimum", 0 } } },
								} },
			};
			auto description = descriptor["description"].get<std::string>();
			description +=
				" status.loadingStatus reports the read-only post-load cover stage: "
				"render_scale while render targets are pending or rebuilding, scene while "
				"awaiting stereo readiness, or hidden. Both visible stages display "
				"\"Setting up render scale.\" Text appears after one second of "
				"post-loading-menu protection and clears with that cover; it is not engine "
				"loading progress. SteamVR presents it through the native headset overlay "
				"even when the saved menu path is in-scene. OpenComposite draws only this "
				"status into the already-cleared eye textures. OCU-owned upscaler startup "
				"has no CSX cover or status message.";
			constexpr std::string_view previousNativeDescription =
				"None and TAA targets validate the authoritative effective profile "
				"and native presentation without requiring inactive controller "
				"projections to mirror TAA.";
			constexpr std::string_view nativeDescription =
				"Native targets require coherent requested, effective, and stable "
				"public profiles plus exact target-correlated stereo presentation; "
				"fixed-resolution vendor targets prove same-frame vendor dispatch "
				"while their render-scale resource key remains inactive.";
			if (const auto position = description.find(previousNativeDescription);
				position != std::string::npos) {
				description.replace(
					position,
					previousNativeDescription.size(),
					nativeDescription);
			}
			descriptor["description"] = description +
			                            " set_render_scale_link requires boolean enabled, developer mode, "
			                            "and an active stress capture. It uses the in-game checkbox policy: "
			                            "enable requests Render Scale without changing quality; disable "
			                            "preserves the remembered preference and current physical mode. "
			                            "accepted reports admission, not physical completion. The setting "
			                            "is saved through the normal CS settings save operation.";
			descriptor["inputSchema"]["properties"]["action"]["enum"].push_back("set_render_scale_link");
			descriptor["inputSchema"]["properties"]["action"]["enum"].push_back("fsr_shared_guides");
			descriptor["inputSchema"]["properties"]["action"]["enum"].push_back("graphics_context_status");
			descriptor["description"] = descriptor["description"].get<std::string>() +
			                            " graphics_context_status reads the current immediate context on the main thread without changing protection. "
			                            "graphicsContext reports device flags, interface availability, multithreadProtected, HRESULT and ready. "
			                            "The renderer_ownership policy validates SE, AE and VR contexts without changing their API protection flag. "
			                            "apiReady requires a compatible multi-thread-capable immediate context; rendererOwnershipAvailable reports its native renderer lock. "
			                            "ready additionally requires that owner and the applicable loading-menu guard to be installed. These are implementation readiness checks, "
			                            "not runtime stability or whole-pass isolation certification. loadingMenuClear separately reports the "
			                            "VR loading-message renderer guard installation and attempted, executed, deferred and missingRenderer counters. "
			                            "Contended loading-message clears remain pending for the native render-side clear. Counters are independently sampled. "
			                            "status includes the same graphicsContext object.";
			descriptor["inputSchema"]["properties"]["enabled"]["description"] =
				"Action-specific enabled state. For fsr_shared_guides, omit to inspect; supplied values "
				"update the live preference while GPU capture is inactive. Save Settings persists the choice.";
			descriptor["description"] = descriptor["description"].get<std::string>() +
			                            " fsr_shared_guides inspects the full-eye FSR shared-guide mode; "
			                            "optional boolean enabled selects direct imports or reference copies while GPU "
			                            "performance capture is inactive. The in-game Upscaling checkbox Share FSR guide "
			                            "textures uses the same setting and capture guard. Changes apply immediately and "
			                            "persist through Save Settings; this action does not write configuration files. "
			                            "Imports remain retained until fenced teardown. "
			                            "GPU status exposes runtimeFSRSharedGuides direct inputs/pixels, fallback guide "
			                            "copies and import failures; item5ActiveFSRCopies counts actual input copies, "
			                            "with avoidedPixels including direct sharing and inactive rectangle savings.";
			descriptor["inputSchema"]["properties"]["foveation"]["description"] =
				"Optional exact settings fixture. Float comparisons use the "
				"tolerance returned in each receipt; live execution flags must "
				"agree with the requested enable states.";
			descriptor["description"] =
				descriptor["description"].get<std::string>() +
				" qualification_wait accepts milestone strict, presentation, or "
				"cleanup; absent milestone preserves strict combined semantics. Its "
				"terminal receipt reports independent milestone timings, cleanup "
				"tail, and the replacement-presentation timeline.";
			descriptor["description"] =
				descriptor["description"].get<std::string>() +
				" Main-thread actions cancelled before admission return "
				"main_thread_timeout; an action already admitted returns "
				"main_thread_in_progress and may complete after the response.";
			const std::string submitFreshnessDescription =
				" status.submitInputFreshness reports fixed process-lifetime "
				"boundaryOutcomes and methods.fsr/dlss/other.inputOutcomes with "
				"accepted or rejection-reason counts. Each method.work reports "
				"fallbackPreparedHits, fallbackOutputHits, guideEncodeEyes, "
				"colorCopyEyes, inputSanitizationEyes, vendorEyeAttempts, and "
				"vendorEyeRetries. Compare snapshots for interval deltas; these "
				"independently sampled counters do not reset with captures. "
				"Guide and copy counts measure dispatched eye regions; sanitization "
				"counts measure eligible helper calls. Vendor attempts count calls "
				"to the vendor dispatch helper after resource validation and each "
				"eye in a runtime stereo batch; retries identify another attempt "
				"with the same proven current-eye identity, including full-eye "
				"fallback after foveated dispatch.";
			const std::string readinessRetryDescription =
				" Render-scale metrics expose readinessDeferrals as the subset of "
				"backendDeferrals proven to wait before provider/shared-resource "
				"release. These remain included in retries; retryTelemetry labels "
				"them PreMutationReadiness. Only otherwise healthy immutable "
				"settings transitions poll these waits each frame and retain "
				"proof-driven settling; partial teardown and recovery stay guarded.";
			const std::string ownedDrainDescription =
				" Owned settings-drain waits remain included in Backend retry totals. "
				"Only a complete healthy owned-release certificate permits proof-driven "
				"release; unproven operations retain the six-frame guard. retryTelemetry records RelatchDrainBegin, "
				"RelatchDrainPending, RelatchDrainReady, RelatchDrainInvalidated, "
				"RelatchCommitBegin and RelatchSharedCleanup with request ownership "
				"and frame/QPC observations. Polling performs no provider teardown; "
				"commit requires the completed native stereo boundary. Additive "
				"ownedRelease schema v1 binds source/target generations, required "
				"providers, revisions, ticket serials and opaque device/context/queue "
				"identities. drainFences records existing issue and observed-ready QPC "
				"timestamps without extra GPU work. OwnedReleaseConsumed, "
				"OwnedTargetPublished, OwnedProviderPrepared and OwnedReleaseEligibility "
				"separate historical drain consumption, target publication/preparation "
				"and scoped eligibility. Guard-exemption eligibility does not enable "
				"vendor dispatch: target preparation and coherent stereo remain required "
				"by promotion. Obligation bits 1,2,4,8,16,32 identify "
				"old-provider drain, completed reset, owned detached retirement, physical "
				"publication, target-provider preparation and coherent stereo. Owned "
				"detached retirement is not a claim that cleanup-only fences completed; "
				"the existing cleanup milestone reports that debt separately. "
				"blockingCleanupReadyQpc observes when guard eligibility verifies "
				"blocking ownership obligations, not cleanup-only fence completion. Missing "
				"timestamps/identities are null; opaque identities are decimal strings.";
			const std::string ordinarySaveDescription =
				" status.vendorWorkGate.ordinarySaveRecovery reports the ordinary save "
				"token, unchanged resource identity, consecutive stereo frame proof, "
				"presentation readiness and the independent persistence guard. "
				"Six successfully prepared stereo world frames from matching outer "
				"submit scopes permit reuse in the following compositor "
				"cycle; loads, unknown engine state and resource changes revoke proof.";
			const std::string textureLifetimeDescription =
				" Texture-lifetime status skips NiSourceTexture owner correlation "
				"when no D3D textures are tracked; "
				"capture.niSourceTextureOwnerScanSkipped reports this. Unsafe "
				"renderer pointers are skipped during correlation. "
				"capture.niSourceTextureInvalidRendererTextureCount counts skipped "
				"owners; capture.niSourceTextureFirstInvalidRendererTexture "
				"reports the first owner and raw renderer pointer, or null. "
				"Texture byte estimates use format-aware logical mip, array and sample payload sizes, "
				"including supported packed/planar formats; they exclude driver padding and residency. "
				"Unknown formats or invalid descriptors retain estimateKnown=false and zero estimated "
				"bytes; outstandingUnknownEstimateCount reports live textures omitted from byte totals.";
			const std::string stressAcceptanceDescription =
				" The record and stop actions retain the raw two-frame presentation "
				"stretch result as a diagnostic_only gate; it does not reject the "
				"stress capture. allowedPresentationStretch adds diagnosticThresholdFrames "
				"while retaining maximumAcceptedFrames for older readers. Other "
				"failed gates still reject the capture.";
			const std::string dlssResultDescription =
				" DLSS trace evaluateFailures and pinned evaluation failures exclude "
				"eWarnOutOfVRAM because evaluation completed successfully; raw records "
				"retain that warning result code. Constants failures remain unchanged. "
				"Controller status includes presentationRecoveryStage (None, ResumePending, "
				"NativeFallback, Quarantined) and nativeFallbackAttemptConsumed. "
				"These are queried on demand; healthy rendering adds no sampling.";
			descriptor["description"] =
				descriptor["description"].get<std::string>() + submitFreshnessDescription + readinessRetryDescription + ownedDrainDescription + ordinarySaveDescription + textureLifetimeDescription + stressAcceptanceDescription + dlssResultDescription;
			descriptor["inputSchema"]["properties"]["action"]["description"] =
				"Select a diagnostic or control action." + submitFreshnessDescription + readinessRetryDescription + ownedDrainDescription + ordinarySaveDescription + textureLifetimeDescription + stressAcceptanceDescription + dlssResultDescription;
			json lifetimeCapture = { { "type", "object" } };
			lifetimeCapture["properties"]["outstandingUnknownEstimateCount"] = {
				{ "type", "integer" }, { "minimum", 0 }, { "description", "Live textures whose logical byte payload could not be estimated; excluded from byte totals." }
			};
			auto& lifetimeGroups = lifetimeCapture["properties"]["groups"];
			lifetimeGroups["type"] = "array";
			lifetimeGroups["items"]["type"] = "object";
			lifetimeGroups["items"]["properties"]["estimateKnown"] = {
				{ "type", "boolean" }, { "description", "False for an unknown format or invalid descriptor; zero bytes then means unknown." }
			};
			lifetimeGroups["items"]["properties"]["estimatedBytesPerTexture"] = {
				{ "type", "integer" }, { "minimum", 0 }, { "description", "Logical mip/array/sample payload bytes, excluding driver alignment and residency." }
			};
			descriptor["outputSchema"]["allOf"].push_back({ { "if", { { "required", json::array({ "action" }) }, { "properties", { { "action", { { "pattern", "^texture_lifetime_" } } } } } } },
				{ "then", { { "properties", { { "capture", std::move(lifetimeCapture) } } } } } });
			descriptor["inputSchema"]["properties"]["milestone"] = {
				{ "type", "string" },
				{ "enum", json::array({ "strict", "presentation", "cleanup" }) },
				{ "default", "strict" },
				{ "description",
					"qualification_wait only: strict requires both coherent current "
					"presentation and drained cleanup; presentation or cleanup may "
					"return its named milestone without weakening strict evidence." },
			};
			descriptor["inputSchema"]["properties"]["cocCellEditorId"] = {
				{ "type", "string" },
				{ "minLength", 1 },
				{ "maxLength", 128 },
				{ "description",
					"qualification_dispatch only: an ASCII editor ID containing "
					"letters, digits, or underscores. The action issues exactly one "
					"COC on the same main-thread operation; its QPC timer is read "
					"immediately before that command." },
			};
			const auto neuralDescriptor = json::parse(kNeuralRenderingDescriptor);
			descriptor["description"] = descriptor["description"].get<std::string>() + " " + neuralDescriptor.at("description").get<std::string>();
			for (const auto& [name, schema] : neuralDescriptor.at("inputSchema").at("properties").items()) {
				if (!descriptor["inputSchema"]["properties"].contains(name))
					descriptor["inputSchema"]["properties"][name] = schema;
			}
			descriptor["inputSchema"]["properties"]["action"]["enum"] = RenderScaleActions();
			descriptor["inputSchema"]["allOf"] = neuralDescriptor.at("inputSchema").at("allOf");
			descriptor["description"] = descriptor["description"].get<std::string>() +
			                            " nvidia_binding_workaround reports the automatic NVIDIA workaround included in all VR-capable builds, independently of DevBench and the upscaling method, for exact verified 616.92, 621.01, 621.14 and 621.24 driver binaries without a GPU model restriction. Optional bindingRefresh boolean selects refresh (default) or matched control after hook installation and before the first eligible replacement locks selection. One native growth hook refreshes an initialized stale second path after verified 44.25-to-69 MiB replacement; normal retirement remains enabled. Unsupported driver binaries and failed guards refuse intervention. Reports counters, the first terminal failure, installationError (Win32), and propagated loggingFailures (which do not disable refresh); one info record with a cumulative session count is emitted for every verified refresh; skipped calls are silent and recordsLimited remains false. Unsupported binaries install no hook and incur no per-frame workaround work. Applied verifies CPU state only, not GPU execution or mapping.";
			descriptor["inputSchema"]["properties"]["bindingRefresh"] = { { "type", "boolean" } };
			descriptor["inputSchema"]["allOf"].push_back({ { "if", { { "properties", { { "action", { { "const", "nvidia_binding_workaround" } } } } }, { "required", { "action" } } } },
				{ "then", { { "propertyNames", { { "enum", { "action", "expectedBuildId", "bindingRefresh" } } } } } } });
			descriptor["inputSchema"]["allOf"].push_back({ { "if", { { "required", { "bindingRefresh" } } } },
				{ "then", { { "required", { "action" } }, { "properties", { { "action", { { "const", "nvidia_binding_workaround" } } } } } } } });
			descriptor["outputSchema"] = neuralDescriptor.at("outputSchema");
			descriptor["outputSchema"]["properties"]["accepted"] = { { "type", "boolean" } };
			descriptor["outputSchema"]["properties"]["workaround"] = {
				{ "type", "object" },
				{ "properties", {
									{ "compiled", { { "type", "boolean" } } },
									{ "installed", { { "type", "boolean" } } },
									{ "enabled", { { "type", "boolean" } } },
									{ "refresh", { { "type", "boolean" } } },
									{ "locked", { { "type", "boolean" } } },
									{ "reason", { { "type", "string" } } },
									{ "candidates", { { "type", "integer" }, { "minimum", 0 } } },
									{ "applied", { { "type", "integer" }, { "minimum", 0 } } },
									{ "rejected", { { "type", "integer" }, { "minimum", 0 } } },
									{ "skipped", { { "type", "integer" }, { "minimum", 0 } } },
									{ "lastSkipped", { { "type", "string" } } },
									{ "recordsLimited", { { "type", "boolean" } } },
									{ "loggingFailures", { { "type", "integer" }, { "minimum", 0 } } },
									{ "installationError", { { "type", "integer" } } },
									{ "gpuExecutionVerified", { { "const", false } } },
								} },
			};
			return descriptor.dump();
		}();
		devBench->RegisterTool(
			"communityshaders.renderscale",
			runtimeDiagnosticDescriptor.c_str(),
			&RenderScaleToolHandler,
			nullptr);
		if (devBench->GetBuildNumber() >= 10500) {
			static constexpr const char* inspectDescriptor =
				R"({"description":"Reports the Community Shaders render-scale diagnostic tool registration and points callers to the top-level communityshaders.renderscale tool."})";
			const bool inserted = devBench->RegisterToolExtension(
				"inspect",
				"communityshaders.renderscale",
				inspectDescriptor,
				&RenderScaleInspectExtensionHandler,
				nullptr);
			logger::info(
				"VRRenderScaleDevBenchBridge: registered inspect extension communityshaders.renderscale with devbench build {}{}",
				devBench->GetBuildNumber(),
				inserted ? "" : " (replaced existing handler)");
		}
		g_registered.store(true, std::memory_order_release);
		logger::info(
			"VRRenderScaleDevBenchBridge: registered communityshaders.renderscale with devbench build {}",
			devBench->GetBuildNumber());
	}

	bool IsBuilt()
	{
		return true;
	}

	bool IsRegistered()
	{
		return g_registered.load(std::memory_order_acquire);
	}
}

#else

namespace VRRenderScaleDevBenchBridge
{
	void Install() {}
	void RegisterNeuralRenderingTool() {}

	bool IsBuilt()
	{
		return false;
	}

	bool IsRegistered()
	{
		return false;
	}
}

#endif
