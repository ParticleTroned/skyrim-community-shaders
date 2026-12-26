#include "BuildProvenance.h"
#include "Deferred.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRMenu.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRPreparation.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/Detail/VRTargets.h"
#include "Features/Upscaling/Detail/VRTransition.h"
#include "Features/Upscaling/Detail/VendorResources.h"
#include "Features/Upscaling/VRPresentationTypes.h"
#include "Features/Upscaling/VRRenderScaleDevBenchBridge.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Features/VR/StabilizerIntegration.h"
#include "Menu.h"
#include "ShaderCache.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/FileSystem.h"
#include "Utils/Game.h"
#include <algorithm>
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <exception>
#include <filesystem>
#include <format>
#include <fstream>
#include <limits>
#include <memory>
#include <mutex>
#include <string>
#include <utility>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t QueryVRRenderScalePresentationQpc() noexcept
	{
		LARGE_INTEGER value{};
		return ::QueryPerformanceCounter(&value) && value.QuadPart > 0 ?
		           static_cast<uint64_t>(value.QuadPart) :
		           0;
	}

	uint64_t GetVRRenderScalePresentationQpcFrequency() noexcept
	{
		static const uint64_t frequency = []() noexcept {
			LARGE_INTEGER value{};
			return ::QueryPerformanceFrequency(&value) && value.QuadPart > 0 ?
			           static_cast<uint64_t>(value.QuadPart) :
			           0;
		}();
		return frequency;
	}

	uint64_t VRRenderScaleQpcElapsed(
		uint64_t a_begin,
		uint64_t a_end) noexcept
	{
		return a_begin != 0 && a_end >= a_begin ? a_end - a_begin : 0;
	}

	uint64_t SaturatingAddVRRenderScaleTelemetry(
		uint64_t a_left,
		uint64_t a_right) noexcept
	{
		return a_right > std::numeric_limits<uint64_t>::max() - a_left ?
		           std::numeric_limits<uint64_t>::max() :
		           a_left + a_right;
	}

	uint32_t CurrentVRRenderScaleTelemetryFrame() noexcept
	{
		return globals::state ?
		           globals::state->frameCountAtomic.load(std::memory_order_relaxed) :
		           0u;
	}
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t VRRenderScalePreparationReasonMask(
		Upscaling::VRRenderScalePreparationReason a_reason) noexcept
	{
		return static_cast<uint64_t>(a_reason);
	}

	void AddVRRenderScalePreparationReason(
		uint64_t& a_mask,
		Upscaling::VRRenderScalePreparationReason a_reason) noexcept
	{
		a_mask |= VRRenderScalePreparationReasonMask(a_reason);
	}

	Upscaling::VRRenderScalePreparationEvent
	BuildVRRenderScalePreparationEvent(
		const VRRenderScalePreparationPolicy::Key& a_key,
		Upscaling::VRRenderScalePreparationEventType a_type,
		Upscaling::VRRenderScalePreparationOutcome a_outcome,
		uint64_t a_reasonMask,
		uint64_t a_beginQpc,
		uint64_t a_endQpc,
		const Util::ShaderCompileTiming& a_shaderTiming)
	{
		return {
			.requestID = a_key.requestID,
			.transitionEpoch = a_key.transitionEpoch,
			.optionsGeneration = a_key.optionsGeneration,
			.shaderDefinesGeneration = a_key.shaderDefinesGeneration,
			.deviceIdentity = a_key.deviceIdentity,
			.frame = globals::state ? globals::state->frameCount : 0u,
			.lastFrame = globals::state ? globals::state->frameCount : 0u,
			.method = static_cast<Upscaling::UpscaleMethod>(a_key.method),
			.qualityMode = a_key.qualityMode,
			.dlssPreset = a_key.dlssPreset,
			.renderEyeWidth = a_key.renderEyeWidth,
			.renderEyeHeight = a_key.renderEyeHeight,
			.displayEyeWidth = a_key.displayEyeWidth,
			.displayEyeHeight = a_key.displayEyeHeight,
			.fsr4RuntimeEnabled = a_key.fsr4RuntimeEnabled,
			.type = a_type,
			.outcome = a_outcome,
			.reasonMask = a_reasonMask,
			.beginQpc = a_beginQpc,
			.endQpc = a_endQpc,
			.durationQpcTicks = VRRenderScaleQpcElapsed(
				a_beginQpc,
				a_endQpc),
			.bytecodeCompilationQpcTicks =
				a_shaderTiming.bytecodeCompilationQpcTicks,
			.d3dObjectCreationQpcTicks =
				a_shaderTiming.d3dObjectCreationQpcTicks,
		};
	}
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	VRPresentationStretchTelemetryPolicy::ObservationKind
	GetVRRenderScalePresentationStretchObservationKind(
		UpscalingContracts::VRRenderScalePresentationPath a_path) noexcept
	{
		using Kind = VRPresentationStretchTelemetryPolicy::ObservationKind;
		switch (a_path) {
		case UpscalingContracts::VRRenderScalePresentationPath::PresentationStretch:
			return Kind::AllowedStretch;
		case UpscalingContracts::VRRenderScalePresentationPath::VendorFailureStretch:
			return Kind::VendorFailureStretch;
		case UpscalingContracts::VRRenderScalePresentationPath::BoundsMismatchOriginalFallback:
			return Kind::BoundsMismatchFallback;
		default:
			return Kind::Other;
		}
	}

	double VRRenderScalePresentationQpcTicksToMilliseconds(
		uint64_t a_qpcTicks,
		uint64_t a_qpcFrequency) noexcept
	{
		return static_cast<double>(
			(static_cast<long double>(a_qpcTicks) * 1000.0L) /
			static_cast<long double>(a_qpcFrequency));
	}
#endif
}

#ifdef DEVBENCH_BRIDGE_ENABLED
Upscaling::VRRenderScaleCPUPerformanceSnapshot
Upscaling::GetVRRenderScaleCPUPerformanceSnapshot() const noexcept
{
	VRRenderScaleCPUPerformanceSnapshot snapshot{};
	for (std::size_t index = 0; index < snapshot.size(); ++index) {
		snapshot[index] = vrRenderScaleCPUPerformanceCounters[index].load(
			std::memory_order_relaxed);
	}
	return snapshot;
}

bool Upscaling::IsVRRenderScaleCPUPerformanceTelemetryActive() const noexcept
{
	return vrRenderScaleCPUPerformanceTelemetryActive.load(
		std::memory_order_acquire);
}

uint64_t Upscaling::GetVRRenderScaleCPUPerformanceSessionID() const noexcept
{
	return vrRenderScaleCPUPerformanceSessionID.load(
		std::memory_order_acquire);
}

uint64_t Upscaling::StartVRRenderScaleCPUPerformanceTelemetry() noexcept
{
	return StartVRRenderScaleCPUPerformanceTelemetry(
		CurrentVRRenderScaleTelemetryFrame());
}

uint64_t Upscaling::StartVRRenderScaleCPUPerformanceTelemetry(
	uint32_t a_startFrame) noexcept
{
	uint64_t sessionID = nextVRRenderScaleCPUPerformanceSessionID.load(
		std::memory_order_relaxed);
	while (sessionID != 0) {
		const uint64_t nextSessionID =
			sessionID == std::numeric_limits<uint64_t>::max() ?
				0 :
				sessionID + 1;
		if (nextVRRenderScaleCPUPerformanceSessionID.compare_exchange_weak(
				sessionID,
				nextSessionID,
				std::memory_order_acq_rel,
				std::memory_order_relaxed)) {
			break;
		}
	}
	if (sessionID == 0)
		return 0;

	ResetVRRenderScaleCPUPerformanceTelemetry();
	vrRenderScaleCPUPerformanceCounters[static_cast<std::size_t>(
											VRRenderScaleCPUPerformanceCounter::WindowStartFrame)]
		.store(
			a_startFrame,
			std::memory_order_relaxed);
	vrRenderScaleCPUPerformanceSessionID.store(
		sessionID,
		std::memory_order_release);
	vrRenderScaleCPUPerformanceTelemetryActive.store(
		true,
		std::memory_order_release);
	return sessionID;
}

void Upscaling::StopVRRenderScaleCPUPerformanceTelemetry() noexcept
{
	vrRenderScaleCPUPerformanceTelemetryActive.store(
		false,
		std::memory_order_release);
}

void Upscaling::ResetVRRenderScaleCPUPerformanceTelemetry() noexcept
{
	StopVRRenderScaleCPUPerformanceTelemetry();
	for (auto& counter : vrRenderScaleCPUPerformanceCounters)
		counter.store(0, std::memory_order_relaxed);
	vrRenderScaleCPUPerformanceSessionID.store(
		0,
		std::memory_order_release);
}

void Upscaling::RecordVRRenderScaleCPUPerformanceCounter(
	VRRenderScaleCPUPerformanceCounter a_counter,
	uint64_t a_delta) const noexcept
{
	if (!IsVRRenderScaleCPUPerformanceTelemetryActive())
		return;
	vrRenderScaleCPUPerformanceCounters[static_cast<std::size_t>(a_counter)]
		.fetch_add(a_delta, std::memory_order_relaxed);
}

void Upscaling::RecordVRRenderScaleCPUPerformanceMaximum(
	VRRenderScaleCPUPerformanceCounter a_counter,
	uint64_t a_value) const noexcept
{
	if (!IsVRRenderScaleCPUPerformanceTelemetryActive())
		return;
	auto& maximum = vrRenderScaleCPUPerformanceCounters[static_cast<std::size_t>(a_counter)];
	uint64_t current = maximum.load(std::memory_order_relaxed);
	while (current < a_value &&
		   !maximum.compare_exchange_weak(
			   current,
			   a_value,
			   std::memory_order_relaxed,
			   std::memory_order_relaxed)) {
	}
}

Upscaling::VRRenderScaleGPUPerformanceSnapshot Upscaling::GetVRRenderScaleGPUPerformanceSnapshot() const noexcept
{
	VRRenderScaleGPUPerformanceSnapshot snapshot{};
	for (std::size_t index = 0; index < snapshot.size(); ++index)
		snapshot[index] = vrRenderScaleGPUPerformanceCounters[index].load(std::memory_order_relaxed);
	return snapshot;
}

bool Upscaling::IsVRRenderScaleGPUPerformanceTelemetryActive() const noexcept
{
	return vrRenderScaleGPUPerformanceTelemetryActive.load(std::memory_order_relaxed);
}

void Upscaling::StartVRRenderScaleGPUPerformanceTelemetry() noexcept
{
	StartVRRenderScaleGPUPerformanceTelemetry(
		CurrentVRRenderScaleTelemetryFrame());
}

void Upscaling::StartVRRenderScaleGPUPerformanceTelemetry(
	uint32_t a_startFrame) noexcept
{
	ResetVRRenderScaleGPUPerformanceTelemetry();
	vrRenderScaleGPUPerformanceCounters[static_cast<std::size_t>(
											VRRenderScaleGPUPerformanceCounter::WindowStartFrame)]
		.store(a_startFrame, std::memory_order_relaxed);
	vrRenderScaleGPUPerformanceTelemetryActive.store(true, std::memory_order_relaxed);
}

void Upscaling::StopVRRenderScaleGPUPerformanceTelemetry() noexcept
{
	vrRenderScaleGPUPerformanceTelemetryActive.store(false, std::memory_order_relaxed);
}

void Upscaling::ResetVRRenderScaleGPUPerformanceTelemetry() noexcept
{
	StopVRRenderScaleGPUPerformanceTelemetry();
	for (auto& counter : vrRenderScaleGPUPerformanceCounters)
		counter.store(0, std::memory_order_relaxed);
	vrRenderScaleGPUPerformanceCounters[static_cast<std::size_t>(VRRenderScaleGPUPerformanceCounter::WindowStartFrame)]
		.store(CurrentVRRenderScaleTelemetryFrame(), std::memory_order_relaxed);
}

void Upscaling::RecordVRRenderScaleGPUPerformanceCounter(VRRenderScaleGPUPerformanceCounter a_counter, uint64_t a_delta) const noexcept
{
	if (!IsVRRenderScaleGPUPerformanceTelemetryActive())
		return;
	vrRenderScaleGPUPerformanceCounters[static_cast<std::size_t>(a_counter)].fetch_add(a_delta, std::memory_order_relaxed);
}
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
Upscaling::VRMainPassDispatchDiagnosticSnapshot
Upscaling::GetVRMainPassDispatchDiagnosticSnapshot() const noexcept
{
	return {
		vrMainPassDispatchLastStage.load(std::memory_order_acquire),
		vrMainPassDispatchLastFrame.load(std::memory_order_acquire),
		vrMainPassDispatchCallCount.load(std::memory_order_acquire),
		vrMainPassEncodeAttemptCount.load(std::memory_order_acquire),
		vrMainPassEncodeSuccessCount.load(std::memory_order_acquire),
		vrMainPassVendorResetBlockedCount.load(std::memory_order_acquire),
		vrMainPassFidelityAttemptCount.load(std::memory_order_acquire),
		vrMainPassFidelitySuccessCount.load(std::memory_order_acquire),
	};
}

Upscaling::VRNativeRestorePreparationDiagnosticSnapshot
Upscaling::GetVRNativeRestorePreparationDiagnosticSnapshot() const noexcept
{
	return {
		vrNativeRestorePreparationRejectMask.load(std::memory_order_acquire),
		vrNativeRestorePreparationRejectFrame.load(std::memory_order_acquire),
		vrNativeRestorePreparationRejectCycle.load(std::memory_order_acquire),
		static_cast<uint32_t>(
			vrNativeRestoreCommitOutcome.load(std::memory_order_acquire)),
		vrNativeRestoreCommitFrame.load(std::memory_order_acquire),
		vrNativeRestoreCommitCycle.load(std::memory_order_acquire),
		vrNativeRestoreCommitAttemptCount.load(std::memory_order_acquire),
		vrNativeRestoreCommitSuccessCount.load(std::memory_order_acquire),
	};
}

void Upscaling::RecordVRNativeRestoreCommitDiagnostic(
	VRNativeRestoreCommitDiagnosticOutcome a_outcome,
	uint32_t a_frame,
	uint64_t a_compositorCycleToken) noexcept
{
	vrNativeRestoreCommitOutcome.store(a_outcome, std::memory_order_release);
	vrNativeRestoreCommitFrame.store(a_frame, std::memory_order_release);
	vrNativeRestoreCommitCycle.store(
		a_compositorCycleToken,
		std::memory_order_release);
	vrNativeRestoreCommitAttemptCount.fetch_add(1, std::memory_order_relaxed);
	if (a_outcome == VRNativeRestoreCommitDiagnosticOutcome::Recorded) {
		vrNativeRestoreCommitSuccessCount.fetch_add(
			1,
			std::memory_order_relaxed);
	}
}

void Upscaling::RecordVRMainPassDispatchStage(
	VRMainPassDispatchStage a_stage,
	uint32_t a_frame) noexcept
{
	vrMainPassDispatchLastStage.store(a_stage, std::memory_order_release);
	vrMainPassDispatchLastFrame.store(a_frame, std::memory_order_release);
	switch (a_stage) {
	case VRMainPassDispatchStage::Entered:
		vrMainPassDispatchCallCount.fetch_add(1, std::memory_order_relaxed);
		break;
	case VRMainPassDispatchStage::EncodingStarted:
		vrMainPassEncodeAttemptCount.fetch_add(1, std::memory_order_relaxed);
		break;
	case VRMainPassDispatchStage::EncodeCompleted:
		vrMainPassEncodeSuccessCount.fetch_add(1, std::memory_order_relaxed);
		break;
	case VRMainPassDispatchStage::VendorResetBlocked:
		vrMainPassVendorResetBlockedCount.fetch_add(1, std::memory_order_relaxed);
		break;
	case VRMainPassDispatchStage::FidelityDispatchStarted:
		vrMainPassFidelityAttemptCount.fetch_add(1, std::memory_order_relaxed);
		break;
	case VRMainPassDispatchStage::FidelityDispatchSucceeded:
		vrMainPassFidelitySuccessCount.fetch_add(1, std::memory_order_relaxed);
		break;
	default:
		break;
	}
}
#endif

void Upscaling::RecordVRRenderScaleRelatch(const VRRenderScaleRelatchSignature& a_signature, bool a_previousActive, UpscaleMethod a_previousMethod, VRUpscalingTransitionOrigin a_origin, uint32_t a_frame)
{
	if (!globals::game::isVR || !a_signature.valid)
		return;

	RecordVRDLSSRenderScaleRelatch(
		a_previousActive,
		a_signature.renderScaleActive,
		a_previousMethod,
		a_signature.method,
		a_origin,
		a_frame);
}

void Upscaling::RecordVRRenderScaleFullEyeEvaluation(UpscaleMethod a_upscaleMethod, uint32_t a_eyeIndex, bool a_success)
{
	if (a_upscaleMethod == UpscaleMethod::kDLSS)
		RecordVRDLSSFullEyeEvaluation(a_eyeIndex, a_success);

	if (!globals::game::isVR || a_eyeIndex >= 2)
		return;

	if (!IsVRRenderScaleMemoryReliefActive())
		return;
	const auto transitionState =
		vrRenderScaleTransitionState.load(std::memory_order_acquire);
	if (transitionState != VRRenderScaleTransitionState::Stabilizing &&
		transitionState != VRRenderScaleTransitionState::Active) {
		return;
	}

	if (!a_success) {
		vrRenderScaleMemoryReliefCleanEyeMask.store(0, std::memory_order_release);
		return;
	}

	const uint32_t eyeBit = 1u << a_eyeIndex;
	const uint32_t cleanMask = vrRenderScaleMemoryReliefCleanEyeMask.fetch_or(eyeBit, std::memory_order_acq_rel) | eyeBit;
	if ((cleanMask & kVRRenderScaleMemoryReliefCleanEyeMask) != kVRRenderScaleMemoryReliefCleanEyeMask)
		return;

	if (HasVRRenderScaleMemoryReliefCleanupPending()) {
		ServiceVRIntermediateTextureCleanup();
		if (HasVRRenderScaleMemoryReliefCleanupPending())
			return;
	}

	ClearVRRenderScaleMemoryRelief();
	logger::debug("[VRRenderScale] Cleared memory relief after clean full-eye evaluation for both eyes.");
}

