#pragma once

#include "Features/Upscaling.h"
#include <algorithm>
#include <array>
#include <cstdint>

namespace UpscalingDetail
{
	struct VRStereoEyeRegion
	{
		uint32_t minX = 0;
		uint32_t minY = 0;
		uint32_t width = 0;
		uint32_t height = 0;

		[[nodiscard]] bool IsValid() const
		{
			return width > 0 && height > 0;
		}

		[[nodiscard]] uint32_t MaxX() const
		{
			return minX + width;
		}

		[[nodiscard]] uint32_t MaxY() const
		{
			return minY + height;
		}

		[[nodiscard]] D3D11_BOX ToClampedD3DBox(uint32_t textureWidth, uint32_t textureHeight) const
		{
			const uint32_t left = std::min(minX, textureWidth);
			const uint32_t top = std::min(minY, textureHeight);
			return {
				left,
				top,
				0,
				std::min(MaxX(), textureWidth),
				std::min(MaxY(), textureHeight),
				1
			};
		}
	};

	struct VRStereoLayout
	{
		std::array<VRStereoEyeRegion, 2> eyes{};
		uint32_t width = 0;
		uint32_t height = 0;

		[[nodiscard]] bool IsValid() const
		{
			return width > 0 && height > 0 && eyes[0].IsValid() && eyes[1].IsValid();
		}
	};

	VRStereoLayout ResolveVRSideBySideStereoLayout(uint32_t eyeWidth, uint32_t eyeHeight);

	bool InputBoundsMatchCombinedStereoEye(
		const vr::VRTextureBounds_t* a_inputBounds,
		uint32_t a_eyeIndex);

	bool InputBoundsMatchFullTexture(const vr::VRTextureBounds_t* a_inputBounds);
}
