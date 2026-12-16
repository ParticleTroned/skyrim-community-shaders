#include "WaterAppearance.h"
#include "Menu/SettingsPage.h"

#include <algorithm>
#include <cmath>

#include "Utils/Finite.h"
#include "Utils/UI.h"

namespace
{
	constexpr float kWaterBrightnessMin = WaterAppearance::kWaterBrightnessMin;
	constexpr float kWaterBrightnessMax = WaterAppearance::kWaterBrightnessMax;
	constexpr float kWaterAmountMin = WaterAppearance::kWaterAmountMin;
	constexpr float kWaterAmountMax = WaterAppearance::kWaterAmountMax;
	constexpr float kWaterSunSpecularMax = WaterAppearance::kWaterSunSpecularMax;
	constexpr float kWaterFresnelMin = WaterAppearance::kWaterFresnelMin;
	constexpr float kWaterFresnelMax = WaterAppearance::kWaterFresnelMax;
	constexpr float kCausticsTilingMin = WaterAppearance::kCausticsTilingMin;
	constexpr float kCausticsTilingMax = WaterAppearance::kCausticsTilingMax;
	constexpr float kCausticsSpeedMax = WaterAppearance::kCausticsSpeedMax;

	void DrawTooltip(const char* a_text)
	{
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", a_text);
	}

	void DrawWaterSlider(
		const char* a_label,
		float& a_value,
		float a_min,
		float a_max,
		const char* a_tooltip)
	{
		Util::Widgets::SliderFloat(
			a_label,
			&a_value,
			a_min,
			a_max,
			"%.2f",
			ImGuiSliderFlags_AlwaysClamp);
		DrawTooltip(a_tooltip);
	}

	bool HasIdentityValues(const WaterAppearance::Profile& a_profile)
	{
		return a_profile.WaterBrightness == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.GlobalReflectionAmount == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.RefractionAmount == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.SunSpecularMultiplier == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.WaveAmplitude == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.FresnelMin == WaterAppearance::Profile::kIdentityFresnelMin &&
		       a_profile.FresnelMax == WaterAppearance::Profile::kIdentityFresnelMax &&
		       a_profile.Muddiness == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.CausticsStrength == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.CausticsTiling == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.CausticsSpeed == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.CausticsDispersion == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.ParallaxStrength == WaterAppearance::Profile::kIdentityScale &&
		       a_profile.ParallaxQuality == WaterAppearance::Profile::kDefaultParallaxQuality;
	}
}

void WaterAppearance::DrawProfileControls(Profile& a_profile)
{
	SanitizeProfile(a_profile);
	DrawWaterSlider(
		"Water Brightness",
		a_profile.WaterBrightness,
		kWaterBrightnessMin,
		kWaterBrightnessMax,
		"Brightness of the water, including its fog and light reflections. 1 is unchanged; 0 makes the water black.");
	SanitizeProfile(a_profile);
}

void WaterAppearance::DrawWaveAmplitudeControl(Profile& a_profile)
{
	SanitizeProfile(a_profile);
	DrawWaterSlider(
		"Base Wave Amplitude",
		a_profile.WaveAmplitude,
		kWaterAmountMin,
		kWaterAmountMax,
		"Wave strength before wind adjustments. 1 is unchanged. Wind off keeps it fixed; the combined wave strength is capped at 2.");
	SanitizeProfile(a_profile);
}

void WaterAppearance::DrawReflectionControls(Profile& a_profile)
{
	SanitizeProfile(a_profile);

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Surface reflectance");
	DrawWaterSlider(
		"Fresnel Minimum",
		a_profile.FresnelMin,
		kWaterFresnelMin,
		a_profile.FresnelMax,
		"Reflection strength when looking down toward the water. Higher values make more reflection visible at this angle.");
	DrawWaterSlider(
		"Fresnel Maximum",
		a_profile.FresnelMax,
		a_profile.FresnelMin,
		kWaterFresnelMax,
		"Reflection strength when looking across the water. Higher values make more reflection visible at this angle.");

	MenuUI::SectionHeading("Reflection strength");
	DrawWaterSlider(
		"Global Reflection Amount",
		a_profile.GlobalReflectionAmount,
		kWaterAmountMin,
		kWaterAmountMax,
		"Strength of scenery reflected in water. 1 is unchanged; 0 removes these reflections. Direct sun and moon highlights are separate.");
	DrawWaterSlider(
		"Sun Specular Multiplier",
		a_profile.SunSpecularMultiplier,
		kWaterAmountMin,
		kWaterSunSpecularMax,
		"Strength of direct sun and moon highlights on water. 1 is unchanged; 0 removes them. Moon Reflection Strength also applies at night.");

	SanitizeProfile(a_profile);
}

