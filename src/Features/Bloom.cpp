#include "Bloom.h"

#include <algorithm>
#include <cmath>

#include "Menu/SettingsPage.h"
#include "Utils/Finite.h"
#include "Utils/UI.h"

namespace
{
	constexpr float kEnhancementIntensityMax = Bloom::kEnhancementIntensityMax;
	constexpr float kHaloRadiusMax = Bloom::kHaloRadiusMax;
	constexpr float kBloomSaturationMax = Bloom::kBloomSaturationMax;
	constexpr float kCompressionCeilingMax = Bloom::kCompressionCeilingMax;
	constexpr uint kPresetCount = Bloom::kPresetCount;

	void DrawTooltip(const char* a_text)
	{
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("%s", a_text);
	}

	bool NearlyEqual(float a_lhs, float a_rhs)
	{
		return std::abs(a_lhs - a_rhs) <= 0.0001f;
	}

	void SanitizeProfileWithDefaults(Bloom::Profile& a_profile, const Bloom::Profile& a_defaults)
	{
		a_profile.EnhancementIntensity = Util::ClampFinite(a_profile.EnhancementIntensity, 0.0f, kEnhancementIntensityMax, a_defaults.EnhancementIntensity);
		a_profile.HaloRadius = Util::ClampFinite(a_profile.HaloRadius, 0.0f, kHaloRadiusMax, a_defaults.HaloRadius);
		a_profile.HaloSpread = Util::ClampFinite(a_profile.HaloSpread, 0.0f, 1.0f, a_defaults.HaloSpread);
		a_profile.BloomSaturation = Util::ClampFinite(a_profile.BloomSaturation, 0.0f, kBloomSaturationMax, a_defaults.BloomSaturation);
		a_profile.BloomTint.x = Util::ClampFinite(a_profile.BloomTint.x, 0.0f, 1.0f, a_defaults.BloomTint.x);
		a_profile.BloomTint.y = Util::ClampFinite(a_profile.BloomTint.y, 0.0f, 1.0f, a_defaults.BloomTint.y);
		a_profile.BloomTint.z = Util::ClampFinite(a_profile.BloomTint.z, 0.0f, 1.0f, a_defaults.BloomTint.z);
		a_profile.CompressionCeiling = Util::ClampFinite(a_profile.CompressionCeiling, 0.0f, kCompressionCeilingMax, a_defaults.CompressionCeiling);
		a_profile.CompressionThreshold = Util::ClampFinite(
			a_profile.CompressionThreshold,
			0.0f,
			a_profile.CompressionCeiling,
			std::min(a_defaults.CompressionThreshold, a_profile.CompressionCeiling));
	}
}

