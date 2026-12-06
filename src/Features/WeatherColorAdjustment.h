#pragma once

#include "Utils/Finite.h"
#include "WeatherColorGrading.h"

#include <array>
#include <cmath>

/** Owns one live weather-colour scale between engine colour updates. */
template <class Color>
class WeatherColorAdjustment
{
public:
	/** Publishes a finite replacement while preserving another writer's later edits. */
	void Set(const void* a_owner, Color& a_color, Color a_adjusted) noexcept
	{
		Restore(a_owner, a_color);
		if (!a_owner || a_color == a_adjusted || !Util::IsFinite(a_adjusted[0]) ||
			!Util::IsFinite(a_adjusted[1]) || !Util::IsFinite(a_adjusted[2]))
			return;
		source = a_color;
		applied = a_adjusted;
		owner = a_owner;
		a_color = applied;
	}

	/** Removes our last scale only while the same live object still contains our output. */
	void Restore(const void* a_owner, Color& a_color) noexcept
	{
		if (owner == a_owner && owner && a_color == applied)
			a_color = source;
		owner = nullptr;
	}

	/** Applies a bounded scale without accumulating it or replacing a later external edit. */
	void Apply(const void* a_owner, Color& a_color, float a_scale) noexcept
	{
		Restore(a_owner, a_color);
		const float scale = Util::ClampFinite(a_scale, 0.0f, 2.0f, 1.0f);
		if (!a_owner || scale == 1.0f)
			return;

		const auto adjusted = a_color * scale;
		if (!Util::IsFinite(adjusted[0]) || !Util::IsFinite(adjusted[1]) || !Util::IsFinite(adjusted[2]))
			return;
		source = a_color;
		applied = adjusted;
		owner = a_owner;
		a_color = adjusted;
	}

	/** Grades a live sky colour while retaining the engine's source for the next update. */
	void ApplyGrade(const void* a_owner, Color& a_color, float a_scale, float a_curve, const std::array<float, 3>& a_tint) noexcept
	{
		Restore(a_owner, a_color);
		if (!a_owner || (a_scale == 1.0f && a_curve == 1.0f && a_tint == std::array{ 1.0f, 1.0f, 1.0f }))
			return;
		const auto grade = WeatherColorGrading::Sanitize({ a_scale, a_curve, a_tint });
		if (grade == WeatherColorGrading::Grade{})
			return;
		if (const auto adjusted = WeatherColorGrading::Apply(a_color, grade))
			Set(a_owner, a_color, *adjusted);
	}

private:
	const void* owner = nullptr;
	Color source{};
	Color applied{};
};
