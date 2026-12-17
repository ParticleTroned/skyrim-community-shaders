#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>

#include "TerrainTessellationSurface.h"
#include "Utils/Finite.h"

namespace TerrainTessellationDecals
{
	inline constexpr uint32_t ProtectChunk = 0, ProtectFootprint = 1, FollowTerrain = 2;
	inline constexpr uint32_t MaximumFootprints = 16;
	inline constexpr float FootprintFade = 64.0f;
	inline constexpr float MaximumProjectionOffset = 32.0f;
	using Vector = std::array<float, 4>;

	/** World-space coverage; protection is aligned to the owning terrain grid before upload. */
	struct Footprint
	{
		Vector bounds{};
		bool valid = false;
		bool operator==(const Footprint&) const = default;

		static Footprint FromSphere(float x, float y, float radius)
		{
			if (!Util::IsFinite(x) || !Util::IsFinite(y) || !Util::IsFinite(radius) ||
				std::abs(x) > 1.0e8f || std::abs(y) > 1.0e8f || radius <= 0 || radius > 8192)
				return {};
			return { { x - radius, y - radius, x + radius, y + radius },
				true };
		}

		/** Retains entire native patches touched by the decal, including exact grid contacts. */
		Footprint Aligned(float originX, float originY) const
		{
			if (!valid || !Util::IsFinite(originX) || !Util::IsFinite(originY))
				return {};
			Footprint result = *this;
			constexpr float spacing = TerrainTessellationSurface::Spacing;
			for (size_t axis = 0; axis < 2; ++axis) {
				const double origin = axis == 0 ? originX : originY;
				const double lower = (double(bounds[axis]) - origin) / spacing;
				const double upper = (double(bounds[axis + 2]) - origin) / spacing;
				result.bounds[axis] = float(origin + (std::ceil(lower) - 1) * spacing);
				result.bounds[axis + 2] = float(origin + (std::floor(upper) + 1) * spacing);
			}
			return result;
		}
	};

	/** Bounded shader input; overflow or unknown coverage retains the whole native chunk. */
	struct Footprints
	{
		std::array<Vector, MaximumFootprints> bounds{};
		uint32_t count = 0;
		bool protectChunk = false;
		bool operator==(const Footprints&) const = default;

		void Add(const Footprint& footprint)
		{
			if (protectChunk)
				return;
			if (!footprint.valid || count == MaximumFootprints) {
				protectChunk = true;
				return;
			}
			bounds[count++] = footprint.bounds;
		}
	};

	/** Matches the optional b4 shader layout; ordinary terrain draws do not bind this buffer. */
	struct alignas(16) SurfaceConstants
	{
		Vector counts{};
		std::array<Vector, MaximumFootprints> footprints{};
		std::array<Vector, MaximumFootprints> previousFootprints{};
		std::array<Vector, 3> terrainToDecal{};
	};
	static_assert(sizeof(SurfaceConstants) == 576);

	struct Vertex
	{
		Vector position{}, texcoord{}, normal{}, bitangent{}, color{};
	};
	struct Patch
	{
		std::array<Vector, 4> corners{};
		std::array<Vertex, 3> vertices{};
		std::array<Vector, 3> triangle{};
	};
	static_assert(sizeof(Patch) == 352);

	/** Keeps each projected decal triangle on the exact native patch that supplied its surface. */
	inline bool BuildPatch(Patch& patch, const TerrainTessellationSurface::Heights& heights, uint32_t quad)
	{
		using namespace TerrainTessellationSurface;
		const auto& first = patch.triangle[0];
		const auto& second = patch.triangle[1];
		const auto& third = patch.triangle[2];
		const double bx = double(second[0]) - first[0], by = double(second[1]) - first[1];
		const double cx = double(third[0]) - first[0], cy = double(third[1]) - first[1];
		const double area = bx * cy - by * cx;
		const double longestEdgeSquared = std::max({ bx * bx + by * by, cx * cx + cy * cy,
			(cx - bx) * (cx - bx) + (cy - by) * (cy - by) });
		// The fixed patch winding and float barycentric division require a well-conditioned, front-facing triangle.
		constexpr double minimumTriangleQuality = 0.0001;
		if (!Util::IsFinite(area) || area <= std::max(0.0001, longestEdgeSquared * minimumTriangleQuality) || quad > 3)
			return false;
		const float x = (first[0] + second[0] + third[0]) / 3;
		const float y = (first[1] + second[1] + third[1]) / 3;
		if (!Util::IsFinite(x) || !Util::IsFinite(y) || x < -2048 || x >= 2048 || y < -2048 || y >= 2048)
			return false;
		const auto column = static_cast<uint32_t>(std::floor((x + 2048) / Spacing));
		const auto row = static_cast<uint32_t>(std::floor((y + 2048) / Spacing));
		if ((column / 16 + 2 * (row / 16)) != quad)
			return false;
		const float minimumX = column * Spacing - 2048;
		const float minimumY = row * Spacing - 2048;
		for (const auto& point : patch.triangle) {
			if (!std::ranges::all_of(point, [](float value) { return Util::IsFinite(value); }) ||
				point[0] < minimumX || point[0] > minimumX + Spacing ||
				point[1] < minimumY || point[1] > minimumY + Spacing)
				return false;
		}
		float minimumSide = 1, maximumSide = -1;
		for (const auto& point : patch.triangle) {
			const float fx = (point[0] - minimumX) / Spacing, fy = (point[1] - minimumY) / Spacing;
			const float side = ((column ^ row) & 1) == 0 ? fy - fx : fx + fy - 1;
			minimumSide = std::min(minimumSide, side);
			maximumSide = std::max(maximumSide, side);
			const float a = heights[row * CellDimension + column], b = heights[row * CellDimension + column + 1];
			const float c = heights[(row + 1) * CellDimension + column], d = heights[(row + 1) * CellDimension + column + 1];
			const float native = ((column ^ row) & 1) == 0 ?
			                         (fy <= fx ? a + fx * (b - a) + fy * (d - b) : a + fy * (c - a) + fx * (d - c)) :
			                         (fx + fy <= 1 ? a + fx * (b - a) + fy * (c - a) : d + (1 - fx) * (c - d) + (1 - fy) * (b - d));
			if (!Util::IsFinite(native) || std::abs(point[2] - native) > MaximumProjectionOffset)
				return false;
		}
		// A projected triangle must originate from one native face, not bridge its checkerboard diagonal.
		if (minimumSide < -0.00001f && maximumSide > 0.00001f)
			return false;
		const auto position = [&](uint32_t dx, uint32_t dy) -> Vector {
			return { minimumX + dx * Spacing, minimumY + dy * Spacing, heights[(row + dy) * CellDimension + column + dx], 1 };
		};
		patch.corners = ((column ^ row) & 1) == 0 ?
		                    std::array{ position(1, 0), position(1, 1), position(0, 0), position(0, 1) } :
		                    std::array{ position(0, 0), position(1, 0), position(0, 1), position(1, 1) };
		return true;
	}
}