void WaterAppearance::DrawClarityControls(Profile& a_profile)
{
	SanitizeProfile(a_profile);

	DrawWaterSlider(
		"Refraction Amount",
		a_profile.RefractionAmount,
		kWaterAmountMin,
		kWaterAmountMax,
		"Distortion of scenery seen through water. 1 is unchanged; 0 removes the distortion.");
	DrawWaterSlider(
		"Muddiness",
		a_profile.Muddiness,
		kWaterAmountMin,
		kWaterAmountMax,
		"How much water colour obscures underwater scenery. 1 is unchanged; lower looks clearer and higher looks muddier.");

	SanitizeProfile(a_profile);
}

void WaterAppearance::DrawCausticsControls(Profile& a_profile)
{
	SanitizeProfile(a_profile);
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionPanelScope::BeginSection();

	DrawWaterSlider("Caustics Strength", a_profile.CausticsStrength, kWaterAmountMin, kWaterAmountMax,
		"Strength of underwater light patterns. 1 is unchanged; 0 removes them. Requires water caustics.");
	const auto disabled = Util::DisableGuard(a_profile.CausticsStrength <= 0.0f);
	DrawWaterSlider("Caustics Tiling", a_profile.CausticsTiling, kCausticsTilingMin, kCausticsTilingMax,
		"Higher values make the caustics pattern smaller and repeat more often.");
	DrawWaterSlider("Caustics Speed", a_profile.CausticsSpeed, kWaterAmountMin, kCausticsSpeedMax,
		"Scales caustics animation speed. Zero freezes the pattern.");
	DrawWaterSlider("Caustics Color Dispersion", a_profile.CausticsDispersion, kWaterAmountMin, kWaterAmountMax,
		"Scales the color separation in caustics. Zero removes color separation.");

	SanitizeProfile(a_profile);
}

void WaterAppearance::DrawParallaxControls(Profile& a_profile)
{
	SanitizeProfile(a_profile);
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionPanelScope::BeginSection();

	DrawWaterSlider("Parallax Strength", a_profile.ParallaxStrength, kWaterAmountMin, kWaterAmountMax,
		"Scales the apparent depth of water waves, including flowmaps. Zero disables water parallax.");
	const auto disabled = Util::DisableGuard(a_profile.ParallaxStrength <= 0.0f);
	Util::Widgets::SliderInt("Parallax Quality", &a_profile.ParallaxQuality, Profile::kMinParallaxQuality, Profile::kMaxParallaxQuality, "%d", ImGuiSliderFlags_AlwaysClamp);
	DrawTooltip("Detail of water-wave depth. 16 is the default; higher values can reduce performance. VR peripheral detail settings still apply.");

	SanitizeProfile(a_profile);
}

WaterAppearance::Settings WaterAppearance::GetCommonBufferData(const Profile& a_profile)
{
	auto profile = a_profile;
	SanitizeProfile(profile);

	return {
		static_cast<uint>(!HasIdentityValues(profile)),
		profile.WaterBrightness,
		profile.GlobalReflectionAmount,
		profile.RefractionAmount,
		profile.SunSpecularMultiplier,
		profile.WaveAmplitude,
		profile.FresnelMin,
		profile.FresnelMax,
		profile.Muddiness,
		profile.CausticsStrength,
		profile.CausticsTiling,
		profile.CausticsSpeed,
		profile.CausticsDispersion,
		profile.ParallaxStrength,
		static_cast<uint>(profile.ParallaxQuality)
	};
}

