#pragma once

#include "Features/Upscaling.h"
#include "ShaderCache.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include <cstdint>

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
		const Upscaling::VRRenderScaleDesiredProfile& a_request);

#ifdef DEVBENCH_BRIDGE_ENABLED
	uint64_t VRRenderScalePreparationReasonMask(
		Upscaling::VRRenderScalePreparationReason a_reason) noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	void AddVRRenderScalePreparationReason(
		uint64_t& a_mask,
		Upscaling::VRRenderScalePreparationReason a_reason) noexcept;
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	Upscaling::VRRenderScalePreparationEvent BuildVRRenderScalePreparationEvent(
		const VRRenderScalePreparationPolicy::Key& a_key,
		Upscaling::VRRenderScalePreparationEventType a_type,
		Upscaling::VRRenderScalePreparationOutcome a_outcome,
		uint64_t a_reasonMask,
		uint64_t a_beginQpc,
		uint64_t a_endQpc,
		const Util::ShaderCompileTiming& a_shaderTiming = {});
#endif

#ifdef DEVBENCH_BRIDGE_ENABLED
	VRPresentationStretchTelemetryPolicy::ObservationKind GetVRRenderScalePresentationStretchObservationKind(
		Upscaling::VRRenderScalePresentationPath a_path) noexcept;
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
