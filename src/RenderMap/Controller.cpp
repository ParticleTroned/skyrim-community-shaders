#include "RenderMap/Controller.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <format>
#include <type_traits>

namespace CSX::RenderMap
{
	namespace
	{
		std::atomic_uint64_t nextCaptureNumericId{ 1 };

		std::string MakeCaptureId(std::uint64_t a_numericId)
		{
			const auto ticks = static_cast<std::uint64_t>(
				std::chrono::steady_clock::now().time_since_epoch().count());
			return std::format("capture-live-{:016x}-{}", ticks, a_numericId);
		}
	}

	CaptureController::CaptureController(std::size_t a_completedHistoryLimit) :
		completedHistoryLimit(std::max<std::size_t>(a_completedHistoryLimit, 1))
	{}

	ControlStatus CaptureController::Start(CollectorConfig a_config, CaptureDescriptor& a_output,
		const std::function<void(const CaptureDescriptor&)>& a_prepare)
	{
		std::lock_guard lock(mutex);
		if (active || GetRuntime().IsCapturing() || GetRuntime().IsCaptureDraining())
			return ControlStatus::kBusy;

		const auto numericId = nextCaptureNumericId.fetch_add(1, std::memory_order_relaxed);
		a_config.captureNumericId = numericId;
		NormalizeEventKindSelection(a_config);
		// Allocate and publish all controller-owned state before activating hooks.
		// A failed runtime start rolls this state back while the controller lock is held.
		try {
			active = CaptureDescriptor{
				.captureId = MakeCaptureId(numericId),
				.numericId = numericId,
				.config = a_config,
			};
			a_output = *active;
			if (a_prepare)
				a_prepare(*active);
		} catch (...) {
			active.reset();
			return ControlStatus::kAllocationFailed;
		}

		StartResult result = StartResult::kAllocationFailed;
		try {
			result = GetRuntime().StartCapture(a_config);
		} catch (...) {
			active.reset();
			return ControlStatus::kAllocationFailed;
		}
		switch (result) {
		case StartResult::kAlreadyCapturing:
			active.reset();
			return ControlStatus::kBusy;
		case StartResult::kInvalidBounds:
			active.reset();
			return ControlStatus::kInvalidBounds;
		case StartResult::kAllocationFailed:
			active.reset();
			return ControlStatus::kAllocationFailed;
		case StartResult::kStarted:
			break;
		}
		return ControlStatus::kSuccess;
	}

	ControlStatus CaptureController::Stop(
		std::string_view a_captureId,
		std::shared_ptr<const CompletedCapture>& a_output,
		bool* a_finalizedActiveCapture)
	{
		if (a_finalizedActiveCapture)
			*a_finalizedActiveCapture = false;
		std::lock_guard lock(mutex);
		if (!a_captureId.empty()) {
			for (const auto& capture : completed) {
				if (capture->descriptor.captureId == a_captureId) {
					a_output = capture;
					return ControlStatus::kSuccess;
				}
			}
		}
		if (!active)
			return ControlStatus::kNotCapturing;
		if (!a_captureId.empty() && active->captureId != a_captureId)
			return ControlStatus::kCaptureNotFound;

		std::shared_ptr<CompletedCapture> capture;
		try {
			capture = std::make_shared<CompletedCapture>();
			capture->descriptor = *active;
#ifdef CSX_RENDER_MAP_CONTROLLER_TESTING
			if (historyAdmissionTestHook)
				historyAdmissionTestHook();
#endif
			// Reserve retained ownership before the runtime can finish irreversibly.
			completed.push_back(capture);
		} catch (...) {
			return ControlStatus::kAllocationFailed;
		}

		std::optional<CaptureSnapshot> snapshot;
		try {
			snapshot = GetRuntime().StopCapture();
		} catch (...) {
			completed.pop_back();
			return ControlStatus::kAllocationFailed;
		}
		if (!snapshot) {
			completed.pop_back();
			return GetRuntime().IsCaptureDraining() ? ControlStatus::kDraining : ControlStatus::kNotCapturing;
		}

		static_assert(std::is_nothrow_move_constructible_v<CaptureSnapshot> && std::is_nothrow_move_assignable_v<CaptureSnapshot>);
		capture->snapshot = std::move(*snapshot);
		active.reset();
		if (a_finalizedActiveCapture)
			*a_finalizedActiveCapture = true;
		while (completed.size() > completedHistoryLimit)
			completed.pop_front();
		a_output = std::move(capture);
		return ControlStatus::kSuccess;
	}

	ControllerSnapshot CaptureController::GetStatus() const
	{
		std::lock_guard lock(mutex);
		const auto window = GetRuntime().GetCaptureWindow();
		ControllerSnapshot output{
			.active = active,
			.accepting = active.has_value() && GetRuntime().IsCapturing(),
			.window = window,
		};
		output.completedCaptureIds.reserve(completed.size());
		for (const auto& capture : completed)
			output.completedCaptureIds.push_back(capture->descriptor.captureId);
		return output;
	}

	std::shared_ptr<const CompletedCapture> CaptureController::GetCompleted(std::string_view a_captureId) const
	{
		std::lock_guard lock(mutex);
		const auto found = std::find_if(completed.begin(), completed.end(), [&](const auto& a_capture) {
			return a_capture->descriptor.captureId == a_captureId;
		});
		return found == completed.end() ? nullptr : *found;
	}

	CaptureController& GetCaptureController() noexcept
	{
		static CaptureController controller;
		return controller;
	}
}
