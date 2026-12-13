#pragma once

#include <algorithm>
#include <cmath>
#include <nlohmann/json.hpp>
#include <stdexcept>

namespace MenuUI
{
	/** Background layers only; -1 retains the theme's inherited opacity. */
	struct SurfaceOpacity
	{
		float Header = 0.0f;
		float Background = -1.0f;
		float Content = -1.0f;

		/** Resolve saved overrides without allowing invalid alpha into draw commands. */
		static float Resolve(float value, float inherited)
		{
			const float alpha = std::isfinite(value) && value >= 0 ? value : inherited;
			return std::isfinite(alpha) ? std::clamp(alpha, 0.0f, 1.0f) : 0.0f;
		}

		/** Validate the entire partial update before changing any layer. */
		bool Apply(const nlohmann::json& values)
		{
			if (!values.is_object())
				return false;
			auto candidate = *this;
			for (const auto& [key, value] : values.items()) {
				float* field = key == "Header" ? &candidate.Header : key == "Background" ? &candidate.Background :
				                                                 key == "Content"        ? &candidate.Content :
				                                                                           nullptr;
				if (!field || !value.is_number())
					return false;
				const double number = value.get<double>();
				if (!std::isfinite(number) || (number != -1 && (number < 0 || number > 1)))
					return false;
				*field = static_cast<float>(number);
			}
			*this = candidate;
			return true;
		}
	};

	inline void to_json(nlohmann::json& value, const SurfaceOpacity& settings)
	{
		value = { { "Header", settings.Header }, { "Background", settings.Background }, { "Content", settings.Content } };
	}

	inline void from_json(const nlohmann::json& value, SurfaceOpacity& settings)
	{
		SurfaceOpacity candidate;
		if (!candidate.Apply(value))
			throw std::invalid_argument("SurfaceOpacity requires Header, Background or Content values in [0,1], or -1 to inherit the theme");
		settings = candidate;
	}
}
