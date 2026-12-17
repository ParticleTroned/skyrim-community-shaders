#pragma once

#include "TerrainTessellationConstants.h"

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
	inline constexpr float MaximumSmoothingOffset = 128.0f;
	using TerrainTessellationLimits::MaximumCurvature;
	inline constexpr std::array<int, 4> SmoothingRadiusSteps{ 0, 1, 2, 4 };
	static_assert(SmoothingRadiusSteps.back() * Spacing == TerrainTessellationLimits::MaximumSmoothingRadius);
	using Heights = std::array<float, CellDimension * CellDimension>;
	using HeightChannels = std::array<float, SmoothingRadiusSteps.size()>;
	using HeightTexture = std::array<HeightChannels, TextureDimension * TextureDimension>;

	struct Interval
	{
		float minimum;
		float maximum;
	};

	/** Matches terrain and decal admission; zero range covers every loaded quad. */
	inline bool RangeIntersects(const std::array<float, 4>& bounds, float x, float y, float range)
	{
		if (range == 0)
			return true;
		const float dx = std::clamp(x, bounds[0], bounds[2]) - x;
		const float dy = std::clamp(y, bounds[1], bounds[3]) - y;
		return dx * dx + dy * dy < range * range;
	}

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

	/** Caches discrete tent radii 0/128/256/512; only the completed two-axis filter is limited. */
	inline HeightTexture BuildHeightTexture(const Heights& heights)
	{
		HeightTexture texture{};
		for (size_t channel = 0; channel < SmoothingRadiusSteps.size(); ++channel) {
			const int steps = SmoothingRadiusSteps[channel];
			Heights horizontal{}, filtered{};
			const Heights* selected = &heights;
			if (steps != 0) {
				const double normalization = (steps + 1) * (steps + 1);
				for (int y = 0; y < static_cast<int>(CellDimension); ++y)
					for (int x = 0; x < static_cast<int>(CellDimension); ++x) {
						double sum = 0;
						for (int offset = -steps; offset <= steps; ++offset)
							sum += Height(heights, x + offset, y) * static_cast<double>(steps + 1 - std::abs(offset));
						horizontal[static_cast<size_t>(y) * CellDimension + x] = static_cast<float>(sum / normalization);
					}
				for (int y = 0; y < static_cast<int>(CellDimension); ++y)
					for (int x = 0; x < static_cast<int>(CellDimension); ++x) {
						double sum = 0;
						for (int offset = -steps; offset <= steps; ++offset)
							sum += Height(horizontal, x, y + offset) * static_cast<double>(steps + 1 - std::abs(offset));
						const auto index = static_cast<size_t>(y) * CellDimension + x;
						filtered[index] = std::clamp(static_cast<float>(sum / normalization),
							heights[index] - MaximumSmoothingOffset, heights[index] + MaximumSmoothingOffset);
					}
				selected = &filtered;
			}
			for (uint32_t y = 0; y < TextureDimension; ++y)
				for (uint32_t x = 0; x < TextureDimension; ++x)
					texture[y * TextureDimension + x][channel] = Height(*selected, static_cast<int>(x) - 1, static_cast<int>(y) - 1);
		}
		return texture;
	}

	/** Encloses every limited Hermite curve because limiting moves each tangent toward zero. */
	inline Interval CurveBounds(Interval a, Interval b, Interval c, Interval d)
	{
		const float lowerTangent = std::min(0.0f, (c.minimum - a.maximum) * (0.5f * MaximumCurvature));
		const float upperTangent = std::max(0.0f, (c.maximum - a.minimum) * (0.5f * MaximumCurvature));
		const float lowerNext = std::min(0.0f, (d.minimum - b.maximum) * (0.5f * MaximumCurvature));
		const float upperNext = std::max(0.0f, (d.maximum - b.minimum) * (0.5f * MaximumCurvature));
		return { std::min({ b.minimum, c.minimum, b.minimum + lowerTangent / 3, c.minimum - upperNext / 3 }),
			std::max({ b.maximum, c.maximum, b.maximum + upperTangent / 3, c.maximum - lowerNext / 3 }) };
	}

	inline constexpr uint32_t PatchDimension = CellDimension - 1;
	using PatchBoundsTexture = std::array<Interval, PatchDimension * PatchDimension>;

	/** Encloses all channel blends, curvature 0..2, nonnegative rise and native fades for one patch. */
	inline Interval PatchBounds(const HeightTexture& texture, uint32_t x, uint32_t y)
	{
		std::array<Interval, 4> rows{};
		for (uint32_t row = 0; row < 4; ++row) {
			std::array<Interval, 4> samples{};
			for (uint32_t column = 0; column < 4; ++column) {
				const auto& values = texture[(y + row) * TextureDimension + x + column];
				const auto [minimum, maximum] = std::minmax_element(values.begin(), values.end());
				samples[column] = { *minimum, *maximum };
			}
			rows[row] = CurveBounds(samples[0], samples[1], samples[2], samples[3]);
		}
		auto result = CurveBounds(rows[0], rows[1], rows[2], rows[3]);
		// Include shader arithmetic rounding and the unmodified edge transition surface.
		const float padding = std::max(1.0f, 32 * std::numeric_limits<float>::epsilon() * std::max(std::abs(result.minimum), std::abs(result.maximum)));
		result.minimum -= padding;
		result.maximum += padding;
		return result;
	}

	/** Builds immutable cell-wide bounds once for both engine admission and hull-shader rejection. */
	inline PatchBoundsTexture BuildPatchBounds(const HeightTexture& texture)
	{
		PatchBoundsTexture result{};
		for (uint32_t y = 0; y < PatchDimension; ++y)
			for (uint32_t x = 0; x < PatchDimension; ++x)
				result[y * PatchDimension + x] = PatchBounds(texture, x, y);
		return result;
	}

	/** Unions the same padded patch intervals consumed by the hull shader. */
	inline Interval QuadBounds(const PatchBoundsTexture& bounds, uint32_t quad)
	{
		Interval result{ std::numeric_limits<float>::max(), std::numeric_limits<float>::lowest() };
		const uint32_t firstX = (quad & 1) * 16;
		const uint32_t firstY = (quad >> 1) * 16;
		for (uint32_t y = firstY; y < firstY + 16; ++y)
			for (uint32_t x = firstX; x < firstX + 16; ++x) {
				const auto bound = bounds[y * PatchDimension + x];
				result.minimum = std::min(result.minimum, bound.minimum);
				result.maximum = std::max(result.maximum, bound.maximum);
			}
		return result;
	}

	inline Interval QuadBounds(const HeightTexture& texture, uint32_t quad)
	{
		return QuadBounds(BuildPatchBounds(texture), quad);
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
