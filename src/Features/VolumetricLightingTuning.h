#pragma once

#include <algorithm>
#include <array>
#include <cmath>

namespace VolumetricLightingTuning
{
	inline constexpr float kShaftIntensityMax = 3.0f;
	inline constexpr float kOpacityMax = 2.0f;
	inline constexpr float kSaturationMax = 4.0f;
	inline constexpr float kFloatEpsilon = 1e-4f;

	struct Profile
	{
		float ShaftIntensity = 1.0f;
		float Opacity = 1.0f;
		float Saturation = 1.0f;
		float CustomColorContribution = 0.0f;
		float CustomColorRed = 1.0f;
		float CustomColorGreen = 1.0f;
		float CustomColorBlue = 1.0f;

		bool operator==(const Profile&) const = default;
	};

	struct ProfileField
	{
		const char* name;
		const char* legacyName;
		const char* label;
		float Profile::* member;
		float maximum;
		const char* tooltip;
	};
	inline constexpr std::array kProfileFields{
		ProfileField{ "ShaftIntensity", "GodrayShaftIntensity", "Godray Intensity", &Profile::ShaftIntensity, kShaftIntensityMax, "Brightness of light shafts. 1 is unchanged; 0 removes shafts while retaining broad haze." },
		ProfileField{ "Opacity", "GodrayOpacity", "Godray Opacity", &Profile::Opacity, kOpacityMax, "Makes light shafts fainter or fuller. 1 is unchanged; 0 removes shafts. Does not change broad haze." },
		ProfileField{ "Saturation", "GodraySaturation", "Godray Saturation", &Profile::Saturation, kSaturationMax, "Colour strength of light shafts before custom colour is mixed in. 0 removes the original colour; 1 leaves it unchanged." },
		ProfileField{ "CustomColorContribution", "CustomColorContribution", "Custom Colour Contribution", &Profile::CustomColorContribution, 1.0f, "Blends light shafts toward the custom colour below. 0 keeps the original colour; 1 replaces it." },
		ProfileField{ "CustomColorRed", "CustomColorRed", "Custom Colour Red", &Profile::CustomColorRed, 1.0f, "Red in the custom shaft colour. Has no effect when Custom Colour Contribution is 0." },
		ProfileField{ "CustomColorGreen", "CustomColorGreen", "Custom Colour Green", &Profile::CustomColorGreen, 1.0f, "Green in the custom shaft colour. Has no effect when Custom Colour Contribution is 0." },
		ProfileField{ "CustomColorBlue", "CustomColorBlue", "Custom Colour Blue", &Profile::CustomColorBlue, 1.0f, "Blue in the custom shaft colour. Has no effect when Custom Colour Contribution is 0." }
	};

	inline float ClampFinite(float a_value, float a_min, float a_max, float a_fallback)
	{
		if (!std::isfinite(a_value))
			a_value = a_fallback;
		return std::clamp(a_value, a_min, a_max);
	}

	inline bool IsNear(float a_value, float a_target, float a_epsilon = kFloatEpsilon)
	{
		return std::abs(a_value - a_target) <= a_epsilon;
	}

	inline Profile SanitizeProfile(const Profile& a_profile)
	{
		auto result = a_profile;
		result.ShaftIntensity = ClampFinite(result.ShaftIntensity, 0.0f, kShaftIntensityMax, 1.0f);
		result.Opacity = ClampFinite(result.Opacity, 0.0f, kOpacityMax, 1.0f);
		result.Saturation = ClampFinite(result.Saturation, 0.0f, kSaturationMax, 1.0f);
		result.CustomColorContribution = ClampFinite(result.CustomColorContribution, 0.0f, 1.0f, 0.0f);
		result.CustomColorRed = ClampFinite(result.CustomColorRed, 0.0f, 1.0f, 1.0f);
		result.CustomColorGreen = ClampFinite(result.CustomColorGreen, 0.0f, 1.0f, 1.0f);
		result.CustomColorBlue = ClampFinite(result.CustomColorBlue, 0.0f, 1.0f, 1.0f);
		return result;
	}

	/** Multiplies tuning and overlays custom colour without changing the authored profile. */
	inline Profile ComposeProfiles(const Profile& a_base, const Profile& a_layer)
	{
		auto result = SanitizeProfile(a_base);
		const auto layer = SanitizeProfile(a_layer);
		result.ShaftIntensity *= layer.ShaftIntensity;
		result.Opacity *= layer.Opacity;
		result.Saturation *= layer.Saturation;
		if (layer.CustomColorContribution > 0.0f) {
			const float baseWeight = result.CustomColorContribution * (1.0f - layer.CustomColorContribution);
			const float amount = baseWeight + layer.CustomColorContribution;
			result.CustomColorRed = (result.CustomColorRed * baseWeight + layer.CustomColorRed * layer.CustomColorContribution) / amount;
			result.CustomColorGreen = (result.CustomColorGreen * baseWeight + layer.CustomColorGreen * layer.CustomColorContribution) / amount;
			result.CustomColorBlue = (result.CustomColorBlue * baseWeight + layer.CustomColorBlue * layer.CustomColorContribution) / amount;
			result.CustomColorContribution = amount;
		}
		return SanitizeProfile(result);
	}

	inline float ApplyOpacityCurve(float a_value, float a_opacity)
	{
		// This reference curve stays aligned with the final volumetric composite shader.
		const float value = std::max(std::isfinite(a_value) ? a_value : 0.0f, 0.0f);
		const float opacity = ClampFinite(a_opacity, 0.0f, kOpacityMax, 1.0f);
		if (opacity <= kFloatEpsilon)
			return 0.0f;
		if (IsNear(opacity, 1.0f))
			return value;

		const float bounded = std::min(value, 1.0f);
		const float shaped = 1.0f - std::pow(std::max(1.0f - bounded, 0.0f), opacity);
		return shaped + std::max(value - 1.0f, 0.0f) * opacity;
	}
}
