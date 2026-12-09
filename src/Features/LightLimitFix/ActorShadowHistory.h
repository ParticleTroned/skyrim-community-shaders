#pragma once

#include "ShadowCullingPolicy.h"
#include <mutex>

namespace LightLimitFixDetail::ShadowCulling
{
	/** Bounded actor-distance hysteresis; native handles distinguish recycled reference addresses. */
	class ActorShadowHistory
	{
	public:
		/** Keep thresholds immutable for the lifetime of snapshots sharing this history. */
		explicit ActorShadowHistory(ActorDistanceBand distances, double margin = EyeDistanceMargin) : distances(distances), margin(margin) {}

		/** Share distance decisions across parts and threads without retaining actors or geometry. */
		bool Beyond(std::uint32_t handle, const std::array<double, 3>& position,
			const std::array<std::array<double, 3>, 2>& eyes, unsigned eyeCount, std::uint64_t sampledAt, std::uint32_t frame)
		{
			if (!handle)
				return false;
			double distanceSquared = std::numeric_limits<double>::infinity();
			bool valid = eyeCount && eyeCount <= eyes.size();
			for (unsigned eye = 0; valid && eye < eyeCount; ++eye) {
				for (unsigned axis = 0; axis < position.size(); ++axis)
					valid &= Util::IsFinite(position[axis]) && Util::IsFinite(eyes[eye][axis]);
				double squared = 0;
				for (unsigned axis = 0; axis < position.size(); ++axis) {
					const double delta = position[axis] - eyes[eye][axis];
					squared += delta * delta;
				}
				valid &= Util::IsFinite(squared);
				distanceSquared = std::min(distanceSquared, squared);
			}
			const std::lock_guard lock{ mutex };
			auto& entry = entries[handle % entries.size()];
			// Distinct frames can share a clock tick; delayed draws must not undo a newer return decision.
			if (sampledAt < entry.sampledAt || frame < entry.frame)
				return false;
			// A skipped frame cannot prove the actor stayed outside the return distance.
			const bool fresh = entry.handle && sampledAt - entry.sampledAt <= SnapshotMaxAgeMs && frame - entry.frame <= 1;
			// Collisions use the normal cutoff without borrowing or evicting another actor's return band.
			const bool collision = fresh && entry.handle != handle;
			const bool wasCulled = fresh && !collision && entry.culled;
			const double threshold = (wasCulled ? distances.returning : distances.cutoff) + margin;
			const bool culled = valid && Util::IsFinite(threshold) && threshold >= 0 && distanceSquared > threshold * threshold;
			if (!collision)
				entry = { handle, frame, sampledAt, culled };
			return culled;
		}

	private:
		const ActorDistanceBand distances;
		const double margin;
		struct Entry
		{
			std::uint32_t handle = 0;
			std::uint32_t frame = 0;
			std::uint64_t sampledAt = 0;
			bool culled = false;
		};
		std::array<Entry, 512> entries{};
		std::mutex mutex;
	};
}