bool Upscaling::RecordVRRenderScaleFidelityObservation(UpscaleMethod a_upscaleMethod, uint32_t a_eyeIndex, bool a_success, uint32_t a_generation, uint32_t a_inputWidth, uint32_t a_inputHeight, uint32_t a_outputWidth, uint32_t a_outputHeight, bool a_evaluated, [[maybe_unused]] const SubmitStageRuntimeFSRStereoState* a_fsrBatch)
{
	if (!globals::game::isVR || a_eyeIndex >= 2)
		return a_success;

	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	const auto provider = GetExistingVRVendorProviderSnapshot();
#ifdef DEVBENCH_BRIDGE_ENABLED
	const auto fsrDispatch =
		a_success && a_evaluated && a_upscaleMethod == UpscaleMethod::kFSR ?
			(a_fsrBatch ? a_fsrBatch->dispatchProof : fidelityFX.GetRuntimeUpscalerDispatchSnapshotForRenderThread()) :
			FidelityFX::RuntimeUpscalerDispatchSnapshot{};
	const auto fsrDispatchBackend =
		GetVRRenderScaleBackendFromFSRDispatchPath(fsrDispatch.path);
	const bool fsrDispatchPathValid = a_fsrBatch ?
	                                      a_fsrBatch->HasValidDispatchProof() && VRSubmitStereoBatch::IsValidDispatchProof(fsrDispatch) &&
	                                          fsrDispatchBackend != VRRenderScaleBackendKind::None &&
	                                          fidelityFX.IsRuntimeUpscalerDispatchProofUsable(fsrDispatch.path) :
	                                      fsrDispatch.valid && fsrDispatch.frame == frame;
#endif
	uint32_t mismatchMask = static_cast<uint32_t>(VRRenderScaleFidelityMismatch::None);
	VRRenderScaleFidelitySnapshot published{};
	{
		std::scoped_lock lock(vrRenderScaleTransitionControllerMutex);
		const auto& applied = vrRenderScaleTransitionController.applied;
		if (!applied.valid || !IsVendorUpscalingMethod(applied.method))
			return a_success;

		auto& fidelity = vrRenderScaleTransitionController.fidelity;
		if (!fidelity.active || fidelity.transitionEpoch != applied.transitionEpoch) {
			fidelity = {};
			fidelity.active = true;
			fidelity.transitionEpoch = applied.transitionEpoch;
			fidelity.contractGeneration = applied.contractGeneration;
			fidelity.method = applied.method;
			fidelity.backend = applied.resources.backend;
			fidelity.expectedInputWidth = applied.renderEyeWidth;
			fidelity.expectedInputHeight = applied.renderEyeHeight;
			fidelity.expectedOutputWidth = applied.displayEyeWidth;
			fidelity.expectedOutputHeight = applied.displayEyeHeight;
		}
		if (provider.valid && provider.method == applied.method &&
			provider.contractGeneration == applied.contractGeneration) {
			fidelity.backend = provider.backend;
		}

		const bool newObservationFrame =
			fidelity.eyes[0].frame != frame &&
			fidelity.eyes[1].frame != frame;
		if (newObservationFrame) {
			fidelity.observationEyeMask = 0;
			fidelity.evaluationEyeMask = 0;
			fidelity.invariantEyeMask = 0;
			fidelity.bothEyesValid = false;
		}

		const auto addMismatch = [&](VRRenderScaleFidelityMismatch a_mismatch) {
			mismatchMask |= static_cast<uint32_t>(a_mismatch);
		};
		if (!a_success)
			addMismatch(VRRenderScaleFidelityMismatch::Evaluation);
		if (a_upscaleMethod != fidelity.method)
			addMismatch(VRRenderScaleFidelityMismatch::Method);
		if (fidelity.contractGeneration != 0 && a_generation != fidelity.contractGeneration)
			addMismatch(VRRenderScaleFidelityMismatch::Generation);
		if (a_inputWidth != fidelity.expectedInputWidth || a_inputHeight != fidelity.expectedInputHeight)
			addMismatch(VRRenderScaleFidelityMismatch::InputDimensions);
		if (a_outputWidth != fidelity.expectedOutputWidth || a_outputHeight != fidelity.expectedOutputHeight)
			addMismatch(VRRenderScaleFidelityMismatch::OutputDimensions);

		auto& eye = fidelity.eyes[a_eyeIndex];
		eye.frame = frame;
		eye.generation = a_generation;
		eye.inputWidth = a_inputWidth;
		eye.inputHeight = a_inputHeight;
		eye.outputWidth = a_outputWidth;
		eye.outputHeight = a_outputHeight;
		eye.evaluated = a_evaluated;
#ifdef DEVBENCH_BRIDGE_ENABLED
		eye.fsrDispatchPathValid = fsrDispatchPathValid;
		eye.fsrDispatchBackend = fsrDispatchPathValid ? fsrDispatchBackend : VRRenderScaleBackendKind::None;
		eye.fsrRuntimeFallback =
			fsrDispatchPathValid &&
			fsrDispatch.path == FidelityFX::RuntimeUpscalerFramePath::kHostFsr31Fallback;
		eye.fsrDispatchSerial = fsrDispatchPathValid ? fsrDispatch.serial : 0;
#endif
		fidelity.observationEyeMask |= 1u << a_eyeIndex;
		if (a_evaluated)
			fidelity.evaluationEyeMask |= 1u << a_eyeIndex;

		const uint32_t otherEyeIndex = a_eyeIndex ^ 1u;
		const auto& otherEye = fidelity.eyes[otherEyeIndex];
		if (otherEye.frame == frame &&
			(otherEye.generation != eye.generation ||
				otherEye.inputWidth != eye.inputWidth ||
				otherEye.inputHeight != eye.inputHeight ||
				otherEye.outputWidth != eye.outputWidth ||
				otherEye.outputHeight != eye.outputHeight)) {
			addMismatch(VRRenderScaleFidelityMismatch::EyeAsymmetry);
			fidelity.invariantEyeMask &= ~(1u << otherEyeIndex);
			fidelity.eyes[otherEyeIndex].valid = false;
		}

		eye.valid = mismatchMask == 0;
		if (eye.valid)
			fidelity.invariantEyeMask |= 1u << a_eyeIndex;
		else
			fidelity.invariantEyeMask &= ~(1u << a_eyeIndex);
		fidelity.lastMismatchMask = mismatchMask;
		if (mismatchMask != 0) {
			if (fidelity.mismatchCount != std::numeric_limits<uint32_t>::max())
				++fidelity.mismatchCount;
			auto& metrics = vrRenderScaleTransitionController.metrics.current;
			if (metrics.valid &&
				metrics.transitionEpoch == fidelity.transitionEpoch &&
				metrics.fidelityMismatches != std::numeric_limits<uint32_t>::max()) {
				++metrics.fidelityMismatches;
			}
			fidelity.consecutiveValidFrames = 0;
			fidelity.lastBothEyesFrame = 0;
		}

		constexpr uint32_t kBothEyesMask = 0x3u;
		if ((fidelity.invariantEyeMask & kBothEyesMask) == kBothEyesMask) {
			if (fidelity.lastBothEyesFrame != frame) {
				fidelity.consecutiveValidFrames =
					fidelity.lastBothEyesFrame != 0 && frame == fidelity.lastBothEyesFrame + 1u ?
						fidelity.consecutiveValidFrames + 1u :
						1u;
				fidelity.lastBothEyesFrame = frame;
			}
			fidelity.bothEyesValid = true;
		}
		published = fidelity;
		++vrRenderScaleTransitionController.revision;
	}

	if (mismatchMask != 0 && ShouldEmitUpscalingDiagLogs()) {
		logger::warn(
			"[VRRenderScale][Fidelity] epoch={} generation={} method={} backend={} eye={} mismatch=0x{:X} input={}x{} expectedInput={}x{} output={}x{} expectedOutput={}x{} evaluated={} totalMismatches={}",
			published.transitionEpoch,
			a_generation,
			magic_enum::enum_name(a_upscaleMethod),
			magic_enum::enum_name(published.backend),
			a_eyeIndex,
			mismatchMask,
			a_inputWidth,
			a_inputHeight,
			published.expectedInputWidth,
			published.expectedInputHeight,
			a_outputWidth,
			a_outputHeight,
			published.expectedOutputWidth,
			published.expectedOutputHeight,
			BoolText(a_evaluated),
			published.mismatchCount);
	}
	return mismatchMask == 0;
}

namespace UpscalingDetail
{
	Upscaling::VRRenderScaleProfileSnapshot BuildVRRenderScaleRequestProfile(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleDesiredProfile& a_request)
	{
		Upscaling::VRRenderScaleProfileSnapshot profile{};
		profile.valid = true;
		profile.active =
			a_request.renderScaleModeEnabled &&
			a_request.perfModeEnabled &&
			IsRenderScaleMethodEligible(a_request.method) &&
			IsRenderScaleQualityMode(a_request.qualityMode);
		profile.requestID = a_request.requestID;
		profile.transitionEpoch = a_request.transitionEpoch;
		profile.preparationOptionsGeneration =
			a_request.preparationOptionsGeneration;
		profile.method = a_request.method;
		profile.qualityMode = std::min(a_request.qualityMode, Upscaling::kQualityModeMaxIndex);
		profile.dlssPreset = Upscaling::ClampDLSSPresetUInt(a_request.dlssPreset);
		profile.dlssSharpener = std::min(a_request.dlssSharpener, Upscaling::kDLSSSharpenerModeMaxIndex);
		profile.dlssSharpness = a_request.dlssSharpness;
		profile.fsrSharpness = a_request.fsrSharpness;
		profile.renderScale = profile.active ? Upscaling::GetQualityModeResolutionScale(profile.qualityMode) : 1.0f;
		profile.renderScaleModePreference = a_request.renderScaleModePreference;
		profile.renderScaleModeEnabled = a_request.renderScaleModeEnabled;
		profile.perfModeEnabled = a_request.perfModeEnabled;
		profile.fsr4RuntimeEnabled = a_request.fsr4RuntimeEnabled;
		profile.displayEyeWidth = a_upscaling.perfMode.trueHMDEyeWidth;
		profile.displayEyeHeight = a_upscaling.perfMode.trueHMDEyeHeight;
		profile.renderEyeWidth = profile.active && profile.displayEyeWidth != 0 ?
		                             Upscaling::ScaleVRRenderDimension(profile.displayEyeWidth, profile.renderScale) :
		                             profile.displayEyeWidth;
		profile.renderEyeHeight = profile.active && profile.displayEyeHeight != 0 ?
		                              Upscaling::ScaleVRRenderDimension(profile.displayEyeHeight, profile.renderScale) :
		                              profile.displayEyeHeight;
		profile.queuedFrame = a_request.queuedFrame;
		profile.origin = a_request.origin;
		profile.directMenuEdit = a_request.directMenuEdit;
		profile.stabilizerDoorHandoff = a_request.stabilizerDoorHandoff;
		profile.stabilizerDoorHandoffSerial = a_request.stabilizerDoorHandoffSerial;
		profile.resources = a_upscaling.BuildVRRenderScaleResourceKey(profile);
		return profile;
	}

	Upscaling::VRRenderScaleProfileSnapshot BuildVRRenderScaleAppliedProfile(
		const Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleProfileSnapshot& a_source,
		Upscaling::VRUpscalingTransitionOrigin a_origin,
		uint32_t a_relatchContractGeneration)
	{
		auto profile = a_source;
		const bool sourceProfileValid = profile.valid;
		const auto& boot = a_upscaling.perfMode.GetBootSnapshot();
		profile.valid = profile.valid || boot.valid;
		profile.origin = a_origin;
		if (!sourceProfileValid) {
			profile.fsr4RuntimeEnabled = a_upscaling.settings.fsr4RuntimeEnable;
			profile.dlssSharpener = std::min(a_upscaling.settings.dlssSharpener, Upscaling::kDLSSSharpenerModeMaxIndex);
			profile.dlssSharpness = a_upscaling.settings.sharpnessDLSS;
			profile.fsrSharpness = a_upscaling.settings.sharpnessFSR;
		}
		if (!boot.valid) {
			profile.contractGeneration =
				VRVendorRelatchPolicy::SelectAppliedContractGeneration({
					.bootContractActive = false,
					.vendorEvaluationSelected = IsVendorUpscalingMethod(profile.method),
					.relatchPlanOwnsTransition = a_relatchContractGeneration != 0,
					.bootGeneration = 0,
					.sourceGeneration = profile.contractGeneration,
					.relatchGeneration = a_relatchContractGeneration,
				});
			profile.resources = a_upscaling.BuildVRRenderScaleResourceKey(profile);
			return profile;
		}

		profile.active =
			boot.active &&
			boot.renderScaleEnabled &&
			boot.perfModeEnabled;
		profile.method = boot.method;
		profile.contractGeneration =
			VRVendorRelatchPolicy::SelectAppliedContractGeneration({
				.bootContractActive = boot.active,
				.vendorEvaluationSelected = IsVendorUpscalingMethod(profile.method),
				.relatchPlanOwnsTransition = a_relatchContractGeneration != 0,
				.bootGeneration = boot.generation,
				.sourceGeneration = profile.contractGeneration,
				.relatchGeneration = a_relatchContractGeneration,
			});
		profile.qualityMode = std::min(boot.qualityMode, Upscaling::kQualityModeMaxIndex);
		profile.dlssPreset = Upscaling::ClampDLSSPresetUInt(boot.dlssPreset);
		profile.renderScale = boot.renderScale;
		if (!sourceProfileValid)
			profile.renderScaleModePreference = boot.renderScaleEnabled;
		profile.renderScaleModeEnabled = boot.renderScaleEnabled;
		profile.perfModeEnabled = boot.perfModeEnabled;
		profile.displayEyeWidth = boot.displayEyeWidth;
		profile.displayEyeHeight = boot.displayEyeHeight;
		profile.renderEyeWidth = boot.renderEyeWidth;
		profile.renderEyeHeight = boot.renderEyeHeight;
		profile.resources = a_upscaling.BuildVRRenderScaleResourceKey(profile);
		return profile;
	}

