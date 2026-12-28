#pragma once

#include "Features/FoveatedCommon.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <limits>

namespace FoveatedExterior
{
	inline constexpr uint32_t kOutputSupportPadding = 2u;
	inline constexpr uint32_t kSharpeningInputPadding = 1u;
	inline constexpr float kDistanceTolerance = 1e-4f;

	/** Reserve a pixel for CPU/shader rounding beyond temporal and downstream filter support. */
	[[nodiscard]] inline constexpr uint32_t HistorySupportPadding(uint32_t requestedPadding, uint32_t historyPadding) noexcept
	{
		const uint32_t support = std::max(requestedPadding, historyPadding);
		return support == std::numeric_limits<uint32_t>::max() ? support : support + 1u;
	}

	/** Includes mask-distance tolerance in pixel padding; supported mask radii are at most one UV. */
	[[nodiscard]] inline uint32_t RectangularSupportPadding(uint32_t width, uint32_t height, uint32_t padding) noexcept
	{
		const uint32_t extent = std::max(width, height);
		const auto tolerancePixels = static_cast<uint32_t>(std::ceil(static_cast<double>(extent) * kDistanceTolerance));
		return static_cast<uint32_t>(std::min<uint64_t>(extent, static_cast<uint64_t>(padding) + tolerancePixels));
	}

	/** Resolved eye-local support; a default or invalid mask preserves ordinary processing. */
	struct Mask
	{
		float scale = 0.0f;
		float feather = 0.0f;
		float horizontalScale = 1.0f;
		float2 offset{};

		[[nodiscard]] bool IsValid() const noexcept
		{
			return scale >= FoveatedCommon::kCenterScaleMin && scale <= FoveatedCommon::kCenterScaleMax &&
			       feather >= 0.0f && feather <= FoveatedCommon::kMaximumFeather &&
			       horizontalScale >= FoveatedCommon::kCenterHorizontalScaleMin && horizontalScale <= FoveatedCommon::kCenterHorizontalScaleMax &&
			       offset.x >= FoveatedCommon::kMaskOffsetMin && offset.x <= FoveatedCommon::kMaskOffsetMax &&
			       offset.y >= FoveatedCommon::kMaskOffsetMin && offset.y <= FoveatedCommon::kMaskOffsetMax;
		}
	};

	/** Rejects only rectangles whose padded pixel-centre footprint cannot touch visible support. */
	[[nodiscard]] inline bool RectIsOutsideProtectedMask(uint32_t minX, uint32_t minY, uint32_t maxX, uint32_t maxY,
		uint32_t width, uint32_t height, const Mask& mask, uint32_t padding = kOutputSupportPadding) noexcept
	{
		if (!mask.IsValid() || !width || !height || minX >= maxX || minY >= maxY || maxX > width || maxY > height)
			return false;

		const float pad = static_cast<float>(padding);
		const float minU = (static_cast<float>(minX) + 0.5f - pad) / static_cast<float>(width);
		const float minV = (static_cast<float>(minY) + 0.5f - pad) / static_cast<float>(height);
		const float maxU = (static_cast<float>(maxX) - 0.5f + pad) / static_cast<float>(width);
		const float maxV = (static_cast<float>(maxY) - 0.5f + pad) / static_cast<float>(height);
		const float nearestU = std::clamp(std::clamp(0.5f + mask.offset.x, 0.0f, 1.0f), minU, maxU);
		const float nearestV = std::clamp(std::clamp(0.5f + mask.offset.y, 0.0f, 1.0f), minV, maxV);
		const float radius = mask.scale * 0.5f;
		const float normalizedFeather = mask.feather <= 0.0f ? 0.0f : std::max(mask.feather, FoveatedCommon::kMinimumFeather) / radius;
		return FoveatedCommon::MaskDistanceUV(nearestU, nearestV, mask.scale, mask.horizontalScale, mask.offset.x, mask.offset.y) >
		       1.0f + normalizedFeather + kDistanceTolerance;
	}
}
