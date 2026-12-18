#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <cstdint>
#include <mutex>
#include <openvr.h>

namespace VRMenuTracking
{
	struct Frame
	{
		std::array<vr::TrackedDevicePose_t, vr::k_unMaxTrackedDeviceCount> poses{};
		std::uint64_t cycle = 0;
		double seconds = 0.0;
		vr::ETrackingUniverseOrigin origin = vr::TrackingUniverseStanding;
		bool valid = false;
	};

	/** Publishes one complete render-pose array from the engine's existing compositor wait. */
	class Store
	{
	public:
		/** Publishes menu/overlay demand; each transition invalidates prior-session samples. */
		void SetActive(bool active)
		{
			if (bool(epoch.load(std::memory_order_acquire) & 1u) == active)
				return;
			std::lock_guard lock(mutex);
			const auto current = epoch.load(std::memory_order_relaxed);
			if (bool(current & 1u) != active) {
				publishedEpoch = 0;
				epoch.store(current + 1, std::memory_order_release);
			}
		}

		/** Samples every active compositor cycle independently of consumer cadence. */
		template <class Compositor, class Clock>
		void CaptureRequested(Compositor& compositor, const vr::TrackedDevicePose_t* poses,
			std::uint32_t count, std::uint64_t cycle, bool success, Clock&& clock)
		{
			const auto requestedEpoch = epoch.load(std::memory_order_acquire);
			if (!(requestedEpoch & 1u))
				return;
			Frame next;
			if (success && (!poses || count < next.poses.size())) {
				// Some native callers omit render poses; reuse this cycle without another wait.
				success = compositor.GetLastPoses(next.poses.data(), static_cast<std::uint32_t>(next.poses.size()), nullptr, 0) == vr::VRCompositorError_None;
			} else if (success)
				std::copy_n(poses, next.poses.size(), next.poses.begin());
			next.cycle = cycle;
			next.seconds = clock();
			next.origin = compositor.GetTrackingSpace();
			next.valid = success;
			std::lock_guard lock(mutex);
			if (epoch.load(std::memory_order_acquire) != requestedEpoch)
				return;
			frame = next;
			publishedEpoch = requestedEpoch;
		}

		/** Copies a current-session snapshot without querying or waiting for the compositor. */
		bool Read(Frame& output) const
		{
			const auto requestedEpoch = epoch.load(std::memory_order_acquire);
			if (requestedEpoch & 1u) {
				std::lock_guard lock(mutex);
				if (epoch.load(std::memory_order_acquire) == requestedEpoch && publishedEpoch == requestedEpoch) {
					output = frame;
					return output.valid;
				}
			}
			output = {};
			return false;
		}

	private:
		std::atomic_uint64_t epoch{ 0 };
		std::uint64_t publishedEpoch = 0;
		mutable std::mutex mutex;
		Frame frame;
	};

	inline Store poses;
}
