#include "Features/SnowCover/Config.h"

#include <atomic>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <map>
#include <stdexcept>
#include <vector>

using SnowConfig::json;
namespace globals
{
	struct State
	{
		bool loading = false;
		bool blocked = false;
		bool IsMainOrLoadingMenuOpen() const { return loading; }
		bool IsPersistentMutationBlocked() const { return blocked; }
	} stateStorage;
	auto* state = &stateStorage;
	struct Menu
	{
		bool allowMutation = true;
		int dirtyRequests = 0;
		bool PrepareSettingsMutation() const { return allowMutation; }
		void RequestSettingsDirtyCheck() { ++dirtyRequests; }
	} menuStorage;
	auto* menu = &menuStorage;
}
struct PerformanceTuningRenderer
{
	static inline bool measuring = false;
	static bool HasActiveMeasurements() { return measuring; }
	static bool BlocksSettingsInteraction() { return HasActiveMeasurements(); }
};
namespace SnowEnvironment
{
	std::string region = "Tamriel";
	std::string_view GetCurrentWorldspaceOrCellEditorID() { return region; }
}
namespace WetternessSnowMelt
{
	void Reset() {}
	void SuspendWorld() {}
	void ResumeWorld(auto&) {}
}
namespace logger
{
	void error(auto&&...) {}
}

std::filesystem::path GetConfigPath(std::string_view name)
{
	return std::filesystem::path("features/Snow Cover/Shaders/SnowCover") / (std::string(name) + ".json");
}

json WorldDefaults()
{
	return { { "EnableSnowCover", false }, { "SnowfallOnly", false }, { "WeatherFadeStart", 0.0f }, { "WeatherFadeEnd", 100.0f },
		{ "ObjectFadeStart", 0.0f }, { "ObjectFadeEnd", 100.0f }, { "MinAngle", 0.0f }, { "MaxAngle", 1.0f },
		{ "MapMin", { 0.0f, 0.0f } }, { "MapMax", { 100.0f, 100.0f } }, { "MainSpec", 0.5f } };
}

