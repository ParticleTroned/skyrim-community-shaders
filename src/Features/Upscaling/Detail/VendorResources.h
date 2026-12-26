#pragma once

#include "Features/Upscaling.h"
#include <exception>

namespace UpscalingDetail
{
	bool HasPendingVRVendorRuntimeReset(const Upscaling& a_upscaling, Upscaling::UpscaleMethod a_upscaleMethod);

	const char* BoolText(bool a_value);

	constexpr VRVendorRelatchPolicy::NativeRestoreTeardownDisposition GetNativeRestoreTeardownDisposition(
		Upscaling::VRVendorResourceResetResult a_result)
	{
		using Outcome = VRVendorRelatchPolicy::NativeRestoreTeardownOutcome;
		switch (a_result) {
		case Upscaling::VRVendorResourceResetResult::Ready:
			return VRVendorRelatchPolicy::SelectNativeRestoreTeardownDisposition(Outcome::Ready);
		case Upscaling::VRVendorResourceResetResult::Pending:
			return VRVendorRelatchPolicy::SelectNativeRestoreTeardownDisposition(Outcome::Pending);
		case Upscaling::VRVendorResourceResetResult::Failed:
			return VRVendorRelatchPolicy::SelectNativeRestoreTeardownDisposition(Outcome::FailedBeforeRelease);
		case Upscaling::VRVendorResourceResetResult::FailedAfterMutation:
			return VRVendorRelatchPolicy::SelectNativeRestoreTeardownDisposition(Outcome::FailedAfterMutation);
		default:
			return VRVendorRelatchPolicy::NativeRestoreTeardownDisposition::Abort;
		}
	}

	bool IsOutOfMemoryException(const std::exception& a_exception);

	void QueueVendorRuntimeResetAfterLoadingMenu(Upscaling& a_upscaling);
}