WaterAppearance::Profile WaterAppearance::LerpProfiles(const Profile& a_a, const Profile& a_b, float a_t)
{
	auto from = a_a;
	auto to = a_b;
	SanitizeProfile(from);
	SanitizeProfile(to);

	const float t = Util::ClampFinite(a_t, 0.0f, 1.0f, 0.0f);
	const auto lerp = [&](float a_start, float a_end) {
		return std::lerp(a_start, a_end, t);
	};

	Profile result{
		lerp(from.WaterBrightness, to.WaterBrightness),
		lerp(from.GlobalReflectionAmount, to.GlobalReflectionAmount),
		lerp(from.RefractionAmount, to.RefractionAmount),
		lerp(from.SunSpecularMultiplier, to.SunSpecularMultiplier),
		lerp(from.WaveAmplitude, to.WaveAmplitude),
		lerp(from.FresnelMin, to.FresnelMin),
		lerp(from.FresnelMax, to.FresnelMax),
		lerp(from.Muddiness, to.Muddiness),
		lerp(from.CausticsStrength, to.CausticsStrength),
		lerp(from.CausticsTiling, to.CausticsTiling),
		lerp(from.CausticsSpeed, to.CausticsSpeed),
		lerp(from.CausticsDispersion, to.CausticsDispersion),
		lerp(from.ParallaxStrength, to.ParallaxStrength),
		static_cast<int>(std::lround(lerp(static_cast<float>(from.ParallaxQuality), static_cast<float>(to.ParallaxQuality))))
	};
	SanitizeProfile(result);
	return result;
}

void WaterAppearance::SanitizeProfile(Profile& a_profile)
{
	const Profile defaults{};
	a_profile.WaterBrightness = Util::ClampFinite(
		a_profile.WaterBrightness,
		kWaterBrightnessMin,
		kWaterBrightnessMax,
		defaults.WaterBrightness);
	a_profile.GlobalReflectionAmount = Util::ClampFinite(
		a_profile.GlobalReflectionAmount,
		kWaterAmountMin,
		kWaterAmountMax,
		defaults.GlobalReflectionAmount);
	a_profile.RefractionAmount = Util::ClampFinite(
		a_profile.RefractionAmount,
		kWaterAmountMin,
		kWaterAmountMax,
		defaults.RefractionAmount);
	a_profile.SunSpecularMultiplier = Util::ClampFinite(
		a_profile.SunSpecularMultiplier,
		kWaterAmountMin,
		kWaterSunSpecularMax,
		defaults.SunSpecularMultiplier);
	a_profile.WaveAmplitude = Util::ClampFinite(
		a_profile.WaveAmplitude,
		kWaterAmountMin,
		kWaterAmountMax,
		defaults.WaveAmplitude);
	a_profile.FresnelMin = Util::ClampFinite(
		a_profile.FresnelMin,
		kWaterFresnelMin,
		kWaterFresnelMax,
		defaults.FresnelMin);
	a_profile.FresnelMax = Util::ClampFinite(
		a_profile.FresnelMax,
		kWaterFresnelMin,
		kWaterFresnelMax,
		defaults.FresnelMax);
	a_profile.FresnelMin = std::min(a_profile.FresnelMin, a_profile.FresnelMax);
	a_profile.Muddiness = Util::ClampFinite(
		a_profile.Muddiness,
		kWaterAmountMin,
		kWaterAmountMax,
		defaults.Muddiness);
	a_profile.CausticsStrength = Util::ClampFinite(a_profile.CausticsStrength, kWaterAmountMin, kWaterAmountMax, defaults.CausticsStrength);
	a_profile.CausticsTiling = Util::ClampFinite(a_profile.CausticsTiling, kCausticsTilingMin, kCausticsTilingMax, defaults.CausticsTiling);
	a_profile.CausticsSpeed = Util::ClampFinite(a_profile.CausticsSpeed, kWaterAmountMin, kCausticsSpeedMax, defaults.CausticsSpeed);
	a_profile.CausticsDispersion = Util::ClampFinite(a_profile.CausticsDispersion, kWaterAmountMin, kWaterAmountMax, defaults.CausticsDispersion);
	a_profile.ParallaxStrength = Util::ClampFinite(a_profile.ParallaxStrength, kWaterAmountMin, kWaterAmountMax, defaults.ParallaxStrength);
	a_profile.ParallaxQuality = std::clamp(a_profile.ParallaxQuality, Profile::kMinParallaxQuality, Profile::kMaxParallaxQuality);
}
