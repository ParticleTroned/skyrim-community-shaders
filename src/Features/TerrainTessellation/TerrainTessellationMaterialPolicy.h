#pragma once

#include "Common/ParallaxConstants.hlsli"
#include "TerrainTessellationCullingPolicy.h"
#include "TerrainTessellationMaterialWork.h"

namespace TerrainTessellationMaterialPolicy
{
	using TerrainTessellationCulling::HiddenFraction;
	using TerrainTessellationCulling::Plane;
	using TerrainTessellationCulling::Point;
	using TerrainTessellationCulling::Source;
	using TerrainTessellationCulling::View;
	inline constexpr float FadeStep = 0.125f;

	/** Projects an inset terrain plane through the shared camera; range and near-plane crossings are clipped. */
	inline float PixelCoverage(const Source& source, const View& view, const Point& center, const Point& extent,
		float width, float height, const Point& player, float range, bool aggressive)
	{
		if (view.eyes == 0 || view.eyes > 2 || view.eyes != source.eyes || !Util::IsFinite(width) || !Util::IsFinite(height) ||
			width <= 0 || height <= 0 || !Util::IsFinite(range) || range < 0 || HiddenFraction(view, center, extent, false) >= 1)
			return 0;
		for (size_t axis = 0; axis < 3; ++axis)
			if (!Util::IsFinite(center[axis]) || !Util::IsFinite(extent[axis]) || extent[axis] < 0 || !Util::IsFinite(player[axis]))
				return 0;
		const float inset = aggressive ? 0 : TerrainTessellationSurface::Spacing;
		const float x = extent[0] - inset, y = extent[1] - inset;
		if (x <= 0 || y <= 0)
			return 0;
		using Polygon = std::array<Plane, 24>;
		const auto clip = [](Polygon& polygon, size_t& count, const Plane& plane) {
			Polygon clipped{};
			size_t written = 0;
			const auto distance = [&](const Plane& point) {
				return point[0] * plane[0] + point[1] * plane[1] + point[2] * plane[2] + point[3] * plane[3];
			};
			if (!count)
				return;
			auto previous = polygon[count - 1];
			float previousDistance = distance(previous);
			for (size_t index = 0; index < count; ++index) {
				const auto current = polygon[index];
				const float currentDistance = distance(current);
				if ((previousDistance >= 0) != (currentDistance >= 0)) {
					const float fraction = previousDistance / (previousDistance - currentDistance);
					if (written >= clipped.size()) {
						count = 0;
						return;
					}
					for (size_t axis = 0; axis < 4; ++axis)
						clipped[written][axis] = previous[axis] + fraction * (current[axis] - previous[axis]);
					++written;
				}
				if (currentDistance >= 0) {
					if (written >= clipped.size()) {
						count = 0;
						return;
					}
					clipped[written++] = current;
				}
				previous = current;
				previousDistance = currentDistance;
			}
			polygon = clipped;
			count = written;
		};
		Polygon surface{ Plane{ -x, -y, 0, 1 }, Plane{ x, -y, 0, 1 }, Plane{ x, y, 0, 1 }, Plane{ -x, y, 0, 1 } };
		size_t surfaceCount = 4;
		if (!aggressive && range > 0) {
			constexpr float diagonal = 0.7071067812f;
			constexpr std::array<std::array<float, 2>, 8> directions{
				std::array<float, 2>{ 1, 0 }, { diagonal, diagonal }, { 0, 1 }, { -diagonal, diagonal },
				{ -1, 0 }, { -diagonal, -diagonal }, { 0, -1 }, { diagonal, -diagonal }
			};
			for (const auto& direction : directions)
				clip(surface, surfaceCount, { -direction[0], -direction[1], 0, range * 0.9238795325f + direction[0] * (player[0] - center[0]) + direction[1] * (player[1] - center[1]) });
		}
		float pixels = 0;
		for (uint32_t eye = 0; eye < view.eyes; ++eye) {
			Polygon visible = surface;
			size_t count = surfaceCount;
			const auto& depth = source.depth[eye];
			for (float component : depth)
				if (!Util::IsFinite(component))
					return 0;
			const float centerDepth = depth[0] * (center[0] - source.cameraOrigin[eye][0]) +
			                          depth[1] * (center[1] - source.cameraOrigin[eye][1]) + depth[2] * (center[2] - source.cameraOrigin[eye][2]) + depth[3];
			// Beyond the full-quality distance, native POM already removes work that this model prices as savings.
			clip(visible, count, { -depth[0], -depth[1], 0, ParallaxConstants::CheapDistance - centerDepth });
			Polygon projected{};
			for (size_t index = 0; index < count; ++index) {
				const Point point{ visible[index][0] + center[0] - source.cameraOrigin[eye][0],
					visible[index][1] + center[1] - source.cameraOrigin[eye][1], center[2] - source.cameraOrigin[eye][2] };
				for (size_t row = 0; row < 4; ++row) {
					const auto& matrix = source.projection[eye];
					projected[index][row] = matrix[row * 4] * point[0] + matrix[row * 4 + 1] * point[1] + matrix[row * 4 + 2] * point[2] + matrix[row * 4 + 3];
					if (!Util::IsFinite(projected[index][row]))
						return 0;
				}
			}
			constexpr std::array<Plane, 6> planes{ Plane{ 1, 0, 0, 1 }, { -1, 0, 0, 1 }, { 0, 1, 0, 1 }, { 0, -1, 0, 1 }, { 0, 0, 1, 0 }, { 0, 0, -1, 1 } };
			for (const auto& plane : planes) clip(projected, count, plane);
			float area = 0;
			for (size_t index = 0; index < count; ++index) {
				const auto& a = projected[index];
				const auto& b = projected[(index + 1) % count];
				if (a[3] <= 1e-6f || b[3] <= 1e-6f)
					return 0;
				area += (a[0] / a[3]) * (b[1] / b[3]) - (b[0] / b[3]) * (a[1] / a[3]);
			}
			pixels += std::min(1.0f, std::abs(area) * .125f) * (width / float(view.eyes)) * height;
		}
		return Util::IsFinite(pixels) ? pixels : 0;
	}

	/** A calibrated estimate with geometry-pass reserve and hysteresis, not a measured GPU guarantee. */
	inline bool Worthwhile(float pixels, float activeLayers, const TerrainTessellationMaterialWork::Vertices& vertices,
		const TerrainTessellationMaterialWork::Passes& passes, uint32_t eyes,
		bool variation, bool aggressive, bool retained)
	{
		if (!Util::IsFinite(pixels) || pixels <= 0 || !Util::IsFinite(activeLayers) || activeLayers < 1 || activeLayers > 6)
			return false;
		// Pixel coefficients are milliseconds per million pixels; reserve includes attribute-based depth/shadow sampling.
		const double pixelSaving = aggressive ? (variation ? .058 + .0512 * (activeLayers - 1) : .043 + .020 * (activeLayers - 1)) :
		                                        (variation ? .0313 + .0303 * (activeLayers - 1) : .025 + .0107 * (activeLayers - 1));
		const double vertexCost = (0.00000006 + 0.00000004 * (activeLayers - 1)) * (variation ? 2 : 1);
		const double cost = TerrainTessellationMaterialWork::InstanceWork(vertices, passes, eyes) * vertexCost;
		return double(pixels) * pixelSaving * 1e-6 >= cost * (retained ? 1.05 : 1.30);
	}
}
