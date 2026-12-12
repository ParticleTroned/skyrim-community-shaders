#pragma once

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>

namespace Util::PrecipitationFade
{
	/** Match the native precipitation thresholds, including the endpoint margins. */
	inline float Threshold(std::uint8_t value, bool outgoing, bool isAE)
	{
		// AE folds the byte conversion differently from SE/VR and for each direction.
		const float fade = isAE ? value * std::bit_cast<float>(outgoing ? 0x3B805F9BU : 0x3B805F9CU) :
		                          value * (1.0f / 255.0f) * 0.999f;
		return outgoing ? fade + 0.001f : fade;
	}

	/** Preserve a bounded weather blend for drying; invalid progress selects the current weather. */
	inline float WeatherWeight(float progress)
	{
		return std::isfinite(progress) ? std::clamp(progress, 0.0f, 1.0f) : 1.0f;
	}

	/** Incoming rain starts at its authored threshold and reaches full strength at completion. */
	inline float Incoming(std::uint8_t beginFadeIn, float progress, bool isAE)
	{
		if (!std::isfinite(progress))
			return 0.0f;
		const float start = Threshold(beginFadeIn, false, isAE);
		if (progress <= start)
			return 0.0f;
		if (progress >= 1.0f)
			return 1.0f;
		return (progress - start) / (1.0f - start);
	}

	/** Outgoing rain reaches zero at its authored endpoint, independently of surface drying. */
	inline float Outgoing(std::uint8_t endFadeOut, float progress, bool isAE)
	{
		if (!std::isfinite(progress))
			return 0.0f;
		const float end = Threshold(endFadeOut, true, isAE);
		if (progress >= end)
			return 0.0f;
		if (progress <= 0.0f)
			return 1.0f;
		return (end - progress) / end;
	}
}