struct SnowCover
{
	struct UserSettings
	{
		int Enable = 1;
		float SnowHeightOffset = -750;
	};
	struct FireMeltSettings
	{
		bool Enabled = false;
		float RadiusScale = 4, Strength = 1;
	};
	UserSettings settings;
	FireMeltSettings fireMeltSettings;
	bool meltWetnessEnabled = false, survivalEnabled = false;
	bool resourcesReady = true, wasLoading = false, fireMeltSnap = false;
	std::atomic<bool> active{ true }, survivalSnowy{ false };
	float timeSnowing = 0.75f, survivalSnowAmount = 0, fireScanTimer = 0;
	double lastGameHours = 200;
	int perFrame = 0, frame = 0, fireFrame = 0, textureLoads = 0;
	static constexpr float FIRE_MELT_SCAN_INTERVAL = 0.25f;
	std::vector<int> trackedFires, fireBaseCache, buildingBaseCache;
	std::string lastWorldspace = "Tamriel", worldEditError, status;
	bool loaded = true, saveFails = false;
	bool editGlobal = true, editingTexture = false, worldEditsPending = false;
	SnowConfig::Overrides worldOverrides;
	json worldConfigBase = json::object();
	json appliedWorldConfig = json::object();
	struct WorldSettings
	{
		bool EnableSnowCover = true;
	} wsettings;
	bool texturesLoaded = true;
	std::atomic<bool> refreshTextures{ false }, reloadRequested{ false };
	json runtimeWorld = WorldDefaults();
	int worldLoads = 0;
	void Reset();
	void ResetRuntimeState(bool preserveSnow = false);
	void ResetRuntimeStateAfterGameLoad();
	void LoadGeometryLists() {}
	bool TryLoadTextures()
	{
		++textureLoads;
		return texturesLoaded = true;
	}
	void ReleaseTextures() {}
	void PublishSurvival(bool) {}
	void ValidateSettings() {}
	void ApplyWorldOverrides();
	bool HasCurrentWorldConfig() const;
	void ApplyPendingWorldEdits();
	bool LoadWorldConfig(const json& input, bool = false)
	{
		auto next = runtimeWorld;
		next.update(input);
		next["EnableSnowCover"] = input.value("EnableSnowCover", true);
		SnowConfig::ValidateWorld(next);
		runtimeWorld = next;
		wsettings.EnableSnowCover = next.at("EnableSnowCover");
		++worldLoads;
		return true;
	}
	void ResetWorldConfig()
	{
		runtimeWorld = WorldDefaults();
		wsettings.EnableSnowCover = false;
	}
	json GetWorldConfig() const { return runtimeWorld; }
	void Reload();
	static json GetControlSchemas() { return SnowConfig::Schemas(); }
	json Control(const json&);
	json GetDiagnostics()
	{
		json saved;
		SaveSettings(saved);
		return { { "settings", saved }, { "world", runtimeWorld } };
	}
	bool SaveConfig()
	{
		json saved;
		SaveSettings(saved);
		ValidateSettingsForSave(saved);
		if (saveFails) {
			status = "Write failed";
			return false;
		}
		OnSettingsSaved();
		return true;
	}
	void LoadSettings(json&);
	void SaveSettings(json&);
	void ValidateSettingsForSave(const json&) const;
	void OnSettingsSaved();
	void RestoreDefaultSettings();
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(SnowCover::UserSettings, Enable, SnowHeightOffset)

#include "snow_apply_under_test.h"
#include "snow_control_under_test.h"
#include "snow_reload_under_test.h"
#include "snow_settings_under_test.h"
#include "snow_toggle_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

void Reject(auto operation)
{
	try {
		operation();
	} catch (const std::exception&) {
		return;
	}
	throw std::runtime_error("Invalid snow mutation was accepted");
}

void CheckCommandsAndTravel()
{
	SnowCover snow;
	snow.lastWorldspace.clear();
	snow.Reload();
	const auto installed = snow.worldConfigBase;
	Require(snow.HasCurrentWorldConfig() && snow.wsettings.EnableSnowCover, "Installed world did not initialize");
	const auto accumulation = snow.timeSnowing;
	snow.Control({ { "snowScope", "global" }, { "snowWorld", { { "SnowfallOnly", true } } } });
	Require(snow.runtimeWorld.at("SnowfallOnly") == true && snow.timeSnowing == accumulation, "Snow mode change lost weather accumulation");
	snow.Control({ { "snowWorld", { { "SnowfallOnly", false } } } });
	snow.Control({ { "snowScope", "global" }, { "snowWorld", { { "MainSpec", 0.4f }, { "WeatherFadeStart", 50.0f } } } });
	snow.Control({ { "snowWorld", { { "MainSpec", 0.7f }, { "MapZscale", 42.0f } } } });
	Require(snow.runtimeWorld.at("MainSpec") == 0.7f, "Region command did not take priority");
	Require(snow.worldOverrides.global.at("WeatherFadeEnd") == installed.at("WeatherFadeEnd"), "Command split a range");
	const auto before = snow.GetDiagnostics();
	Reject([&] { snow.Control({ { "snowScope", "global" }, { "snowWorld", { { "MapZscale", 1.0f } } } }); });
	Reject([&] { snow.Control({ { "snowCover", { { "Enable", 0 } } }, { "snowWorld", { { "MinAngle", 0.9f }, { "MaxAngle", 0.2f } } } }); });
	Require(snow.GetDiagnostics() == before, "Rejected command partly changed settings");
	for (auto* busy : { &globals::state->loading, &globals::state->blocked, &PerformanceTuningRenderer::measuring, &snow.saveFails }) {
		*busy = true;
		Reject([&] { snow.Control({ { "snowOperation", "save" } }); });
		Require(snow.Control(json::object()) == before, "Inspection mutated settings while busy");
		*busy = false;
	}
	SnowEnvironment::region = "WhiterunWorld";
	Require(!snow.HasCurrentWorldConfig(), "Stale region was editable during travel");
	Reject([&] { snow.Control({ { "snowOperation", "use_global" } }); });
	snow.timeSnowing = 0.8f;
	snow.Reload();
	Require(snow.timeSnowing == 0 && snow.runtimeWorld.at("MainSpec") == 0.4f, "Travel did not reset accumulation or inherit global settings");
	Require(snow.runtimeWorld.at("SnowfallOnly") == true, "Travel lost the global snow mode");
	snow.Control({ { "snowWorld", { { "MainSpec", 0.6f } } } });
	snow.Control({ { "snowOperation", "save" } });
	Require(snow.worldOverrides.regions.size() == 2, "Saving another world lost earlier edits");
	SnowEnvironment::region = "Tamriel";
	snow.Reload();
	Require(snow.runtimeWorld.at("MainSpec") == 0.7f, "Returning to a region lost its overrides");
	Require(snow.runtimeWorld.at("SnowfallOnly") == false, "Returning to a region lost its snow mode override");
	snow.Control({ { "snowOperation", "use_global" } });
	Require(snow.runtimeWorld.at("MainSpec") == 0.4f && snow.runtimeWorld.at("MapZscale") == 42.0f, "Use global erased map data or retained appearance overrides");
	snow.Control({ { "snowOperation", "global_defaults" } });
	snow.Control({ { "snowOperation", "world_defaults" } });
	Require(snow.runtimeWorld == installed, "Reset commands did not restore installed defaults");
	snow.worldOverrides.global["MainTexture"] = "../invalid";
	snow.Control(json::object());
	Reject([&] { snow.Control({ { "snowOperation", "save" } }); });
	snow.Control({ { "snowOperation", "global_defaults" } });
	Require(snow.worldOverrides.global.empty(), "Reset command could not recover an invalid menu draft");
	SnowEnvironment::region = "CSXMissingSnowRegionTest";
	snow.Reload();
	Require(!snow.wsettings.EnableSnowCover, "Global settings enabled an unsupported region");
	SnowEnvironment::region = "Tamriel";
}

int main()
try {
	SnowCover snow;
	snow.worldOverrides.global = { { "MainSpec", 0.4f } };
	snow.worldOverrides.regions["Tamriel"] = { { "SnowingSpeed", 2.5f } };
	snow.worldOverrides.regions["WhiterunWorld"] = { { "MainSpec", 0.7f } };
	json original;
	snow.SaveSettings(original);
	for (int repeat = 0; repeat < 3; ++repeat) {
		snow.settings.Enable = 0;
		snow.Reset();
		Require(!snow.active && snow.timeSnowing == 0.75f, "Disable erased accumulated weather snow");
		snow.settings.Enable = 1;
		snow.Reset();
		Require(snow.active && snow.timeSnowing == 0.75f && snow.lastGameHours == -1, "Enable lost snow or retained disabled elapsed time");
		json after;
		snow.SaveSettings(after);
		Require(after == original, "Toggle altered personal settings");
	}
	snow.ValidateSettingsForSave(original);
	SnowCover restarted;
	auto fromDisk = json::parse(original.dump());
	restarted.LoadSettings(fromDisk);
	json afterRestart;
	restarted.SaveSettings(afterRestart);
	Require(afterRestart == original, "Ordinary serialization lost global or regional settings after restart");
	snow.ResetRuntimeStateAfterGameLoad();
	Require(snow.timeSnowing == 0 && snow.lastWorldspace.empty(), "Actual save load retained stale world accumulation");
	json afterGameLoad;
	snow.SaveSettings(afterGameLoad);
	Require(afterGameLoad == original, "Game load discarded personal edits");
	auto invalid = original;
	invalid["Global"]["MainTexture"] = "../escape";
	bool rejected = false;
	try {
		restarted.LoadSettings(invalid);
	} catch (const std::invalid_argument&) {
		rejected = true;
	}
	restarted.SaveSettings(afterRestart);
	Require(rejected && afterRestart == original, "Rejected load partially replaced settings");
	restarted.worldConfigBase = WorldDefaults();
	restarted.worldOverrides.global = { { "MainSpec", 0.3 }, { "MainTexture", "textures\\snow\\main" } };
	restarted.ApplyWorldOverrides();
	restarted.ApplyWorldOverrides();
	Require(restarted.worldLoads == 1, "Unchanged authored settings repeatedly reloaded textures or reset snowmelt");
	restarted.worldOverrides.global["MainTexture"] = "textures/snow/pending";
	json pendingTexture;
	restarted.SaveSettings(pendingTexture);
	restarted.ValidateSettingsForSave(pendingTexture);
	restarted.OnSettingsSaved();
	Require(restarted.worldLoads == 2 && restarted.appliedWorldConfig.at("MainTexture") == "textures/snow/pending",
		"Ordinary save did not apply pending texture edits after leaving the editor");
	restarted.worldOverrides.global["MainTexture"] = "textures/snow/deferred";
	restarted.worldEditsPending = restarted.editingTexture = true;
	restarted.ApplyPendingWorldEdits();
	Require(restarted.worldLoads == 2 && restarted.worldEditsPending, "Active text entry triggered a texture reload");
	restarted.editingTexture = false;
	restarted.ApplyPendingWorldEdits();
	Require(restarted.worldLoads == 3 && !restarted.worldEditsPending, "Finished text entry was not previewed");
	restarted.worldOverrides.global["MainTexture"] = "../invalid";
	for (int frame = 0; frame < 5; ++frame) restarted.ApplyPendingWorldEdits();
	Require(restarted.worldEditError.empty(), "Idle editor revalidated unchanged drafts");
	restarted.worldEditsPending = true;
	restarted.ApplyPendingWorldEdits();
	Require(!restarted.worldEditError.empty() && restarted.worldLoads == 3, "Invalid preview replaced valid runtime settings");
	CheckCommandsAndTravel();
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
