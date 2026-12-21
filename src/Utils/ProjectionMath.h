#pragma once

namespace Util::ProjectionMath
{
	/** Screen-to-view coefficients, with an optional packed-stereo x scale for pixel sizes. */
	struct ScreenToViewTransform
	{
		float mulX;
		float mulY;
		float addX;
		float addY;
	};

	/** Includes off-axis projection offsets; packed stereo doubles only the pixel-size x scale. */
	constexpr ScreenToViewTransform MakeScreenToView(float proj00, float proj11, float proj02, float proj12, bool sideBySide)
	{
		ScreenToViewTransform transform{
			2.0f / proj00,
			-2.0f / proj11,
			-(1.0f + proj02) / proj00,
			(1.0f - proj12) / proj11,
		};
		if (sideBySide)
			transform.mulX *= 2.0f;
		return transform;
	}
}
