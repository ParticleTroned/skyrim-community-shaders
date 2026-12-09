#include "GrassLighting.h"
#include "Menu/SettingsPage.h"
#include "Utils/Finite.h"
#include "Utils/UI.h"

#include <algorithm>
#include <cmath>

NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(
	GrassLighting::Settings,
	Glossiness,
	SpecularStrength,
	SubsurfaceScatteringAmount,
	OverrideComplexGrassSettings,
	BasicGrassBrightness,
	EnableWrappedLighting,
	ComplexGrassThreshold,
	Enabled,
	EnableNewLightingModel,
	PBRWrappedLightingAmount,
	SubsurfaceBalance,
	CanopyOcclusion,
	ClumpShading)

float GrassLighting::ClampGlossiness(float glossiness, float fallback)
{
	if (!std::isfinite(glossiness)) {
		return fallback;
	}
	return std::clamp(glossiness, kGlossinessMin, kGlossinessMax);
}

float GrassLighting::ClampSpecularStrength(float specularStrength, float fallback)
{
	if (!std::isfinite(specularStrength)) {
		return fallback;
	}
	return std::clamp(specularStrength, kSpecularStrengthMin, kSpecularStrengthMax);
}

float GrassLighting::ClampSubsurfaceScatteringAmount(float subsurfaceScatteringAmount, float fallback)
{
	if (!std::isfinite(subsurfaceScatteringAmount)) {
		return fallback;
	}
	return std::clamp(subsurfaceScatteringAmount, kSubsurfaceScatteringAmountMin, kSubsurfaceScatteringAmountMax);
}

void GrassLighting::SanitizeSettings()
{
	settings.Glossiness = ClampGlossiness(settings.Glossiness, Settings{}.Glossiness);
	settings.SpecularStrength = ClampSpecularStrength(settings.SpecularStrength, Settings{}.SpecularStrength);
	settings.SubsurfaceScatteringAmount = ClampSubsurfaceScatteringAmount(
		settings.SubsurfaceScatteringAmount,
		Settings{}.SubsurfaceScatteringAmount);
	if (std::isfinite(settings.ComplexGrassThreshold)) {
		settings.ComplexGrassThreshold = std::clamp(
			settings.ComplexGrassThreshold,
			kComplexGrassThresholdMin,
			kComplexGrassThresholdMax);
	} else {
		settings.ComplexGrassThreshold = Settings{}.ComplexGrassThreshold;
	}
	settings.Enabled = settings.Enabled != 0;
	settings.BasicGrassBrightness = Util::ClampFinite(settings.BasicGrassBrightness, 0.f, 1.f, Settings{}.BasicGrassBrightness);
	settings.EnableNewLightingModel = settings.EnableNewLightingModel != 0;
	settings.PBRWrappedLightingAmount = Util::ClampFinite(settings.PBRWrappedLightingAmount, 0.f, 1.f, 0.5f);
	settings.SubsurfaceBalance = Util::ClampFinite(settings.SubsurfaceBalance, 0.f, 1.f, 1.f);
	settings.CanopyOcclusion = Util::ClampFinite(settings.CanopyOcclusion, 0.f, 1.f, 0.5f);
	settings.ClumpShading = Util::ClampFinite(settings.ClumpShading, 0.f, 1.f, 0.5f);
}

float GrassLighting::GetCanopyHeight(float centerZ, float radius)
{
	if (!Util::IsFinite(centerZ) || !Util::IsFinite(radius) || radius < 0.f)
		return -1.f;
	const float height = centerZ > 1.f ? 2.f * centerZ : -std::max(centerZ + radius, 1.f);
	return Util::IsFinite(height) ? height : -1.f;
}

bool GrassLighting::DrawEnabledCheckbox()
{
	SanitizeSettings();
	bool enabled = settings.Enabled != 0;
	if (Util::Widgets::Checkbox("Enabled", &enabled))
		settings.Enabled = enabled ? 1u : 0u;
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextUnformatted("Enables enhanced grass lighting at runtime. Disable to use the basic grass lighting path without restarting.");
	return enabled;
}

void GrassLighting::DrawComplexGrassDetectionThreshold()
{
	Util::Widgets::SliderFloat(
		"Complex Grass Detection",
		&settings.ComplexGrassThreshold,
		kComplexGrassThresholdMin,
		kComplexGrassThresholdMax,
		"%.3f",
		ImGuiSliderFlags_AlwaysClamp);
	SanitizeSettings();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Controls how strictly complex grass textures are detected. Lower values are more strict.");
		ImGui::TextUnformatted("Classifying fewer textures as complex can reduce enhanced normal and specular work, but may change their appearance.");
		ImGui::TextUnformatted("The performance effect depends on the grass textures currently visible.");
	}
}

