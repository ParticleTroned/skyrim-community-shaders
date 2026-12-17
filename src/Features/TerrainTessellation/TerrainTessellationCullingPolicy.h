#pragma once

#include "TerrainTessellationSurface.h"
#include "Utils/Finite.h"
#include "Utils/Frustum.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>

namespace TerrainTessellationCulling
{
	using Plane = std::array<float, 4>;
	using Point = std::array<float, 3>;
	struct Source
	{
		std::array<Util::Frustum::Matrix, 2> projection{};
		std::array<Point, 2> cameraOrigin{};
		std::array<Plane, 2> depth{};
		uint32_t eyes = 1;
		bool operator==(const Source& other) const noexcept
		{
			return eyes == other.eyes && std::memcmp(projection.data(), other.projection.data(), sizeof(projection)) == 0 &&
			       std::memcmp(cameraOrigin.data(), other.cameraOrigin.data(), sizeof(cameraOrigin)) == 0 &&
			       std::memcmp(depth.data(), other.depth.data(), sizeof(depth)) == 0;
		}
	};

	struct View
	{
		std::array<std::array<Plane, 4>, 2> sides{};
		std::array<Point, 2> cameraOrigin{};
		uint32_t eyes = 0;
	};

	/** Reuses the uploaded camera snapshot only to select a shader, never to reject geometry. */
	inline View Prepare(const Source& source)
	{
		if (source.eyes < 1 || source.eyes > 2)
			return {};
		View result;
		result.cameraOrigin = source.cameraOrigin;
		for (uint32_t eye = 0; eye < source.eyes; ++eye) {
			for (float value : source.projection[eye])
				if (!Util::IsFinite(value))
					return {};
			for (float value : source.cameraOrigin[eye])
				if (!Util::IsFinite(value))
					return {};
			const auto planes = Util::Frustum::ExtractPlanes(source.projection[eye]);
			for (size_t side = 0; side < 4; ++side) {
				auto plane = planes[side];
				const auto scale = std::max({ std::abs(plane[0]), std::abs(plane[1]), std::abs(plane[2]) });
				if (!Util::IsFinite(scale) || scale < 1e-8f)
					return {};
				for (auto& value : plane) {
					value /= scale;
					if (!Util::IsFinite(value))
						return {};
				}
				result.sides[eye][side] = plane;
			}
		}
		result.eyes = source.eyes;
		return result;
	}

	/** Estimate whole hidden patches analytically, with no per-patch traversal or GPU readback. */
	inline float HiddenArea(float x, float y, float upperAtCenter, const Point& extent)
	{
		const float a = std::abs(x) * 2 * extent[0], b = std::abs(y) * 2 * extent[1];
		const float edge = std::abs(x) + std::abs(y);
		if (!Util::IsFinite(a + b + edge) || !Util::IsFinite(upperAtCenter))
			return 0;
		const float error = 1e-5f * (1 + std::abs(upperAtCenter) + a + b);
		if (upperAtCenter + (a + b) * .5f + edge < -error)
			return 1;
		float reach = (a + b) * .5f - upperAtCenter - edge - error;
		if (reach <= 0)
			return 0;
		const float narrow = std::min(a, b), wide = std::max(a, b);
		if (wide <= 0)
			return 0;
		if (narrow == 0)
			return std::clamp(std::floor(reach * (TerrainTessellationSurface::QuadDimension - 1) / wide) / (TerrainTessellationSurface::QuadDimension - 1), 0.0f, 1.0f);
		// Erode oblique cuts by a patch footprint so partial patches do not inflate the benefit.
		reach -= TerrainTessellationSurface::Spacing * edge;
		if (reach <= 0)
			return 0;
		if (reach < narrow)
			return reach * reach / (2 * a * b);
		if (reach < wide)
			return (reach - narrow * .5f) / wide;
		const float remaining = std::max(0.0f, a + b - reach);
		return 1 - remaining * remaining / (2 * a * b);
	}

	/** Combines the same side of both eyes before estimating conservative rejection. */
	inline float HiddenFraction(const View& view, const Point& center, const Point& extent, bool aggressive)
	{
		if (view.eyes == 0 || view.eyes > 2)
			return 0;
		for (size_t axis = 0; axis < 3; ++axis)
			if (!Util::IsFinite(center[axis]) || !Util::IsFinite(extent[axis]) || extent[axis] < 0)
				return 0;
		std::array<float, 2> hidden{};
		for (size_t side = 0; side < 4; ++side) {
			std::array<Plane, 2> local{};
			for (uint32_t eye = 0; eye < view.eyes; ++eye) {
				local[eye] = view.sides[eye][side];
				for (size_t axis = 0; axis < 3; ++axis)
					local[eye][3] += local[eye][axis] * (center[axis] - view.cameraOrigin[eye][axis]);
				local[eye][3] += std::abs(local[eye][2]) * extent[2];
				if (!Util::IsFinite(local[eye][3]))
					return 0;
			}
			if (!aggressive && view.eyes == 2) {
				// This affine upper bound must be outside in both eyes before counting any area.
				const float difference = std::abs(local[0][3] - local[1][3]) +
				                         std::abs(local[0][0] - local[1][0]) * extent[0] + std::abs(local[0][1] - local[1][1]) * extent[1];
				hidden[0] = std::max(hidden[0], HiddenArea((local[0][0] + local[1][0]) * .5f,
													(local[0][1] + local[1][1]) * .5f, (local[0][3] + local[1][3] + difference) * .5f, extent));
			} else {
				for (uint32_t eye = 0; eye < view.eyes; ++eye)
					hidden[eye] = std::max(hidden[eye], HiddenArea(local[eye][0], local[eye][1], local[eye][3], extent));
			}
		}
		// Two instances do not prove native stereo is enabled; mono uses eye zero for both.
		return aggressive && view.eyes == 2 ? std::min(hidden[0], (hidden[0] + hidden[1]) * .5f) : hidden[0];
	}

	/** Unknown subdivision work needs full rejection; patch coverage alone cannot price its benefit. */
	inline float MinimumHiddenFraction(bool fixed, uint32_t factor, bool entireRange, uint32_t materialMaximum = 1, bool smoothing = true)
	{
		if (!fixed || !entireRange || factor == 1 || (materialMaximum > 1 && (!smoothing || factor < materialMaximum)))
			return 1;
		if (factor < 3)
			return .375f;
		return factor == 3 ? .25f : .125f;
	}
}
