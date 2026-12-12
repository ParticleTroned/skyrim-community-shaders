#pragma once

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace TerrainTessellationSurface
{
	inline constexpr uint32_t QuadDimension = 17;
	inline constexpr uint32_t CellDimension = 33;
	inline constexpr uint32_t TextureDimension = CellDimension + 2;
	inline constexpr uint32_t VertexCount = QuadDimension * QuadDimension;
	inline constexpr uint32_t NativeIndexCount = 16 * 16 * 6;
	inline constexpr uint32_t PatchIndexCount = 16 * 16 * 4;
	inline constexpr uint32_t VertexStride = 40;
	inline constexpr float Spacing = 128.0f;
	inline constexpr float QuadSize = 2048.0f;
	using Heights = std::array<float, CellDimension * CellDimension>;

	struct Interval
	{
		float minimum;
		float maximum;
	};

	/** Mirror extrapolation preserves the native slope at the exterior cell boundary. */
	inline float Height(const Heights& heights, int x, int y)
	{
		constexpr int finalSample = static_cast<int>(CellDimension) - 1;
		if (x < 0)
			return 2 * Height(heights, 0, y) - Height(heights, -x, y);
		if (x > finalSample)
			return 2 * Height(heights, finalSample, y) - Height(heights, 2 * finalSample - x, y);
		if (y < 0)
			return 2 * Height(heights, x, 0) - Height(heights, x, -y);
		if (y > finalSample)
			return 2 * Height(heights, x, finalSample) - Height(heights, x, 2 * finalSample - y);
		return heights[static_cast<size_t>(y) * CellDimension + x];
	}

	/** Encloses every limited Hermite curve because limiting moves each tangent toward zero. */
	inline Interval CurveBounds(Interval a, Interval b, Interval c, Interval d)
	{
		const float lowerTangent = std::min(0.0f, (c.minimum - a.maximum) * 0.5f);
		const float upperTangent = std::max(0.0f, (c.maximum - a.minimum) * 0.5f);
		const float lowerNext = std::min(0.0f, (d.minimum - b.maximum) * 0.5f);
		const float upperNext = std::max(0.0f, (d.maximum - b.minimum) * 0.5f);
		return { std::min({ b.minimum, c.minimum, b.minimum + lowerTangent / 3, c.minimum - upperNext / 3 }),
			std::max({ b.maximum, c.maximum, b.maximum + upperTangent / 3, c.maximum - lowerNext / 3 }) };
	}

	/** Bezier control hulls enclose the continuous surface for any nonnegative rise setting. */
	inline Interval QuadBounds(const Heights& heights, uint32_t quad)
	{
		Interval result{ std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest() };
		const int firstX = static_cast<int>(quad & 1) * 16;
		const int firstY = static_cast<int>(quad >> 1) * 16;
		for (int y = firstY; y < firstY + 16; ++y) {
			for (int x = firstX; x < firstX + 16; ++x) {
				std::array<Interval, 4> rows{};
				for (int row = 0; row < 4; ++row) {
					std::array<Interval, 4> samples{};
					for (int column = 0; column < 4; ++column) {
						const float value = Height(heights, x + column - 1, y + row - 1);
						samples[column] = { value, value };
					}
					rows[row] = CurveBounds(samples[0], samples[1], samples[2], samples[3]);
				}
				const auto bound = CurveBounds(rows[0], rows[1], rows[2], rows[3]);
				result.minimum = std::min(result.minimum, bound.minimum);
				result.maximum = std::max(result.maximum, bound.maximum);
			}
		}
		// Include shader arithmetic rounding and the unmodified edge transition surface.
		const float padding = std::max(1.0f, 32 * std::numeric_limits<float>::epsilon() * std::max(std::abs(result.minimum), std::abs(result.maximum)));
		result.minimum -= padding;
		result.maximum += padding;
		return result;
	}

	/** Alternating parameter orientation retains the native checkerboard diagonal at factor one. */
	inline constexpr std::array<uint16_t, PatchIndexCount> PatchIndices()
	{
		std::array<uint16_t, PatchIndexCount> result{};
		uint32_t offset = 0;
		for (uint16_t y = 0; y < 16; ++y) {
			for (uint16_t x = 0; x < 16; ++x) {
				const auto lower = static_cast<uint16_t>(y * QuadDimension + x);
				const auto right = static_cast<uint16_t>(lower + 1);
				const auto upper = static_cast<uint16_t>(lower + QuadDimension);
				const auto diagonal = static_cast<uint16_t>(upper + 1);
				const std::array<uint16_t, 4> patch = ((x ^ y) & 1) == 0 ?
				                                          std::array<uint16_t, 4>{ right, diagonal, lower, upper } :
				                                          std::array<uint16_t, 4>{ lower, right, upper, diagonal };
				for (auto vertex : patch)
					result[offset++] = vertex;
			}
		}
		return result;
	}

	/** Tests the engine's canonical two-triangle order when a CPU index copy is available. */
	inline bool HasNativeIndices(const uint16_t* indices)
	{
		uint32_t offset = 0;
		for (uint16_t y = 0; y < 16; ++y) {
			for (uint16_t x = 0; x < 16; ++x) {
				const auto lower = static_cast<uint16_t>(y * QuadDimension + x);
				const auto right = static_cast<uint16_t>(lower + 1);
				const auto upper = static_cast<uint16_t>(lower + QuadDimension);
				const auto diagonal = static_cast<uint16_t>(upper + 1);
				const std::array<uint16_t, 6> triangle = ((x ^ y) & 1) == 0 ?
				                                             std::array<uint16_t, 6>{ diagonal, upper, lower, lower, right, diagonal } :
				                                             std::array<uint16_t, 6>{ upper, lower, right, right, diagonal, upper };
				for (auto vertex : triangle)
					if (indices[offset++] != vertex)
						return false;
			}
		}
		return true;
	}
}