	Upscaling::VRRenderScaleProfileSnapshot BuildCurrentVRRenderScaleProfile(
		const Upscaling& a_upscaling)
	{
		Upscaling::VRRenderScaleDesiredProfile current{};
		current.method = a_upscaling.GetUpscaleMethod();
		current.qualityMode = ClampQualityModeUInt(a_upscaling.settings.qualityMode);
		const auto renderScale = VRRenderScaleModePolicy::Resolve(
			IsRenderScaleMethodEligible(current.method),
			IsRenderScaleQualityMode(current.qualityMode),
			ClampToggleUInt(a_upscaling.settings.renderScaleMode) != 0);
		current.renderScaleModePreference = renderScale.preference;
		current.renderScaleModeEnabled = renderScale.enabled;
		current.dlssPreset = Upscaling::ClampDLSSPresetUInt(a_upscaling.settings.dlssPreset);
		current.perfModeEnabled = ClampToggleUInt(a_upscaling.settings.perfMode) != 0;
		current.fsr4RuntimeEnabled = a_upscaling.settings.fsr4RuntimeEnable;
		current.dlssSharpener = std::min(a_upscaling.settings.dlssSharpener, Upscaling::kDLSSSharpenerModeMaxIndex);
		current.dlssSharpness = a_upscaling.settings.sharpnessDLSS;
		current.fsrSharpness = a_upscaling.settings.sharpnessFSR;
		const auto source = BuildVRRenderScaleRequestProfile(a_upscaling, current);
		return BuildVRRenderScaleAppliedProfile(
			a_upscaling,
			source,
			Upscaling::VRUpscalingTransitionOrigin::CSMenu);
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
Upscaling::VRRenderScaleAuthorityDiagnosticSnapshot
Upscaling::GetVRRenderScaleAuthorityDiagnosticSnapshot() const
{
	VRRenderScaleAuthorityPolicy::Facts facts{};
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const bool controllerNeedsRelatchService =
		controller.targetEpoch != 0 &&
		controller.state != VRRenderScaleTransitionState::Idle &&
		controller.state != VRRenderScaleTransitionState::Active &&
		controller.state != VRRenderScaleTransitionState::Stabilizing;
	facts.controllerTransitionEpoch =
		controllerNeedsRelatchService ? controller.targetEpoch : 0;
	facts.controllerPresentationEpoch =
		controller.state == VRRenderScaleTransitionState::Stabilizing ?
			controller.targetEpoch :
			0;
	facts.controllerStateMirrorBusy =
		vrRenderScaleTransitionState.load(std::memory_order_acquire) !=
		VRRenderScaleTransitionState::Idle;

	{
		const std::scoped_lock ownerLock(
			pendingVRRenderScaleRequestMutex,
			perfModeRenderTargetRecreateQueueMutex);
		if (pendingVRRenderScaleRequest) {
			facts.pendingRequestPresent = true;
			facts.pendingRequestID = pendingVRRenderScaleRequest->requestID;
			facts.pendingRequestEpoch =
				pendingVRRenderScaleRequest->transitionEpoch;
		}
		if (deferredVRRenderScaleRequestAfterPhysicalRecovery) {
			facts.deferredRequestPresent = true;
			facts.deferredRequestID =
				deferredVRRenderScaleRequestAfterPhysicalRecovery->requestID;
			facts.deferredRequestEpoch =
				deferredVRRenderScaleRequestAfterPhysicalRecovery
					->transitionEpoch;
		}
		facts.physicalRelatchQueued =
			pendingPerfModeRenderTargetRecreate.load(
				std::memory_order_relaxed);
		facts.physicalRelatchInProgress =
			perfModeRenderTargetRecreateInProgress.load(
				std::memory_order_relaxed);
		facts.physicalRelatchEpoch =
			pendingPerfModeRenderTargetRecreateEpoch.load(
				std::memory_order_relaxed);
	}
	facts.deferredRequestHint =
		deferredVRRenderScaleRequestPending.load(std::memory_order_acquire);
	facts.postLoadResetPending =
		postLoadRuntimeResetPending.load(std::memory_order_acquire);
	facts.pendingPostLoadResetEpoch =
		pendingPostLoadRuntimeResetEpoch.load(std::memory_order_acquire);
	facts.deferredPostLoadRecoveryEpoch =
		deferredVRRenderScalePostLoadRecoveryEpoch.load(
			std::memory_order_acquire);
	facts.postLoadRecoveryActive = controller.postLoadRecovery.active;
	facts.postLoadRecoveryEpoch =
		controller.postLoadRecovery.recoveryEpoch;
	facts.preMutationFallbackEpoch =
		vrRenderScalePreMutationNativeFallbackTransitionEpoch.load(
			std::memory_order_acquire);
	facts.preMutationFallbackAdmissionActive =
		vrRenderScalePreMutationNativeFallbackAdmissionActive.load(
			std::memory_order_acquire);
	facts.providerNeutralRecoveryEpoch =
		vrRenderScaleProviderNeutralNativeRecoveryEpoch.load(
			std::memory_order_acquire);

	const auto physicalMutation = GetVRRenderScalePhysicalMutationSnapshot();
	facts.unresolvedPhysicalMutationEpoch = physicalMutation.epoch;
	facts.postMutationSerializationEpoch =
		physicalMutation.serializationEpoch;
	facts.postMutationChainSerial = physicalMutation.chainSerial;
	const auto vendorWorkGateState =
		vrVendorWorkGateState.load(std::memory_order_acquire);
	facts.vendorWorkGateOwnerMask =
		VRVendorRelatchPolicy::GetStateMask(vendorWorkGateState);
	facts.vendorWorkGateOwnerEpoch =
		VRVendorRelatchPolicy::GetStateEpoch(vendorWorkGateState);
	{
		const std::scoped_lock holdLock(vrPostLoadCompositorHoldMutex);
		facts.compositorHoldActive =
			static_cast<VRPostLoadCompositorHoldState>(
				vrPostLoadCompositorHoldState.load(
					std::memory_order_relaxed)) !=
			VRPostLoadCompositorHoldState::Idle;
		facts.compositorHoldEpoch =
			vrPostLoadCompositorHoldEpoch.load(std::memory_order_relaxed);
		facts.compositorCycleDrainPending =
			vrPostLoadCompositorCycleDrainPending.load(
				std::memory_order_relaxed);
		facts.compositorAwaitingSyncEpoch =
			vrPostLoadCompositorHoldAwaitingSyncEpoch.load(
				std::memory_order_relaxed);
	}

	const auto nativeRestore = GetVRLowPeakNativeRestoreProgress();
	facts.nativeRestoreOwnerEpoch = nativeRestore.ownerEpoch;
	facts.nativeRestoreActive =
		nativeRestore.ownerEpoch != 0 &&
		nativeRestore.phase != VRVendorRelatchPolicy::NativeRestorePhase::Idle;
	facts.nativeRestorePresentationGuardEpoch =
		vrNativeRestorePresentationGuardEpoch.load(std::memory_order_acquire);
	facts.intermediateRetirementPending =
		controller.retirement.pendingSets != 0 ||
		controller.retirement.nextCleanupFrame != 0 ||
		controller.retirement.fencePending ||
		controller.retirement.capacityBlocked;
	facts.engineTargetRetirementPending =
		controller.engineTargetRetirement.pending ||
		controller.engineTargetRetirement.pendingGenerations != 0 ||
		controller.engineTargetRetirement.fencePending ||
		controller.engineTargetRetirement.capacityBlocked;
	facts.memoryTrimPending =
		vrRenderScaleMemoryTrimPending.load(std::memory_order_acquire);
	facts.memoryTrimOwnerEpoch = controller.memoryTrim.ownerEpoch;
	facts.dlssResetPending =
		pendingDLSSReset.load(std::memory_order_acquire);
	facts.dlssResetGeneration =
		pendingDLSSResetGeneration.load(std::memory_order_acquire);
	facts.fsrResetPending =
		pendingFSRReset.load(std::memory_order_acquire);
	facts.fsrResetGeneration =
		pendingFSRResetGeneration.load(std::memory_order_acquire);

	const auto lifecycleActive = [](VRVendorRuntimeLifecyclePhase a_phase) {
		return a_phase == VRVendorRuntimeLifecyclePhase::Dirty ||
		       a_phase == VRVendorRuntimeLifecyclePhase::WaitingForDrain ||
		       a_phase == VRVendorRuntimeLifecyclePhase::Destroying ||
		       a_phase == VRVendorRuntimeLifecyclePhase::Creating;
	};
	facts.dlssLifecycleActive = lifecycleActive(controller.dlssLifecycle.phase);
	facts.fsrLifecycleActive = lifecycleActive(controller.fsrLifecycle.phase);
	facts.resourceTrackingSyncPending =
		vrRenderScaleResourceTrackingSyncPending.load(
			std::memory_order_acquire);
	facts.fpsStabilizerSyncFrame =
		pendingVRFpsStabilizerSyncFrame.load(std::memory_order_acquire);
	facts.stableRuntimeProfileHint =
		vrRenderScaleStableRuntimeProfileAuthoritative.load(
			std::memory_order_acquire);
	facts.dlssViewportPreparationPending =
		submitStageDLSSViewportPreparationPending.load(
			std::memory_order_acquire);
	const auto finalController = GetVRRenderScaleTransitionSnapshot();

	return {
		.facts = facts,
		.resolution = VRRenderScaleAuthorityPolicy::Resolve(facts),
		.controllerRevision = controller.revision,
		.controllerRevisionStable =
			controller.revision == finalController.revision,
	};
}

Upscaling::VRRenderScalePreparationTelemetrySnapshot
Upscaling::GetVRRenderScalePreparationTelemetrySnapshot() const
{
	std::scoped_lock lock(vrRenderScalePreparationTelemetryMutex);
	auto snapshot = vrRenderScalePreparationTelemetry;
	snapshot.active = vrRenderScaleStressSessionActive.load(
		std::memory_order_acquire);
	return snapshot;
}

VRRenderScaleRetryTelemetry::Context Upscaling::CaptureVRRenderScaleRetryContext() const
{
	if (!vrRenderScaleStressSessionActive.load(std::memory_order_acquire))
		return {};
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const auto& profile = controller.applying.valid && controller.applying.transitionEpoch == controller.targetEpoch ?
	                          controller.applying :
	                      controller.requested.valid ? controller.requested :
	                                                   controller.applied;
	std::scoped_lock lock(vrRenderScaleStressSessionMutex);
	if (!vrRenderScaleStressSession.active)
		return {};
	return { vrRenderScaleStressSession.sessionID, profile.requestID,
		profile.transitionEpoch, static_cast<uint32_t>(profile.method), profile.qualityMode, profile.dlssPreset };
}

void Upscaling::AppendVRRenderScaleRetryEventLocked(VRRenderScaleRetryTelemetry::Event a_event)
{
	auto& telemetry = vrRenderScaleRetryTelemetry;
	if (!telemetry.active || a_event.context.sessionID != telemetry.sessionID ||
		a_event.context.requestID == 0 || a_event.context.transitionEpoch == 0)
		return;
	a_event.sequence = telemetry.nextSequence++;
	if (a_event.qpc == 0)
		a_event.qpc = QueryVRRenderScalePresentationQpc();
	if (a_event.frame == 0)
		a_event.frame = CurrentVRRenderScaleTelemetryFrame();
	telemetry.events[telemetry.nextIndex] = a_event;
	telemetry.nextIndex = (telemetry.nextIndex + 1u) % VRRenderScaleRetryTelemetry::kCapacity;
	if (telemetry.count < VRRenderScaleRetryTelemetry::kCapacity)
		++telemetry.count;
	else
		++telemetry.overwrittenEvents;
}

void Upscaling::RecordVRRenderScaleRetryEvent(VRRenderScaleRetryTelemetry::Event a_event)
{
	if (!vrRenderScaleStressSessionActive.load(std::memory_order_acquire))
		return;
	if (a_event.context.sessionID == 0)
		a_event.context = CaptureVRRenderScaleRetryContext();
	std::scoped_lock lock(vrRenderScaleRetryTelemetryMutex);
	AppendVRRenderScaleRetryEventLocked(a_event);
}

void Upscaling::CloseVRRenderScaleViewportWaitLocked(
	VRRenderScaleRetryTelemetry::ViewportState& a_viewport, const char* a_reason)
{
	if (!a_viewport.pending)
		return;
	auto end = a_viewport.begin;
	end.type = VRRenderScaleRetryTelemetry::EventType::ViewportWaitEnd;
	end.reason = a_reason;
	end.beginSequence = a_viewport.begin.sequence;
	end.beginQpc = a_viewport.begin.qpc;
	end.beginFrame = a_viewport.begin.frame;
	end.qpc = 0;
	end.frame = 0;
	end.pendingObservations = a_viewport.pendingObservations;
	AppendVRRenderScaleRetryEventLocked(end);
	a_viewport.pending = false;
}

void Upscaling::CloseVRRenderScaleViewportWaitsLocked(const char* a_reason)
{
	for (auto& viewport : vrRenderScaleRetryTelemetry.viewports)
		CloseVRRenderScaleViewportWaitLocked(viewport, a_reason);
}

void Upscaling::RecordVRRenderScaleViewportPreparation(
	const VRRenderScaleRetryTelemetry::ViewportObservation& a_observation,
	Streamline::DLSSViewportPreparationResult a_result, uint32_t a_generation)
{
	using namespace VRRenderScaleRetryTelemetry;
	if (!vrRenderScaleStressSessionActive.load(std::memory_order_acquire) || a_observation.role >= kViewportRoles)
		return;
	std::scoped_lock lock(vrRenderScaleRetryTelemetryMutex);
	auto& telemetry = vrRenderScaleRetryTelemetry;
	if (!telemetry.active || telemetry.guardContext.sessionID != telemetry.sessionID ||
		telemetry.guardContext.requestID == 0 || telemetry.guardContext.transitionEpoch == 0)
		return;
	auto& viewport = telemetry.viewports[a_observation.role];
	const bool pending = a_result == Streamline::DLSSViewportPreparationResult::Pending;
	const bool failed = a_result == Streamline::DLSSViewportPreparationResult::Failed;
	if (viewport.observed && viewport.generation != a_generation) {
		CloseVRRenderScaleViewportWaitLocked(viewport, "viewport_generation_changed");
		viewport = {};
	}
	if (viewport.pending && pending) {
		if (viewport.pendingObservations != UINT32_MAX)
			++viewport.pendingObservations;
		return;
	}
	if (viewport.observed && !viewport.pending && !pending && viewport.failed == failed)
		return;
	Event event{};
	event.context = telemetry.guardContext;
	event.generation = a_generation;
	event.viewportObserved = true;
	event.viewport = a_observation;
	event.reason = a_observation.reason;
	event.qpc = QueryVRRenderScalePresentationQpc();
	event.frame = CurrentVRRenderScaleTelemetryFrame();
	if (viewport.pending) {
		event.type = EventType::ViewportWaitEnd;
		event.reason = a_result == Streamline::DLSSViewportPreparationResult::Ready ?
		                   "viewport_preparation_ready" :
		                   "viewport_preparation_failed";
		event.beginSequence = viewport.begin.sequence;
		event.beginQpc = viewport.begin.qpc;
		event.beginFrame = viewport.begin.frame;
		event.pendingObservations = viewport.pendingObservations;
	} else {
		event.type = pending                                                      ? EventType::ViewportWaitBegin :
		             a_result == Streamline::DLSSViewportPreparationResult::Ready ? EventType::ViewportReady :
		                                                                            EventType::Failure;
		event.pendingObservations = pending ? 1u : 0u;
	}
	event.sequence = telemetry.nextSequence;
	AppendVRRenderScaleRetryEventLocked(event);
	viewport.observed = true;
	viewport.pending = pending;
	viewport.failed = failed;
	viewport.generation = a_generation;
	if (pending) {
		viewport.begin = event;
		viewport.pendingObservations = 1;
	}
}

void Upscaling::RecordVRRenderScaleResumeEvent(VRRenderScaleRetryTelemetry::EventType a_type,
	const char* a_reason, uint32_t a_requiredStableCycles, bool a_doorHandoff)
{
	using namespace VRRenderScaleRetryTelemetry;
	if (!vrRenderScaleStressSessionActive.load(std::memory_order_acquire))
		return;
	const auto context = a_type == EventType::GuardArmed ? CaptureVRRenderScaleRetryContext() : Context{};
	std::scoped_lock lock(vrRenderScaleRetryTelemetryMutex);
	auto& telemetry = vrRenderScaleRetryTelemetry;
	if (a_type == EventType::GuardArmed) {
		if (!telemetry.active || context.sessionID != telemetry.sessionID)
			return;
		CloseVRRenderScaleViewportWaitsLocked("guard_rearmed");
		telemetry.viewports = {};
		telemetry.guardContext = context;
		telemetry.settleGuardObserved = false;
	}
	if (a_type == EventType::SettleGuardSatisfied) {
		if (telemetry.settleGuardObserved)
			return;
		telemetry.settleGuardObserved = true;
	}
	Event event{};
	event.context = telemetry.guardContext;
	event.type = a_type;
	event.reason = a_reason;
	event.guardStartFrame = submitStageVendorResumeFrame.load(std::memory_order_acquire);
	event.minimumSettleFrames = kVRUpscalingTransitionApplyDelayFrames;
	event.stableCycles = submitStageVendorResumeStableFrames.load(std::memory_order_acquire);
	event.requiredStableCycles = a_requiredStableCycles;
	event.proofDrivenRelease = submitStageVendorResumeProofDrivenRelease.load(std::memory_order_acquire);
	if (a_type == EventType::ProofRevoked)
		event.proofDrivenRelease = false;
	event.settleGuardRequired = !event.proofDrivenRelease && !a_doorHandoff;
	AppendVRRenderScaleRetryEventLocked(event);
	if (a_type == EventType::GuardCleared) {
		CloseVRRenderScaleViewportWaitsLocked("guard_cleared");
		telemetry.guardContext = {};
	}
}

json Upscaling::BuildVRRenderScaleRetryTelemetry() const
{
	using namespace VRRenderScaleRetryTelemetry;
	auto snapshot = std::make_unique<VRRenderScaleRetryTelemetry::State>();
	{
		std::scoped_lock lock(vrRenderScaleRetryTelemetryMutex);
		*snapshot = vrRenderScaleRetryTelemetry;
	}
	json events = json::array();
	const auto milliseconds = [&](uint64_t ticks) -> json {
		return snapshot->qpcFrequency != 0 ? json(1000.0 * static_cast<double>(ticks) / snapshot->qpcFrequency) : json(nullptr);
	};
	for (uint32_t i = 0; i < snapshot->count; ++i) {
		const auto& event = snapshot->events[(snapshot->nextIndex + kCapacity - snapshot->count + i) % kCapacity];
		const bool intervalValid = event.beginQpc != 0 && event.qpc >= event.beginQpc;
		json row = {
			{ "sequence", event.sequence }, { "sessionId", event.context.sessionID },
			{ "requestId", event.context.requestID }, { "transitionEpoch", event.context.transitionEpoch },
			{ "method", magic_enum::enum_name(static_cast<UpscaleMethod>(event.context.method)) },
			{ "qualityMode", event.context.qualityMode }, { "dlssPreset", event.context.dlssPreset },
			{ "event", magic_enum::enum_name(event.type) }, { "reason", event.reason },
			{ "sourceFile", std::filesystem::path(event.sourceFile).filename().string() }, { "sourceLine", event.sourceLine },
			{ "retryKind", magic_enum::enum_name(static_cast<VRRenderScaleRetryKind>(event.retryKind)) },
			{ "timestampQpc", event.qpc }, { "frame", event.frame }, { "generation", event.generation },
			{ "beginSequence", event.beginSequence }, { "beginQpc", event.beginQpc }, { "beginFrame", event.beginFrame },
			{ "observedWaitMs", intervalValid ? milliseconds(event.qpc - event.beginQpc) : json(nullptr) },
			{ "pendingObservations", event.pendingObservations },
			{ "guardStartFrame", event.guardStartFrame }, { "minimumSettleFrames", event.minimumSettleFrames },
			{ "stableCycles", event.stableCycles }, { "requiredStableCycles", event.requiredStableCycles },
			{ "proofDrivenRelease", event.proofDrivenRelease }, { "settleGuardRequired", event.settleGuardRequired },
			{ "guardDeadlineFrame", event.guardStartFrame != 0 && event.settleGuardRequired ?
										json(static_cast<uint64_t>(event.guardStartFrame) + event.minimumSettleFrames) :
										json(nullptr) }
		};
		if (event.viewportObserved) {
			const auto& viewport = event.viewport;
			row["viewport"] = {
				{ "role", magic_enum::enum_name(static_cast<Streamline::DLSSViewportRole>(viewport.role)) },
				{ "slot", viewport.slot == kNoSlot ? json(nullptr) : json(viewport.slot) },
				{ "cacheHit", viewport.cacheHit }, { "victimValid", viewport.victimValid },
				{ "victimQuality", viewport.victimValid ? json(viewport.victimQuality) : json(nullptr) },
				{ "victimPreset", viewport.victimValid ? json(viewport.victimPreset) : json(nullptr) },
				{ "victimLastUse", viewport.victimLastUse }, { "fenceAlreadyPending", viewport.fenceAlreadyPending },
				{ "fenceResult", magic_enum::enum_name(viewport.fenceResult) }, { "reason", viewport.reason }
			};
		}
		const auto opaqueIdentity = [](uint64_t a_value) -> json {
			return a_value ? json(std::to_string(a_value)) : json(nullptr);
		};
		if (event.ownedRelease.observed) {
			const auto& proof = event.ownedRelease;
			row["ownedRelease"] = {
				{ "schemaVersion", 1 }, { "sourceGeneration", proof.sourceGeneration },
				{ "requiredProviders", proof.requiredProviders },
				{ "fsrRevision", opaqueIdentity(proof.fsrRevision) }, { "dlssRevision", opaqueIdentity(proof.dlssRevision) },
				{ "targetFSRRevision", opaqueIdentity(proof.targetFSRRevision) }, { "targetDLSSRevision", opaqueIdentity(proof.targetDLSSRevision) },
				{ "fsrTicketSerial", opaqueIdentity(proof.fsrTicketSerial) }, { "dlssTicketSerial", opaqueIdentity(proof.dlssTicketSerial) },
				{ "certificateSerial", opaqueIdentity(proof.certificateSerial) },
				{ "targetQueueIdentity", opaqueIdentity(proof.targetQueueIdentity) },
				{ "targetFenceIdentity", opaqueIdentity(proof.targetFenceIdentity) },
				{ "deviceIdentity", opaqueIdentity(proof.deviceIdentity) }, { "contextIdentity", opaqueIdentity(proof.contextIdentity) },
				{ "queueIdentity", opaqueIdentity(proof.queueIdentity) },
				{ "requestQueuedQpc", proof.requestQueuedQpc ? json(proof.requestQueuedQpc) : json(nullptr) },
				{ "blockingCleanupReadyQpc", proof.blockingCleanupReadyQpc ? json(proof.blockingCleanupReadyQpc) : json(nullptr) },
				{ "requiredObligations", proof.requiredObligations }, { "satisfiedObligations", proof.satisfiedObligations },
				{ "oldProofConsumed", proof.oldProofConsumed }, { "targetPublished", proof.targetPublished },
				{ "providerPrepared", proof.providerPrepared }, { "eligible", proof.eligible },
				{ "eligibilityScope", proof.presentationEligibility ? "presentation" : "guard_exemption" }
			};
		}
		json fences = json::array();
		for (const auto& fence : event.drainFences) {
			if (!fence.observed)
				continue;
			fences.push_back({ { "role", magic_enum::enum_name(fence.role) }, { "result", magic_enum::enum_name(fence.result) },
				{ "issueQpc", fence.issueQpc ? json(fence.issueQpc) : json(nullptr) },
				{ "readyQpc", fence.readyQpc ? json(fence.readyQpc) : json(nullptr) },
				{ "deviceIdentity", opaqueIdentity(fence.deviceIdentity) }, { "contextIdentity", opaqueIdentity(fence.contextIdentity) },
				{ "queueIdentity", opaqueIdentity(fence.queueIdentity) }, { "fenceIdentity", opaqueIdentity(fence.fenceIdentity) },
				{ "fenceValue", opaqueIdentity(fence.fenceValue) } });
		}
		if (event.ownedRelease.observed || !fences.empty())
			row["drainFences"] = std::move(fences);
		events.push_back(std::move(row));
	}
	return { { "schemaVersion", 1 }, { "devBenchOnly", true }, { "active", snapshot->active },
		{ "sessionId", snapshot->sessionID }, { "qpcFrequency", snapshot->qpcFrequency },
		{ "capacity", kCapacity }, { "retainedEvents", snapshot->count },
		{ "overwrittenEvents", snapshot->overwrittenEvents }, { "coalescedEvents", 0 }, { "events", std::move(events) } };
}

Upscaling::VRRenderScalePreparationAdmissionSnapshot
Upscaling::GetVRRenderScalePreparationAdmissionSnapshot(
	uint64_t a_requestID,
	uint64_t a_transitionEpoch) const
{
	VRRenderScalePreparationAdmissionSnapshot snapshot{};
	if (a_requestID == 0 || a_transitionEpoch == 0)
		return snapshot;

	std::scoped_lock lock(vrRenderScalePreparationTelemetryMutex);
	for (const auto& event : vrRenderScalePreparationTelemetry.events) {
		if (event.sequence == 0 ||
			event.sessionID != vrRenderScalePreparationTelemetry.sessionID ||
			event.requestID != a_requestID ||
			event.transitionEpoch != a_transitionEpoch ||
			(event.type != VRRenderScalePreparationEventType::AdmissionCheck &&
				event.type != VRRenderScalePreparationEventType::EarlyExit) ||
			event.sequence <= snapshot.sequence) {
			continue;
		}
		snapshot = {
			.observed = true,
			.sequence = event.sequence,
			.requestID = event.requestID,
			.transitionEpoch = event.transitionEpoch,
			.frame = event.lastFrame,
			.outcome = event.outcome,
			.reasonMask = event.reasonMask,
		};
	}
	return snapshot;
}

void Upscaling::RecordVRRenderScalePreparationEvent(
	VRRenderScalePreparationEvent a_event)
{
	if (!vrRenderScaleStressSessionActive.load(std::memory_order_acquire))
		return;

	uint64_t sessionID = 0;
	{
		std::scoped_lock sessionLock(vrRenderScaleStressSessionMutex);
		if (!vrRenderScaleStressSession.active ||
			vrRenderScaleStressSession.sessionID == 0) {
			return;
		}
		sessionID = vrRenderScaleStressSession.sessionID;
	}
	if (a_event.sessionID != 0 && a_event.sessionID != sessionID)
		return;

	std::scoped_lock telemetryLock(
		vrRenderScalePreparationTelemetryMutex);
	auto& telemetry = vrRenderScalePreparationTelemetry;
	if (telemetry.sessionID != sessionID) {
		telemetry = {};
		telemetry.active = true;
		telemetry.sessionID = sessionID;
		telemetry.qpcFrequency =
			GetVRRenderScalePresentationQpcFrequency();
	}
	a_event.sessionID = sessionID;

	VRRenderScalePreparationEvent* repeated = nullptr;
	for (auto& existing : telemetry.events) {
		if (existing.sequence != 0 &&
			existing.sessionID == sessionID &&
			existing.requestID == a_event.requestID &&
			existing.transitionEpoch == a_event.transitionEpoch &&
			existing.optionsGeneration == a_event.optionsGeneration &&
			existing.shaderDefinesGeneration ==
				a_event.shaderDefinesGeneration &&
			existing.deviceIdentity == a_event.deviceIdentity &&
			existing.method == a_event.method &&
			existing.qualityMode == a_event.qualityMode &&
			existing.dlssPreset == a_event.dlssPreset &&
			existing.renderEyeWidth == a_event.renderEyeWidth &&
			existing.renderEyeHeight == a_event.renderEyeHeight &&
			existing.displayEyeWidth == a_event.displayEyeWidth &&
			existing.displayEyeHeight == a_event.displayEyeHeight &&
			existing.fsr4RuntimeEnabled == a_event.fsr4RuntimeEnabled &&
			existing.type == a_event.type &&
			existing.outcome == a_event.outcome &&
			existing.reasonMask == a_event.reasonMask &&
			(!repeated || existing.sequence > repeated->sequence)) {
			repeated = std::addressof(existing);
		}
	}
	if (repeated) {
		repeated->lastFrame = a_event.lastFrame;
		if (repeated->type ==
			VRRenderScalePreparationEventType::ShaderCacheBusyWait) {
			repeated->endQpc = a_event.endQpc;
			repeated->durationQpcTicks = VRRenderScaleQpcElapsed(
				repeated->beginQpc,
				repeated->endQpc);
		} else {
			repeated->beginQpc = a_event.beginQpc;
			repeated->endQpc = a_event.endQpc;
			repeated->durationQpcTicks = a_event.durationQpcTicks;
			repeated->bytecodeCompilationQpcTicks =
				a_event.bytecodeCompilationQpcTicks;
			repeated->d3dObjectCreationQpcTicks =
				a_event.d3dObjectCreationQpcTicks;
		}
		if (repeated->occurrences !=
			std::numeric_limits<uint32_t>::max()) {
			++repeated->occurrences;
		}
		if (telemetry.coalescedEvents !=
			std::numeric_limits<uint32_t>::max()) {
			++telemetry.coalescedEvents;
		}
		return;
	}

	a_event.sequence = telemetry.nextSequence++;
	if (telemetry.nextSequence == 0)
		telemetry.nextSequence = std::numeric_limits<uint64_t>::max();
	telemetry.events[telemetry.nextIndex] = a_event;
	telemetry.nextIndex = static_cast<uint32_t>(
		(telemetry.nextIndex + 1) % telemetry.events.size());
	if (telemetry.count < telemetry.events.size()) {
		++telemetry.count;
	} else if (telemetry.overwrittenEvents !=
			   std::numeric_limits<uint32_t>::max()) {
		++telemetry.overwrittenEvents;
	}
}

void Upscaling::RecordVRRenderScalePreparationRequestQueued(
	const VRRenderScaleDesiredProfile& a_request)
{
	const auto key = BuildVRRenderScalePreparationKey(*this, a_request);
	const uint64_t qpc = QueryVRRenderScalePresentationQpc();
	RecordVRRenderScalePreparationEvent(
		BuildVRRenderScalePreparationEvent(
			key,
			VRRenderScalePreparationEventType::RequestQueued,
			VRRenderScalePreparationOutcome::Observed,
			0,
			qpc,
			qpc));
}

void Upscaling::RecordVRRenderScalePreparationCreatorEntered(
	uint64_t a_transitionEpoch)
{
	if (a_transitionEpoch == 0 ||
		!vrRenderScaleStressSessionActive.load(std::memory_order_acquire)) {
		return;
	}

	VRRenderScalePreparationEvent prepared{};
	bool found = false;
	{
		std::scoped_lock telemetryLock(
			vrRenderScalePreparationTelemetryMutex);
		for (const auto& event : vrRenderScalePreparationTelemetry.events) {
			if (event.sessionID ==
					vrRenderScalePreparationTelemetry.sessionID &&
				event.transitionEpoch == a_transitionEpoch &&
				event.type ==
					VRRenderScalePreparationEventType::TotalPreparation &&
				event.outcome ==
					VRRenderScalePreparationOutcome::Ready &&
				(!found || event.sequence > prepared.sequence)) {
				prepared = event;
				found = true;
			}
		}
	}
	if (!found)
		return;

	const uint64_t creatorQpc = QueryVRRenderScalePresentationQpc();
	prepared.sequence = 0;
	prepared.type = VRRenderScalePreparationEventType::PreparedToCreator;
	prepared.outcome = VRRenderScalePreparationOutcome::Observed;
	prepared.reasonMask = 0;
	prepared.beginQpc = prepared.endQpc;
	prepared.endQpc = creatorQpc;
	prepared.durationQpcTicks = VRRenderScaleQpcElapsed(
		prepared.beginQpc,
		creatorQpc);
	prepared.bytecodeCompilationQpcTicks = 0;
	prepared.d3dObjectCreationQpcTicks = 0;
	prepared.frame = globals::state ? globals::state->frameCount : 0u;
	prepared.lastFrame = prepared.frame;
	prepared.occurrences = 1;
	RecordVRRenderScalePreparationEvent(prepared);
}
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::StartVRRenderScaleStressSession()
{
	SampleVRRenderScaleMemory(true, "stress capture start");
	uint64_t sessionID = nextVRRenderScaleStressSessionID.fetch_add(1, std::memory_order_acq_rel);
	if (sessionID == 0)
		sessionID = nextVRRenderScaleStressSessionID.fetch_add(1, std::memory_order_acq_rel);
	const uint32_t frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	const uint64_t presentationQpcFrequency =
		GetVRRenderScalePresentationQpcFrequency();
	{
		std::scoped_lock lock(
			vrRenderScaleTransitionControllerMutex,
			vrRenderScaleStressSessionMutex);
		const uint64_t presentationQpc = QueryVRRenderScalePresentationQpc();
		vrRenderScaleStressSessionActive.store(false, std::memory_order_release);
		VRPresentationStretchTelemetryPolicy::Reset(
			vrRenderScalePresentationStretchSessionTelemetry);
		vrRenderScalePresentationStretchSessionTelemetry.captureEpisodeTrace = true;
		vrRenderScalePresentationStretchSessionTelemetry.completedEpisodeTrace.reserve(
			VRPresentationStretchTelemetryPolicy::kMaximumEpisodeTraceEntries);

		auto& presentation =
			vrRenderScaleTransitionController.presentation;
		PublishVRRenderScalePresentationStretchTelemetry(
			presentation,
			VRPresentationStretchTelemetryPolicy::Inspect(
				vrRenderScalePresentationStretchLifetimeTelemetry,
				presentationQpc),
			presentationQpcFrequency);
		vrRenderScaleStressSession = {};
		vrRenderScaleStressSession.active = true;
		vrRenderScaleStressSession.sessionID = sessionID;
		vrRenderScaleStressSession.startFrame = frame;
		vrRenderScaleStressSession.baselineVendorEvaluatedEyeObservations = presentation.vendorEvaluatedEyeObservations;
		vrRenderScaleStressSession.baselineValidatedPresentationHoldEyeObservations =
			presentation.validatedPresentationHoldEyeObservations;
		vrRenderScaleStressSession.baselinePresentationStretchEyeObservations = presentation.presentationStretchEyeObservations;
		vrRenderScaleStressSession.baselineVendorFailureStretchEyeObservations = presentation.vendorFailureStretchEyeObservations;
		vrRenderScaleStressSession.baselineBoundsMismatchOriginalFallbackEyeObservations = presentation.boundsMismatchOriginalFallbackEyeObservations;
		vrRenderScaleStressSession.baselinePresentationStretchEpisodes =
			presentation.presentationStretchEpisodes;
		vrRenderScaleStressSession.baselinePresentationStretchCompletedEpisodes =
			presentation.presentationStretchCompletedEpisodes;
		vrRenderScaleStressSession.baselinePresentationStretchTimedCompletedEpisodes =
			presentation.presentationStretchTimedCompletedEpisodes;
		vrRenderScaleStressSession.baselinePresentationStretchCompletedFrames =
			presentation.presentationStretchCompletedFrames;
		vrRenderScaleStressSession.baselinePresentationStretchCompletedQpcTicks =
			presentation.presentationStretchCompletedQpcTicks;
		vrRenderScaleStressSession.baselineMaximumPresentationStretchFrames =
			presentation.maximumPresentationStretchFrames;
		vrRenderScaleStressSession.baselineMaximumPresentationStretchQpcTicks =
			presentation.maximumPresentationStretchQpcTicks;
		PublishVRRenderScalePresentationStretchTelemetry(
			vrRenderScaleStressSession,
			VRPresentationStretchTelemetryPolicy::Inspect(
				vrRenderScalePresentationStretchSessionTelemetry,
				presentationQpc),
			presentationQpcFrequency);

		presentation.maximumConsecutivePresentationStretchFrames = 0;
		presentation.consecutiveBothEyesVendorFrames = 0;
		for (auto& eye : presentation.eyes)
			eye.consecutiveFrames = 0;
		++vrRenderScaleTransitionController.revision;
	}
#	ifdef DEVBENCH_BRIDGE_ENABLED
	{
		std::scoped_lock telemetryLock(
			vrRenderScalePreparationTelemetryMutex);
		vrRenderScalePreparationTelemetry = {};
		vrRenderScalePreparationTelemetry.active = true;
		vrRenderScalePreparationTelemetry.sessionID = sessionID;
		vrRenderScalePreparationTelemetry.qpcFrequency =
			presentationQpcFrequency;
	}
	{
		std::scoped_lock telemetryLock(vrRenderScaleRetryTelemetryMutex);
		vrRenderScaleRetryTelemetry = {};
		vrRenderScaleRetryTelemetry.active = true;
		vrRenderScaleRetryTelemetry.sessionID = sessionID;
		vrRenderScaleRetryTelemetry.qpcFrequency = presentationQpcFrequency;
	}
#	endif
	vrRenderScaleStressSessionActive.store(true, std::memory_order_release);
	RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::SessionStarted);
	logger::debug("[VRRenderScale][Stress] Started deterministic CSX-menu capture session {} at frame {}.", sessionID, frame);
}

void Upscaling::StopVRRenderScaleStressSession()
{
	SampleVRRenderScaleMemory(true, "stress capture stop");
	RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType::SessionStopped);
	const uint64_t presentationQpcFrequency =
		GetVRRenderScalePresentationQpcFrequency();
	uint64_t sessionID = 0;
	uint32_t count = 0;
	uint32_t overwritten = 0;
	{
		std::scoped_lock lock(
			vrRenderScaleTransitionControllerMutex,
			vrRenderScaleStressSessionMutex);
		if (!vrRenderScaleStressSession.active)
			return;
		const uint64_t presentationQpc = QueryVRRenderScalePresentationQpc();
		vrRenderScaleStressSessionActive.store(false, std::memory_order_release);
		const auto stoppedTelemetry =
			VRPresentationStretchTelemetryPolicy::Stop(
				vrRenderScalePresentationStretchSessionTelemetry,
				presentationQpc);
		PublishVRRenderScalePresentationStretchTelemetry(
			vrRenderScaleStressSession,
			stoppedTelemetry.snapshot,
			presentationQpcFrequency);
		vrRenderScaleStressSession.presentationStretchEpisodeActiveAtStop =
			stoppedTelemetry.activeAtStop;
		vrRenderScaleStressSession.presentationStretchActiveFramesAtStop =
			stoppedTelemetry.activeFramesAtStop;
		vrRenderScaleStressSession.presentationStretchActiveQpcTicksAtStop =
			stoppedTelemetry.activeQpcTicksAtStop;
		vrRenderScaleStressSession.presentationStretchActiveQpcTimingAvailableAtStop =
			stoppedTelemetry.activeQpcTimingAvailableAtStop;
		vrRenderScaleStressSession.presentationStretchIncompleteStereoCycleAtStop =
			stoppedTelemetry.incompleteStereoCycleAtStop;
		vrRenderScaleStressSession.presentationStretchIncompleteStereoEyeMaskAtStop =
			stoppedTelemetry.incompleteStereoEyeMaskAtStop;
		vrRenderScaleStressSession.presentationStretchEpisodeTrace =
			vrRenderScalePresentationStretchSessionTelemetry.completedEpisodeTrace;
		vrRenderScaleStressSession.presentationStretchEpisodeTraceOverflow =
			vrRenderScalePresentationStretchSessionTelemetry.episodeTraceOverflow;
		PublishVRRenderScalePresentationStretchTelemetry(
			vrRenderScaleTransitionController.presentation,
			VRPresentationStretchTelemetryPolicy::Inspect(
				vrRenderScalePresentationStretchLifetimeTelemetry,
				presentationQpc),
			presentationQpcFrequency);
		++vrRenderScaleTransitionController.revision;
		vrRenderScaleStressSession.active = false;
		vrRenderScaleStressSession.endFrame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
		sessionID = vrRenderScaleStressSession.sessionID;
		count = vrRenderScaleStressSession.count;
		overwritten = vrRenderScaleStressSession.overwrittenEvents;
	}
#	ifdef DEVBENCH_BRIDGE_ENABLED
	{
		std::scoped_lock telemetryLock(vrRenderScaleRetryTelemetryMutex);
		CloseVRRenderScaleViewportWaitsLocked("capture_stopped");
		vrRenderScaleRetryTelemetry.active = false;
	}
#	endif
	logger::debug(
		"[VRRenderScale][Stress] Stopped capture session {} with {} retained event(s) and {} overwritten event(s).",
		sessionID,
		count,
		overwritten);
	WriteVRRenderScaleIterationRecord();
}