void Bloom::DrawProfileControls(Profile& a_profile, PresetSlots& a_presets)
{
	SanitizeProfile(a_profile);
	SanitizePresets(a_presets);
	ImGui::PushID(&a_profile);

	const auto drawBloomSlider = [&]() {
		Util::Widgets::SliderFloat("Bloom Strength", &a_profile.EnhancementIntensity, 0.0f, kEnhancementIntensityMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
		DrawTooltip("Adds bloom from this layer (combined max 6). At 0, game bloom and other active layers still apply.");
	};
	const auto& style = ImGui::GetStyle();
	const float bloomLabelWidth = ImGui::CalcTextSize("Bloom Strength").x + style.ItemInnerSpacing.x;
	const float minimumSliderWidth = ImGui::CalcTextSize("0.00").x + style.FramePadding.x * 4.0f;
	float minimumInlineWidth = bloomLabelWidth + minimumSliderWidth + style.CellPadding.x * 2.0f * (kPresetCount + 1);
	for (uint preset = 0; preset < kPresetCount; ++preset) {
		minimumInlineWidth += ImGui::CalcTextSize(GetPresetName(preset)).x + style.FramePadding.x * 2.0f;
	}
	const bool drawInline = ImGui::GetContentRegionAvail().x >= minimumInlineWidth;

	if (!drawInline)
		drawBloomSlider();

	if (ImGui::BeginTable("##BloomQuickControls", 4, ImGuiTableFlags_SizingStretchProp)) {
		ImGui::TableSetupColumn("Bloom Presets", ImGuiTableColumnFlags_WidthStretch, 1.0f);
		for (uint preset = 0; preset < kPresetCount; ++preset) {
			const auto* name = GetPresetName(preset);
			const float width = ImGui::CalcTextSize(name).x + style.FramePadding.x * 2.0f;
			ImGui::TableSetupColumn(name, ImGuiTableColumnFlags_WidthFixed, width);
		}

		ImGui::TableNextRow();
		ImGui::TableNextColumn();
		if (drawInline) {
			ImGui::SetNextItemWidth(std::max(1.0f, ImGui::GetContentRegionAvail().x - bloomLabelWidth));
			drawBloomSlider();
		} else {
			ImGui::AlignTextToFramePadding();
			ImGui::TextUnformatted("Bloom Presets");
		}

		for (uint preset = 0; preset < kPresetCount; ++preset) {
			ImGui::TableNextColumn();
			[[maybe_unused]] auto presetStyle = Util::PresetButtonStyle(a_presets.selected == preset);
			if (ImGui::Button(GetPresetName(preset)))
				SelectPreset(a_profile, a_presets, preset);
			DrawTooltip("Selects this layer's editable preset slot. Switching keeps edits, including hidden shaping settings.");
		}
		ImGui::EndTable();
	}
	if (ImGui::Button("Reset Preset"))
		ResetPreset(a_profile, a_presets);
	DrawTooltip("Restores factory values for the selected slot; other slots and layers keep their edits.");

	ImGui::PopID();
	SanitizeProfile(a_profile);
}

bool Bloom::DrawAdvancedProfileSettings(Profile& a_profile)
{
	bool changed = false;
	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Bloom shape and colour");
	{
		const auto disabled = Util::DisableGuard(a_profile.HaloSpread <= 0.0f);
		changed |= Util::Widgets::SliderFloat("Halo Radius", &a_profile.HaloRadius, 0.0f, kHaloRadiusMax, "%.1f", ImGuiSliderFlags_AlwaysClamp);
		DrawTooltip("Width of the added halo. Requires Halo Spread above 0.");
	}
	changed |= Util::Widgets::SliderFloat("Halo Spread", &a_profile.HaloSpread, 0.0f, 1.0f, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	DrawTooltip("0 keeps the original shape; 1 uses the width set by Halo Radius.");
	changed |= Util::Widgets::SliderFloat("Bloom Saturation", &a_profile.BloomSaturation, 0.0f, kBloomSaturationMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	DrawTooltip("Colour vividness before Tint. 0 makes bloom grey; 1 keeps its colour. Tint can recolour it.");
	changed |= Util::Widgets::ColorEdit3("Bloom Tint", reinterpret_cast<float*>(&a_profile.BloomTint));
	DrawTooltip("Colours enhanced bloom. White keeps its colour; black suppresses it.");
	MenuUI::SectionHeading("Bloom compression");
	changed |= Util::Widgets::SliderFloat("Compression Ceiling", &a_profile.CompressionCeiling, 0.0f, kCompressionCeilingMax, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	DrawTooltip("Softly limits enhanced bloom brightness; 0 suppresses enhancement.");
	changed |= Util::Widgets::SliderFloat("Compression Threshold", &a_profile.CompressionThreshold, 0.0f, a_profile.CompressionCeiling, "%.2f", ImGuiSliderFlags_AlwaysClamp);
	DrawTooltip("Compression starts at this bloom brightness. Dimmer bloom is not compressed; Ceiling 0 suppresses enhancement.");

	SanitizeProfile(a_profile);
	return changed;
}

Bloom::Settings Bloom::GetCommonBufferData(const Profile& a_profile, float a_blendWeight)
{
	auto profile = a_profile;
	SanitizeProfile(profile);
	const float blendWeight = std::clamp(std::isfinite(a_blendWeight) ? a_blendWeight : 0.0f, 0.0f, 1.0f);
	const float enhancementBlend = std::clamp(profile.EnhancementIntensity, 0.0f, 1.0f);
	const bool enhancementEnabled = blendWeight > 0.0f && enhancementBlend > 0.0f;
	// Amount 0 is exact vanilla passthrough. Between 0 and 1, crossfade to this
	// profile's unit-strength result so profile/time transitions remain continuous.
	// At 1 and above, preserve Open Shaders' enhancement-intensity semantics.
	const float processingIntensity = enhancementEnabled ? std::max(profile.EnhancementIntensity, 1.0f) : 0.0f;
	const float effectiveBlendWeight = enhancementEnabled ? blendWeight * enhancementBlend : 0.0f;
	return {
		static_cast<uint>(enhancementEnabled),
		processingIntensity,
		profile.HaloRadius,
		profile.HaloSpread,
		profile.BloomSaturation,
		profile.BloomTint,
		profile.CompressionThreshold,
		profile.CompressionCeiling,
		effectiveBlendWeight
	};
}

const char* Bloom::GetPresetName(uint a_preset)
{
	switch (a_preset) {
	case 1:
		return "Fantasy";
	case 2:
		return "Dreamy";
	default:
		return "Default";
	}
}

Bloom::Profile Bloom::GetPresetProfile(uint a_preset)
{
	switch (a_preset) {
	case 1:
		return { 4.0f, 5.0f, 1.0f, 1.3f, { 1.0f, 0.98f, 0.94f }, 0.0f, 0.67f };
	case 2:
		return { 2.5f, 4.0f, 0.72f, 0.85f, { 165.0f / 255.0f, 205.0f / 255.0f, 1.0f }, 0.08f, 0.9f };
	default:
		{
			auto profile = Profile{};
			profile.EnhancementIntensity = 1.0f;
			return profile;
		}
	}
}

void Bloom::SanitizePresets(PresetSlots& a_presets)
{
	a_presets.selected = std::min(a_presets.selected, kPresetCount - 1);
	for (auto& profile : a_presets.profiles)
		SanitizeProfile(profile);
}

void Bloom::SelectPreset(Profile& a_profile, PresetSlots& a_presets, uint a_selected)
{
	SanitizePresets(a_presets);
	SanitizeProfile(a_profile);
	a_presets.profiles[a_presets.selected] = a_profile;
	a_presets.selected = std::min(a_selected, kPresetCount - 1);
	a_profile = a_presets.profiles[a_presets.selected];
}

void Bloom::ResetPreset(Profile& a_profile, PresetSlots& a_presets)
{
	SanitizePresets(a_presets);
	a_profile = GetPresetProfile(a_presets.selected);
	a_presets.profiles[a_presets.selected] = a_profile;
}

bool Bloom::IsPreset(const Profile& a_profile, uint a_preset)
{
	auto profile = a_profile;
	auto preset = GetPresetProfile(a_preset);
	SanitizeProfile(profile);
	SanitizeProfile(preset);
	return NearlyEqual(profile.EnhancementIntensity, preset.EnhancementIntensity) &&
	       NearlyEqual(profile.HaloRadius, preset.HaloRadius) &&
	       NearlyEqual(profile.HaloSpread, preset.HaloSpread) &&
	       NearlyEqual(profile.BloomSaturation, preset.BloomSaturation) &&
	       NearlyEqual(profile.BloomTint.x, preset.BloomTint.x) &&
	       NearlyEqual(profile.BloomTint.y, preset.BloomTint.y) &&
	       NearlyEqual(profile.BloomTint.z, preset.BloomTint.z) &&
	       NearlyEqual(profile.CompressionThreshold, preset.CompressionThreshold) &&
	       NearlyEqual(profile.CompressionCeiling, preset.CompressionCeiling);
}

Bloom::Profile Bloom::LerpProfiles(const Profile& a_a, const Profile& a_b, float a_t)
{
	const float t = std::clamp(std::isfinite(a_t) ? a_t : 0.0f, 0.0f, 1.0f);
	const auto lerp = [&](float a_start, float a_end) {
		return std::lerp(a_start, a_end, t);
	};

	Profile result{
		lerp(a_a.EnhancementIntensity, a_b.EnhancementIntensity),
		lerp(a_a.HaloRadius, a_b.HaloRadius),
		lerp(a_a.HaloSpread, a_b.HaloSpread),
		lerp(a_a.BloomSaturation, a_b.BloomSaturation),
		{ lerp(a_a.BloomTint.x, a_b.BloomTint.x),
			lerp(a_a.BloomTint.y, a_b.BloomTint.y),
			lerp(a_a.BloomTint.z, a_b.BloomTint.z) },
		lerp(a_a.CompressionThreshold, a_b.CompressionThreshold),
		lerp(a_a.CompressionCeiling, a_b.CompressionCeiling)
	};
	SanitizeProfile(result);
	return result;
}

void Bloom::SanitizeProfile(Profile& a_profile)
{
	SanitizeProfileWithDefaults(a_profile, Profile{});
}
