#pragma once

#include "PerformanceResultsFormatting.h"
#include "ThemePalette.h"
#include <algorithm>
#include <vector>

namespace MenuUI::ReportDocument
{
	using Json = nlohmann::json;
	using PerformanceResults::ReportFormatting::Escape;
	using ThemeColor = MenuUI::ThemePalette::Color;
	namespace Palette = MenuUI::ThemePalette;
	inline ThemeColor ThemeValue(const Json& theme, const char* section, const char* key, ThemeColor fallback)
	{
		if (!theme.is_object() || !theme.contains(section) || !theme.at(section).is_object() || !theme.at(section).contains(key))
			return fallback;
		const auto& channels = theme.at(section).at(key);
		if (!channels.is_array() || channels.size() != 4 || std::ranges::any_of(channels, [](const Json& value) {
				return !value.is_number() || !std::isfinite(value.get<double>()) || value < 0 || value > 1;
			}))
			return fallback;
		return { channels[0].get<float>(), channels[1].get<float>(), channels[2].get<float>(), channels[3].get<float>() };
	}
	inline std::string CssColor(ThemeColor color)
	{
		return "rgb(" + std::to_string(std::lround(color.r * 255)) + "," + std::to_string(std::lround(color.g * 255)) + "," + std::to_string(std::lround(color.b * 255)) + ")";
	}
	inline std::string ThemeStyle(const Json& record)
	{
		const auto presentation = record.value("presentation", Json::object());
		const auto theme = presentation.is_object() ? presentation.value("theme", Json::object()) : Json::object();
		const auto base = ThemeValue(theme, "Palette", "Background", Palette::Background);
		const auto background = ThemeValue(theme, "Colors", "WindowBg", base);
		const auto control = ThemeValue(theme, "Colors", "FrameBg", ThemeValue(theme, "Palette", "FrameBorder", Palette::FrameBorder));
		const auto text = ThemeValue(theme, "Colors", "Text", ThemeValue(theme, "Palette", "Text", Palette::Text));
		const auto accent = ThemeValue(theme, "Colors", "TextLink", ThemeValue(theme, "StatusPalette", "InfoColor", Palette::Info));
		const auto warning = ThemeValue(theme, "StatusPalette", "Warning", Palette::Warning);
		std::string css = ":root{color-scheme:" + std::string(background.r * .2126 + background.g * .7152 + background.b * .0722 > .5 ? "light;" : "dark;");
		for (const auto& [name, color] : std::vector<std::pair<const char*, ThemeColor>>{
				 { "background", background }, { "text", text }, { "panel", ThemeValue(theme, "Colors", "ChildBg", background) },
				 { "control", control }, { "hover", ThemeValue(theme, "Colors", "HeaderHovered", control) },
				 { "line", ThemeValue(theme, "Colors", "TableBorderLight", ThemeValue(theme, "Palette", "Separator", Palette::Separator)) },
				 { "muted", ThemeValue(theme, "Colors", "TextDisabled", ThemeValue(theme, "StatusPalette", "Disable", Palette::Disable)) },
				 { "accent", accent }, { "warning", warning }, { "median", warning },
				 { "series-0", accent }, { "series-1", ThemeValue(theme, "StatusPalette", "RestartNeeded", Palette::RestartNeeded) },
				 { "series-2", ThemeValue(theme, "StatusPalette", "SuccessColor", Palette::Success) }, { "series-3", ThemeValue(theme, "Palette", "ResizeGrip", Palette::ResizeGrip) },
				 { "series-4", ThemeValue(theme, "StatusPalette", "Error", Palette::Error) }, { "series-5", text } })
			css += "--" + std::string(name) + ":" + CssColor(color) + ";";
		return css + "}";
	}
	/** Shared offline CSX document shell, using the theme saved with a measurement. */
	inline std::string Begin(std::string_view title, std::string_view subtitle, const Json& presentationRecord, std::string_view extraStyle = {})
	{
		return "<!doctype html><html lang=\"en\"><head><meta charset=\"utf-8\"><meta name=\"viewport\" content=\"width=device-width, initial-scale=1\"><title>CSX " + Escape(title) + "</title><style>" + R"css(
:root{color-scheme:dark;font:15px system-ui;}body{margin:0;background:var(--background);color:var(--text)}main{max-width:1440px;margin:auto;padding:32px 24px}header{padding:20px 0 28px}h1{font-size:36px;margin:8px 0}h2{margin:0 0 12px}h3{margin-top:28px}p{line-height:1.6}a{color:var(--accent)}small,.muted{color:var(--muted)}.eyebrow{text-transform:uppercase;letter-spacing:.15em;color:var(--accent)}.run{background:var(--panel);border:1px solid var(--line);border-radius:14px;padding:24px;margin:24px 0;scroll-margin-top:16px}.scroll{overflow:auto}table{border-collapse:collapse;width:100%;font-variant-numeric:tabular-nums}td,th{padding:12px 10px;text-align:left;border-bottom:1px solid var(--line);vertical-align:top}th{font-size:12px;text-transform:uppercase;letter-spacing:.04em;color:var(--muted)}tbody tr:hover{background:var(--hover)}pre{white-space:pre-wrap;overflow-wrap:anywhere;max-height:550px;overflow:auto;font-size:12px}details{margin:16px 0;padding:14px;background:var(--control);border:1px solid var(--line);border-radius:8px}summary{cursor:pointer;color:var(--accent);font-weight:600}.metadata{display:grid;grid-template-columns:repeat(auto-fit,minmax(280px,1fr));gap:16px}.metadata details{margin:0}meter{display:block;width:100%;min-width:70px;height:8px;margin-top:5px;accent-color:var(--accent)}@media(max-width:700px){main{padding:16px 10px}.run{padding:14px}h1{font-size:28px}}@media print{body{background:white;color:black}.run{break-inside:avoid}details{background:white}a{color:#705000}}
)css" + ThemeStyle(presentationRecord) +
		       std::string(extraStyle) + "</style></head><body><main><header><div class=\"eyebrow\">Community Shaders Expanded</div><h1>" + Escape(title) + "</h1><p class=\"muted\">" + Escape(subtitle) + "</p></header>";
	}
	/** Shared SVG bar body; callers may append statistical markers before closing the SVG. */
	inline std::string BarStart(double zero, double position, std::string_view label)
	{
		const auto number = [](double n) { return Json(n).dump(); };
		return "<svg class=\"bar-chart\" viewBox=\"0 0 1000 28\" preserveAspectRatio=\"none\" role=\"img\" aria-label=\"" + Escape(label) + "\"><line class=\"zero\" x1=\"" + number(zero) + "\" x2=\"" + number(zero) + "\" y1=\"0\" y2=\"28\"/><rect class=\"mean-bar\" x=\"" + number(std::min(zero, position)) + "\" y=\"7\" width=\"" + number(std::abs(position - zero)) + "\" height=\"14\"/><circle class=\"mean-dot\" cx=\"" + number(position) + "\" cy=\"14\" r=\"3\"/>";
	}
	inline std::string_view ChartStyle()
	{
		return R"css(
[hidden]{display:none!important}.run-key{display:flex;flex-wrap:wrap;gap:10px 24px;margin:16px 0}.run-key a{color:var(--series)}.chart-controls{display:flex;flex-wrap:wrap;gap:20px;padding:16px 0}.chart-controls label{max-width:100%;min-width:0;display:flex;align-items:center;gap:10px}select{max-width:100%;min-width:0;font:inherit;padding:9px;border:1px solid var(--line);border-radius:6px;background:var(--control);color:inherit}.feature-chart{border:1px solid var(--line);border-radius:10px;margin:12px 0;padding:16px}.feature-chart h4{overflow-wrap:anywhere;margin:0 0 12px;font-size:17px}.metric-pair{display:grid;grid-template-columns:1fr 1fr;gap:24px}.metric-chart h5{margin:0 0 12px;color:var(--muted);font-size:13px}.chart-series{display:grid;grid-template-columns:90px minmax(70px,1fr) minmax(130px,1fr);gap:10px;align-items:center;margin:10px 0;--series:var(--series-0)}.color-1{--series:var(--series-1)}.color-2{--series:var(--series-2)}.color-3{--series:var(--series-3)}.color-4{--series:var(--series-4)}.color-5{--series:var(--series-5)}.bar-chart{width:100%;height:30px;overflow:visible;background:var(--background)}.zero{vector-effect:non-scaling-stroke;stroke:var(--muted);stroke-width:1;stroke-dasharray:3}.mean-bar,.mean-dot{fill:var(--series)}.se-whisker{vector-effect:non-scaling-stroke;fill:none;stroke:var(--text);stroke-width:2}.median-halo{stroke:var(--background);stroke-width:7;vector-effect:non-scaling-stroke}.median-marker{vector-effect:non-scaling-stroke;stroke:var(--median);stroke-width:3}.median-label{color:var(--median)}.chart-value{font-variant-numeric:tabular-nums;font-size:13px}.chart-value small{font-size:11px}.comparison-notice{border-left:3px solid var(--warning);padding:8px 14px;background:var(--control)}@media(max-width:1050px){.metric-pair{grid-template-columns:1fr}}@media(max-width:550px){.chart-series{grid-template-columns:76px 1fr}.chart-value{grid-column:2}.chart-controls label{align-items:flex-start;flex-direction:column}}@media print{.chart-controls{display:none}.feature-chart{break-inside:avoid}.median-label{color:#8a5900}}
)css";
	}

}
