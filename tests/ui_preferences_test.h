#pragma once

namespace UIPreferencesTest
{
	using json = nlohmann::json;
	struct Menu
	{
		struct Settings
		{
			bool SkipConstraintWarning = false;
			bool SkipClearCacheConfirmation = false;
		} settings;
		json pendingUIPreferences = json::object();
		json settingsDirtyBaseline = json::object();
		bool settingsDirtyBaselineInitialized = false;
		bool open = true;
		bool messageError = false;
		int dirtyRequests = 0;
		std::string message;
		bool SetUIPreferences(const json&);
		bool SaveUIPreferences();
		bool IsMenuSessionOpen() const { return open; }
		void RequestSettingsDirtyCheck() { ++dirtyRequests; }
		void ReportSettingsSaveResult(bool success, std::string text)
		{
			messageError = !success;
			message = std::move(text);
		}
	};
	struct State
	{
		bool blocked = false;
		bool startupComplete = true;
		bool startupSaveReady = true;
		bool CanSaveSettingsDuringStartup() const { return startupSaveReady; }
		bool IsStartupMenuInitializationComplete() const { return startupComplete; }
		bool fail = false;
		int writes = 0;
		json saved = json::object();
		bool IsPersistentMutationBlocked() const { return blocked; }
		bool IsSaveLoadSafeModeActive() const { return blocked; }
		bool IsEngineSaveLoadActivityActive() const { return blocked; }
		bool isLoadingMenuOpen = false, pendingPostLoadRuntimeReset = false;
		bool SaveUIPreferences(const json& patch, std::string& error)
		{
			++writes;
			if (fail || Util::IsSettingsSaveBlocked(this)) {
				error = "simulated write failure";
				return false;
			}
			saved.merge_patch(patch);
			return true;
		}
	};
	namespace globals
	{
		State* state = nullptr;
		namespace features
		{
			struct Overlay
			{
				bool loaded = true;
				struct Settings
				{
					bool ShowInOverlay = true;
				} settings;
			} performanceOverlay;
		}
	}
	struct PerformanceTuningRenderer
	{
		static inline bool active = false;
		static bool HasActiveMeasurements() { return active; }
		static bool BlocksSettingsInteraction() { return HasActiveMeasurements(); }
	};
	struct ABTestingManager
	{
		bool active = false;
		bool IsEnabled() const { return active; }
		static ABTestingManager* GetSingleton()
		{
			static ABTestingManager instance;
			return &instance;
		}
	};
	namespace logger
	{
		template <class... Args>
		void warn(Args&&...)
		{}
	}
#include "ui_preferences_under_test.h"

