#pragma once

#include <cstdint>

namespace UpscalingDetail
{
	struct HMDMaskClearConstants
	{
		uint32_t depthOffsetX = 0;
		uint32_t colorOffsetX = 0;
		uint32_t depthOffsetY = 0;
		uint32_t colorOffsetY = 0;
		uint32_t depthWidth = 0;
		uint32_t depthHeight = 0;
		uint32_t colorWidth = 0;
		uint32_t colorHeight = 0;
	};

	static_assert(sizeof(HMDMaskClearConstants) == sizeof(uint32_t) * 8u);

	HMDMaskClearConstants MakeHMDMaskClearConstants(
		uint32_t a_depthOffsetX,
		uint32_t a_colorOffsetX,
		uint32_t a_depthOffsetY,
		uint32_t a_colorOffsetY,
		uint32_t a_depthWidth,
		uint32_t a_depthHeight,
		uint32_t a_colorWidth,
		uint32_t a_colorHeight) noexcept;
}
