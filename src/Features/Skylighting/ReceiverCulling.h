#pragma once

#include "Utils/Finite.h"
#include "Utils/Frustum.h"
#include "Utils/GeometryBounds.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <limits>

namespace SkylightingReceiverCulling
{
	using Vector = std::array<float, 3>;
	using Matrix = Util::Frustum::Matrix;

	struct Grid
	{
		std::array<unsigned, 3> dimensions{};
		std::array<unsigned, 3> origin{};
		unsigned start = 0, count = 0;
		float fieldSize = 0.0f;
		Vector offset{};
		bool operator==(const Grid&) const = default;
	};

	struct Sphere
	{
		Vector center{};
		float radius = 1.0f;
	};

	/** Receiver footprints extruded in both depth directions; invalid inputs retain geometry. */
	struct Footprint
	{
		Matrix projection{};
		// Capture-camera origin minus the eye origin used by probe shader positions.
		Vector receiverOffset{};
		std::array<double, 2> rowLength{};
		std::array<std::array<double, 4>, 2> rectangles{};
		unsigned count = 0;

		/** Broad footprints bypass per-object work; clipped union area counts overlap once. */
		[[nodiscard]] bool IsSelective() const noexcept
		{
			if (!count)
				return false;
			const auto area = [](const std::array<double, 4>& r) {
				return std::max(0.0, std::min(1.0, r[1]) - std::max(-1.0, r[0])) *
				       std::max(0.0, std::min(1.0, r[3]) - std::max(-1.0, r[2]));
			};
			double covered = area(rectangles[0]);
			if (count == 2) {
				covered += area(rectangles[1]);
				covered -= area({ std::max(rectangles[0][0], rectangles[1][0]), std::min(rectangles[0][1], rectangles[1][1]),
					std::max(rectangles[0][2], rectangles[1][2]), std::min(rectangles[0][3], rectangles[1][3]) });
			}
			constexpr double maximumCoverage = 0.75;
			return covered <= 4.0 * maximumCoverage;
		}

		/** Validate the engine's camera-relative shader mapping before consuming a culled capture. */
		[[nodiscard]] bool MatchesProjection(const Matrix& shader, const Vector& eye, const Vector& origin, unsigned resolution) const noexcept
		{
			if (!count || !resolution)
				return false;
			for (unsigned row = 0; row < 2; ++row) {
				double world = projection[row * 4 + 3], relative = shader[row * 4 + 3], magnitude = std::abs(world) + std::abs(relative);
				if (!Util::IsFinite(relative))
					return false;
				for (unsigned axis = 0; axis < 3; ++axis) {
					const double coefficient = shader[row * 4 + axis];
					if (!Util::IsFinite(coefficient) || !Util::IsFinite(eye[axis]) || !Util::IsFinite(origin[axis]) ||
						std::abs(coefficient - projection[row * 4 + axis]) > rowLength[row] * 1e-6)
						return false;
					const double a = static_cast<double>(projection[row * 4 + axis]) * (static_cast<double>(origin[axis]) + receiverOffset[axis]);
					const double b = coefficient * (static_cast<double>(origin[axis]) - eye[axis]);
					world += a;
					relative += b;
					magnitude += std::abs(a) + std::abs(b);
				}
				if (std::abs(world - relative) > 1.0 / resolution + 8.0 * std::numeric_limits<float>::epsilon() * (magnitude + 1.0))
					return false;
			}
			return true;
		}

		/** Convert NiCamera's off-centre convention; frustum order is left, right, top, bottom. */
		static Footprint FromCamera(const Grid& grid, Matrix matrix, const std::array<float, 4>& frustum,
			bool orthographic, unsigned resolution, const Vector& receiverOffset = {})
		{
			if (!orthographic)
				return {};
			for (float value : frustum)
				if (!Util::IsFinite(value))
					return {};
			const double width = static_cast<double>(frustum[1]) - frustum[0];
			const double height = static_cast<double>(frustum[2]) - frustum[3];
			if (width <= 0 || height <= 0)
				return {};
			for (unsigned row = 0; row < 2; ++row) {
				const double sum = row ? static_cast<double>(frustum[2]) + frustum[3] : static_cast<double>(frustum[0]) + frustum[1];
				const double translation = matrix[row * 4 + 3] - 2.0 * sum / (row ? height : width);
				if (!Util::IsFinite(translation) || std::abs(translation) > std::numeric_limits<float>::max())
					return {};
				matrix[row * 4 + 3] = static_cast<float>(translation);
			}
			return Build(grid, matrix, resolution, receiverOffset);
		}

