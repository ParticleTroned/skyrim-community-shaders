#pragma once

#include "Utils/Finite.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <nlohmann/json.hpp>
#include <string>
#include <string_view>

namespace SkySyncSettings
{
	struct Number
	{
		std::string_view name;
		float minimum;
		float maximum;
		bool integer = false;
	};
	inline constexpr std::array Numbers{
		Number{ "MoonLightSource", 0, 2, true }, Number{ "SunPath", 0, 3, true },
		Number{ "CustomAngle", -90, 90 },
		Number{ "SunriseBeginOffset", -5, 5 }, Number{ "SunriseEndOffset", -5, 5 },
		Number{ "SunsetBeginOffset", -5, 5 }, Number{ "SunsetEndOffset", -5, 5 },
		Number{ "MinShadowElevation", 0, 45 }, Number{ "HorizonFadeHours", 0, 1.5f },
		Number{ "HorizonFadeElevation", 0, 45 }, Number{ "HorizonElevation", -10, 0 },
		Number{ "ShadowTransitionDuration", 0, 600 },
		Number{ "NewMoonIntensity", 0, 1 }, Number{ "CrescentMoonIntensity", 0, 1 }, Number{ "FullMoonIntensity", 0, 1 }
	};
	inline constexpr std::array<std::string_view, 5> Booleans{
		"Enabled", "UseAlternateSunPath", "EnableSunLensFlare", "DimSunlightUnderHorizon", "DimVolumetricLighting"
	};

	/** Validates the complete partial edit before any live setting is changed. */
	inline bool Validate(const nlohmann::json& patch, std::string& error)
	{
		if (!patch.is_object() || patch.empty() || patch.size() > Numbers.size() + Booleans.size()) {
			error = "Sky Sync settings must be a nonempty object of supported settings";
			return false;
		}
		for (const auto& [key, value] : patch.items()) {
			if (std::ranges::find(Booleans, key) != Booleans.end()) {
				if (value.is_boolean())
					continue;
			} else if (const auto field = std::ranges::find(Numbers, key, &Number::name); field != Numbers.end() && value.is_number()) {
				const double number = value.get<double>();
				if (Util::IsFinite(number) && number >= field->minimum && number <= field->maximum &&
					(!field->integer || value.is_number_integer()))
					continue;
			}
			error = "Invalid Sky Sync setting: " + key;
			return false;
		}
		return true;
	}

	/** Describes the same bounds enforced by Validate, for automation clients. */
	inline nlohmann::json Schema()
	{
		nlohmann::json properties = nlohmann::json::object();
		for (const auto& field : Numbers)
			properties[std::string(field.name)] = { { "type", field.integer ? "integer" : "number" }, { "minimum", field.minimum }, { "maximum", field.maximum } };
		for (const auto field : Booleans)
			properties[std::string(field)] = { { "type", "boolean" } };
		return { { "type", "object" }, { "minProperties", 1 }, { "additionalProperties", false }, { "properties", std::move(properties) } };
	}
}