void Upscaling::ResetVRRenderScaleStressSession()
{
	{
		std::scoped_lock lock(
			vrRenderScaleTransitionControllerMutex,
			vrRenderScaleStressSessionMutex);
		vrRenderScaleStressSessionActive.store(false, std::memory_order_release);
		VRPresentationStretchTelemetryPolicy::Reset(
			vrRenderScalePresentationStretchSessionTelemetry);
		vrRenderScaleStressSession = {};
	}
#	ifdef DEVBENCH_BRIDGE_ENABLED
	std::scoped_lock telemetryLock(
		vrRenderScalePreparationTelemetryMutex, vrRenderScaleRetryTelemetryMutex);
	vrRenderScalePreparationTelemetry = {};
	vrRenderScaleRetryTelemetry = {};
#	endif
}

json Upscaling::BuildVRRenderScaleIterationRecord() const
{
	constexpr uint32_t kSchemaVersion = 14u;
	constexpr uint32_t kMinimumRequests = 2u;
	constexpr uint32_t kMaximumRetriesPerTransition = 32u;
	constexpr uint32_t kMaximumStableLatencyFrames = 120u;
	constexpr uint32_t kMaximumPressureProtectedStableLatencyFrames = 3600u;
	constexpr uint64_t kMaximumSteadyStateMemoryGrowthBytes = 256ull * 1024ull * 1024ull;
	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const auto session = GetVRRenderScaleStressSessionSnapshot();
	const auto vendorWorkGate = GetVRVendorWorkGateSnapshot();
	const auto physicalMutation = GetVRRenderScalePhysicalMutationSnapshot();
	uint64_t livenessCueSuccessfulActivationCount = 0;
	uint64_t livenessCueLastActivationTickMs = 0;
	uint64_t livenessCueLastActivationHoldEpoch = 0;
	uint64_t livenessCueLastActivationCycleToken = 0;
	vr::EColorSpace livenessCueLastActivationColorSpace =
		vr::ColorSpace_Auto;
	livenessCueSuccessfulActivationCount =
		vrPostLoadRecoveryLivenessCueActivationCount.load(
			std::memory_order_acquire);
	livenessCueLastActivationTickMs =
		vrPostLoadRecoveryLivenessCueLastActivationTickMs.load(
			std::memory_order_acquire);
	livenessCueLastActivationHoldEpoch =
		vrPostLoadRecoveryLivenessCueLastActivationHoldEpoch.load(
			std::memory_order_acquire);
	livenessCueLastActivationCycleToken =
		vrPostLoadRecoveryLivenessCueLastActivationCycleToken.load(
			std::memory_order_acquire);
	livenessCueLastActivationColorSpace =
		static_cast<vr::EColorSpace>(
			vrPostLoadRecoveryLivenessCueLastActivationColorSpace.load(
				std::memory_order_acquire));
	const auto vendorWorkGateSourceNames = [](uint32_t a_mask) {
		json names = json::array();
		for (const auto source : VRVendorRelatchPolicy::kWorkGateSources) {
			if ((a_mask & VRVendorRelatchPolicy::ToMask(source)) != 0u)
				names.push_back(VRVendorRelatchPolicy::GetWorkGateSourceName(source));
		}
		return names;
	};

	json record;
	record["schema"] = "community-shaders.vr-render-scale.iteration";
	record["schemaVersion"] = kSchemaVersion;
	record["producer"] = BuildProvenance::GetProducer();
	record["producer"]["component"] = "Upscaling.VRRenderScale";
	record["producer"]["version"] = std::string{ Plugin::VERSION_LABEL };
	record["producer"]["implementationStep"] = 30;
	record["session"] = {
		{ "id", session.sessionID },
		{ "active", session.active },
		{ "startFrame", session.startFrame },
		{ "endFrame", session.endFrame },
		{ "retainedEvents", session.count },
		{ "overwrittenEvents", session.overwrittenEvents },
		{ "coalescedDuplicateCount", session.coalescedDuplicateCount }
	};
	record["vendorWorkGate"] = {
		{ "state", vendorWorkGate.state },
		{ "epoch", vendorWorkGate.stateEpoch },
		{ "activeMask", vendorWorkGate.activeMask },
		{ "effectiveLifecycleMask", vendorWorkGate.effectiveLifecycleMask },
		{ "gameEntryOwnerMask", vendorWorkGate.gameEntryOwnerMask },
		{ "sources", vendorWorkGateSourceNames(vendorWorkGate.activeMask) },
		{ "effectiveSources", vendorWorkGateSourceNames(vendorWorkGate.effectiveLifecycleMask) },
		{ "lifecycleGateRelevant", vendorWorkGate.lifecycleGateRelevant },
		{ "lifecycleMutationDeferred", vendorWorkGate.lifecycleMutationDeferred },
		{ "existingVendorDispatchReady", vendorWorkGate.existingVendorDispatchReady },
		{ "postLoadResetPending", vendorWorkGate.postLoadResetPending },
		{ "relatchQueued", vendorWorkGate.relatchQueued },
		{ "relatchInProgress", vendorWorkGate.relatchInProgress },
		{ "relatchFramePending", vendorWorkGate.relatchFramePending },
		{ "relatchPostLoadSettle", vendorWorkGate.relatchPostLoadSettle },
		{ "mainMenuActive", vendorWorkGate.mainMenuActive },
		{ "loadingPresentationActive", vendorWorkGate.loadingPresentationActive },
		{ "raceSexPresentationActive", vendorWorkGate.raceSexPresentationActive },
		{ "saveLoadProtectionActive", vendorWorkGate.saveLoadProtectionActive },
		{ "completedWorldFrame", vendorWorkGate.completedWorldFrame },
		{ "recoveryPending", vendorWorkGate.recoveryPending },
		{ "relatchPending", vendorWorkGate.relatchPending },
		{ "profileTransitionPending", vendorWorkGate.profileTransitionPending },
		{ "gameEntryReleaseReady", vendorWorkGate.gameEntryReleaseReady }
	};
	record["postMutationRecovery"] = {
		{ "physicalEpoch", physicalMutation.epoch },
		{ "serializationEpoch", physicalMutation.serializationEpoch },
		{ "chainSerial", physicalMutation.chainSerial },
		{ "startTickMs", physicalMutation.startTickMs },
		{ "progressPhase", GetVRRenderScalePostMutationProgressPhaseName(
							   physicalMutation.progressPhase) },
		{ "lastProgressTickMs", physicalMutation.lastProgressTickMs },
		{ "emergencyAttemptConsumed", physicalMutation.emergencyAttemptConsumed },
		{ "emergencyRecoveryRequested", physicalMutation.emergencyRecoveryRequested },
		{ "selectedTerminalDeadlineMs",
			physicalMutation.serializationEpoch != 0 ?
				GetVRRenderScalePostMutationTerminalDeadlineMilliseconds(
					physicalMutation.progressPhase) :
				0 },
		{ "debuggerAttached", ::IsDebuggerPresent() != FALSE },
		{ "deadlineValuesProvisional", true },
		{ "livenessCueCompiled",
			kVRPostLoadRecoveryLivenessCueCompiled },
		{ "livenessCueActive",
			vrPostLoadRecoveryLivenessCueActive.load(
				std::memory_order_acquire) },
		{ "livenessCueSuccessfulActivationCount",
			livenessCueSuccessfulActivationCount },
		{ "livenessCueLastActivationTickMs",
			livenessCueLastActivationTickMs },
		{ "livenessCueLastActivationHoldEpoch",
			livenessCueLastActivationHoldEpoch },
		{ "livenessCueLastActivationCycleToken",
			livenessCueLastActivationCycleToken },
		{ "livenessCueLastActivationColorSpace",
			std::string{ magic_enum::enum_name(
				livenessCueLastActivationColorSpace) } },
		{ "livenessCueDelayMs",
			kVRPostLoadRecoveryLivenessCueDelayMilliseconds },
		{ "livenessCuePeriodMs",
			kVRPostLoadRecoveryLivenessCuePeriodMilliseconds },
		{ "livenessCuePhaseDomain", "holdEpoch+compositorCycle" },
		{ "livenessCueColorEncoding", "OpenVR source color space plus D3D view" },
		{ "livenessCueValuesProvisional", true }
	};

	json events = json::array();
	uint32_t requestCount = 0;
	uint32_t stableCount = 0;
	uint32_t failureEventCount = 0;
	uint32_t outOfMemoryFailureEventCount = 0;
	uint32_t deviceLostFailureEventCount = 0;
	std::vector<uint64_t> requestEpochs;
	const uint32_t eventCapacity = static_cast<uint32_t>(session.events.size());
	const uint32_t firstEvent =
		(session.nextIndex + eventCapacity - session.count) % eventCapacity;
	for (uint32_t offset = 0; offset < session.count; ++offset) {
		const auto& event = session.events[(firstEvent + offset) % eventCapacity];
		if (event.type == VRRenderScaleStressEventType::Request) {
			++requestCount;
			if (event.transitionEpoch != 0 &&
				std::find(requestEpochs.begin(), requestEpochs.end(), event.transitionEpoch) == requestEpochs.end()) {
				requestEpochs.push_back(event.transitionEpoch);
			}
		}
		if (event.type == VRRenderScaleStressEventType::Stable)
			++stableCount;
		if (event.type == VRRenderScaleStressEventType::Failure) {
			++failureEventCount;
			if (event.failureKind == VRRenderScaleFailureKind::OutOfMemory)
				++outOfMemoryFailureEventCount;
			if (event.failureKind == VRRenderScaleFailureKind::DeviceLost)
				++deviceLostFailureEventCount;
		}
		events.push_back({ { "sequence", event.sequence },
			{ "frame", event.frame },
			{ "lastFrame", event.lastFrame },
			{ "occurrences", event.occurrences },
			{ "type", std::string{ magic_enum::enum_name(event.type) } },
			{ "requestID", event.requestID },
			{ "transitionEpoch", event.transitionEpoch },
			{ "origin", std::string{ magic_enum::enum_name(event.origin) } },
			{ "method", std::string{ magic_enum::enum_name(event.method) } },
			{ "active", event.active },
			{ "qualityMode", event.qualityMode },
			{ "dlssPreset", event.dlssPreset },
			{ "state", GetVRRenderScaleTransitionStateName(event.state) },
			{ "pressure", GetVRRenderScaleMemoryPressureName(event.pressure) },
			{ "retryKind", std::string{ magic_enum::enum_name(event.retryKind) } },
			{ "failureKind", std::string{ magic_enum::enum_name(event.failureKind) } },
			{ "usageBytes", event.usageBytes },
			{ "systemCommitBytes", event.systemCommitBytes },
			{ "processPrivateUsageBytes", event.processPrivateUsageBytes },
			{ "retries", event.retries },
			{ "failures", event.failures },
			{ "fidelityMismatches", event.fidelityMismatches },
			{ "vendorWorkGateState", event.vendorWorkGateState },
			{ "vendorWorkGateEpoch", event.vendorWorkGateEpoch },
			{ "vendorWorkGateMask", event.vendorWorkGateMask },
			{ "vendorWorkGateEffectiveMask", event.vendorWorkGateEffectiveMask },
			{ "vendorLifecycleGateRelevant", event.vendorLifecycleGateRelevant },
			{ "vendorLifecycleMutationDeferred", event.vendorLifecycleMutationDeferred },
			{ "existingVendorDispatchReady", event.existingVendorDispatchReady } });
	}
	record["events"] = std::move(events);
#	ifdef DEVBENCH_BRIDGE_ENABLED
	record["retryTelemetry"] = BuildVRRenderScaleRetryTelemetry();
#	endif

	json metrics = json::array();
	uint32_t maximumRetries = 0;
	uint32_t maximumFastPathLatencyFrames = 0;
	uint32_t maximumPressureProtectedLatencyFrames = 0;
	uint32_t completedMetricCount = 0;
	uint64_t totalFailures = 0;
	uint64_t outOfMemoryFailures = 0;
	uint64_t deviceLostFailures = 0;
	uint64_t fidelityMismatches = 0;
	uint64_t memoryTrimFailures = 0;
	uint64_t memoryPreRecreateDrainFailures = 0;
	struct ProfileMemoryTrend
	{
		VRRenderScaleResourceKey resources{};
		uint32_t samples = 0;
		uint64_t oldestPeakUsageBytes = 0;
		uint64_t previousPeakUsageBytes = 0;
		uint64_t latestPeakUsageBytes = 0;
		uint64_t oldestPeakSystemCommitBytes = 0;
		uint64_t previousPeakSystemCommitBytes = 0;
		uint64_t latestPeakSystemCommitBytes = 0;
		uint64_t oldestPeakProcessPrivateUsageBytes = 0;
		uint64_t previousPeakProcessPrivateUsageBytes = 0;
		uint64_t latestPeakProcessPrivateUsageBytes = 0;
	};
	std::vector<ProfileMemoryTrend> memoryTrends;
	const auto sameMemoryProfile = [](const VRRenderScaleResourceKey& a_lhs, const VRRenderScaleResourceKey& a_rhs) {
		return a_lhs.valid &&
		       a_rhs.valid &&
		       a_lhs.active == a_rhs.active &&
		       a_lhs.method == a_rhs.method &&
		       a_lhs.backend == a_rhs.backend &&
		       a_lhs.qualityMode == a_rhs.qualityMode &&
		       (a_lhs.method != UpscaleMethod::kDLSS || a_lhs.dlssPreset == a_rhs.dlssPreset) &&
		       a_lhs.displayEyeWidth == a_rhs.displayEyeWidth &&
		       a_lhs.displayEyeHeight == a_rhs.displayEyeHeight &&
		       a_lhs.renderEyeWidth == a_rhs.renderEyeWidth &&
		       a_lhs.renderEyeHeight == a_rhs.renderEyeHeight &&
		       a_lhs.contextCount == a_rhs.contextCount &&
		       a_lhs.foveatedVendorDispatch == a_rhs.foveatedVendorDispatch &&
		       a_lhs.peripheryTAA == a_rhs.peripheryTAA;
	};
	std::vector<uint64_t> metricEpochs;
	auto appendMetrics = [&](const VRRenderScaleTransitionMetrics& a_metrics) {
		if (!a_metrics.valid ||
			std::find(requestEpochs.begin(), requestEpochs.end(), a_metrics.transitionEpoch) == requestEpochs.end()) {
			return;
		}
		if (std::find(metricEpochs.begin(), metricEpochs.end(), a_metrics.transitionEpoch) == metricEpochs.end())
			metricEpochs.push_back(a_metrics.transitionEpoch);
		maximumRetries = std::max(maximumRetries, a_metrics.retries);
		if (a_metrics.completed) {
			++completedMetricCount;
			if (a_metrics.pressureDeferrals != 0) {
				maximumPressureProtectedLatencyFrames =
					std::max(maximumPressureProtectedLatencyFrames, a_metrics.totalFrames);
			} else {
				maximumFastPathLatencyFrames =
					std::max(maximumFastPathLatencyFrames, a_metrics.totalFrames);
			}
		}
		totalFailures += a_metrics.failures;
		outOfMemoryFailures += a_metrics.outOfMemoryFailures;
		deviceLostFailures += a_metrics.deviceLostFailures;
		fidelityMismatches += a_metrics.fidelityMismatches;
		memoryTrimFailures += a_metrics.memoryTrimFailures;
		memoryPreRecreateDrainFailures += a_metrics.memoryPreRecreateDrainFailures;
		if (a_metrics.completed &&
			!a_metrics.superseded &&
			a_metrics.peakUsageBytes != 0 &&
			a_metrics.resources.valid &&
			a_metrics.resources.active &&
			IsVendorUpscalingMethod(a_metrics.resources.method)) {
			auto trendIt = std::find_if(memoryTrends.begin(), memoryTrends.end(), [&](const ProfileMemoryTrend& a_trend) {
				return sameMemoryProfile(a_trend.resources, a_metrics.resources);
			});
			if (trendIt == memoryTrends.end()) {
				memoryTrends.emplace_back();
				memoryTrends.back().resources = a_metrics.resources;
				trendIt = memoryTrends.end() - 1;
			}
			trendIt->oldestPeakUsageBytes = trendIt->previousPeakUsageBytes;
			trendIt->previousPeakUsageBytes = trendIt->latestPeakUsageBytes;
			trendIt->latestPeakUsageBytes = a_metrics.peakUsageBytes;
			trendIt->oldestPeakSystemCommitBytes = trendIt->previousPeakSystemCommitBytes;
			trendIt->previousPeakSystemCommitBytes = trendIt->latestPeakSystemCommitBytes;
			trendIt->latestPeakSystemCommitBytes = a_metrics.peakSystemCommitBytes;
			trendIt->oldestPeakProcessPrivateUsageBytes = trendIt->previousPeakProcessPrivateUsageBytes;
			trendIt->previousPeakProcessPrivateUsageBytes = trendIt->latestPeakProcessPrivateUsageBytes;
			trendIt->latestPeakProcessPrivateUsageBytes = a_metrics.peakProcessPrivateUsageBytes;
			++trendIt->samples;
		}
		metrics.push_back({ { "transitionEpoch", a_metrics.transitionEpoch },
			{ "requestID", a_metrics.requestID },
			{ "contractGeneration", a_metrics.contractGeneration },
			{ "origin", std::string{ magic_enum::enum_name(a_metrics.origin) } },
			{ "method", std::string{ magic_enum::enum_name(a_metrics.method) } },
			{ "backend", std::string{ magic_enum::enum_name(a_metrics.resources.backend) } },
			{ "qualityMode", a_metrics.resources.qualityMode },
			{ "dlssPreset", a_metrics.resources.dlssPreset },
			{ "renderEyeWidth", a_metrics.resources.renderEyeWidth },
			{ "renderEyeHeight", a_metrics.resources.renderEyeHeight },
			{ "displayEyeWidth", a_metrics.resources.displayEyeWidth },
			{ "displayEyeHeight", a_metrics.resources.displayEyeHeight },
			{ "completed", a_metrics.completed },
			{ "superseded", a_metrics.superseded },
			{ "requestedFrame", a_metrics.requestedFrame },
			{ "preparingFrame", a_metrics.preparingFrame },
			{ "applyingFrame", a_metrics.applyingFrame },
			{ "appliedFrame", a_metrics.appliedFrame },
			{ "stableFrame", a_metrics.stableFrame },
			{ "totalFrames", a_metrics.totalFrames },
			{ "retries", a_metrics.retries },
			{ "pressureDeferrals", a_metrics.pressureDeferrals },
			{ "retirementDeferrals", a_metrics.retirementDeferrals },
			{ "backendDeferrals", a_metrics.backendDeferrals },
			{ "readinessDeferrals", a_metrics.readinessDeferrals },
			{ "failures", a_metrics.failures },
			{ "outOfMemoryFailures", a_metrics.outOfMemoryFailures },
			{ "deviceLostFailures", a_metrics.deviceLostFailures },
			{ "lastFailure", std::string{ magic_enum::enum_name(a_metrics.lastFailure) } },
			{ "fidelityMismatches", a_metrics.fidelityMismatches },
			{ "peakPressure", GetVRRenderScaleMemoryPressureName(a_metrics.peakPressure) },
			{ "peakUsageBytes", a_metrics.peakUsageBytes },
			{ "peakSystemCommitBytes", a_metrics.peakSystemCommitBytes },
			{ "peakProcessPrivateUsageBytes", a_metrics.peakProcessPrivateUsageBytes },
			{ "peakRetiredSets", a_metrics.peakRetiredSets },
			{ "memoryTrimCount", a_metrics.memoryTrimCount },
			{ "memoryTrimFailures", a_metrics.memoryTrimFailures },
			{ "memoryPreRecreateDrainCount", a_metrics.memoryPreRecreateDrainCount },
			{ "memoryPreRecreateDrainFailures", a_metrics.memoryPreRecreateDrainFailures } });
	};
	const uint32_t metricCapacity = static_cast<uint32_t>(controller.metrics.recent.size());
	const uint32_t firstMetric =
		(controller.metrics.nextIndex + metricCapacity - controller.metrics.count) % metricCapacity;
	for (uint32_t offset = 0; offset < controller.metrics.count; ++offset)
		appendMetrics(controller.metrics.recent[(firstMetric + offset) % metricCapacity]);
	appendMetrics(controller.metrics.current);
	const bool metricsComplete =
		requestEpochs.size() == requestCount &&
		std::all_of(requestEpochs.begin(), requestEpochs.end(), [&](uint64_t a_epoch) {
			return std::find(metricEpochs.begin(), metricEpochs.end(), a_epoch) != metricEpochs.end();
		});
	record["metrics"] = std::move(metrics);

	const auto lifecycleJson = [](const VRVendorRuntimeLifecycleSnapshot& a_lifecycle) {
		return json{
			{ "method", std::string{ magic_enum::enum_name(a_lifecycle.method) } },
			{ "backend", std::string{ magic_enum::enum_name(a_lifecycle.backend) } },
			{ "phase", GetVRVendorRuntimeLifecyclePhaseName(a_lifecycle.phase) },
			{ "transitionEpoch", a_lifecycle.transitionEpoch },
			{ "requestedGeneration", a_lifecycle.requestedGeneration },
			{ "runtimeGeneration", a_lifecycle.runtimeGeneration },
			{ "stateFrame", a_lifecycle.stateFrame },
			{ "resourcesPresent", a_lifecycle.resourcesPresent },
			{ "readyForContract", a_lifecycle.readyForContract },
			{ "attempts", a_lifecycle.attempts },
			{ "deferrals", a_lifecycle.deferrals },
			{ "failures", a_lifecycle.failures }
		};
	};
	const auto fidelityEyeJson = [](const VRRenderScaleFidelityEyeSnapshot& a_eye) {
		return json{
			{ "frame", a_eye.frame },
			{ "generation", a_eye.generation },
			{ "inputWidth", a_eye.inputWidth },
			{ "inputHeight", a_eye.inputHeight },
			{ "outputWidth", a_eye.outputWidth },
			{ "outputHeight", a_eye.outputHeight },
			{ "evaluated", a_eye.evaluated },
			{ "valid", a_eye.valid }
		};
	};
	const auto presentationEyeJson = [](const VRRenderScalePresentationEyeSnapshot& a_eye) {
		return json{
			{ "valid", a_eye.valid },
			{ "path", GetVRRenderScalePresentationPathName(a_eye.path) },
			{ "frame", a_eye.frame },
			{ "compositorCycle", a_eye.compositorCycleToken },
			{ "transitionEpoch", a_eye.transitionEpoch },
			{ "contractGeneration", a_eye.contractGeneration },
			{ "method", std::string{ magic_enum::enum_name(a_eye.method) } },
			{ "inputWidth", a_eye.inputWidth },
			{ "inputHeight", a_eye.inputHeight },
			{ "expectedInputWidth", a_eye.expectedInputWidth },
			{ "expectedInputHeight", a_eye.expectedInputHeight },
			{ "outputWidth", a_eye.outputWidth },
			{ "outputHeight", a_eye.outputHeight },
			{ "vendorBackend", std::string{ magic_enum::enum_name(a_eye.vendorBackend) } },
			{ "vendorDispatchFrame", a_eye.vendorDispatchFrame },
			{ "vendorDispatchSerial", a_eye.vendorDispatchSerial },
			{ "vendorRuntimeFallback", a_eye.vendorRuntimeFallback },
			{ "deviceIdentity", static_cast<uint64_t>(a_eye.deviceIdentity) },
			{ "resourceRevision", a_eye.resourceRevision },
			{ "consecutiveFrames", a_eye.consecutiveFrames },
			{ "loadingOrMenuContext", a_eye.loadingOrMenuContext },
			{ "transitionCooldown", a_eye.transitionCooldown }
		};
	};
	const auto& relatchPlan = controller.relatchPlan;
	record["controller"] = {
		{ "state", GetVRRenderScaleTransitionStateName(controller.state) },
		{ "targetEpoch", controller.targetEpoch },
		{ "revision", controller.revision },
		{ "memory", { { "valid", controller.memory.valid },
						{ "sampleFrame", controller.memory.sampleFrame },
						{ "transitionEpoch", controller.memory.transitionEpoch },
						{ "usageBytes", controller.memory.currentUsageBytes },
						{ "budgetBytes", controller.memory.budgetBytes },
						{ "reservationBytes", controller.memory.currentReservationBytes },
						{ "availableForReservationBytes", controller.memory.availableForReservationBytes },
						{ "headroomBytes", controller.memory.headroomBytes },
						{ "usageRatio", controller.memory.usageRatio },
						{ "systemCommitValid", controller.memory.systemCommitValid },
						{ "systemCommitBytes", controller.memory.systemCommitBytes },
						{ "systemCommitLimitBytes", controller.memory.systemCommitLimitBytes },
						{ "systemCommitHeadroomBytes", controller.memory.systemCommitHeadroomBytes },
						{ "systemCommitRatio", controller.memory.systemCommitRatio },
						{ "processPrivateUsageValid", controller.memory.processPrivateUsageValid },
						{ "processPrivateUsageBytes", controller.memory.processPrivateUsageBytes },
						{ "observedPressure", GetVRRenderScaleMemoryPressureName(controller.memory.observedPressure) },
						{ "pressure", GetVRRenderScaleMemoryPressureName(controller.memory.pressure) },
						{ "pressureSinceFrame", controller.memory.pressureSinceFrame },
						{ "recoverySamples", controller.memory.recoverySamples } } },
		{ "memoryTrim", { { "pending", controller.memoryTrim.pending },
							{ "reason", GetVRRenderScaleMemoryTrimReasonName(controller.memoryTrim.reason) },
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
							{ "lastOfferUsedDecommit", controller.memoryTrim.lastOfferUsedDecommit } } },
		{ "retirement", { { "pendingSets", controller.retirement.pendingSets },
							{ "oldestEpoch", controller.retirement.oldestEpoch },
							{ "newestEpoch", controller.retirement.newestEpoch },
							{ "nextCleanupFrame", controller.retirement.nextCleanupFrame },
							{ "fencePending", controller.retirement.fencePending },
							{ "capacityBlocked", controller.retirement.capacityBlocked } } },
		{ "engineTargetRetirement", { { "supported", controller.engineTargetRetirement.supported },
										{ "pending", controller.engineTargetRetirement.pending },
										{ "oldestEpoch", controller.engineTargetRetirement.oldestEpoch },
										{ "newestEpoch", controller.engineTargetRetirement.newestEpoch },
										{ "pendingGenerations", controller.engineTargetRetirement.pendingGenerations },
										{ "capturedPointerCount", controller.engineTargetRetirement.capturedPointerCount },
										{ "aliasedPointerCount", controller.engineTargetRetirement.aliasedPointerCount },
										{ "provenPointerCount", controller.engineTargetRetirement.provenPointerCount },
										{ "retainedUnprovenPointerCount", controller.engineTargetRetirement.retainedUnprovenPointerCount },
										{ "replacedPointerCount", controller.engineTargetRetirement.replacedPointerCount },
										{ "poisonReferenceCount", controller.engineTargetRetirement.poisonReferenceCount },
										{ "restoredPointerCount", controller.engineTargetRetirement.restoredPointerCount },
										{ "pendingReleaseCount", controller.engineTargetRetirement.pendingReleaseCount },
										{ "lastReleasedPointerCount", controller.engineTargetRetirement.lastReleasedPointerCount },
										{ "totalReleasedPointerCount", controller.engineTargetRetirement.totalReleasedPointerCount },
										{ "completedCount", controller.engineTargetRetirement.completedCount },
										{ "fenceFailures", controller.engineTargetRetirement.fenceFailures },
										{ "fencePending", controller.engineTargetRetirement.fencePending },
										{ "capacityBlocked", controller.engineTargetRetirement.capacityBlocked } } },
		{ "postLoadRecovery", { { "active", controller.postLoadRecovery.active },
								  { "recoveryEpoch", controller.postLoadRecovery.recoveryEpoch },
								  { "transitionEpoch", controller.postLoadRecovery.transitionEpoch },
								  { "loadingSerial", controller.postLoadRecovery.loadingSerial },
								  { "startFrame", controller.postLoadRecovery.startFrame },
								  { "lastSampleFrame", controller.postLoadRecovery.lastSampleFrame },
								  { "firstSettledFrame", controller.postLoadRecovery.firstSettledFrame },
								  { "lastSettledFrame", controller.postLoadRecovery.lastSettledFrame },
								  { "settledSamples", controller.postLoadRecovery.settledSamples },
								  { "baselineUsageBytes", controller.postLoadRecovery.baselineUsageBytes },
								  { "peakUsageBytes", controller.postLoadRecovery.peakUsageBytes },
								  { "baselineSystemCommitBytes", controller.postLoadRecovery.baselineSystemCommitBytes },
								  { "peakSystemCommitBytes", controller.postLoadRecovery.peakSystemCommitBytes },
								  { "baselineProcessPrivateUsageBytes", controller.postLoadRecovery.baselineProcessPrivateUsageBytes },
								  { "peakProcessPrivateUsageBytes", controller.postLoadRecovery.peakProcessPrivateUsageBytes },
								  { "peakPressure", GetVRRenderScaleMemoryPressureName(controller.postLoadRecovery.peakPressure) },
								  { "cleanupArmed", controller.postLoadRecovery.cleanupArmed },
								  { "cleanupDrained", controller.postLoadRecovery.cleanupDrained },
								  { "trimArmed", controller.postLoadRecovery.trimArmed },
								  { "trimCompleted", controller.postLoadRecovery.trimCompleted },
								  { "trimSucceeded", controller.postLoadRecovery.trimSucceeded },
								  { "settleTimeoutUsed", controller.postLoadRecovery.settleTimeoutUsed },
								  { "timedAttemptConsumed", controller.postLoadRecovery.timedAttemptConsumed },
								  { "timedAttemptInProgress", controller.postLoadRecovery.timedAttemptInProgress },
								  { "timedAttemptStartTickMs", controller.postLoadRecovery.timedAttemptStartTickMs },
								  { "vendorTeardownPhase", std::string{ magic_enum::enum_name(controller.postLoadRecovery.vendorTeardownPhase) } },
								  { "vendorTeardownFallbackRequested", controller.postLoadRecovery.vendorTeardownFallbackRequested },
								  { "relatchAdmitted", controller.postLoadRecovery.relatchAdmitted },
								  { "cleanupDeferredUntilStable", controller.postLoadRecovery.cleanupDeferredUntilStable } } },
		{ "resourcePlan", { { "valid", relatchPlan.valid },
							  { "transitionEpoch", relatchPlan.transitionEpoch },
							  { "contractGeneration", relatchPlan.contractGeneration },
							  { "origin", std::string{ magic_enum::enum_name(relatchPlan.origin) } },
							  { "previousVendorMethod", std::string{ magic_enum::enum_name(relatchPlan.previousVendorMethod) } },
							  { "actionMask", relatchPlan.actionMask },
							  { "reuseRenderTargets", relatchPlan.reuseRenderTargets },
							  { "reuseStableRenderTargets", relatchPlan.reuseStableRenderTargets },
							  { "reusePublishableInactiveRenderTargets", relatchPlan.reusePublishableInactiveRenderTargets },
							  { "renderTargetDimensionsMatch", relatchPlan.renderTargetDimensionsMatch },
							  { "stableContractEvidenceMatches", relatchPlan.stableContractEvidenceMatches },
							  { "stateScreenDimensionsMatch", relatchPlan.stateScreenDimensionsMatch },
							  { "renderTargetMissingMask", relatchPlan.renderTargetMissingMask },
							  { "renderTargetMissing", GetVRRenderScaleRenderTargetProbeNames(relatchPlan.renderTargetMissingMask) },
							  { "renderTargetRequiredMissingMask", relatchPlan.renderTargetRequiredMissingMask },
							  { "renderTargetRequiredMissing", GetVRRenderScaleRenderTargetProbeNames(relatchPlan.renderTargetRequiredMissingMask) },
							  { "renderTargetDimensionMismatchMask", relatchPlan.renderTargetDimensionMismatchMask },
							  { "renderTargetDimensionMismatches", GetVRRenderScaleRenderTargetProbeNames(relatchPlan.renderTargetDimensionMismatchMask) },
							  { "stableContractEvidenceBlockers", relatchPlan.stableContractEvidenceBlockers },
							  { "stableContractEvidenceBlockerNames", GetVRRenderScaleStableEvidenceBlockerNames(relatchPlan.stableContractEvidenceBlockers) },
							  { "stateScreenWidth", relatchPlan.stateScreenWidth },
							  { "stateScreenHeight", relatchPlan.stateScreenHeight },
							  { "vendorDimensionsUnchanged", relatchPlan.vendorDimensionsUnchanged },
							  { "reuseSharedSubmitResources", relatchPlan.reuseSharedSubmitResources },
							  { "preserveDLSSResources", relatchPlan.preserveDLSSResources },
							  { "preserveFSRResources", relatchPlan.preserveFSRResources },
							  { "reuseCompatibleFSRResources", relatchPlan.reuseCompatibleFSRResources },
							  { "preserveCompatibleFSRIntermediates", relatchPlan.preserveCompatibleFSRIntermediates },
							  { "reuseCompatibleHostFSRResources", relatchPlan.reuseCompatibleFSRResources && relatchPlan.target.backend == VRRenderScaleBackendKind::FSRHost },
							  { "retainInactiveDLSSResources", relatchPlan.retainInactiveDLSSResources },
							  { "retainWarmDLSSResources", relatchPlan.retainWarmDLSSResources },
							  { "retainWarmFSRResources", relatchPlan.retainWarmFSRResources },
							  { "reuseWarmTargetRuntime", relatchPlan.reuseWarmTargetRuntime },
							  { "destroyDLSSResources", relatchPlan.destroyDLSSResources },
							  { "destroyFSRResources", relatchPlan.destroyFSRResources },
							  { "memoryPressure", GetVRRenderScaleMemoryPressureName(relatchPlan.memoryPressure) },
							  { "estimatedCurrentBytes", relatchPlan.estimatedCurrentBytes },
							  { "estimatedTargetBytes", relatchPlan.estimatedTargetBytes },
							  { "estimatedAdditionalBytes", relatchPlan.estimatedAdditionalBytes },
							  { "projectedAdditionalBytes", relatchPlan.projectedAdditionalBytes },
							  { "projectedUsageBytes", relatchPlan.projectedUsageBytes },
							  { "admissionUsageLimitBytes", relatchPlan.admissionUsageLimitBytes },
							  { "postTrimAdmissionUsageLimitBytes", relatchPlan.postTrimAdmissionUsageLimitBytes },
							  { "projectedSystemCommitAdditionalBytes", relatchPlan.projectedSystemCommitAdditionalBytes },
							  { "projectedSystemCommitBytes", relatchPlan.projectedSystemCommitBytes },
							  { "systemCommitAdmissionPolicy", GetVRRenderScaleSystemCommitAdmissionPolicyName(relatchPlan.systemCommitAdmissionPolicy) },
							  { "systemCommitLimitBytes", relatchPlan.systemCommitLimitBytes },
							  { "systemCommitReserveBytes", relatchPlan.systemCommitReserveBytes },
							  { "systemCommitAdmissionLimitBytes", relatchPlan.systemCommitAdmissionLimitBytes },
							  { "pressureCleanupRequired", relatchPlan.pressureCleanupRequired },
							  { "projectedResidencyGuardActive", relatchPlan.projectedResidencyGuardActive },
							  { "projectedResidencyPostTrimRelaxed", relatchPlan.projectedResidencyPostTrimRelaxed },
							  { "projectedResidencyDeferred", relatchPlan.projectedResidencyDeferred },
							  { "systemCommitGuardActive", relatchPlan.systemCommitGuardActive },
							  { "doorHandoffHardReserveOnly", relatchPlan.doorHandoffHardReserveOnly },
							  { "preserveStablePresentationResources", relatchPlan.preserveStablePresentationResources },
							  { "systemCommitDeferred", relatchPlan.systemCommitDeferred },
							  { "pressureDeferred", relatchPlan.pressureDeferred },
							  { "emergencySystemCommitGuardActive", relatchPlan.emergencySystemCommitGuardActive },
							  { "emergencySystemCommitProjectionMultiplier", relatchPlan.emergencySystemCommitProjectionMultiplier },
							  { "emergencySystemCommitMinimumProjectionBytes", relatchPlan.emergencySystemCommitMinimumProjectionBytes },
							  { "emergencySystemCommitProjectionValid", relatchPlan.emergencySystemCommitProjectionValid },
							  { "emergencyProjectedSystemCommitAdditionalBytes", relatchPlan.emergencyProjectedSystemCommitAdditionalBytes },
							  { "emergencyProjectedSystemCommitBytes", relatchPlan.emergencyProjectedSystemCommitBytes },
							  { "emergencySystemCommitReserveBytes", relatchPlan.emergencySystemCommitReserveBytes },
							  { "emergencySystemCommitAdmissionLimitBytes", relatchPlan.emergencySystemCommitAdmissionLimitBytes },
							  { "emergencySystemCommitSafe", relatchPlan.emergencySystemCommitSafe } } },
		{ "fidelity", { { "active", controller.fidelity.active },
						  { "transitionEpoch", controller.fidelity.transitionEpoch },
						  { "contractGeneration", controller.fidelity.contractGeneration },
						  { "method", std::string{ magic_enum::enum_name(controller.fidelity.method) } },
						  { "backend", std::string{ magic_enum::enum_name(controller.fidelity.backend) } },
						  { "expectedInputWidth", controller.fidelity.expectedInputWidth },
						  { "expectedInputHeight", controller.fidelity.expectedInputHeight },
						  { "expectedOutputWidth", controller.fidelity.expectedOutputWidth },
						  { "expectedOutputHeight", controller.fidelity.expectedOutputHeight },
						  { "observationEyeMask", controller.fidelity.observationEyeMask },
						  { "bothEyesValid", controller.fidelity.bothEyesValid },
						  { "evaluationEyeMask", controller.fidelity.evaluationEyeMask },
						  { "invariantEyeMask", controller.fidelity.invariantEyeMask },
						  { "mismatchCount", controller.fidelity.mismatchCount },
						  { "lastMismatchMask", controller.fidelity.lastMismatchMask },
						  { "consecutiveValidFrames", controller.fidelity.consecutiveValidFrames },
						  { "lastBothEyesFrame", controller.fidelity.lastBothEyesFrame },
						  { "eyes", json::array({ fidelityEyeJson(controller.fidelity.eyes[0]), fidelityEyeJson(controller.fidelity.eyes[1]) }) } } },
		{ "presentation", { { "lastBothEyesVendorFrame", controller.presentation.lastBothEyesVendorFrame },
							  { "lastBothEyesVendorCycle", controller.presentation.lastBothEyesVendorCycle },
							  { "consecutiveBothEyesVendorFrames", controller.presentation.consecutiveBothEyesVendorFrames },
							  { "lastFallbackFrame", controller.presentation.lastFallbackFrame },
							  { "maximumConsecutivePresentationStretchFrames", controller.presentation.maximumConsecutivePresentationStretchFrames },
							  { "vendorEvaluatedEyeObservations", controller.presentation.vendorEvaluatedEyeObservations },
							  { "validatedPresentationHoldEyeObservations", controller.presentation.validatedPresentationHoldEyeObservations },
							  { "presentationStretchEyeObservations", controller.presentation.presentationStretchEyeObservations },
							  { "vendorFailureStretchEyeObservations", controller.presentation.vendorFailureStretchEyeObservations },
							  { "boundsMismatchOriginalFallbackEyeObservations", controller.presentation.boundsMismatchOriginalFallbackEyeObservations },
							  { "presentationStretchEpisodes", controller.presentation.presentationStretchEpisodes },
							  { "presentationStretchCompletedEpisodes", controller.presentation.presentationStretchCompletedEpisodes },
							  { "presentationStretchTimedCompletedEpisodes", controller.presentation.presentationStretchTimedCompletedEpisodes },
							  { "presentationStretchCompletedFrames", controller.presentation.presentationStretchCompletedFrames },
							  { "presentationStretchCompletedQpcTicks", controller.presentation.presentationStretchCompletedQpcTicks },
							  { "presentationStretchEpisodeActive", controller.presentation.presentationStretchEpisodeActive },
							  { "presentationStretchActiveFrames", controller.presentation.presentationStretchActiveFrames },
							  { "presentationStretchActiveQpcTicks", controller.presentation.presentationStretchActiveQpcTicks },
							  { "presentationStretchActiveQpcTimingAvailable", controller.presentation.presentationStretchActiveQpcTimingAvailable },
							  { "maximumPresentationStretchFrames", controller.presentation.maximumPresentationStretchFrames },
							  { "maximumPresentationStretchQpcTicks", controller.presentation.maximumPresentationStretchQpcTicks },
							  { "presentationStretchQpcFrequency", controller.presentation.presentationStretchQpcFrequency },
							  { "eyes", json::array({ presentationEyeJson(controller.presentation.eyes[0]), presentationEyeJson(controller.presentation.eyes[1]) }) } } },
		{ "dlssLifecycle", lifecycleJson(controller.dlssLifecycle) },
		{ "fsrLifecycle", lifecycleJson(controller.fsrLifecycle) }
	};

	const bool terminalState =
		controller.state == VRRenderScaleTransitionState::Active ||
		controller.state == VRRenderScaleTransitionState::Idle;
	const bool stableActiveVendor =
		controller.stable.valid &&
		controller.stable.active &&
		IsVendorUpscalingMethod(controller.stable.method);
	bool lifecycleReady = true;
	if (stableActiveVendor) {
		const auto& lifecycle = controller.stable.method == UpscaleMethod::kDLSS ?
		                            controller.dlssLifecycle :
		                            controller.fsrLifecycle;
		lifecycleReady =
			lifecycle.readyForContract &&
			lifecycle.requestedGeneration == controller.stable.contractGeneration &&
			lifecycle.runtimeGeneration == controller.stable.contractGeneration;
	}
	const bool memoryEvidenceValid =
		controller.memory.valid &&
		controller.memory.sampleFrame >= session.startFrame;
	const bool systemCommitEvidenceValid =
		memoryEvidenceValid &&
		controller.memory.systemCommitValid &&
		controller.memory.processPrivateUsageValid;
	const uint64_t systemCommitRecoveryLimit =
		GetVRRenderScaleSystemCommitAdmissionLimit(
			controller.memory.systemCommitLimitBytes);
	const uint64_t systemCommitRecoveryReserve =
		GetVRRenderScaleSystemCommitReserve(
			controller.memory.systemCommitLimitBytes);
	const bool systemCommitRecovered =
		systemCommitEvidenceValid &&
		systemCommitRecoveryLimit != 0 &&
		controller.memory.systemCommitBytes < systemCommitRecoveryLimit &&
		!controller.relatchPlan.systemCommitDeferred;
	const bool pressureRecovered =
		memoryEvidenceValid &&
		controller.memory.pressure != VRRenderScaleMemoryPressure::High &&
		controller.memory.pressure != VRRenderScaleMemoryPressure::Critical &&
		!controller.postLoadRecovery.active;
	const bool fidelityValid =
		!stableActiveVendor ||
		(controller.fidelity.active &&
			controller.fidelity.transitionEpoch == controller.stable.transitionEpoch &&
			controller.fidelity.contractGeneration == controller.stable.contractGeneration &&
			(controller.fidelity.evaluationEyeMask & 0x3u) == 0x3u &&
			controller.fidelity.bothEyesValid &&
			controller.fidelity.lastMismatchMask == 0);
	const auto observationsSinceStart = [](uint64_t a_current, uint64_t a_baseline) {
		return a_current >= a_baseline ? a_current - a_baseline : a_current;
	};
	const uint64_t vendorEvaluatedEyeObservations = observationsSinceStart(
		controller.presentation.vendorEvaluatedEyeObservations,
		session.baselineVendorEvaluatedEyeObservations);
	const uint64_t validatedPresentationHoldEyeObservations = observationsSinceStart(
		controller.presentation.validatedPresentationHoldEyeObservations,
		session.baselineValidatedPresentationHoldEyeObservations);
	const uint64_t presentationStretchEyeObservations = observationsSinceStart(
		controller.presentation.presentationStretchEyeObservations,
		session.baselinePresentationStretchEyeObservations);
	const uint64_t vendorFailureStretchEyeObservations = observationsSinceStart(
		controller.presentation.vendorFailureStretchEyeObservations,
		session.baselineVendorFailureStretchEyeObservations);
	const uint64_t boundsMismatchOriginalFallbackEyeObservations = observationsSinceStart(
		controller.presentation.boundsMismatchOriginalFallbackEyeObservations,
		session.baselineBoundsMismatchOriginalFallbackEyeObservations);
	const bool stableVendorPresentation =
		controller.stable.valid &&
		IsVendorUpscalingMethod(controller.stable.method);
	const uint32_t presentationReferenceFrame = session.active ?
	                                                (globals::state ? std::max(globals::state->frameCount, 1u) : controller.presentation.lastBothEyesVendorFrame) :
	                                                session.endFrame;
	constexpr uint32_t kMaximumPresentationAgeFrames = 2u;
	const auto presentationFrameIsFresh = [&](uint32_t a_frame) {
		return a_frame != 0 &&
		       presentationReferenceFrame >= a_frame &&
		       presentationReferenceFrame - a_frame <= kMaximumPresentationAgeFrames;
	};
	const auto presentationEyeMatchesStable = [&](const VRRenderScalePresentationEyeSnapshot& a_eye) {
		return a_eye.valid &&
		       a_eye.path == VRRenderScalePresentationPath::VendorEvaluated &&
		       a_eye.frame >= controller.presentation.lastBothEyesVendorFrame &&
		       presentationFrameIsFresh(a_eye.frame) &&
		       a_eye.transitionEpoch == controller.stable.transitionEpoch &&
		       a_eye.contractGeneration == controller.stable.contractGeneration &&
		       a_eye.method == controller.stable.method &&
		       a_eye.inputWidth == controller.stable.renderEyeWidth &&
		       a_eye.inputHeight == controller.stable.renderEyeHeight &&
		       a_eye.expectedInputWidth == controller.stable.renderEyeWidth &&
		       a_eye.expectedInputHeight == controller.stable.renderEyeHeight &&
		       a_eye.outputWidth == controller.stable.displayEyeWidth &&
		       a_eye.outputHeight == controller.stable.displayEyeHeight;
	};
	const bool presentationFresh =
		presentationFrameIsFresh(controller.presentation.lastBothEyesVendorFrame);
	const bool presentationRecovered =
		!stableVendorPresentation ||
		(presentationFresh &&
			presentationEyeMatchesStable(controller.presentation.eyes[0]) &&
			presentationEyeMatchesStable(controller.presentation.eyes[1]) &&
			controller.presentation.lastBothEyesVendorCycle != 0 &&
			controller.presentation.eyes[0].compositorCycleToken ==
				controller.presentation.lastBothEyesVendorCycle &&
			controller.presentation.eyes[1].compositorCycleToken ==
				controller.presentation.lastBothEyesVendorCycle);
	const bool presentationStretchHasCompletedEpisodes =
		session.presentationStretchCompletedEpisodes != 0;
	const bool presentationStretchQpcAvailable =
		session.presentationStretchQpcFrequency != 0;
	const bool presentationStretchCompletedTimingComplete =
		session.presentationStretchTimedCompletedEpisodes ==
		session.presentationStretchCompletedEpisodes;
	const bool presentationStretchEpisodeAccountingComplete =
		session.active ||
		(!session.presentationStretchEpisodeActive &&
			session.presentationStretchEpisodes ==
				session.presentationStretchCompletedEpisodes);
	const bool presentationStretchTimingAcceptable =
		!presentationStretchHasCompletedEpisodes ||
		(presentationStretchQpcAvailable &&
			presentationStretchCompletedTimingComplete);
	const uint64_t maximumObservedPresentationStretchFrames = std::max({ session.maximumPresentationStretchFrames,
		session.presentationStretchActiveFrames,
		session.presentationStretchActiveFramesAtStop });
	json presentationStretchEpisodeTrace = json::array();
	uint64_t tracedPresentationStretchFrames = 0;
	uint64_t unattributedPresentationStretchFrames = 0;
	bool presentationStretchEpochsCoherent = true;
	for (const auto& episode : session.presentationStretchEpisodeTrace) {
		tracedPresentationStretchFrames = VRPresentationStretchTelemetryPolicy::SaturatingAdd(
			tracedPresentationStretchFrames, episode.frames);
		unattributedPresentationStretchFrames = VRPresentationStretchTelemetryPolicy::SaturatingAdd(
			unattributedPresentationStretchFrames, episode.unattributedFrames);
		presentationStretchEpochsCoherent = presentationStretchEpochsCoherent && episode.epochCoherent;
		presentationStretchEpisodeTrace.push_back({
			{ "startFrame", episode.startFrame },
			{ "endFrame", episode.endFrame },
			{ "frames", episode.frames },
			{ "transitionEpoch", episode.transitionEpoch },
			{ "startQpc", episode.startQpc },
			{ "endQpc", episode.endQpc },
			{ "unattributedFrames", episode.unattributedFrames },
			{ "reasonMask", episode.reasonMask },
			{ "epochCoherent", episode.epochCoherent },
		});
	}
	const bool presentationStretchTraceComplete =
		session.presentationStretchEpisodeTraceOverflow == 0 &&
		session.presentationStretchEpisodeTrace.size() == session.presentationStretchCompletedEpisodes &&
		tracedPresentationStretchFrames == session.presentationStretchCompletedFrames &&
		presentationStretchEpochsCoherent;
	json presentationStretchCompletedMilliseconds = nullptr;
	json presentationStretchMeanFrames = nullptr;
	json presentationStretchMeanMilliseconds = nullptr;
	json maximumPresentationStretchMilliseconds = nullptr;
	json presentationStretchActiveMilliseconds = nullptr;
	json presentationStretchActiveMillisecondsAtStop = nullptr;
	if (presentationStretchHasCompletedEpisodes) {
		presentationStretchMeanFrames =
			static_cast<double>(session.presentationStretchCompletedFrames) /
			static_cast<double>(session.presentationStretchCompletedEpisodes);
	}
	if (presentationStretchHasCompletedEpisodes &&
		presentationStretchQpcAvailable &&
		presentationStretchCompletedTimingComplete) {
		const double completedMilliseconds =
			VRRenderScalePresentationQpcTicksToMilliseconds(
				session.presentationStretchCompletedQpcTicks,
				session.presentationStretchQpcFrequency);
		presentationStretchCompletedMilliseconds = completedMilliseconds;
		presentationStretchMeanMilliseconds =
			completedMilliseconds /
			static_cast<double>(session.presentationStretchCompletedEpisodes);
		maximumPresentationStretchMilliseconds =
			VRRenderScalePresentationQpcTicksToMilliseconds(
				session.maximumPresentationStretchQpcTicks,
				session.presentationStretchQpcFrequency);
	}
	if (session.presentationStretchEpisodeActive &&
		session.presentationStretchActiveQpcTimingAvailable &&
		presentationStretchQpcAvailable) {
		presentationStretchActiveMilliseconds =
			VRRenderScalePresentationQpcTicksToMilliseconds(
				session.presentationStretchActiveQpcTicks,
				session.presentationStretchQpcFrequency);
	}
	if (session.presentationStretchEpisodeActiveAtStop &&
		session.presentationStretchActiveQpcTimingAvailableAtStop &&
		presentationStretchQpcAvailable) {
		presentationStretchActiveMillisecondsAtStop =
			VRRenderScalePresentationQpcTicksToMilliseconds(
				session.presentationStretchActiveQpcTicksAtStop,
				session.presentationStretchQpcFrequency);
	}
	const char* presentationStretchTimingStatus =
		!presentationStretchHasCompletedEpisodes ?
			"no_completed_episodes" :
		!presentationStretchQpcAvailable ?
			"qpc_frequency_unavailable" :
		!presentationStretchCompletedTimingComplete ?
			"incomplete_qpc_samples" :
			"complete";
	record["presentationPath"] = {
		{ "vendorEvaluatedEyeObservations", vendorEvaluatedEyeObservations },
		{ "validatedPresentationHoldEyeObservations", validatedPresentationHoldEyeObservations },
		{ "presentationStretchEyeObservations", presentationStretchEyeObservations },
		{ "vendorFailureStretchEyeObservations", vendorFailureStretchEyeObservations },
		{ "boundsMismatchOriginalFallbackEyeObservations", boundsMismatchOriginalFallbackEyeObservations },
		{ "maximumConsecutivePresentationStretchFrames", controller.presentation.maximumConsecutivePresentationStretchFrames },
		{ "presentationStretchEpisodes", session.presentationStretchEpisodes },
		{ "presentationStretchCompletedEpisodes", session.presentationStretchCompletedEpisodes },
		{ "presentationStretchCompletedFrames", session.presentationStretchCompletedFrames },
		{ "presentationStretchCompletedQpcTicks", session.presentationStretchCompletedQpcTicks },
		{ "presentationStretchActiveFrames", session.presentationStretchActiveFrames },
		{ "presentationStretchActiveQpcTicks", session.presentationStretchActiveQpcTicks },
		{ "presentationStretchIncompleteStereoCycleAtStop", session.presentationStretchIncompleteStereoCycleAtStop },
		{ "presentationStretchIncompleteStereoEyeMaskAtStop", session.presentationStretchIncompleteStereoEyeMaskAtStop },
		{ "maximumPresentationStretchFrames", session.maximumPresentationStretchFrames },
		{ "maximumPresentationStretchQpcTicks", session.maximumPresentationStretchQpcTicks },
		{ "allowedPresentationStretch", { { "episodes", session.presentationStretchEpisodes },
											{ "completedEpisodes", session.presentationStretchCompletedEpisodes },
											{ "timedCompletedEpisodes", session.presentationStretchTimedCompletedEpisodes },
											{ "completedFrames", session.presentationStretchCompletedFrames },
											{ "meanCompletedFrames", presentationStretchMeanFrames },
											{ "maximumCompletedFrames", session.maximumPresentationStretchFrames },
											{ "maximumObservedFrames", maximumObservedPresentationStretchFrames },
											{ "maximumAcceptedFrames", VRPresentationStretchTelemetryPolicy::kPresentationStretchDiagnosticFrameThreshold },
											{ "diagnosticThresholdFrames", VRPresentationStretchTelemetryPolicy::kPresentationStretchDiagnosticFrameThreshold },
											{ "episodeTrace", presentationStretchEpisodeTrace },
											{ "episodeTraceOverflow", session.presentationStretchEpisodeTraceOverflow },
											{ "tracedFrames", tracedPresentationStretchFrames },
											{ "unattributedFrames", unattributedPresentationStretchFrames },
											{ "traceComplete", presentationStretchTraceComplete },
											{ "episodeActive", session.presentationStretchEpisodeActive },
											{ "activeFrames", session.presentationStretchActiveFrames },
											{ "activeAtStop", session.presentationStretchEpisodeActiveAtStop },
											{ "activeFramesAtStop", session.presentationStretchActiveFramesAtStop },
											{ "incompleteStereoCycleAtStop", session.presentationStretchIncompleteStereoCycleAtStop },
											{ "incompleteStereoEyeMaskAtStop", session.presentationStretchIncompleteStereoEyeMaskAtStop },
											{ "completeStereoEyeMask", VRPresentationStretchTelemetryPolicy::kCompleteStereoEyeMask },
											{ "stereoCompletionStatus", session.presentationStretchIncompleteStereoCycleAtStop ? "incomplete_at_stop" : "complete_or_absent_at_stop" },
											{ "qpcFrequency", session.presentationStretchQpcFrequency },
											{ "completedQpcTicks", session.presentationStretchCompletedQpcTicks },
											{ "completedMilliseconds", presentationStretchCompletedMilliseconds },
											{ "meanCompletedMilliseconds", presentationStretchMeanMilliseconds },
											{ "maximumCompletedQpcTicks", session.maximumPresentationStretchQpcTicks },
											{ "maximumCompletedMilliseconds", maximumPresentationStretchMilliseconds },
											{ "activeQpcTicks", session.presentationStretchActiveQpcTicks },
											{ "activeMilliseconds", presentationStretchActiveMilliseconds },
											{ "activeQpcTimingAvailable", session.presentationStretchActiveQpcTimingAvailable },
											{ "activeQpcTicksAtStop", session.presentationStretchActiveQpcTicksAtStop },
											{ "activeMillisecondsAtStop", presentationStretchActiveMillisecondsAtStop },
											{ "activeQpcTimingAvailableAtStop", session.presentationStretchActiveQpcTimingAvailableAtStop },
											{ "completedTimingComplete", presentationStretchCompletedTimingComplete },
											{ "timingStatus", presentationStretchTimingStatus },
											{ "lifetimeBaseline", { { "episodes", session.baselinePresentationStretchEpisodes },
																	  { "completedEpisodes", session.baselinePresentationStretchCompletedEpisodes },
																	  { "timedCompletedEpisodes", session.baselinePresentationStretchTimedCompletedEpisodes },
																	  { "completedFrames", session.baselinePresentationStretchCompletedFrames },
																	  { "completedQpcTicks", session.baselinePresentationStretchCompletedQpcTicks },
																	  { "maximumFrames", session.baselineMaximumPresentationStretchFrames },
																	  { "maximumQpcTicks", session.baselineMaximumPresentationStretchQpcTicks } } },
											{ "lifetimeCurrent", { { "episodes", controller.presentation.presentationStretchEpisodes },
																	 { "completedEpisodes", controller.presentation.presentationStretchCompletedEpisodes },
																	 { "timedCompletedEpisodes", controller.presentation.presentationStretchTimedCompletedEpisodes },
																	 { "completedFrames", controller.presentation.presentationStretchCompletedFrames },
																	 { "completedQpcTicks", controller.presentation.presentationStretchCompletedQpcTicks },
																	 { "active", controller.presentation.presentationStretchEpisodeActive },
																	 { "activeFrames", controller.presentation.presentationStretchActiveFrames },
																	 { "activeQpcTicks", controller.presentation.presentationStretchActiveQpcTicks },
																	 { "maximumFrames", controller.presentation.maximumPresentationStretchFrames },
																	 { "maximumQpcTicks", controller.presentation.maximumPresentationStretchQpcTicks } } } } },
		{ "stableVendorPresentation", stableVendorPresentation },
		{ "referenceFrame", presentationReferenceFrame },
		{ "maximumAgeFrames", kMaximumPresentationAgeFrames },
		{ "fresh", presentationFresh },
		{ "recovered", presentationRecovered }
	};
	const bool retirementDrained =
		controller.retirement.pendingSets == 0 &&
		controller.retirement.nextCleanupFrame == 0 &&
		!controller.retirement.fencePending &&
		!controller.retirement.capacityBlocked;
	const bool memoryTrimDrained = !controller.memoryTrim.pending;
	const auto positiveGrowthBytes = [](uint64_t a_previous, uint64_t a_latest) {
		return a_latest > a_previous ? a_latest - a_previous : 0u;
	};
	const auto sustainedGrowthBytes = [&](uint32_t a_samples, uint64_t a_oldest, uint64_t a_previous, uint64_t a_latest) {
		if (a_samples < 3)
			return uint64_t{ 0 };

		const uint64_t priorGrowth = positiveGrowthBytes(a_oldest, a_previous);
		const uint64_t latestGrowth = positiveGrowthBytes(a_previous, a_latest);
		return std::min(priorGrowth, latestGrowth);
	};
	bool memoryTrendEvaluated = false;
	uint64_t maximumSteadyStateGrowthBytes = 0;
	uint64_t maximumSteadyStateSystemCommitGrowthBytes = 0;
	uint64_t maximumSteadyStateProcessPrivateGrowthBytes = 0;
	json profileMemoryTrends = json::array();
	for (const auto& trend : memoryTrends) {
		const bool evaluated = trend.samples >= 3;
		const uint64_t priorGrowthBytes =
			positiveGrowthBytes(trend.oldestPeakUsageBytes, trend.previousPeakUsageBytes);
		const uint64_t latestGrowthBytes =
			positiveGrowthBytes(trend.previousPeakUsageBytes, trend.latestPeakUsageBytes);
		const uint64_t growthBytes = sustainedGrowthBytes(
			trend.samples,
			trend.oldestPeakUsageBytes,
			trend.previousPeakUsageBytes,
			trend.latestPeakUsageBytes);
		const uint64_t priorSystemCommitGrowthBytes = positiveGrowthBytes(
			trend.oldestPeakSystemCommitBytes,
			trend.previousPeakSystemCommitBytes);
		const uint64_t latestSystemCommitGrowthBytes = positiveGrowthBytes(
			trend.previousPeakSystemCommitBytes,
			trend.latestPeakSystemCommitBytes);
		const uint64_t systemCommitGrowthBytes = sustainedGrowthBytes(
			trend.samples,
			trend.oldestPeakSystemCommitBytes,
			trend.previousPeakSystemCommitBytes,
			trend.latestPeakSystemCommitBytes);
		const uint64_t priorProcessPrivateGrowthBytes = positiveGrowthBytes(
			trend.oldestPeakProcessPrivateUsageBytes,
			trend.previousPeakProcessPrivateUsageBytes);
		const uint64_t latestProcessPrivateGrowthBytes = positiveGrowthBytes(
			trend.previousPeakProcessPrivateUsageBytes,
			trend.latestPeakProcessPrivateUsageBytes);
		const uint64_t processPrivateGrowthBytes = sustainedGrowthBytes(
			trend.samples,
			trend.oldestPeakProcessPrivateUsageBytes,
			trend.previousPeakProcessPrivateUsageBytes,
			trend.latestPeakProcessPrivateUsageBytes);
		memoryTrendEvaluated = memoryTrendEvaluated || evaluated;
		maximumSteadyStateGrowthBytes = std::max(maximumSteadyStateGrowthBytes, growthBytes);
		maximumSteadyStateSystemCommitGrowthBytes =
			std::max(maximumSteadyStateSystemCommitGrowthBytes, systemCommitGrowthBytes);
		maximumSteadyStateProcessPrivateGrowthBytes =
			std::max(maximumSteadyStateProcessPrivateGrowthBytes, processPrivateGrowthBytes);
		profileMemoryTrends.push_back({ { "method", std::string{ magic_enum::enum_name(trend.resources.method) } },
			{ "backend", std::string{ magic_enum::enum_name(trend.resources.backend) } },
			{ "qualityMode", trend.resources.qualityMode },
			{ "dlssPreset", trend.resources.dlssPreset },
			{ "renderEyeWidth", trend.resources.renderEyeWidth },
			{ "renderEyeHeight", trend.resources.renderEyeHeight },
			{ "displayEyeWidth", trend.resources.displayEyeWidth },
			{ "displayEyeHeight", trend.resources.displayEyeHeight },
			{ "samples", trend.samples },
			{ "evaluated", evaluated },
			{ "oldestPeakUsageBytes", trend.oldestPeakUsageBytes },
			{ "previousPeakUsageBytes", trend.previousPeakUsageBytes },
			{ "latestPeakUsageBytes", trend.latestPeakUsageBytes },
			{ "priorGrowthBytes", priorGrowthBytes },
			{ "latestGrowthBytes", latestGrowthBytes },
			{ "steadyStateGrowthBytes", growthBytes },
			{ "oldestPeakSystemCommitBytes", trend.oldestPeakSystemCommitBytes },
			{ "previousPeakSystemCommitBytes", trend.previousPeakSystemCommitBytes },
			{ "latestPeakSystemCommitBytes", trend.latestPeakSystemCommitBytes },
			{ "priorSystemCommitGrowthBytes", priorSystemCommitGrowthBytes },
			{ "latestSystemCommitGrowthBytes", latestSystemCommitGrowthBytes },
			{ "steadyStateSystemCommitGrowthBytes", systemCommitGrowthBytes },
			{ "oldestPeakProcessPrivateUsageBytes", trend.oldestPeakProcessPrivateUsageBytes },
			{ "previousPeakProcessPrivateUsageBytes", trend.previousPeakProcessPrivateUsageBytes },
			{ "latestPeakProcessPrivateUsageBytes", trend.latestPeakProcessPrivateUsageBytes },
			{ "priorProcessPrivateGrowthBytes", priorProcessPrivateGrowthBytes },
			{ "latestProcessPrivateGrowthBytes", latestProcessPrivateGrowthBytes },
			{ "steadyStateProcessPrivateGrowthBytes", processPrivateGrowthBytes } });
	}
	const bool steadyStateMemoryGrowthBounded =
		!memoryTrendEvaluated ||
		maximumSteadyStateGrowthBytes <= kMaximumSteadyStateMemoryGrowthBytes;
	const bool steadyStateSystemCommitGrowthBounded =
		!memoryTrendEvaluated ||
		maximumSteadyStateSystemCommitGrowthBytes <= kMaximumSteadyStateMemoryGrowthBytes;
	const bool steadyStateProcessPrivateGrowthBounded =
		!memoryTrendEvaluated ||
		maximumSteadyStateProcessPrivateGrowthBytes <= kMaximumSteadyStateMemoryGrowthBytes;
	record["memoryTrend"] = {
		{ "minimumSamplesPerBackend", 3 },
		{ "requiredConsecutiveGrowthIntervals", 2 },
		{ "mode", "minimum_positive_growth_across_two_consecutive_intervals" },
		{ "evaluated", memoryTrendEvaluated },
		{ "maximumSteadyStateGrowthBytes", maximumSteadyStateGrowthBytes },
		{ "maximumSteadyStateSystemCommitGrowthBytes", maximumSteadyStateSystemCommitGrowthBytes },
		{ "maximumSteadyStateProcessPrivateGrowthBytes", maximumSteadyStateProcessPrivateGrowthBytes },
		{ "limitBytes", kMaximumSteadyStateMemoryGrowthBytes },
		{ "profiles", std::move(profileMemoryTrends) }
	};

	json gates = json::array();
	json failureReasons = json::array();
	bool accepted = true;
	enum class GateClassification
	{
		Health,
		DiagnosticOnly
	};
	auto addGate = [&](const char* a_name, bool a_passed, const json& a_observed,
					   const json& a_limit,
					   GateClassification a_classification = GateClassification::Health) {
		json gate = { { "name", a_name },
			{ "passed", a_passed },
			{ "observed", a_observed },
			{ "limit", a_limit } };
		if (a_classification == GateClassification::DiagnosticOnly)
			gate["classification"] = "diagnostic_only";
		gates.push_back(std::move(gate));
		if (!a_passed && a_classification == GateClassification::Health) {
			accepted = false;
			failureReasons.push_back(a_name);
		}
	};
	addGate("capture_complete", !session.active && session.endFrame != 0, session.active ? "active" : "stopped", "stopped");
	addGate("minimum_requests", requestCount >= kMinimumRequests, requestCount, kMinimumRequests);
	addGate("terminal_state", terminalState && !controller.metrics.current.valid, GetVRRenderScaleTransitionStateName(controller.state), "Active or Idle with no current transition");
	addGate("no_capture_overflow", session.overwrittenEvents == 0, session.overwrittenEvents, 0);
	addGate("metrics_complete", metricsComplete, metricEpochs.size(), requestEpochs.size());
	addGate("no_failures", totalFailures == 0 && failureEventCount == 0, std::max<uint64_t>(totalFailures, failureEventCount), 0);
	addGate("no_out_of_memory", outOfMemoryFailures == 0 && outOfMemoryFailureEventCount == 0, std::max<uint64_t>(outOfMemoryFailures, outOfMemoryFailureEventCount), 0);
	addGate("no_device_loss", deviceLostFailures == 0 && deviceLostFailureEventCount == 0, std::max<uint64_t>(deviceLostFailures, deviceLostFailureEventCount), 0);
	addGate("retry_bound", maximumRetries <= kMaximumRetriesPerTransition, maximumRetries, kMaximumRetriesPerTransition);
	addGate(
		"stable_latency_bound",
		stableCount != 0 &&
			completedMetricCount != 0 &&
			maximumFastPathLatencyFrames <= kMaximumStableLatencyFrames &&
			maximumPressureProtectedLatencyFrames <= kMaximumPressureProtectedStableLatencyFrames,
		{ { "fastPathFrames", maximumFastPathLatencyFrames },
			{ "pressureProtectedFrames", maximumPressureProtectedLatencyFrames } },
		{ { "fastPathFrames", kMaximumStableLatencyFrames },
			{ "pressureProtectedFrames", kMaximumPressureProtectedStableLatencyFrames } });
	addGate("fidelity_invariants", fidelityMismatches == 0 && controller.fidelity.mismatchCount == 0 && fidelityValid, { { "metrics", fidelityMismatches }, { "current", controller.fidelity.mismatchCount } }, 0);
	addGate(
		"presentation_fallbacks",
		vendorFailureStretchEyeObservations == 0 && boundsMismatchOriginalFallbackEyeObservations == 0,
		{ { "vendorFailureStretchEyeObservations", vendorFailureStretchEyeObservations },
			{ "boundsMismatchOriginalFallbackEyeObservations", boundsMismatchOriginalFallbackEyeObservations },
			{ "validatedPresentationHoldEyeObservations", validatedPresentationHoldEyeObservations },
			{ "allowedPresentationStretchEyeObservations", presentationStretchEyeObservations },
			{ "allowedPresentationStretchEpisodes", session.presentationStretchEpisodes },
			{ "allowedPresentationStretchCompletedFrames", session.presentationStretchCompletedFrames },
			{ "allowedPresentationStretchMaximumFrames", session.maximumPresentationStretchFrames } },
		{ { "vendorFailureStretchEyeObservations", 0 }, { "boundsMismatchOriginalFallbackEyeObservations", 0 } });
	addGate(
		"presentation_stretch_episode_accounting",
		presentationStretchEpisodeAccountingComplete,
		{ { "episodes", session.presentationStretchEpisodes },
			{ "completedEpisodes", session.presentationStretchCompletedEpisodes },
			{ "active", session.presentationStretchEpisodeActive },
			{ "activeAtStop", session.presentationStretchEpisodeActiveAtStop } },
		"every allowed episode completed or explicitly active while capture is running");
	addGate(
		"presentation_stretch_attribution",
		presentationStretchTraceComplete && unattributedPresentationStretchFrames == 0,
		{ { "completedEpisodes", session.presentationStretchCompletedEpisodes },
			{ "traceEntries", session.presentationStretchEpisodeTrace.size() },
			{ "completedFrames", session.presentationStretchCompletedFrames },
			{ "tracedFrames", tracedPresentationStretchFrames },
			{ "unattributedFrames", unattributedPresentationStretchFrames },
			{ "traceOverflow", session.presentationStretchEpisodeTraceOverflow },
			{ "epochCoherent", presentationStretchEpochsCoherent } },
		{ { "traceComplete", true }, { "unattributedFrames", 0 } });
	addGate(
		"presentation_stretch_complete_stereo_at_stop",
		!session.presentationStretchIncompleteStereoCycleAtStop,
		{ { "incompleteStereoCycleAtStop", session.presentationStretchIncompleteStereoCycleAtStop },
			{ "observedEyeMask", session.presentationStretchIncompleteStereoEyeMaskAtStop } },
		{ { "incompleteStereoCycleAtStop", false },
			{ "completeStereoEyeMask", VRPresentationStretchTelemetryPolicy::kCompleteStereoEyeMask } });
	addGate(
		"presentation_stretch_inactive_at_stop",
		!session.presentationStretchEpisodeActiveAtStop,
		{ { "activeAtStop", session.presentationStretchEpisodeActiveAtStop },
			{ "activeFramesAtStop", session.presentationStretchActiveFramesAtStop },
			{ "activeQpcTicksAtStop", session.presentationStretchActiveQpcTicksAtStop } },
		{ { "activeAtStop", false } });
	addGate(
		"presentation_stretch_frame_bound",
		maximumObservedPresentationStretchFrames <=
			VRPresentationStretchTelemetryPolicy::kPresentationStretchDiagnosticFrameThreshold,
		{ { "maximumCompletedFrames", session.maximumPresentationStretchFrames },
			{ "activeFrames", session.presentationStretchActiveFrames },
			{ "activeFramesAtStop", session.presentationStretchActiveFramesAtStop },
			{ "maximumObservedFrames", maximumObservedPresentationStretchFrames } },
		{ { "maximumFrames", VRPresentationStretchTelemetryPolicy::kPresentationStretchDiagnosticFrameThreshold } },
		GateClassification::DiagnosticOnly);
	addGate(
		"presentation_stretch_timing",
		presentationStretchTimingAcceptable,
		{ { "completedEpisodes", session.presentationStretchCompletedEpisodes },
			{ "timedCompletedEpisodes", session.presentationStretchTimedCompletedEpisodes },
			{ "qpcFrequency", session.presentationStretchQpcFrequency },
			{ "status", presentationStretchTimingStatus } },
		"QPC timing for every completed allowed episode when episodes are present");
	addGate(
		"presentation_recovered",
		presentationRecovered,
		{ { "stableVendorPresentation", stableVendorPresentation },
			{ "lastBothEyesVendorFrame", controller.presentation.lastBothEyesVendorFrame },
			{ "referenceFrame", presentationReferenceFrame },
			{ "leftPath", GetVRRenderScalePresentationPathName(controller.presentation.eyes[0].path) },
			{ "rightPath", GetVRRenderScalePresentationPathName(controller.presentation.eyes[1].path) } },
		{ { "path", "VendorEvaluated" }, { "bothEyes", true }, { "maximumAgeFrames", kMaximumPresentationAgeFrames }, { "stableContract", true } });
	addGate("retirement_drained", retirementDrained, { { "pendingSets", controller.retirement.pendingSets }, { "nextCleanupFrame", controller.retirement.nextCleanupFrame }, { "fencePending", controller.retirement.fencePending }, { "capacityBlocked", controller.retirement.capacityBlocked } }, 0);
	addGate("common_target_predrain", memoryPreRecreateDrainFailures == 0, memoryPreRecreateDrainFailures, 0);
	addGate("memory_trim_failures", memoryTrimFailures == 0, memoryTrimFailures, 0);
	addGate("memory_trim_drained", memoryTrimDrained, { { "pending", controller.memoryTrim.pending }, { "reason", GetVRRenderScaleMemoryTrimReasonName(controller.memoryTrim.reason) }, { "ownerEpoch", controller.memoryTrim.ownerEpoch } }, false);
	addGate("memory_sample_valid", memoryEvidenceValid, memoryEvidenceValid, true);
	addGate("memory_recovered", pressureRecovered, GetVRRenderScaleMemoryPressureName(controller.memory.pressure), "Normal or Elevated with recovery inactive");
	addGate("system_commit_sample_valid", systemCommitEvidenceValid, systemCommitEvidenceValid, true);
	addGate(
		"system_commit_recovered",
		systemCommitRecovered,
		{ { "usageBytes", controller.memory.systemCommitBytes },
			{ "headroomBytes", controller.memory.systemCommitHeadroomBytes },
			{ "ratio", controller.memory.systemCommitRatio },
			{ "processPrivateUsageBytes", controller.memory.processPrivateUsageBytes },
			{ "deferred", controller.relatchPlan.systemCommitDeferred } },
		{ { "maximumUsageBytes", systemCommitRecoveryLimit },
			{ "reserveBytes", systemCommitRecoveryReserve },
			{ "minimumReserveBytes", kVRRenderScaleSystemCommitMinimumReserveBytes },
			{ "maximumReserveBytes", kVRRenderScaleSystemCommitMaximumReserveBytes },
			{ "reserveScaleDenominator", kVRRenderScaleSystemCommitReserveScaleDenominator },
			{ "policy", GetVRRenderScaleSystemCommitAdmissionPolicyName(
							VRRenderScaleSystemCommitAdmissionPolicy::BoundedReserve) } });
	addGate(
		"steady_state_memory_growth",
		steadyStateMemoryGrowthBounded,
		{ { "evaluated", memoryTrendEvaluated }, { "growthBytes", maximumSteadyStateGrowthBytes } },
		{ { "maximumBytes", kMaximumSteadyStateMemoryGrowthBytes },
			{ "minimumSamplesPerBackend", 3 },
			{ "requiredConsecutiveGrowthIntervals", 2 } });
	addGate(
		"steady_state_system_commit_growth",
		steadyStateSystemCommitGrowthBounded,
		{ { "evaluated", memoryTrendEvaluated }, { "growthBytes", maximumSteadyStateSystemCommitGrowthBytes } },
		{ { "maximumBytes", kMaximumSteadyStateMemoryGrowthBytes },
			{ "minimumSamplesPerBackend", 3 },
			{ "requiredConsecutiveGrowthIntervals", 2 } });
	addGate(
		"steady_state_process_private_growth",
		steadyStateProcessPrivateGrowthBounded,
		{ { "evaluated", memoryTrendEvaluated }, { "growthBytes", maximumSteadyStateProcessPrivateGrowthBytes } },
		{ { "maximumBytes", kMaximumSteadyStateMemoryGrowthBytes },
			{ "minimumSamplesPerBackend", 3 },
			{ "requiredConsecutiveGrowthIntervals", 2 } });
	addGate("backend_ready", lifecycleReady, lifecycleReady, true);
	addGate(
		"vendor_lifecycle_mutation_released",
		!vendorWorkGate.lifecycleMutationDeferred,
		{ { "state", vendorWorkGate.state },
			{ "activeMask", vendorWorkGate.activeMask },
			{ "effectiveLifecycleMask", vendorWorkGate.effectiveLifecycleMask },
			{ "effectiveSources", vendorWorkGateSourceNames(vendorWorkGate.effectiveLifecycleMask) },
			{ "postLoadResetPending", vendorWorkGate.postLoadResetPending },
			{ "relatchQueued", vendorWorkGate.relatchQueued },
			{ "relatchInProgress", vendorWorkGate.relatchInProgress },
			{ "relatchFramePending", vendorWorkGate.relatchFramePending },
			{ "relatchPostLoadSettle", vendorWorkGate.relatchPostLoadSettle } },
		{ { "lifecycleMutationDeferred", false } });
	record["acceptance"] = {
		{ "verdict", accepted ? "pass" : "fail" },
		{ "accepted", accepted },
		{ "gates", std::move(gates) },
		{ "failureReasons", std::move(failureReasons) }
	};
	record["analysis"] = {
		{ "baseline", "RC173" },
		{ "ghidraVersion", "12.1.2_PUBLIC" },
		{ "control", { { "provider", "devbench" },
						 { "tool", "communityshaders.renderscale" },
						 { "built", VRRenderScaleDevBenchBridge::IsBuilt() },
						 { "registered", VRRenderScaleDevBenchBridge::IsRegistered() } } },
		{ "symbols", { "Upscaling::ApplyPendingPerfModeRenderTargetRecreate",
						 "Upscaling::ApplyPendingPostLoadRuntimeReset",
						 "Upscaling::ResetVRVendorRuntimeResources",
						 "Upscaling::EnsureVRIntermediateTextures",
						 "Upscaling::AreVRIntermediateTexturesCompatibleForFSR",
						 "Upscaling::ServiceVRRenderScaleMemoryTrim",
						 "CaptureVREngineTargetGeneration",
						 "ReconcileVREngineTargetGeneration",
						 "Upscaling::QueueVREngineTargetRetirement",
						 "Upscaling::ServiceVREngineTargetRetirement",
						 "QueryVRRenderScaleSystemCommit",
						 "Upscaling::TryPromoteVRRenderScaleSubmitStageContract",
						 "Upscaling::RecordVRRenderScaleFidelityObservation",
						 "Upscaling::RecordVRRenderScalePresentationObservation",
						 "FidelityFX::AreFSRResourcesCompatible",
						 "FidelityFX::CreateFSRResources",
						 "FidelityFX::DestroyFSRResources" } }
	};
	return record;
}

