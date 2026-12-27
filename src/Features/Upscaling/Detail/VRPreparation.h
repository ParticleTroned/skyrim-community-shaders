#pragma once

#include "Features/Upscaling/VRPresentationTypes.h"
#include "Features/Upscaling/VRRenderScalePreparationPolicy.h"
#include "Features/Upscaling/VRRenderScalePreparationTypes.h"
#include "Features/Upscaling/VRRenderScaleProfiles.h"
#include "Utils/ShaderCompileTiming.h"
#include <cstdint>

struct Upscaling;

namespace UpscalingDetail
{
#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t QueryVRRenderScalePresentationQpc() noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t GetVRRenderScalePresentationQpcFrequency() noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t SaturatingAddVRRenderScaleTelemetry(
		uint64_t a_left,
		uint64_t a_right) noexcept;
#endif

	VRRenderScalePreparationPolicy::Key BuildVRRenderScalePreparationKey(
		const Upscaling& a_upscaling,
		const UpscalingContracts::VRRenderScaleDesiredProfile& a_request);

#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t VRRenderScalePreparationReasonMask(
		UpscalingContracts::VRRenderScalePreparationReason a_reason) noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	void AddVRRenderScalePreparationReason(
		uint64_t& a_mask,
		UpscalingContracts::VRRenderScalePreparationReason a_reason) noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	UpscalingContracts::VRRenderScalePreparationEvent BuildVRRenderScalePreparationEvent(
		const VRRenderScalePreparationPolicy::Key& a_key,
		UpscalingContracts::VRRenderScalePreparationEventType a_type,
		UpscalingContracts::VRRenderScalePreparationOutcome a_outcome,
		uint64_t a_reasonMask,
		uint64_t a_beginQpc,
		uint64_t a_endQpc,
		const Util::ShaderCompileTiming& a_shaderTiming = {});
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	VRPresentationStretchTelemetryPolicy::ObservationKind GetVRRenderScalePresentationStretchObservationKind(
		UpscalingContracts::VRRenderScalePresentationPath a_path) noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	template <class T>
	void PublishVRRenderScalePresentationStretchTelemetry(
		T& a_destination,
		const VRPresentationStretchTelemetryPolicy::Snapshot& a_snapshot,
		uint64_t a_qpcFrequency) noexcept
	{
		a_destination.presentationStretchEpisodes = a_snapshot.episodes;
		a_destination.presentationStretchCompletedEpisodes =
			a_snapshot.completedEpisodes;
		a_destination.presentationStretchTimedCompletedEpisodes =
			a_snapshot.timedCompletedEpisodes;
		a_destination.presentationStretchCompletedFrames =
			a_snapshot.completedFrames;
		a_destination.presentationStretchCompletedQpcTicks =
			a_snapshot.completedQpcTicks;
		a_destination.presentationStretchEpisodeActive = a_snapshot.active;
		a_destination.presentationStretchActiveFrames = a_snapshot.activeFrames;
		a_destination.presentationStretchActiveQpcTicks =
			a_snapshot.activeQpcTicks;
		a_destination.presentationStretchActiveQpcTimingAvailable =
			a_snapshot.activeQpcTimingAvailable;
		a_destination.maximumPresentationStretchFrames =
			a_snapshot.maximumFrames;
		a_destination.maximumPresentationStretchQpcTicks =
			a_snapshot.maximumQpcTicks;
		a_destination.presentationStretchQpcFrequency = a_qpcFrequency;
	}
#endif
}
