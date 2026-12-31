#pragma once

#include "../FoveatedCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <limits>

namespace LightLimitFixDetail
{
	struct ContactShadowRect
	{
		std::uint32_t left = 0, top = 0, right = 0, bottom = 0;
		bool Contains(std::uint32_t x, std::uint32_t y) const
		{
			return x >= left && x < right && y >= top && y < bottom;
		}
	};
	static_assert(sizeof(ContactShadowRect) == 16);

	struct ContactShadowFoveationBounds
	{
		bool enabled = false;
		std::array<ContactShadowRect, 2> eyes{};
	};

	/** Retain every cluster that either eye's lighting mask or first-person remapping can consume. */
	inline ContactShadowFoveationBounds BuildContactShadowFoveationBounds(
		std::uint32_t frameWidth, std::uint32_t height, std::uint32_t columns, std::uint32_t rows,
		float scale, float feather, float horizontalScale, const std::array<std::array<float, 2>, 2>& offsets)
	{
		ContactShadowFoveationBounds result;
		const ContactShadowRect full{ 0, 0, columns, rows };
		result.eyes = { full, full };
		constexpr auto maxDimension = static_cast<std::uint32_t>(std::numeric_limits<int>::max() / 4);
		if (frameWidth < 2 || !height || !columns || !rows || frameWidth > maxDimension || height > maxDimension ||
			columns > frameWidth / 2 || rows > height || !std::isfinite(scale) || !std::isfinite(feather) ||
			feather < 0.0f || feather > FoveatedCommon::kMaximumFeather ||
			!std::isfinite(horizontalScale) || !FoveatedCommon::IsActiveCoverage(scale))
			return result;
		for (const auto& offset : offsets)
			if (!std::isfinite(offset[0]) || !std::isfinite(offset[1]))
				return result;
		// Positive shader feathers have a minimum width; exact zero retains the hard boundary.
		feather = FoveatedCommon::GetOuterFeather(feather, feather == 0.0f);

		for (std::uint32_t eye = 0; eye < 2; ++eye) {
			const auto width = eye ? frameWidth - frameWidth / 2 : frameWidth / 2;
			const auto bounds = FoveatedCommon::BuildCenteredDispatchBounds(0, width, height,
				scale, offsets[eye][0], offsets[eye][1], feather, horizontalScale);
			// Clusters partition normalized eye UVs, rather than fixed 64-pixel intervals.
			const auto low = [](int pixel, std::uint32_t count, std::uint32_t extent) {
				return static_cast<std::uint32_t>(std::uint64_t(std::max(pixel - 1, 0)) * count / extent);
			};
			const auto high = [](int pixel, std::uint32_t count, std::uint32_t extent) {
				return static_cast<std::uint32_t>((std::uint64_t(std::min(std::uint32_t(pixel) + 1, extent)) * count + extent - 1) / extent);
			};
			result.eyes[eye] = { low(bounds.minX, columns, width), low(bounds.minY, rows, height),
				high(bounds.maxX, columns, width), high(bounds.maxY, rows, height) };
		}

		const auto& a = result.eyes[0];
		const auto& b = result.eyes[1];
		const auto area = [](const ContactShadowRect& rect) {
			return std::uint64_t(rect.right - rect.left) * (rect.bottom - rect.top);
		};
		const ContactShadowRect intersection{ std::max(a.left, b.left), std::max(a.top, b.top),
			std::max(std::max(a.left, b.left), std::min(a.right, b.right)),
			std::max(std::max(a.top, b.top), std::min(a.bottom, b.bottom)) };
		const bool centerOutside = !a.Contains(columns / 2, rows / 2) && !b.Contains(columns / 2, rows / 2);
		result.enabled = area(a) + area(b) - area(intersection) + centerOutside < std::uint64_t(columns) * rows;
		return result;
	}
}