void GrassLighting::DrawSettings()
{
	SanitizeSettings();

	MenuUI::SettingsPage page("GrassLighting", {
												   { "highlights", "Highlights", "Choose how grass reflects direct light.", "Direct-light shine", true, true, "Shape the shared look" },
												   { "lighting", "Lighting", "Refine grass colour and indirect lighting.", "Colour and indirect light", true, true, nullptr },
												   { "effects", "Effects", "Refine grass lighting effects.", "Additional lighting effects", true, true, "Refine grass effects" },
											   });
	const auto controlsDisabled = Util::DisableGuard(!(settings.Enabled != 0));
	if (page.Is("highlights")) {
		ImGui::TextWrapped("Specular highlights for complex grass");
		Util::Widgets::SliderFloat(
			"Glossiness",
			&settings.Glossiness,
			kGlossinessMin,
			kGlossinessMax,
			"%.0f",
			ImGuiSliderFlags_AlwaysClamp);
		SanitizeSettings();
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(
				"Higher values give grass tighter, sharper highlights. Wetterness returns to this look when the grass dries.");
		}

		Util::Widgets::SliderFloat(
			"Specular Strength",
			&settings.SpecularStrength,
			kSpecularStrengthMin,
			kSpecularStrengthMax,
			"%.2f",
			ImGuiSliderFlags_AlwaysClamp);
		SanitizeSettings();
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(
				"Brightness of shine on dry grass. Higher values make it shinier; Wetterness returns to this strength after drying.");
		}

		ImGui::Spacing();
		DrawComplexGrassDetectionThreshold();

		ImGui::Spacing();
		ImGui::Spacing();
	}

	if (page.Is("effects")) {
		Util::Widgets::SliderFloat(
			"SSS Amount",
			&settings.SubsurfaceScatteringAmount,
			kSubsurfaceScatteringAmountMin,
			kSubsurfaceScatteringAmountMax,
			"%.2f",
			ImGuiSliderFlags_AlwaysClamp);
		SanitizeSettings();
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text(
				"Light transmission through grass: Soft Lighting evens out illumination; Back Lighting lights the back face. Values above 1 strengthen compatibility tuning for grass that looks too harsh.");
		}

		ImGui::Spacing();
		ImGui::Spacing();
	}

	if (page.Is("lighting")) {
		Util::UIntCheckbox("Thin-Surface Grass Lighting", settings.EnableNewLightingModel);
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Enables canopy and clump shading, thin-surface transmission, and authored PBR grass fuzz and emission. Off preserves the legacy lighting model.");
		{
			const auto modelDisabled = Util::DisableGuard(settings.EnableNewLightingModel == 0);
			Util::Widgets::SliderFloat("PBR Light Wrap", &settings.PBRWrappedLightingAmount, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::Widgets::SliderFloat("Subsurface Balance", &settings.SubsurfaceBalance, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::Widgets::SliderFloat("Canopy Occlusion", &settings.CanopyOcclusion, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
			Util::Widgets::SliderFloat("Clump Shading", &settings.ClumpShading, 0.f, 1.f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		}
		SanitizeSettings();
		ImGui::Spacing();
		Util::UIntCheckbox("Wrapped Lighting for Vanilla Grass", settings.EnableWrappedLighting);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text(
				"Softens the boundary between lit and shaded sides of basic grass. Off keeps a stronger contrast. Complex grass is unaffected.");
		}
		ImGui::Spacing();
		ImGui::Spacing();

		Util::UIntCheckbox("Override Complex Grass Lighting Settings", settings.OverrideComplexGrassSettings);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text(
				"On: applies the basic-grass brightness setting to complex grass too. Off: keeps the brightness chosen by the grass mod.");
		}
		ImGui::Spacing();
		ImGui::Spacing();
		ImGui::TextWrapped("Basic Grass");
		Util::Widgets::SliderFloat("Brightness", &settings.BasicGrassBrightness, 0.0f, 1.0f);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Brightness of basic grass. Lower values darken it; 1 keeps its original color.");
		}
	}
}

void GrassLighting::DrawPerformanceSettings(bool)
{
	const bool enabled = DrawEnabledCheckbox();
	ImGui::BeginDisabled(!enabled);
	DrawComplexGrassDetectionThreshold();
	ImGui::EndDisabled();
}

json GrassLighting::CapturePerformanceSettingsState() const
{
	return settings;
}

void GrassLighting::LoadSettings(json& o_json)
{
	settings = o_json;
	SanitizeSettings();
}

void GrassLighting::SaveSettings(json& o_json)
{
	SanitizeSettings();
	o_json = settings;
}

void GrassLighting::RestoreDefaultSettings()
{
	settings = {};
	SanitizeSettings();
}
