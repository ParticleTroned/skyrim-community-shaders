#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>

namespace VRSubmitViewport
{
	/** A positive pixel rectangle and the orientation of its submitted UV bounds. */
	struct Viewport
	{
		float x{}, y{}, width{}, height{};
		bool flipX{}, flipY{};
	};

	/** Reject non-finite or empty bounds before projection or integer conversion. */
	inline bool Resolve(std::uint32_t width, std::uint32_t height,
		float u0, float v0, float u1, float v1, Viewport& result)
	{
		result = {};
		if (!width || !height || width > 16384 || height > 16384 ||
			!std::isfinite(u0) || !std::isfinite(v0) || !std::isfinite(u1) || !std::isfinite(v1))
			return false;
		u0 = std::clamp(u0, 0.0f, 1.0f);
		u1 = std::clamp(u1, 0.0f, 1.0f);
		v0 = std::clamp(v0, 0.0f, 1.0f);
		v1 = std::clamp(v1, 0.0f, 1.0f);
		if (u0 == u1 || v0 == v1)
			return false;
		result = { std::min(u0, u1) * width, std::min(v0, v1) * height,
			std::abs(u1 - u0) * width, std::abs(v1 - v0) * height, u1 < u0, v1 < v0 };
		return true;
	}
}
