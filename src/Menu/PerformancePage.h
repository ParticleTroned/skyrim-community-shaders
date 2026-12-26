#pragma once

#include <filesystem>
#include <nlohmann/json_fwd.hpp>
#include <string>
#include <string_view>

struct Feature;
namespace MenuUI
{
	struct SettingsFooter;
}

namespace MenuUI::PerformancePage
{
	/** Draw preset choices within the shared Performance navigation. */
	void RenderPresets();
	/** Top content action aligned to a tool tab; null saves all editable performance choices. */
	void DrawSaveChoice(Feature* a_feature = nullptr, float a_rightEdge = 0);
	/** Persist the editable profile without reapplying its base during settings load. */
	void Save(nlohmann::json& a_settings);
	void Load(const nlohmann::json& a_settings);
	/** Queue only a confirmed clean install; settings loads cancel pending defaults. */
	void QueueAutomaticDefaults(bool freshSettings);
	void ApplyStartupDefaults();
	/** Deselect without restoring settings; applies to the global baseline only. */
	nlohmann::json ClearSelection();
	/** Shared availability for feature preset UI and automation. */
	const char* FeaturePresetBlockReason(Feature* feature);
	/** Apply or clear a native feature quality selection, including Automatic. */
	nlohmann::json ApplyFeaturePreset(std::string_view feature, std::string_view preset);
	/** Shared UI/DevBench operations; failures leave the saved user profile unchanged. */
	nlohmann::json Apply(std::string_view a_profile);
	nlohmann::json Capture(std::string_view a_feature);
	/** Snapshot all editable choices atomically; skipped features retain existing saved choices. */
	nlohmann::json CaptureAll();
	/** Save reviewed performance settings while retaining choices for features blocked by session conflicts. */
	nlohmann::json CaptureCurrentSettings();
	nlohmann::json SetBase(std::string_view a_profile);
	/** Report saved snapshots and whether effective performance choices match. */
	nlohmann::json Status();
	/** Import saved choices and settings without applying them to the game. */
	nlohmann::json ImportProfile(const std::filesystem::path& source);
	/** Exports one portable MyPerformance JSON without saving or applying settings. */
	nlohmann::json ExportProfile(const std::filesystem::path& folder, const std::string& name);
	/** Inspect or stage Included Features; none of these actions change live feature settings. */
	nlohmann::json IncludedFeaturesStatus();
	nlohmann::json SelectIncludedFeature(std::string_view a_feature, bool a_enabled);
	nlohmann::json RestoreIncludedFeatures();
	nlohmann::json SaveIncludedFeatures();
	/** Open the native feature UI from profile tiles; Back retains live edits. */
	nlohmann::json BeginFeatureEdit(std::string_view a_feature);
	nlohmann::json EndFeatureEdit();
	nlohmann::json RestoreFeatureEdit();
	/** Save current feature values to both MyPerformance and the normal settings file. */
	nlohmann::json ApplyFeatureEdit();
	Feature* EditedFeature();
	SettingsFooter FeatureEditFooter();
}
