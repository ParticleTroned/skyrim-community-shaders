#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Features/Upscaling.h"

namespace UpscalingDetail
{
	inline constexpr uint32_t kVRLoadPresentationHAMProbeGridSize = 9;
	inline constexpr uint32_t kVRLoadPresentationHAMProbeSampleCount =
		kVRLoadPresentationHAMProbeGridSize * kVRLoadPresentationHAMProbeGridSize;

	struct VRLoadPresentationHMDMaskObservation
	{
		uint64_t sessionID = 0;
		uint64_t compositorCycleToken = 0;
		uint64_t dispatchSequence = 0;
		uint64_t captureSequence = 0;
		uintptr_t colorIdentity = 0;
		uintptr_t depthIdentity = 0;
		uint32_t frame = 0;
		uint32_t eyeIndex = 0;
		uint32_t requestedEyeIndex = std::numeric_limits<uint32_t>::max();
		uint32_t phase = 0;
		bool observed = false;
		bool eligible = false;
		bool deferred = false;
		bool executed = false;
		bool captureRequested = false;
		Upscaling::VRLoadPresentationProbeCaptureStatus captureStatus =
			Upscaling::VRLoadPresentationProbeCaptureStatus::Pending;
	};

	struct VRLoadPresentationHAMProbeSubmitContext
	{
		uint64_t compositorCycleToken = 0;
		uint32_t requestedEyeIndex = std::numeric_limits<uint32_t>::max();
	};

	extern std::atomic_bool vrLoadPresentationProbeActive;
	extern std::atomic<uint64_t> vrLoadPresentationProbeSessionID;
	extern std::atomic<uint64_t> vrLoadPresentationProbeHMDDispatchSequence;
	extern std::mutex vrLoadPresentationProbeObservationMutex;
	extern thread_local VRLoadPresentationHAMProbeSubmitContext vrLoadPresentationHAMProbeSubmitContext;
	extern std::array<std::array<VRLoadPresentationHMDMaskObservation, 5>, 2> vrLoadPresentationHMDMaskObservations;

	inline constexpr uint32_t kVRLoadPresentationHAMProbeInvalidSlot =
		std::numeric_limits<uint32_t>::max();

	struct VRLoadPresentationHAMProbeLuminanceSummary
	{
		bool valid = false;
		float minimum = 0.0f;
		float maximum = 0.0f;
		float mean = 0.0f;
		float edgeMean = 0.0f;
		float center = 0.0f;
		float edgeBrightMinimum = 0.0f;
		float edgeBrightMaximum = 0.0f;
		float edgeDarkMinimum = 0.0f;
		float edgeDarkMaximum = 0.0f;
		uint32_t whiteSamples = 0;
		uint32_t brightSamples = 0;
		uint32_t darkSamples = 0;
		uint32_t blackSamples = 0;
		uint32_t edgeWhiteSamples = 0;
		uint32_t edgeBrightSamples = 0;
		uint32_t edgeDarkSamples = 0;
		uint32_t edgeBlackSamples = 0;
		bool predominantlyWhite = false;
		bool predominantlyBlack = false;
		bool whiteHAMPattern = false;
		bool brightHAMPattern = false;
		bool blackHAMPattern = false;
		bool darkHAMPattern = false;
	};

	struct VRLoadPresentationHAMProbeAlphaSummary
	{
		bool valid = false;
		float minimum = 0.0f;
		float maximum = 0.0f;
		float mean = 0.0f;
		uint32_t transparentSamples = 0;
		uint32_t opaqueSamples = 0;
	};

	enum class VRLoadPresentationHAMProbeHandoffSource : uint8_t
	{
		None,
		StereoRelease,
		TimeoutRelease
	};

	enum class VRLoadPresentationHAMProbeHandoffRoute : uint8_t
	{
		Unknown,
		MainMenuLoad,
		InGameLoad
	};

	enum class VRLoadPresentationHAMProbeTimeoutSubmitCorrelation : uint8_t
	{
		NotApplicable,
		Matched,
		NoSubmitStageClearBeforeSubmit,
		ClearFailedBeforeSubmit,
		IdentityMismatch,
		InvalidSubmitTexture
	};