bool Upscaling::WriteVRRenderScaleIterationRecord() const
{
	const auto session = GetVRRenderScaleStressSessionSnapshot();
	if (session.sessionID == 0 || session.active)
		return false;

	try {
		const auto directory = Util::PathHelpers::GetCommunityShaderPath() / "Diagnostics" / "VRRenderScale";
		std::filesystem::create_directories(directory);
		const auto contents = BuildVRRenderScaleIterationRecord().dump(2);
		const auto filenameStem = std::format(
			"iteration-{}-{}-{}",
			session.sessionID,
			session.startFrame,
			session.endFrame);
		auto path = directory / std::format("{}.json", filenameStem);
		for (uint32_t suffix = 1u; std::filesystem::exists(path); ++suffix)
			path = directory / std::format("{}-{}.json", filenameStem, suffix);
		auto temporaryPath = path;
		temporaryPath += ".tmp";
		std::ofstream file(temporaryPath, std::ios::out | std::ios::trunc);
		if (!file) {
			logger::error("[VRRenderScale][Iteration] Could not open {} for writing.", temporaryPath.string());
			return false;
		}
		file << contents;
		file.flush();
		if (!file) {
			file.close();
			std::error_code cleanupError;
			std::filesystem::remove(temporaryPath, cleanupError);
			logger::error("[VRRenderScale][Iteration] Failed while writing {}.", temporaryPath.string());
			return false;
		}
		file.close();
		if (!file) {
			std::error_code cleanupError;
			std::filesystem::remove(temporaryPath, cleanupError);
			logger::error("[VRRenderScale][Iteration] Failed while closing {}.", temporaryPath.string());
			return false;
		}
		std::error_code renameError;
		std::filesystem::rename(temporaryPath, path, renameError);
		if (renameError) {
			std::error_code cleanupError;
			std::filesystem::remove(temporaryPath, cleanupError);
			logger::error(
				"[VRRenderScale][Iteration] Could not finalize {}: {}.",
				path.string(),
				renameError.message());
			return false;
		}
		logger::debug("[VRRenderScale][Iteration] Wrote machine-readable iteration record to {}.", path.string());
		return true;
	} catch (const std::exception& e) {
		logger::error("[VRRenderScale][Iteration] Failed to write iteration record: {}", e.what());
		return false;
	}
}
#endif

