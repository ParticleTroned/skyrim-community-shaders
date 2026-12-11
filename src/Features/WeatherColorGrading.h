#pragma once

#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <optional>

namespace WeatherColorGrading
{
	struct Grade
	{
		float scale = 1.0f;
		float curve = 1.0f;
		std::array<float, 3> tint{ 1.0f, 1.0f, 1.0f };
		bool operator==(const Grade&) const = default;
	};

	/** Only identical linear grades commute with weather-colour blending. */
	inline bool CanBlendAfterGrading(const Grade& from, const Grade& to) noexcept
	{
		return from == to && from.curve == 1.0f;
	}

	/** Bounds one CPU weather-colour grade before evaluation. */
	inline Grade Sanitize(Grade grade, float maxScale = 5.0f) noexcept
	{
		grade.scale = Util::ClampFinite(grade.scale, 0.0f, maxScale, 1.0f);
		grade.curve = Util::ClampFinite(grade.curve, 0.1f, 4.0f, 1.0f);
		for (auto& value : grade.tint)
			value = Util::ClampFinite(value, 0.0f, 2.0f, 1.0f);
		return grade;
	}

	/** Evaluates a sanitized grade, retaining the caller's previous value on failure. */
	template <class Color>
	std::optional<Color> Apply(Color color, const Grade& grade) noexcept
	{
		for (std::size_t i = 0; i < 3; ++i) {
			if (!Util::IsFinite(color[i]))
				return std::nullopt;
			if (grade.scale == 0.0f || grade.tint[i] == 0.0f)
				color[i] = 0.0f;
			else {
				if (grade.curve != 1.0f)
					color[i] = std::pow(std::max(color[i], 0.0f), grade.curve);
				color[i] *= grade.scale * grade.tint[i];
			}
			if (!Util::IsFinite(color[i]))
				return std::nullopt;
		}
		return color;
	}

	/** Corrects a live grade using endpoint output, with bounded gain and a dark-reference fallback. */
	template <class Color>
	Color Correct(Color live, const Color& reference, const Color& target) noexcept
	{
		constexpr float minReference = 1e-4f;
		constexpr float maxCorrection = 8.0f;
		auto corrected = live;
		for (std::size_t i = 0; i < 3; ++i) {
			if (!Util::IsFinite(reference[i]) || !Util::IsFinite(target[i]) || target[i] < 0.0f)
				return live;
			if (reference[i] > minReference)
				corrected[i] *= std::clamp(target[i] / reference[i], 0.0f, maxCorrection);
			if (!Util::IsFinite(corrected[i]))
				return live;
		}
		return corrected;
	}
}
