#pragma once

#include "NeuralRendering/PipelinePolicy.h"
#include "VRPresentationStretchTelemetryPolicy.h"
#include "VRRenderScaleProfiles.h"
#include "VRRenderScaleTypes.h"
#include <array>
#include <cstdint>
#include <memory>

namespace UpscalingContracts
{
	enum class VRRenderScalePresentationPath : uint8_t
	{
		Unknown,
		VendorEvaluated,
		NativeOriginal,
		ValidatedPresentationHold,
		PresentationStretch,
		VendorFailureStretch,
		BoundsMismatchOriginalFallback
	};

	struct VRRenderScalePresentationEyeSnapshot
	{
		bool valid = false;
		VRRenderScalePresentationPath path = VRRenderScalePresentationPath::Unknown;
		uint32_t frame = 0;
		uint64_t compositorCycleToken = 0;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t expectedInputWidth = 0;
		uint32_t expectedInputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		VRRenderScaleBackendKind vendorBackend = VRRenderScaleBackendKind::None;
		uint32_t vendorDispatchFrame = 0;
		uint64_t vendorDispatchSerial = 0;
		bool vendorRuntimeFallback = false;
		uintptr_t deviceIdentity = 0;
		uint64_t resourceRevision = 0;
		uint32_t consecutiveFrames = 0;
		bool loadingOrMenuContext = false;
		bool transitionCooldown = false;
		VRPresentationStretchTelemetryPolicy::StretchReason stretchReason =
			VRPresentationStretchTelemetryPolicy::StretchReason::Unattributed;
	};

	/// Identity of a coherent presented vendor pair retained across fallback frames.
	struct VRRenderScaleStereoPresentationProof
	{
		uint64_t transitionEpoch = 0;
		uintptr_t deviceIdentity = 0;
		uint64_t resourceRevision = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		bool valid = false;

		bool operator==(const VRRenderScaleStereoPresentationProof&) const = default;
	};

	struct VRRenderScalePresentationSnapshot
	{
		std::array<VRRenderScalePresentationEyeSnapshot, 2> eyes{};
		// A queued replacement must retain stereo proof across fallback eye updates.
		VRRenderScaleStereoPresentationProof lastVendorStereoProof{};
#ifdef DEVBENCH_BRIDGE_ENABLED
		// Preserve the last coherent vendor pair when an asynchronous status read
		// lands between the two eye publications of the next compositor cycle.
		std::array<VRRenderScalePresentationEyeSnapshot, 2>
			lastCoherentVendorEyes{};
#endif
		uint32_t lastBothEyesVendorFrame = 0;
		uint64_t lastBothEyesVendorCycle = 0;
		uint32_t consecutiveBothEyesVendorFrames = 0;
		uint32_t lastFallbackFrame = 0;
#ifdef DEVBENCH_BRIDGE_ENABLED
		uint32_t maximumConsecutivePresentationStretchFrames = 0;
		uint64_t vendorEvaluatedEyeObservations = 0;
		uint64_t validatedPresentationHoldEyeObservations = 0;
		uint64_t presentationStretchEyeObservations = 0;
		uint64_t vendorFailureStretchEyeObservations = 0;
		uint64_t boundsMismatchOriginalFallbackEyeObservations = 0;
		// Allowed PresentationStretch episodes are compositor-cycle metrics, not
		// per-eye observations. Durations use QueryPerformanceCounter ticks.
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
		// QPC ticks per second. Zero means millisecond conversion is unavailable.
		uint64_t presentationStretchQpcFrequency = 0;
#endif
	};

	/** Diagnostic captures remain opaque to consumers of the presentation contract. */
	template <class CaptureRecord = void>
	struct VRRenderScalePresentationObservation
	{
		bool valid = false;
		VRRenderScalePresentationPath path = VRRenderScalePresentationPath::Unknown;
		uint32_t eyeIndex = 0;
		uint32_t frame = 0;
		uint64_t compositorCycleToken = 0;
		uint64_t transitionEpoch = 0;
		uint32_t contractGeneration = 0;
		UpscaleMethod method = UpscaleMethod::kNONE;
		uint32_t inputWidth = 0;
		uint32_t inputHeight = 0;
		uint32_t expectedInputWidth = 0;
		uint32_t expectedInputHeight = 0;
		uint32_t outputWidth = 0;
		uint32_t outputHeight = 0;
		VRRenderScaleBackendKind vendorBackend = VRRenderScaleBackendKind::None;
		uint32_t vendorDispatchFrame = 0;
		uint64_t vendorDispatchSerial = 0;
		bool vendorRuntimeFallback = false;
		bool loadingOrMenuContext = false;
		bool transitionCooldown = false;
		VRPresentationStretchTelemetryPolicy::StretchReason stretchReason =
			VRPresentationStretchTelemetryPolicy::StretchReason::Unattributed;
#ifdef DEVBENCH_BRIDGE_ENABLED
		std::shared_ptr<const CaptureRecord> neuralCapture;
		std::uintptr_t neuralCaptureTexture = 0;
#endif
		bool retainedNeuralPair = false;
		uint64_t retainedNeuralCompositorCycleToken = 0;
		uint64_t retainedNeuralSettingsKey = 0;
		NeuralRendering::SubmitStereoSourceProof retainedNeuralSubmitSourceProof{};
	};

	struct VRRenderScaleHotPresentationContract
	{
		uint64_t compositorCycleToken = 0;
		uint32_t frame = 0;
		uint64_t revision = 0;
		VRRenderScaleTransitionState state = VRRenderScaleTransitionState::Idle;
		uint64_t targetEpoch = 0;
		uint32_t stateFrame = 0;
		VRRenderScaleProfileSnapshot applied{};
		VRRenderScaleProfileSnapshot stable{};
		VRRenderScalePresentationSnapshot presentation{};
		uint64_t postLoadRecoveryLoadingSerial = 0;
	};
}
