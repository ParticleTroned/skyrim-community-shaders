#pragma once

#ifdef DEVBENCH_BRIDGE_ENABLED
#	include <array>
#	include <cstddef>
#	include <cstdint>

namespace TerrainTessellationDecals
{
	/** First failed admission check; compiled out with the developer bridge. */
	enum class Reason
	{
		ChunkMode,
		FootprintMode,
		TrackingUnavailable,
		UnknownCoverage,
		FootprintCapacity,
		MultipleSources,
		NotPrepared,
		PreparationCapacity,
		SnapshotChanged,
		Geometry,
		TransformOrBounds,
		Layout,
		Projection,
		Resources,
		ShaderPreparation,
		DrawState,
		Count
	};
	inline constexpr std::array ReasonNames{
		"Whole-chunk mode", "Footprint mode", "Tracking unavailable", "Unknown coverage", "Footprint capacity",
		"Multiple or unknown sources", "Not prepared", "Preparation capacity", "Surface snapshot changed", "Unsupported geometry",
		"Transform or bounds", "Vertex/index layout", "Triangle projection", "Resource failure",
		"Shaders preparing", "Draw state changed"
	};
	static_assert(ReasonNames.size() == size_t(Reason::Count));

	/** Completed-frame counts: following draws, footprint associations and protected chunks. */
	struct Diagnostics
	{
		uint64_t frame = 0;
		uint32_t following = 0, footprints = 0, chunks = 0;
		std::array<uint32_t, ReasonNames.size()> reasons{};
		void Reject(Reason reason) { ++reasons[size_t(reason)]; }
		void Follow(uint64_t& lastFrame)
		{
			if (lastFrame != frame) {
				lastFrame = frame;
				++following;
			}
		}
	};
}
#endif
