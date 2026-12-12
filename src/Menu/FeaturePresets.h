#pragma once

#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>
#include <vector>

struct Feature;
namespace MenuUI::FeaturePresets
{
	/** Native quality choices plus Automatic; artistic presets remain feature-owned. */
	std::vector<std::string> Names(const Feature& feature);
	/** Apply once, retaining independent feature switches and subsequent manual edits. */
	bool Apply(Feature& feature, std::string_view name);
	/** Empty means custom or explicitly deselected; no settings are changed. */
	std::string Selected(Feature& feature);
	void Clear(Feature& feature);
	/** Serialize selection metadata separately from feature settings. Loading never applies presets. */
	nlohmann::json Save();
	void Load(const nlohmann::json& selections);
	/** Restore only this feature's saved selection alongside a feature-footer settings load. */
	void LoadFeature(Feature& feature, const nlohmann::json& settings);
	/** Live indicators may differ from saved selections under weather overrides or manual tuning. */
	nlohmann::json Status();
	/** Native quality cards highlight the resolved preset; Automatic belongs to the Performance page. */
	using Description = std::string_view (*)(std::string_view);
	void Draw(Feature& feature, const char* id, Description description = nullptr);
}
