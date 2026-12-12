#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace UnifiedWaterBounds
{
	inline constexpr int32_t MaxWorldspaceCells = 512;
	inline constexpr int32_t FlowTilePixels = 64;

	struct CellBounds
	{
		int32_t minX{}, minY{}, maxX{}, maxY{};
	};

	/// Reject invalid world coordinates before floating-point conversion can overflow.
	inline bool TryCellCoordinate(float coordinate, int32_t& cell)
	{
		if (!std::isfinite(coordinate) || coordinate == std::numeric_limits<float>::min() ||
			std::abs(coordinate) == std::numeric_limits<float>::max())
			return false;
		const double value = std::floor(static_cast<double>(coordinate) / 4096.0);
		if (value < std::numeric_limits<int32_t>::min() || value > std::numeric_limits<int32_t>::max())
			return false;
		cell = static_cast<int32_t>(value);
		return true;
	}

	/// Convert the world's exclusive maximum to inclusive cell bounds without overflow.
	inline bool TryCellBounds(float minX, float minY, float maxX, float maxY, CellBounds& bounds)
	{
		CellBounds candidate;
		if (!TryCellCoordinate(minX, candidate.minX) || !TryCellCoordinate(minY, candidate.minY) ||
			!TryCellCoordinate(maxX, candidate.maxX) || !TryCellCoordinate(maxY, candidate.maxY) ||
			candidate.maxX == std::numeric_limits<int32_t>::min() || candidate.maxY == std::numeric_limits<int32_t>::min())
			return false;
		--candidate.maxX;
		--candidate.maxY;
		if (candidate.maxX < candidate.minX || candidate.maxY < candidate.minY)
			return false;
		bounds = candidate;
		return true;
	}

	/// Flow files use an exclusive upper scan limit; keep that convention within a bounded intersection.
	inline bool ClampFlowScanBounds(CellBounds& bounds, bool& clamped)
	{
		constexpr int32_t radius = MaxWorldspaceCells / 2;
		const CellBounds limited{ std::max(bounds.minX, -radius), std::max(bounds.minY, -radius),
			std::min(bounds.maxX, radius), std::min(bounds.maxY, radius) };
		clamped = limited.minX != bounds.minX || limited.minY != bounds.minY || limited.maxX != bounds.maxX || limited.maxY != bounds.maxY;
		bounds = limited;
		return bounds.minX < bounds.maxX && bounds.minY < bounds.maxY;
	}

	/// Compute a positive inclusive extent using wide arithmetic before allocation.
	inline bool TryExtent(int32_t minimum, int32_t maximum, int32_t limit, int32_t& extent)
	{
		const int64_t value = static_cast<int64_t>(maximum) - minimum + 1;
		if (value <= 0 || value > limit)
			return false;
		extent = static_cast<int32_t>(value);
		return true;
	}
}