const char* Upscaling::GetVRRenderScaleTransitionStateName(VRRenderScaleTransitionState a_state)
{
	switch (a_state) {
	case VRRenderScaleTransitionState::Idle:
		return "Idle";
	case VRRenderScaleTransitionState::Requested:
		return "Requested";
	case VRRenderScaleTransitionState::WaitingForSafePoint:
		return "WaitingForSafePoint";
	case VRRenderScaleTransitionState::Preparing:
		return "Preparing";
	case VRRenderScaleTransitionState::Applying:
		return "Applying";
	case VRRenderScaleTransitionState::Stabilizing:
		return "Stabilizing";
	case VRRenderScaleTransitionState::Active:
		return "Active";
	default:
		return "Unknown";
	}
}

const char* Upscaling::GetVRRenderScaleMemoryPressureName(VRRenderScaleMemoryPressure a_pressure)
{
	switch (a_pressure) {
	case VRRenderScaleMemoryPressure::Unknown:
		return "Unknown";
	case VRRenderScaleMemoryPressure::Normal:
		return "Normal";
	case VRRenderScaleMemoryPressure::Elevated:
		return "Elevated";
	case VRRenderScaleMemoryPressure::High:
		return "High";
	case VRRenderScaleMemoryPressure::Critical:
		return "Critical";
	default:
		return "Unknown";
	}
}

