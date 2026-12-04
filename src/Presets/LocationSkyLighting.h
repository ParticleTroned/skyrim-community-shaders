#pragma once

#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace Presets::LocationSkyLighting
{
	inline constexpr float MaxShadowElevation = 45.0f;
	inline constexpr float MaxHorizonFadeHours = 1.5f;

	struct Field
	{
		std::string_view name;
		float minimum;
		float maximum;
	};
	inline constexpr std::array Fields{
		Field{ "MinShadowElevation", 0, MaxShadowElevation }, Field{ "HorizonFadeHours", 0, MaxHorizonFadeHours },
		Field{ "HorizonFadeElevation", 0, 45 }, Field{ "HorizonElevation", -10, 0 },
		Field{ "ShadowTransitionDuration", 0, 600 }, Field{ "NewMoonIntensity", 0, 1 },
		Field{ "CrescentMoonIntensity", 0, 1 }, Field{ "FullMoonIntensity", 0, 1 }
	};

	/** Empty objects inherit all fields; supplied values are absolute overrides. */
	inline bool Validate(const nlohmann::json& values, std::string& error)
	{
		if (!values.is_object() || values.size() > Fields.size()) {
			error = "Sky lighting must be an object containing at most eight supported settings";
			return false;
		}
		for (const auto& [key, value] : values.items()) {
			const auto field = std::ranges::find(Fields, key, &Field::name);
			if (field == Fields.end() || !value.is_number() || !Util::IsFinite(value.get<double>()) ||
				value.get<double>() < field->minimum || value.get<double>() > field->maximum) {
				error = "Invalid sky lighting setting: " + key;
				return false;
			}
		}
		return true;
	}
}