	struct VRLoadPresentationHAMProbeHandoff
	{
		VRLoadPresentationHAMProbeHandoffSource source =
			VRLoadPresentationHAMProbeHandoffSource::None;
		VRLoadPresentationHAMProbeHandoffRoute route =
			VRLoadPresentationHAMProbeHandoffRoute::Unknown;
		uint64_t protectionEpoch = 0;
		uint64_t loadingSerial = 0;
		uint64_t compositorCycleToken = 0;
		uint64_t holdElapsedMs = 0;
		uint64_t softDeadlineMs = 0;
		uint64_t hardDeadlineMs = 0;
		uint64_t timeoutElapsedMs = 0;
		uint64_t timeoutBudgetMs = 0;
	};

	struct VRLoadPresentationHAMProbeRecord
	{
		uint64_t sequence = 0;
		uint64_t sessionID = 0;
		uint64_t dispatchSequence = 0;
		uint64_t queuedQpc = 0;
		uint64_t completedQpc = 0;
		uint32_t frame = 0;
		uint32_t eyeIndex = 0;
		uint32_t phase = 0;
		VRLoadPresentationHAMProbeHandoff handoff{};
		Upscaling::VRLoadPresentationProbeCaptureStatus captureStatus =
			Upscaling::VRLoadPresentationProbeCaptureStatus::Pending;
		bool clearExecuted = false;
		uintptr_t colorIdentity = 0;
		uintptr_t depthIdentity = 0;
		uint32_t colorWidth = 0;
		uint32_t colorHeight = 0;
		uint32_t colorOffsetX = 0;
		uint32_t colorOffsetY = 0;
		uint32_t colorResourceWidth = 0;
		uint32_t colorResourceHeight = 0;
		uint32_t colorResourceFormat = 0;
		uint32_t colorViewFormat = 0;
		bool colorHasAlphaChannel = false;
		uint32_t colorSubresource = 0;
		uint32_t depthWidth = 0;
		uint32_t depthHeight = 0;
		uint32_t depthOffsetX = 0;
		uint32_t depthOffsetY = 0;
		uint32_t depthViewWidth = 0;
		uint32_t depthViewHeight = 0;
		uint32_t depthResourceFormat = 0;
		uint32_t depthViewFormat = 0;
		uint32_t depthViewMip = 0;
		bool preLuminanceValid = false;
		bool preAlphaValid = false;
		bool depthValid = false;
		bool postLuminanceValid = false;
		bool postAlphaValid = false;
		bool deltaValid = false;
		bool alphaDeltaValid = false;
		VRLoadPresentationHAMProbeLuminanceSummary preSummary{};
		VRLoadPresentationHAMProbeLuminanceSummary postSummary{};
		VRLoadPresentationHAMProbeAlphaSummary preAlphaSummary{};
		VRLoadPresentationHAMProbeAlphaSummary postAlphaSummary{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> preLuminance{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> preAlpha{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> centerDepth{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> neighborhoodMinimumDepth{};
		std::array<uint32_t, kVRLoadPresentationHAMProbeSampleCount> hiddenDepthSampleCount{};
		std::array<uint32_t, kVRLoadPresentationHAMProbeSampleCount> clearMask{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> postLuminance{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> postAlpha{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> luminanceDelta{};
		std::array<float, kVRLoadPresentationHAMProbeSampleCount> alphaDelta{};
		uint32_t darkenedSamples = 0;
		uint32_t brightenedSamples = 0;
		uint32_t newlyBlackSamples = 0;
		uint32_t newlyWhiteSamples = 0;
		uint32_t clearMaskDarkenedSamples = 0;
		uint32_t clearMaskBrightenedSamples = 0;
		uint32_t clearMaskNewlyBlackSamples = 0;
		uint32_t clearMaskNewlyWhiteSamples = 0;
		uint32_t unmaskedDarkenedSamples = 0;
		uint32_t unmaskedBrightenedSamples = 0;
		uint32_t unmaskedNewlyBlackSamples = 0;
		uint32_t unmaskedNewlyWhiteSamples = 0;
		uint32_t newlyTransparentSamples = 0;
		uint32_t newlyOpaqueSamples = 0;
		uint32_t clearMaskNewlyTransparentSamples = 0;
		uint32_t clearMaskNewlyOpaqueSamples = 0;
		uint32_t unmaskedNewlyTransparentSamples = 0;
		uint32_t unmaskedNewlyOpaqueSamples = 0;
		uint32_t clearMaskSamples = 0;
		uint32_t unmaskedSamples = 0;
		uint32_t preClearMaskWhiteSamples = 0;
		uint32_t preClearMaskBrightSamples = 0;
		uint32_t preClearMaskDarkSamples = 0;
		uint32_t preClearMaskBlackSamples = 0;
		uint32_t postClearMaskWhiteSamples = 0;
		uint32_t postClearMaskBrightSamples = 0;
		uint32_t postClearMaskDarkSamples = 0;
		uint32_t postClearMaskBlackSamples = 0;
		uint32_t preUnmaskedWhiteSamples = 0;
		uint32_t preUnmaskedBrightSamples = 0;
		uint32_t preUnmaskedDarkSamples = 0;
		uint32_t preUnmaskedBlackSamples = 0;
		uint32_t postUnmaskedWhiteSamples = 0;
		uint32_t postUnmaskedBrightSamples = 0;
		uint32_t postUnmaskedDarkSamples = 0;
		uint32_t postUnmaskedBlackSamples = 0;
		bool preDepthAlignedWhiteHAMPattern = false;
		bool preDepthAlignedBrightHAMPattern = false;
		bool preDepthAlignedBlackHAMPattern = false;
		bool preDepthAlignedDarkHAMPattern = false;
		bool postDepthAlignedWhiteHAMPattern = false;
		bool postDepthAlignedBrightHAMPattern = false;
		bool postDepthAlignedBlackHAMPattern = false;
		bool postDepthAlignedDarkHAMPattern = false;
		bool introducedBrightHAMPattern = false;
		bool introducedDarkHAMPattern = false;
		bool introducedBlackHAMPattern = false;
		bool removedWhiteHAMPattern = false;
		bool removedBrightHAMPattern = false;
	};

	struct VRLoadPresentationHAMCaptureToken
	{
		bool requested = false;
		uint32_t slotIndex = kVRLoadPresentationHAMProbeInvalidSlot;
		VRLoadPresentationHAMProbeRecord record{};
	};

	void ResetVRLoadPresentationHAMProbeTimeoutHandoff() noexcept;

	void ArmVRLoadPresentationHAMProbeTimeoutHandoff(
		const VRLoadPresentationHAMProbeHandoff& a_handoff) noexcept;

	std::optional<VRLoadPresentationHAMProbeHandoff>
	TryClaimVRLoadPresentationHAMProbeTimeoutClear(
		uint64_t a_compositorCycleToken,
		uint32_t a_requestedEyeIndex,
		uint32_t a_clearEyeIndex) noexcept;

	void RecordVRLoadPresentationHAMProbeTimeoutNoClear(
		uint64_t a_compositorCycleToken,
		uint32_t a_requestedEyeIndex,
		uint32_t a_clearEyeIndex,
		bool a_eligible,
		bool a_deferred,
		uint32_t a_phase) noexcept;

	void CompleteVRLoadPresentationHAMProbeTimeoutClear(
		const VRLoadPresentationHAMProbeHandoff& a_handoff,
		uint32_t a_eyeIndex,
		uintptr_t a_colorIdentity,
		bool a_eligible,
		bool a_deferred,
		bool a_executed,
		uint32_t a_phase,
		uint64_t a_dispatchSequence,
		const VRLoadPresentationHAMCaptureToken& a_capture) noexcept;

	void ResetVRLoadPresentationHAMProbeShaderResources() noexcept;

	void WarmVRLoadPresentationHAMProbeResources(
		ID3D11UnorderedAccessView* a_colorUAV) noexcept;

	VRLoadPresentationHAMCaptureToken BeginVRLoadPresentationHAMCapture(
		uint64_t a_dispatchSequence,
		uint32_t a_frame,
		uint32_t a_eyeIndex,
		uint32_t a_phase,
		const VRLoadPresentationHAMProbeHandoff& a_handoff,
		ID3D11UnorderedAccessView* a_colorUAV,
		ID3D11ShaderResourceView* a_depthSRV,
		uint32_t a_depthWidth,
		uint32_t a_depthHeight,
		uint32_t a_colorWidth,
		uint32_t a_colorHeight,
		uint32_t a_depthOffsetX,
		uint32_t a_colorOffsetX,
		uint32_t a_depthOffsetY,
		uint32_t a_colorOffsetY) noexcept;

	void CompleteVRLoadPresentationHAMCapture(
		VRLoadPresentationHAMCaptureToken& a_token,
		bool a_clearExecuted,
		ID3D11UnorderedAccessView* a_colorUAV) noexcept;

}
#endif