const char* Upscaling::GetVRRenderScaleSystemCommitAdmissionPolicyName(
	VRRenderScaleSystemCommitAdmissionPolicy a_policy)
{
	switch (a_policy) {
	case VRRenderScaleSystemCommitAdmissionPolicy::None:
		return "none";
	case VRRenderScaleSystemCommitAdmissionPolicy::BoundedReserve:
		return "bounded_eighth_clamped_8_to_16_gib";
	case VRRenderScaleSystemCommitAdmissionPolicy::DoorHandoffFixedReserve:
		return "door_handoff_fixed_8_gib";
	default:
		return "unknown";
	}
}

const char* Upscaling::GetVRRenderScaleMemoryTrimReasonName(VRRenderScaleMemoryTrimReason a_reason)
{
	switch (a_reason) {
	case VRRenderScaleMemoryTrimReason::None:
		return "None";
	case VRRenderScaleMemoryTrimReason::RapidRelatch:
		return "RapidRelatch";
	case VRRenderScaleMemoryTrimReason::Pressure:
		return "Pressure";
	case VRRenderScaleMemoryTrimReason::PostLoad:
		return "PostLoad";
	case VRRenderScaleMemoryTrimReason::NativeRestore:
		return "NativeRestore";
	default:
		return "Unknown";
	}
}

