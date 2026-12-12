#pragma once
#include "Menu.h"

namespace MenuUI
{
	/** Snapshot presentation once before a worker begins; workers never read live ImGui state. */
	inline nlohmann::json CaptureReportPresentation(const Menu& menu)
	{
		const auto& theme = menu.GetTheme();
		nlohmann::json reportTheme;
		Menu::PaletteToJson(reportTheme, theme.FullPalette);
		reportTheme["Palette"] = { { "Background", theme.Palette.Background }, { "Text", theme.Palette.Text },
			{ "FrameBorder", theme.Palette.FrameBorder }, { "Separator", theme.Palette.Separator }, { "ResizeGrip", theme.Palette.ResizeGrip } };
		reportTheme["StatusPalette"] = { { "InfoColor", theme.StatusPalette.InfoColor }, { "Warning", theme.StatusPalette.Warning },
			{ "Disable", theme.StatusPalette.Disable }, { "RestartNeeded", theme.StatusPalette.RestartNeeded },
			{ "SuccessColor", theme.StatusPalette.SuccessColor }, { "Error", theme.StatusPalette.Error } };
		return { { "theme", std::move(reportTheme) } };
	}
}
