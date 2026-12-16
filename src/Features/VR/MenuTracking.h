#pragma once

#include <algorithm>
#include <array>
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
		void Publish(const vr::TrackedDevicePose_t* poses, std::uint32_t count,
			std::uint64_t cycle, double seconds, vr::ETrackingUniverseOrigin origin, bool success)
		{
			Frame next;
			next.cycle = cycle;
			next.seconds = seconds;
			next.origin = origin;
			next.valid = success && poses && count > vr::k_unTrackedDeviceIndex_Hmd;
			if (next.valid)
				std::copy_n(poses, std::min<std::size_t>(count, next.poses.size()), next.poses.begin());
			std::lock_guard lock(mutex);
			frame = next;
		}

		/** Copies an atomic compositor snapshot without another wait. */
		bool Read(Frame& output) const
		{
			std::lock_guard lock(mutex);
			output = frame;
			return output.valid;
		}

	private:
		mutable std::mutex mutex;
		Frame frame;
	};

	inline Store poses;
}