const char* Upscaling::GetVRRenderScalePresentationPathName(VRRenderScalePresentationPath a_path)
{
	switch (a_path) {
	case VRRenderScalePresentationPath::Unknown:
		return "Unknown";
	case VRRenderScalePresentationPath::VendorEvaluated:
		return "VendorEvaluated";
	case VRRenderScalePresentationPath::NativeOriginal:
		return "NativeOriginal";
	case VRRenderScalePresentationPath::ValidatedPresentationHold:
		return "ValidatedPresentationHold";
	case VRRenderScalePresentationPath::PresentationStretch:
		return "PresentationStretch";
	case VRRenderScalePresentationPath::VendorFailureStretch:
		return "VendorFailureStretch";
	case VRRenderScalePresentationPath::BoundsMismatchOriginalFallback:
		return "BoundsMismatchOriginalFallback";
	default:
		return "Unknown";
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
const char* Upscaling::GetVRLoadPresentationProbeCaptureStatusName(
	VRLoadPresentationProbeCaptureStatus a_status)
{
	switch (a_status) {
	case VRLoadPresentationProbeCaptureStatus::Pending:
		return "Pending";
	case VRLoadPresentationProbeCaptureStatus::Complete:
		return "Complete";
	case VRLoadPresentationProbeCaptureStatus::InvalidTexture:
		return "InvalidTexture";
	case VRLoadPresentationProbeCaptureStatus::UnsupportedTexture:
		return "UnsupportedTexture";
	case VRLoadPresentationProbeCaptureStatus::ResourceFailure:
		return "ResourceFailure";
	case VRLoadPresentationProbeCaptureStatus::QueueSaturated:
		return "QueueSaturated";
	case VRLoadPresentationProbeCaptureStatus::MapFailure:
		return "MapFailure";
	default:
		return "Unknown";
	}
}

const char* Upscaling::GetVRLoadPresentationProbeSubmitPathName(
	VRLoadPresentationProbeSubmitPath a_path)
{
	switch (a_path) {
	case VRLoadPresentationProbeSubmitPath::Unknown:
		return "Unknown";
	case VRLoadPresentationProbeSubmitPath::Original:
		return "Original";
	case VRLoadPresentationProbeSubmitPath::Upscaled:
		return "Upscaled";
	case VRLoadPresentationProbeSubmitPath::TransitionHold:
		return "TransitionHold";
	case VRLoadPresentationProbeSubmitPath::CompositorHold:
		return "CompositorHold";
	case VRLoadPresentationProbeSubmitPath::InSceneOverlay:
		return "InSceneOverlay";
	case VRLoadPresentationProbeSubmitPath::CompositorKeepalive:
		return "CompositorKeepalive";
	case VRLoadPresentationProbeSubmitPath::CompositorQuarantine:
		return "CompositorQuarantine";
	default:
		return "Unknown";
	}
}
#endif

const char* Upscaling::GetVRVendorRuntimeLifecyclePhaseName(VRVendorRuntimeLifecyclePhase a_phase)
{
	switch (a_phase) {
	case VRVendorRuntimeLifecyclePhase::Inactive:
		return "Inactive";
	case VRVendorRuntimeLifecyclePhase::Dirty:
		return "Dirty";
	case VRVendorRuntimeLifecyclePhase::WaitingForDrain:
		return "WaitingForDrain";
	case VRVendorRuntimeLifecyclePhase::Destroying:
		return "Destroying";
	case VRVendorRuntimeLifecyclePhase::Creating:
		return "Creating";
	case VRVendorRuntimeLifecyclePhase::Ready:
		return "Ready";
	case VRVendorRuntimeLifecyclePhase::Failed:
		return "Failed";
	default:
		return "Unknown";
	}
}

#ifdef DEVBENCH_BRIDGE_ENABLED
void Upscaling::RecordVRRenderScaleCoalescedDuplicate()
{
	std::scoped_lock lock(vrRenderScaleStressSessionMutex);
	if (!vrRenderScaleStressSession.active)
		return;
	if (vrRenderScaleStressSession.coalescedDuplicateCount !=
		std::numeric_limits<uint32_t>::max()) {
		++vrRenderScaleStressSession.coalescedDuplicateCount;
	}
}

void Upscaling::RecordVRRenderScaleStressEvent(VRRenderScaleStressEventType a_type, VRRenderScaleRetryKind a_retryKind, VRRenderScaleFailureKind a_failureKind,
	const char* a_reason, std::source_location a_source)
{
	uint64_t activeSessionID = 0;
	{
		// Avoid controller/backend snapshots unless an active capture owns them.
		std::scoped_lock lock(vrRenderScaleStressSessionMutex);
		if (!vrRenderScaleStressSession.active)
			return;
		activeSessionID = vrRenderScaleStressSession.sessionID;
	}

	const auto controller = GetVRRenderScaleTransitionSnapshot();
	const auto vendorWorkGate = GetVRVendorWorkGateSnapshot();
	const auto& profile =
		a_type == VRRenderScaleStressEventType::Request ? controller.requested :
		a_type == VRRenderScaleStressEventType::Applied ? controller.applied :
		a_type == VRRenderScaleStressEventType::Stable  ? controller.stable :
		controller.applying.valid                       ? controller.applying :
		controller.requested.valid                      ? controller.requested :
		controller.applied.valid                        ? controller.applied :
														  controller.stable;
	VRRenderScaleTransitionMetrics metrics{};
	const bool transitionEvent =
		a_type != VRRenderScaleStressEventType::SessionStarted &&
		a_type != VRRenderScaleStressEventType::SessionStopped;
	if (transitionEvent) {
		if (controller.metrics.current.valid) {
			metrics = controller.metrics.current;
		} else if (controller.metrics.count != 0) {
			const uint32_t index =
				(controller.metrics.nextIndex + static_cast<uint32_t>(controller.metrics.recent.size()) - 1u) %
				static_cast<uint32_t>(controller.metrics.recent.size());
			metrics = controller.metrics.recent[index];
		}
	}

	std::scoped_lock lock(vrRenderScaleStressSessionMutex);
	if (!vrRenderScaleStressSession.active ||
		vrRenderScaleStressSession.sessionID != activeSessionID) {
		return;
	}

	VRRenderScaleStressEvent event{};
	event.sessionID = activeSessionID;
	event.frame = globals::state ? std::max(globals::state->frameCount, 1u) : 0u;
	event.lastFrame = event.frame;
	event.type = a_type;
	event.requestID = profile.requestID;
	event.transitionEpoch = profile.transitionEpoch != 0 ? profile.transitionEpoch : controller.targetEpoch;
	event.origin = profile.origin;
	event.method = profile.method;
	event.active = profile.active;
	event.qualityMode = profile.qualityMode;
	event.dlssPreset = profile.dlssPreset;
	event.state = controller.state;
	event.pressure = controller.memory.pressure;
	event.retryKind = a_retryKind;
	event.failureKind = a_failureKind;
	event.usageBytes = controller.memory.currentUsageBytes;
	event.systemCommitBytes = controller.memory.systemCommitBytes;
	event.processPrivateUsageBytes = controller.memory.processPrivateUsageBytes;
	event.retries = metrics.retries;
	event.failures = metrics.failures;
	event.fidelityMismatches = metrics.fidelityMismatches;
	event.vendorWorkGateState = vendorWorkGate.state;
	event.vendorWorkGateMask = vendorWorkGate.activeMask;
	event.vendorWorkGateEffectiveMask = vendorWorkGate.effectiveLifecycleMask;
	event.vendorWorkGateEpoch = vendorWorkGate.stateEpoch;
	event.vendorLifecycleGateRelevant = vendorWorkGate.lifecycleGateRelevant;
	event.vendorLifecycleMutationDeferred = vendorWorkGate.lifecycleMutationDeferred;
	event.existingVendorDispatchReady = vendorWorkGate.existingVendorDispatchReady;

#	ifdef DEVBENCH_BRIDGE_ENABLED
	if (a_type == VRRenderScaleStressEventType::Retry || a_type == VRRenderScaleStressEventType::Applied ||
		a_type == VRRenderScaleStressEventType::Stable || a_type == VRRenderScaleStressEventType::Failure) {
		using namespace VRRenderScaleRetryTelemetry;
		Event diagnostic{};
		diagnostic.context = { event.sessionID, event.requestID, event.transitionEpoch,
			static_cast<uint32_t>(event.method), event.qualityMode, event.dlssPreset };
		diagnostic.frame = event.frame;
		diagnostic.type = a_type == VRRenderScaleStressEventType::Retry   ? EventType::Retry :
		                  a_type == VRRenderScaleStressEventType::Applied ? EventType::Applied :
		                  a_type == VRRenderScaleStressEventType::Stable  ? EventType::Stable :
		                                                                    EventType::Failure;
		diagnostic.reason = a_reason;
		diagnostic.retryKind = static_cast<uint32_t>(a_retryKind);
		diagnostic.sourceFile = a_source.file_name();
		diagnostic.sourceLine = a_source.line();
		RecordVRRenderScaleRetryEvent(diagnostic);
	}
#	endif

	if (event.type == VRRenderScaleStressEventType::Retry && vrRenderScaleStressSession.count != 0) {
		const uint32_t capacity = static_cast<uint32_t>(vrRenderScaleStressSession.events.size());
		const uint32_t previousIndex =
			(vrRenderScaleStressSession.nextIndex + capacity - 1u) % capacity;
		auto& previous = vrRenderScaleStressSession.events[previousIndex];
		const bool equivalentRetry =
			previous.type == VRRenderScaleStressEventType::Retry &&
			previous.requestID == event.requestID &&
			previous.transitionEpoch == event.transitionEpoch &&
			previous.origin == event.origin &&
			previous.method == event.method &&
			previous.active == event.active &&
			previous.qualityMode == event.qualityMode &&
			previous.dlssPreset == event.dlssPreset &&
			previous.state == event.state &&
			previous.pressure == event.pressure &&
			previous.retryKind == event.retryKind &&
			previous.failureKind == event.failureKind &&
			previous.vendorWorkGateState == event.vendorWorkGateState &&
			previous.vendorLifecycleGateRelevant == event.vendorLifecycleGateRelevant &&
			previous.vendorLifecycleMutationDeferred == event.vendorLifecycleMutationDeferred &&
			previous.existingVendorDispatchReady == event.existingVendorDispatchReady;
		if (equivalentRetry) {
			previous.lastFrame = event.lastFrame;
			if (previous.occurrences != std::numeric_limits<uint32_t>::max())
				++previous.occurrences;
			previous.usageBytes = event.usageBytes;
			previous.systemCommitBytes = event.systemCommitBytes;
			previous.processPrivateUsageBytes = event.processPrivateUsageBytes;
			previous.retries = event.retries;
			previous.failures = event.failures;
			previous.fidelityMismatches = event.fidelityMismatches;
			return;
		}
	}

	event.sequence = vrRenderScaleStressSession.nextSequence++;
	vrRenderScaleStressSession.events[vrRenderScaleStressSession.nextIndex] = event;
	vrRenderScaleStressSession.nextIndex =
		(vrRenderScaleStressSession.nextIndex + 1u) % static_cast<uint32_t>(vrRenderScaleStressSession.events.size());
	if (vrRenderScaleStressSession.count < vrRenderScaleStressSession.events.size()) {
		++vrRenderScaleStressSession.count;
	} else if (vrRenderScaleStressSession.overwrittenEvents != std::numeric_limits<uint32_t>::max()) {
		++vrRenderScaleStressSession.overwrittenEvents;
	}
}
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
Upscaling::PhysicalRecoveryStatus Upscaling::ReadPhysicalRecoveryStatus() const noexcept
{
	return {
		vrRenderScaleUnresolvedPhysicalMutationEpoch.load(std::memory_order_acquire),
		vrRenderScaleUnresolvedPhysicalMutationStartTickMs.load(std::memory_order_acquire),
		vrRenderScalePostMutationEmergencyAttemptConsumed.load(std::memory_order_acquire),
		vrRenderScalePresentationRecoveryStage.load(std::memory_order_acquire),
		vrRenderScaleNativeFallbackAttemptConsumed.load(std::memory_order_acquire),
		vrRenderScaleEmergencyRecoveryRequested.load(std::memory_order_acquire),
		vrRenderScaleTerminalFailureSignaled.load(std::memory_order_acquire),
		vrRenderScalePostMutationSerializationEpoch.load(std::memory_order_acquire),
	};
}
#endif
