#include "LensFlareWidget.h"
#include "../EditorWindow.h"
#include "../WeatherUtils.h"
#include "Menu/SettingsPage.h"

namespace
{
	namespace LensFlareSetting
	{
		constexpr const char* kFadeDistRadiusScale = "Fade Dist Radius Scale";
		constexpr const char* kColorInfluence = "Color Influence";
	}
}

void LensFlareWidget::DrawWidget()
{
	WeatherUtils::SetCurrentWidget(this);
	if (BeginWidgetWindow()) {
		DrawWidgetHeader("##LensFlareSearch", true, true);
		DrawSearchDropdown();
	}
	BeginScrollableContent("##LFScroll");
	{
		bool changed = false;
		auto drawSection = [&](const char* settingId, const char* sectionLabel, float& value) {
			DrawSearchSectionIfMatches(settingId, [&](const char* label) {
				MenuUI::SectionPanelScope sectionPanels;
				MenuUI::SectionHeading(sectionLabel);
				if (WeatherUtils::DrawSliderFloat(label, value, 0.0f, 1.0f))
					changed = true;
			});
		};

		drawSection(LensFlareSetting::kFadeDistRadiusScale, "Fade Distance", settings.fadeDistRadiusScale);
		drawSection(LensFlareSetting::kColorInfluence, "Color", settings.colorInfluence);

		if (changed && EditorWindow::GetSingleton()->settings.autoApplyChanges) {
			ApplyChanges();
		}
	}
	EndScrollableContent();
	ImGui::End();
}

void LensFlareWidget::LoadSettings()
{
	if (!lensFlare)
		return;

	if (!js.empty()) {
		settings = vanillaSettings;
		try {
			if (js.contains("fadeDistRadiusScale"))
				settings.fadeDistRadiusScale = js["fadeDistRadiusScale"];
			if (js.contains("colorInfluence"))
				settings.colorInfluence = js["colorInfluence"];
		} catch (const std::exception& e) {
			logger::error("LensFlare {}: Failed to load from JSON: {}", GetEditorID(), e.what());
			settings = vanillaSettings;
		}
	} else {
		settings = vanillaSettings;
	}
	originalSettings = settings;
	ApplyChanges();
}

void LensFlareWidget::LoadFromGameSettings()
{
	if (!lensFlare)
		return;
	settings.fadeDistRadiusScale = lensFlare->fadeDistRadiusScale;
	settings.colorInfluence = lensFlare->colorInfluence;
}

void LensFlareWidget::SaveSettings()
{
	js["fadeDistRadiusScale"] = settings.fadeDistRadiusScale;
	js["colorInfluence"] = settings.colorInfluence;
}

void LensFlareWidget::ApplyChanges()
{
	if (!CanApplyPersistentChanges())
		return;

	if (!lensFlare)
		return;

	lensFlare->fadeDistRadiusScale = settings.fadeDistRadiusScale;
	lensFlare->colorInfluence = settings.colorInfluence;
}

void LensFlareWidget::RevertChanges()
{
	settings = vanillaSettings;
	ApplyChanges();
}

Widget::UndoRestoreAction LensFlareWidget::CaptureUndoState() const
{
	const auto snapshot = settings;
	return [snapshot](Widget& widget) {
		auto& self = static_cast<LensFlareWidget&>(widget);
		self.settings = snapshot;
	};
}

Widget::UndoRestoreAction LensFlareWidget::CaptureBaselineState() const
{
	const auto snapshot = vanillaSettings;
	return [snapshot](Widget& widget) {
		static_cast<LensFlareWidget&>(widget).vanillaSettings = snapshot;
	};
}

bool LensFlareWidget::HasUnsavedChanges() const
{
	return !(settings == originalSettings);
}

std::vector<Widget::SearchResult> LensFlareWidget::CollectSearchableSettings() const
{
	return {
		{ LensFlareSetting::kFadeDistRadiusScale, "", LensFlareSetting::kFadeDistRadiusScale },
		{ LensFlareSetting::kColorInfluence, "", LensFlareSetting::kColorInfluence },
	};
}