	void Run(auto require)
	{
		State state;
		globals::state = &state;
		Menu menu;
		const json hide{ { "Performance Overlay", { { "ShowInOverlay", false } } } };
		const json flags{ { "Menu", { { "SkipConstraintWarning", true }, { "SkipClearCacheConfirmation", true } } } };
		for (int i = 0; i < 5; ++i)
			require(menu.SaveUIPreferences() && state.writes == 0, "unchanged closes do not reach the writer");
		require(menu.SetUIPreferences(flags) && menu.SetUIPreferences(hide) && state.writes == 0,
			"open-session preference changes coalesce without disk access");
		menu.settingsDirtyBaselineInitialized = true;
		menu.settingsDirtyBaseline = { { "Menu", { { "Theme", "saved theme" } } },
			{ "Performance Overlay", { { "ShowInOverlay", true }, { "TextSize", 1.5 } } } };
		const auto baseline = menu.settingsDirtyBaseline;
		globals::features::performanceOverlay.settings.ShowInOverlay = true;
		PerformanceTuningRenderer::active = true;
		require(!menu.SaveUIPreferences() && state.writes == 0 && !menu.pendingUIPreferences.empty(),
			"temporary measurement overrides neither persist nor discard user intent");
		PerformanceTuningRenderer::active = false;
		globals::features::performanceOverlay.settings.ShowInOverlay = false;
		state.fail = true;
		require(!menu.SaveUIPreferences() && !menu.pendingUIPreferences.empty() && menu.messageError && menu.settingsDirtyBaseline == baseline,
			"failed transaction retains pending intent and the saved baseline");
		state.fail = false;
		require(menu.SaveUIPreferences() && menu.pendingUIPreferences.empty() && !menu.messageError,
			"successful retry clears only the pending preference patch");
		require(menu.settings.SkipClearCacheConfirmation && state.saved["Menu"]["SkipClearCacheConfirmation"] == true &&
					menu.settingsDirtyBaseline["Menu"]["SkipClearCacheConfirmation"] == true,
			"UI flags persist with the UI baseline after a failed save is retried");
		require(!menu.SetUIPreferences(json{ { "Menu", { { "ShowFeaturePerformanceCounters", false } } } }) && menu.pendingUIPreferences.empty(),
			"retired counter visibility cannot disable the always-visible header");
		require(state.saved["Performance Overlay"]["ShowInOverlay"] == false && !globals::features::performanceOverlay.settings.ShowInOverlay,
			"restored measurement state saves the explicit user intent");
		require(menu.settingsDirtyBaseline["Menu"]["Theme"] == "saved theme" &&
					menu.settingsDirtyBaseline["Performance Overlay"]["TextSize"] == 1.5 &&
					menu.settingsDirtyBaseline["Performance Overlay"]["ShowInOverlay"] == false,
			"feature revert sees persisted visibility while unrelated baselines remain unchanged");
		auto current = menu.settingsDirtyBaseline;
		current["Menu"]["SkipConstraintWarning"] = false;
		require(UIPreferences::SettingsEqual("Menu", current["Menu"], menu.settingsDirtyBaseline["Menu"], json{ { "Menu", { { "SkipConstraintWarning", false } } } }), "UI preferences do not mark graphics dirty");
		current["Menu"]["Theme"] = "edited theme";
		require(!UIPreferences::SettingsEqual("Menu", current["Menu"], menu.settingsDirtyBaseline["Menu"], json{ { "Menu", { { "SkipConstraintWarning", false } } } }), "ordinary Menu edits stay dirty");
		require(!UIPreferences::SettingsEqual("Menu", json::object(), current["Menu"], json::object()), "removed ordinary fields stay dirty");
		const int writes = state.writes;
		menu.open = false;
		require(menu.SetUIPreferences(flags) && state.writes == writes, "unchanged explicit values do not access disk");
		globals::features::performanceOverlay.settings.ShowInOverlay = true;
		require(menu.SetUIPreferences(hide) && state.writes == writes + 1, "closed-session explicit changes persist immediately");
		PerformanceTuningRenderer::active = true;
		require(!menu.SetUIPreferences(flags) && menu.messageError && menu.pendingUIPreferences.empty(), "measurements reject edits before queueing");
		PerformanceTuningRenderer::active = false;
		state.blocked = true;
		require(!menu.SetUIPreferences(flags), "persistent mutation guard rejects preference edits");
		state.blocked = false;
		ABTestingManager::GetSingleton()->active = true;
		require(!menu.SetUIPreferences(flags), "legacy A/B test rejects preference edits");
		ABTestingManager::GetSingleton()->active = false;
		globals::features::performanceOverlay.loaded = false;
		require(!menu.SetUIPreferences(hide), "unavailable overlay settings are preserved");
		globals::features::performanceOverlay.loaded = true;
		require(!menu.SetUIPreferences(json{ { "Menu", { { "SkipConstraintWarning", true }, { "Theme", false } } } }),
			"unsupported fields reject the entire patch");
		menu.open = true;
		require(menu.SetUIPreferences(json{ { "Menu", { { "SkipConstraintWarning", false } } } }), "queue explicit preference");
		menu.settings.SkipConstraintWarning = true;
		const int beforeBulk = state.writes;
		require(menu.SaveUIPreferences() && state.writes == beforeBulk && menu.pendingUIPreferences.empty(),
			"later bulk edits supersede queued intent without an unintended write");
		require(!UIPreferences::SettingsEqual("Menu", json{ { "SkipConstraintWarning", false } }, json{ { "SkipConstraintWarning", true } }, json::object()),
			"bulk preference edits remain dirty until an ordinary settings save");
		state.blocked = true;
		state.startupComplete = false;
		const json startupPatch{ { "Menu", { { "SkipConstraintWarning", false } } } };
		state.startupSaveReady = false;
		require(!menu.SetUIPreferences(startupPatch), "initialization protects UI preferences before the stable compilation window");
		state.startupSaveReady = true;
		require(menu.SetUIPreferences(startupPatch) && !menu.settings.SkipConstraintWarning,
			"UI preferences can be staged during startup compilation");
		require(menu.SaveUIPreferences() && state.saved["Menu"]["SkipConstraintWarning"] == false &&
					menu.settingsDirtyBaseline["Menu"]["Theme"] == "saved theme",
			"startup preference saves preserve unrelated UI settings");
		state.startupComplete = true;
		require(!menu.SetUIPreferences(startupPatch), "ordinary game save/load protection remains after startup");

		globals::state = nullptr;
	}
}