		/** Receiver positions can use a different camera origin from rendered geometry in VR. */
		static Footprint Build(const Grid& grid, const Matrix& matrix, unsigned resolution, const Vector& receiverOffset = {})
		{
			Footprint result;
			if (!resolution || !Util::IsFinite(grid.fieldSize) || grid.fieldSize <= 0 ||
				grid.fieldSize > 1e7f || !grid.count || !grid.dimensions[2] ||
				grid.start >= grid.dimensions[2] || grid.count > grid.dimensions[2] - grid.start)
				return result;
			for (unsigned i = 0; i < 3; ++i)
				if (!grid.dimensions[i] || grid.dimensions[i] > 4096 ||
					grid.origin[i] >= grid.dimensions[i] || !Util::IsFinite(grid.offset[i]) || std::abs(grid.offset[i]) > 1e7f ||
					!Util::IsFinite(receiverOffset[i]) || std::abs(receiverOffset[i]) > 1e7f)
					return result;
			for (float value : matrix)
				if (!Util::IsFinite(value))
					return result;
			if (matrix[12] != 0 || matrix[13] != 0 || matrix[14] != 0 || matrix[15] != 1)
				return result;
			result.projection = matrix;
			result.receiverOffset = receiverOffset;
			for (unsigned row = 0; row < 2; ++row) {
				const double x = matrix[row * 4], y = matrix[row * 4 + 1], z = matrix[row * 4 + 2];
				result.rowLength[row] = std::sqrt(x * x + y * y + z * z);
				if (result.rowLength[row] <= 0 || !Util::IsFinite(result.rowLength[row]))
					return {};
			}
			const unsigned first = (grid.start + grid.dimensions[2] - grid.origin[2]) % grid.dimensions[2];
			const unsigned firstCount = std::min(grid.count, grid.dimensions[2] - first);
			const std::array starts{ first, 0u }, counts{ firstCount, grid.count - firstCount };
			for (unsigned part = 0; part < 2; ++part) {
				if (!counts[part])
					continue;
				std::array<double, 3> center{}, extent{};
				for (unsigned axis = 0; axis < 3; ++axis) {
					const double size = grid.fieldSize * (axis == 2 ? 0.5 : 1.0);
					const unsigned low = axis == 2 ? starts[part] : 0;
					const unsigned high = axis == 2 ? low + counts[part] - 1 : grid.dimensions[axis] - 1;
					center[axis] = ((low + high + 1.0) * 0.5 / grid.dimensions[axis] - 0.5) * size + grid.offset[axis] + receiverOffset[axis];
					// Cover shader coordinate arithmetic as well as degenerate single-slice bounds.
					extent[axis] = (high - low) * 0.5 / grid.dimensions[axis] * size +
					               32.0 * std::numeric_limits<float>::epsilon() * (size + std::abs(grid.offset[axis]) + std::abs(receiverOffset[axis]) + 1.0);
				}
				const auto bounds = Util::GeometryBounds::FromCenterExtent(center, extent);
				if (!bounds.IsValid())
					return {};
				auto& rectangle = result.rectangles[result.count++];
				for (unsigned row = 0; row < 2; ++row) {
					double low = matrix[row * 4 + 3], high = low, magnitude = std::abs(low);
					for (unsigned axis = 0; axis < 3; ++axis) {
						const double a = static_cast<double>(matrix[row * 4 + axis]) * bounds.minimum[axis];
						const double b = static_cast<double>(matrix[row * 4 + axis]) * bounds.maximum[axis];
						low += std::min(a, b);
						high += std::max(a, b);
						magnitude += std::max(std::abs(a), std::abs(b));
					}
					// Two texels cover comparison filtering and subpixel rasterization precision.
					const double padding = 4.0 / resolution + 32.0 * std::numeric_limits<float>::epsilon() * (magnitude + 1.0);
					if (magnitude > std::numeric_limits<float>::max() * 0.25)
						return {};
					rectangle[row * 2] = low - padding;
					rectangle[row * 2 + 1] = high + padding;
				}
			}
			return result;
		}

		[[nodiscard]] bool Retain(const Sphere& sphere) const noexcept
		{
			if (!count || !Util::IsFinite(sphere.radius) || sphere.radius <= 0)
				return true;
			for (float value : sphere.center)
				if (!Util::IsFinite(value))
					return true;
			std::array<double, 2> low{}, high{};
			for (unsigned row = 0; row < 2; ++row) {
				double center = projection[row * 4 + 3], magnitude = std::abs(center);
				for (unsigned axis = 0; axis < 3; ++axis) {
					const double term = static_cast<double>(projection[row * 4 + axis]) * sphere.center[axis];
					center += term;
					magnitude += std::abs(term);
				}
				const double radius = rowLength[row] * sphere.radius;
				if (magnitude + radius > std::numeric_limits<float>::max() * 0.25)
					return true;
				const double padding = 32.0 * std::numeric_limits<float>::epsilon() * (magnitude + radius + 1.0);
				low[row] = center - radius - padding;
				high[row] = center + radius + padding;
			}
			for (unsigned part = 0; part < count; ++part) {
				const auto& r = rectangles[part];
				if (!(high[0] < r[0] || low[0] > r[1] || high[1] < r[2] || low[1] > r[3]))
					return true;
			}
			return false;
		}
	};

	/** Finalized at the first eligible visit; consumers must use the same world grid and slice range. */
	struct Capture
	{
		Grid grid;
		Footprint footprint;
		unsigned sequence = 0;
		unsigned resolution = 0;
		Vector worldEye{};
	};
}
