#pragma once

#include "FeatureSettingsScope.h"
#include "Features/UnifiedWaterSettingsMigration.h"
#include "PresetCompatibility.h"
#include "Presets/LookProfiles.h"
#include "Presets/LookSceneRuntime.h"
#include "Presets/ModlistSettings.h"
#include "Presets/UpscalingAppearance.h"
#include "SettingsMigrations.h"
#include "Utils/PathValidation.h"
#include "Utils/StringUtils.h"

#include <functional>

using uint = unsigned int;
using json = Json;
struct float3
{
	float x = 0, y = 0, z = 0;
};
NLOHMANN_DEFINE_TYPE_NON_INTRUSIVE_WITH_DEFAULT(float3, x, y, z)
#include "Features/AdaptiveBalanceAppearance.h"
#include "Features/AdaptiveBalanceDepthOfField.h"
#include "Features/AdaptiveBalanceGodraySettings.h"
#include "Features/Bloom.h"
#include "Features/GrassPlacementSettings.h"
#include "Features/ImageSpaceTint.h"
#include "Features/WaterAppearance.h"
namespace Plugin
{
	constexpr auto VERSION_LABEL = "CSX 3.21.3-VR";
}

// Only engine services are substituted; profile loading, saving and exchange use production code.
struct ScreenSpaceGI
{
	static constexpr int kResourceProfileFullGI = 0;
	bool loaded = false;
	struct
	{
		bool EnableGI = false, EnableExperimentalSpecularGI = false;
	} settings;
	bool IsResourceProfileRestartPending() const { return false; }
};
struct Upscaling
{
	static constexpr unsigned kDLSSSharpenerModeMaxIndex = 2;
	struct Settings
	{
		float sharpnessFSR = .5f, sharpnessDLSS = .5f;
		unsigned dlssSharpener = 0;
		unsigned renderScaleMode = 7;
		bool renderScaleStartupTargets = false;
		bool motionAdaptiveRCAS = false;
		float motionSharpnessAdjustment = 0, motionSharpnessThreshold = 2, motionSharpnessCap = 1;
	} settings;
	bool neuralAvailable = true;
	bool IsNeuralRenderingUpscalingAvailable() const { return neuralAvailable; }
};
struct Feature
{
	Json settings = { { "EnableSkylighting", true }, { "ProbeGridQuality", 2 }, { "MinDiffuseVisibility", .3f }, { "MinSpecularVisibility", .4f } };
	bool loaded = true, throwNext = false, restoreVisualOnEnable = false, toggleSupported = true;
	const char* conflict = nullptr;
	unsigned loads = 0;
	Json transient = Json::object();
	std::function<void(Json&)> normalizeSettings;
	std::string name = "Skylighting", shortName = "Skylighting";
	std::string GetShortName() const { return shortName; }
	std::string GetName() const { return name; }
	bool SupportsPerformanceProfileToggle() const { return toggleSupported; }
	const char* GetPresetConflictReason() const { return conflict; }
	bool IsPerformanceToggleEnabled() const { return settings.at(settings.contains("EnableSkylighting") ? "EnableSkylighting" : "enabled").get<bool>(); }
	void SetPerformanceToggleEnabled(bool enabled)
	{
		settings[settings.contains("EnableSkylighting") ? "EnableSkylighting" : "enabled"] = enabled;
		if (enabled && restoreVisualOnEnable)
			settings["MinDiffuseVisibility"] = .11f;
	}
	static inline std::vector<Feature*> additional;
	static std::vector<Feature*> GetFeatureList()
	{
		static Feature feature;
		auto result = additional;
		result.insert(result.begin(), &feature);
		return result;
	}
	void SaveSettings(Json& value)
	{
		value = settings;
		Overlay(value, transient);
	}
	void SaveBaseSettings(Json& value) { value = settings; }
	void LoadSettings(Json& value)
	{
		++loads;
		settings = value;
		if (throwNext) {
			throwNext = false;
			throw std::runtime_error("Simulated feature apply failure");
		}
		if (normalizeSettings)
			normalizeSettings(settings);
	}
	void LoadSettingsChecked(const Json& value)
	{
		auto copy = value;
		LoadSettings(copy);
		if (settings.contains("rendering") && settings["rendering"].contains("neuralRenderingEnabled"))
			settings["enabled"] = settings["rendering"]["neuralRenderingEnabled"];
	}
};

namespace NeuralRendering
{
	struct Runtime
	{
		static inline bool installed = true;
		static bool IsInstalled() { return installed; }
	};
}
struct NeuralRenderingFeature
{
	static Feature& Instance()
	{
		for (auto* feature : Feature::GetFeatureList())
			if (feature->GetShortName() == "NeuralRendering")
				return *feature;
		throw std::runtime_error("Missing test Neural Rendering feature");
	}
};

struct SceneSettingsManager
{
	struct LookState
	{
		Json layer = Json::object(), edits = Json::array();
		std::string id;
		bool managed = false;
	} state;
	struct BaseSettingsScope
	{
		void Finish() {}
	};
	static SceneSettingsManager* GetSingleton()
	{
		static SceneSettingsManager manager;
		return &manager;
	}
	LookState CaptureLookState() const { return state; }
	void RestoreLookState(const LookState& previous) { state = previous; }
	void UseLookPersistence(bool enabled) { state.managed = enabled; }
	void SetLookLayer(const Json& layer, const std::string& id)
	{
		state.layer = layer;
		state.id = id;
	}
	Json ExportLookLayer() const { return state.layer; }
	Json SerializeLookEdits() const { return state.edits; }
	Json savedEdits = Json::array();
	Json ReadSavedLookEdits() const { return savedEdits; }
	void UpdateBaseSettings(const std::string&, const Json&) {}
	void LoadLookEdits(const Json& edits, const Json&) { state.edits = edits; }
};

namespace Presets::LookSceneRuntime
{
	std::map<std::string, Json> testScenes;
	void Use(const LookPack* pack) { testScenes = pack ? pack->scenes : std::map<std::string, Json>{}; }
	void UpdateBaseSettings(const std::string&, const Json&) {}
	const std::string& Error()
	{
		static const std::string error;
		return error;
	}
}

namespace globals
{
	struct State
	{
		float refractionScale = 1, pbrMetalReflectionScale = 1, pbrMetalHighlightScale = 1;
	} stateStorage;
	inline State* state = &stateStorage;
	struct Menu
	{
		bool throwNext = false;
		Json settings{ { "ToggleKey", 35 }, { "GlobalScale", -.5 }, { "SelectedThemePreset", "" }, { "Theme", { { "TestColor", 1.0 } } }, { "FirstTimeSetupCompleted", false } };
		void Save(Json& value) { value = settings; }
		void Load(Json& value, bool loadTheme = true)
		{
			const auto theme = settings.at("Theme");
			settings = value;
			if (throwNext) {
				throwNext = false;
				throw std::runtime_error("Simulated menu apply failure");
			}
			if (!loadTheme)
				settings["Theme"] = theme;
			else if (!settings.at("SelectedThemePreset").get<std::string>().empty())
				settings["Theme"] = { { "TestColor", 0.5 } };
		}
		Json ExportTheme() const { return settings.at("Theme"); }
		std::function<void()> CaptureInterfaceRollback()
		{
			return [this, previous = settings] { settings = previous; };
		}
		bool PrepareSettingsMutation() { return true; }
		void RequestSettingsDirtyCheck() {}
	} menuStorage;
	inline Menu* menu = &menuStorage;
	namespace features
	{
		ScreenSpaceGI screenSpaceGI;
		Upscaling upscaling;
		struct AdaptiveBrightness
		{
			bool locationOverrideEditProfile = false;
			Json legacyFixture;
			Json migrationFixture;
			unsigned legacyReads = 0;
			unsigned migrations = 0;
			Json MigrateProfileSettings(const Json& values)
			{
				++migrations;
				return migrationFixture.is_object() ? migrationFixture : values;
			}
			bool ReadLegacyVisuals(const std::filesystem::path&, Json& values, std::string& error)
			{
				++legacyReads;
				if (legacyFixture.is_object()) {
					values = legacyFixture;
					return true;
				}
				error = "Legacy fixture not provided";
				return false;
			}
		} adaptiveBrightness;
	}
}
namespace Util::PathHelpers
{
	std::filesystem::path testRoot;
	std::filesystem::path GetCommunityShaderPath() { return testRoot; }
	std::filesystem::path GetLogPath() { return testRoot / "logs" / "CSX.log"; }
}
namespace MenuUI
{
	enum class GlobalSettingsAction
	{
		Load
	};
	const char* GetGlobalSettingsActionBlockReason(GlobalSettingsAction) { return nullptr; }
}
struct SettingsOverrideManager
{
	static SettingsOverrideManager* GetSingleton()
	{
		static SettingsOverrideManager manager;
		return &manager;
	}
	void ApplyGlobalOverrides(Json&) {}
	void ApplyOverrides(const std::string&, Json&) {}
};
struct WeatherManager
{
	static WeatherManager* GetSingleton()
	{
		static WeatherManager manager;
		return &manager;
	}
	void NotifyUserSettingsChanged() {}
};
namespace WeatherVariables
{
	struct GlobalWeatherRegistry
	{
		static GlobalWeatherRegistry* GetSingleton()
		{
			static GlobalWeatherRegistry registry;
			return &registry;
		}
		void CaptureFeatureUserSettings(const std::string&) {}
	};
}
namespace PerformanceTuningRenderer
{
	void NotifyFeatureSettingsChanged(Feature*) {}
	const char* GetFeatureControlBlockReason(Feature*) { return nullptr; }
	const char* GetFeatureToggleFailureReason(Feature*) { return nullptr; }
	bool SetFeatureEnabled(Feature* feature, bool enabled)
	{
		feature->SetPerformanceToggleEnabled(enabled);
		return true;
	}
	Json CaptureFeatureToggleHistory() { return Json::object(); }
	void RestoreFeatureToggleHistory(const Json&) {}
	template <class Apply>
	bool ApplyFeatureSettingsTransaction(const std::vector<Feature*>&, Apply apply)
	{
		return apply();
	}
}
namespace logger
{
	template <class... Args>
	void error(Args&&...)
	{}
	template <class... Args>
	void warn(Args&&...)
	{}
}

#include "look_profiles_under_test.h"

void TestInheritedModlistFeatureSave(const std::filesystem::path& root)
{
	auto* feature = Feature::GetFeatureList().front();
	const auto originalSettings = feature->settings;
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	Feature other;
	other.name = "Hair Specular";
	other.shortName = "HairSpecular";
	other.settings = { { "enabled", true }, { "SpecularMult", .5 } };
	Feature::additional = { &other };
	Util::PathHelpers::testRoot = root / "InheritedSave";
	const Json authored{ { "MinDiffuseVisibility", .75 } };
	const auto baselinePath = LookProfiles::RootPath() / "Inherited" / "Baseline" / "Skylighting.json";
	Save(baselinePath, authored);
	Save(Util::PathHelpers::testRoot / ModlistSettings::FileName,
		{ { "format", "CSX.ModlistSettings" }, { "version", 1 }, { "visualProfile", "Inherited" } });
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	Json defaults = Json::object();
	profiles.LoadModlistDefaults(defaults);
	profiles.Load(defaults, Json::object());
	Require(profiles.GetLoadError().empty() && profiles.ActiveId() == "Inherited", "Inherited profile applies before the first user save");
	std::string error;
	Require(profiles.Restore(error, "Inherited") && profiles.Inspect()["followsModlist"] == true,
		"Restoring the active supplied preset retains modlist following before the first user save");
	feature->settings["MinDiffuseVisibility"] = .45;
	Json saved{ { "Skylighting", feature->settings }, { "Hair Specular", other.settings }, { "Unrelated", { { "value", 7 } } } };
	other.settings["SpecularMult"] = .8;
	Require(profiles.PrepareSave(saved, error, feature), "First feature save accepts an already applied modlist profile");
	Require(saved["Presets"]["followModlist"] == true && saved["Presets"]["activePackId"] == "Inherited" &&
				saved["Presets"]["baselinePackIds"] == Json::array({ "Inherited" }) && saved["Unrelated"]["value"] == 7,
		"Feature save persists inherited selection and preserves unrelated saved data");
	Require(saved["Presets"]["csxProfiles"]["Inherited"]["edits"]["Skylighting"]["MinDiffuseVisibility"] == .45,
		"Feature save persists personal edits against the supplied baseline");
	Require(saved["Hair Specular"]["SpecularMult"] == .5 && !saved["Presets"]["csxProfiles"]["Inherited"]["edits"].contains("HairSpecular"),
		"First feature save cannot capture another feature's unsaved edits");
	const auto firstSave = saved;
	Require(profiles.PrepareSave(saved, error, feature) && saved == firstSave, "Repeated inherited feature saves are stable");
	for (const auto& invalid : { Json{ { "baselinePackIds", false } }, Json{ { "activePackId", "Different" } },
			 Json{ { "baselinePackIds", Json::array({ 7 }) } }, Json{ { "followModlist", "yes" } } }) {
		auto malformed = saved;
		malformed["Presets"].update(invalid);
		const auto unchanged = malformed;
		Require(!profiles.PrepareSave(malformed, error, feature) && malformed == unchanged,
			"Inconsistent saved selection metadata cannot silently lose personal feature edits");
	}
	profiles.Load(defaults, saved);
	Require(profiles.GetLoadError().empty() && feature->settings["MinDiffuseVisibility"] == .45,
		"Personal feature edits survive reload over modlist defaults");
	Require(ReadProfileDocument(baselinePath) == authored, "Personal feature saves preserve the author's preset");
	Require(profiles.Clear(error), "Explicit profile changes remain available");
	const auto beforeRejectedSave = saved;
	Require(!profiles.PrepareSave(saved, error, feature) && saved == beforeRejectedSave,
		"A feature save cannot silently commit an unrelated explicit profile switch");
	Save(Util::PathHelpers::testRoot / ModlistSettings::FileName,
		{ { "format", "CSX.ModlistSettings" }, { "version", 1 }, { "interface", { { "Menu", { { "ToggleKey", 42 } } } } } });
	defaults = Json::object();
	profiles.LoadModlistDefaults(defaults);
	profiles.Load(defaults, Json::object());
	Require(profiles.GetLoadError().empty() && profiles.ActiveId().empty(), "Interface-only modlists have no visual selection");
	SceneSettingsManager::GetSingleton()->state.edits = Json::array({ { { "feature", "Skylighting" }, { "setting", "MinDiffuseVisibility" }, { "value", .6 } } });
	Json interfaceSave{ { "Skylighting", feature->settings } };
	Require(profiles.PrepareSave(interfaceSave, error, feature) && interfaceSave["Presets"]["csxLookSchema"] == 1 &&
				interfaceSave["Presets"]["followModlist"] == true && interfaceSave["Presets"]["activePackId"] == "" &&
				interfaceSave["Presets"]["csxInteriorEdits"][0]["value"] == .6,
		"First feature save under interface-only defaults includes its scene edits and empty inherited selection");
	feature->settings = originalSettings;
	Feature::additional.clear();
	Util::PathHelpers::testRoot = originalRoot;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
}

void TestConflictingVisualFeatures(const std::filesystem::path& root)
{
	auto* sky = Feature::GetFeatureList().front();
	const auto original = sky->settings;
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	const auto originalFeatures = Feature::additional;
	Util::PathHelpers::testRoot = root / "VisualConflicts";
	Feature terrain, helper;
	terrain.name = "Terrain Tessellation";
	terrain.shortName = "TerrainTessellation";
	terrain.settings = { { "enabled", false }, { "Strength", .25 } };
	helper.name = "Terrain Helper";
	helper.shortName = "TerrainHelper";
	helper.settings = { { "enabled", false } };
	Feature::additional = { &terrain, &helper };
	const auto source = root / "TerrainSettingsUser.json";
	Save(source, { { terrain.name, { { "Enabled", true }, { "Strength", .75 } } },
					 { helper.name, { { "EnableTerrainHelper", true } } }, { sky->name, { { "MinDiffuseVisibility", .65 } } } });
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	terrain.loaded = helper.toggleSupported = false;
	terrain.conflict = "SmoothTerrain.dll";
	helper.conflict = "Missing companion";
	profiles.Load(Json::object(), Json::object());
	std::string error;
	const bool imported = profiles.ImportModlist(source, "Terrain", error, true, false);
	Require(imported, error);
	Require(sky->settings["MinDiffuseVisibility"] == .65 && !terrain.loads && !helper.loads &&
				!terrain.IsPerformanceToggleEnabled() && !helper.IsPerformanceToggleEnabled() && profiles.VisualFeatureOverrides().empty(),
		"Visuals import skips unavailable controls and still applies other appearance settings");
	Json saved = Json::object();
	const bool prepared = profiles.PrepareSave(saved, error);
	Require(prepared, error);
	profiles.Load(Json::object(), saved);
	Require(profiles.GetLoadError().empty() && profiles.ActiveId() == "Terrain" && profiles.Restore(error) &&
				!terrain.loads && !helper.loads && !helper.IsPerformanceToggleEnabled(),
		"the installed pack must also reload and restore under the same conflicts");
	auto edited = saved;
	auto& personal = edited["Presets"]["csxProfiles"]["Terrain"];
	personal["featureSwitches"][terrain.shortName] = false;
	personal["edits"][terrain.shortName]["Strength"] = .5;
	profiles.Load(Json::object(), edited);
	Require(profiles.GetLoadError().empty() && profiles.PrepareSave(edited, error) && !terrain.loads &&
				edited["Presets"]["csxProfiles"]["Terrain"]["featureSwitches"][terrain.shortName] == false,
		"a conflicting feature keeps its personal switch across saves");
	Require(profiles.Export("SharedTerrain", error), "export must accept validated dormant settings");
	const auto shared = ReadProfileDocument(LookProfiles::RootPath() / "SharedTerrain/SharedTerrain.json");
	Require(shared["csx"].contains("sceneOverrides") && shared["csx"]["sceneOverrides"].contains(terrain.shortName) &&
				shared["csx"]["sceneOverrides"][terrain.shortName].at("Strength") == .5,
		"exported personal edits must still override scene layers after a conflict ends");
	terrain.conflict = helper.conflict = nullptr;
	terrain.loaded = helper.toggleSupported = true;
	Require(profiles.Select("SharedTerrain", error) && !terrain.IsPerformanceToggleEnabled() &&
				terrain.settings["Strength"] == .5 && helper.IsPerformanceToggleEnabled(),
		"sharing a profile must preserve the authored settings and personal edits of inactive features");
	profiles.Load(Json::object(), saved);
	Require(profiles.GetLoadError().empty() && terrain.IsPerformanceToggleEnabled() &&
				terrain.settings["Strength"] == .75 && helper.IsPerformanceToggleEnabled(),
		"validated pack values must survive until the features become available");
	terrain.loaded = false;
	Require(!profiles.Restore(error), "a missing required feature without a known conflict must still fail validation");
	Feature::additional = originalFeatures;
	sky->settings = original;
	Util::PathHelpers::testRoot = originalRoot;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
}

void TestRestoreNamedProfiles(const std::filesystem::path& root)
{
	auto* feature = Feature::GetFeatureList().front();
	const auto originalSettings = feature->settings;
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	Util::PathHelpers::testRoot = root / "RestoreProfiles";
	const Json first{ { "MinDiffuseVisibility", .75 } };
	const Json second{ { "MinDiffuseVisibility", .25 } };
	Save(LookProfiles::RootPath() / "First" / "Baseline" / "Skylighting.json", first);
	Save(LookProfiles::RootPath() / "Second" / "Baseline" / "Skylighting.json", second);
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	std::string error;
	Require(profiles.Select("First", error), error.c_str());
	feature->settings["MinDiffuseVisibility"] = .65;
	Require(profiles.Select("Second", error), error.c_str());
	feature->settings["MinDiffuseVisibility"] = .35;
	feature->settings["MinSpecularVisibility"] = .55;
	feature->settings["ProbeGridQuality"] = 7;
	Require(profiles.Restore(error, "First") && profiles.ActiveId() == "First" && feature->settings["MinDiffuseVisibility"] == .75,
		"Restoring an inactive preset selects its supplied values");
	Require(feature->settings["ProbeGridQuality"] == 7, "Restoring a supplied preset preserves performance choices");
	Require(feature->settings["MinSpecularVisibility"] == .55, "Restoring a partial supplied preset preserves unspecified appearance values");
	Json firstRestoreSave{ { "Skylighting", feature->settings } };
	Require(profiles.PrepareSave(firstRestoreSave, error), error.c_str());
	profiles.Load(Json::object(), firstRestoreSave);
	Require(profiles.Select("Second", error) && feature->settings["MinDiffuseVisibility"] == .35,
		"Restoring and saving another preset preserves the previous preset's personal edits across reload");
	Require(profiles.Restore(error) && feature->settings["MinDiffuseVisibility"] == .25,
		"Restoring without an identifier still resets the active preset");
	feature->settings["MinDiffuseVisibility"] = .4;
	const auto beforeFailure = feature->settings;
	Require(!profiles.Restore(error, "Missing") && profiles.ActiveId() == "Second" && feature->settings == beforeFailure,
		"Restoring a missing preset preserves selection and edits");
	Require(profiles.Restore(error, "Second") && feature->settings["MinDiffuseVisibility"] == .25,
		"Each preset can restore its own supplied values");
	Json saved{ { "Skylighting", feature->settings } };
	Require(profiles.PrepareSave(saved, error), error.c_str());
	profiles.Load(Json::object(), saved);
	Require(profiles.ActiveId() == "Second" && feature->settings["MinDiffuseVisibility"] == .25,
		"Restored preset values survive save and reload");
	Require(profiles.Select("First", error) && feature->settings["MinDiffuseVisibility"] == .75,
		"Another restored preset remains restored after saving and switching");
	Require(ReadProfileDocument(LookProfiles::RootPath() / "First" / "Baseline" / "Skylighting.json") == first &&
				ReadProfileDocument(LookProfiles::RootPath() / "Second" / "Baseline" / "Skylighting.json") == second,
		"Restoration never rewrites either supplied preset");
	Require(profiles.Import(LookProfiles::RootPath() / "First", "First", error) && profiles.HasUnsavedImport(),
		"Reimporting an installed preset still requires saving its applied selection");
	Json snapshot;
	profiles.SaveSelection(snapshot);
	profiles.Load(Json::object(), snapshot, false);
	Require(profiles.GetLoadError().empty() && profiles.HasUnsavedImport(), "Temporary runtime snapshots cannot acknowledge an import as saved");
	auto rejected = saved;
	rejected["Presets"]["csxLookSchema"] = 2;
	profiles.Load(Json::object(), rejected);
	Require(!profiles.GetLoadError().empty() && profiles.HasUnsavedImport(), "A rejected reload retains pending import feedback");
	profiles.Load(Json::object(), saved);
	Require(profiles.GetLoadError().empty() && !profiles.HasUnsavedImport(), "Loading saved settings clears pending import feedback");
	feature->settings = originalSettings;
	Util::PathHelpers::testRoot = originalRoot;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
}

void TestLegacyProfileMigration()
{
	auto* feature = Feature::GetFeatureList().front();
	auto* scenes = SceneSettingsManager::GetSingleton();
	const auto originalSettings = feature->settings;
	const auto originalScenes = scenes->state;
	Presets::LookProfiles profile;
	profile.CaptureFactorySettings();
	const Json source{ { "Skylighting", feature->settings }, { "Other", { { "enabled", false }, { "quality", 2 } } },
		{ "Unavailable", { { "custom", 0 } } } };
	profile.Load(Json::object(), source);
	auto legacySource = source;
	legacySource["Disable at Boot"] = nullptr;
	auto effective = source;
	effective["Disable at Boot"] = { { "Upscaling", true } };
	profile.StageLegacySettings(legacySource, effective);
	auto preferenceSave = legacySource;
	preferenceSave["Menu"] = { { "FirstTimeSetupCompleted", true } };
	profile.AcceptLegacySettingsPatch(legacySource, preferenceSave);
	auto preferenceDraft = preferenceSave;
	std::string error;
	Require(profile.PrepareLegacySave(preferenceDraft, error) && preferenceDraft["Menu"]["FirstTimeSetupCompleted"] == true &&
				preferenceDraft.at("Disable at Boot") == effective.at("Disable at Boot"),
		"setup updates the legacy source without replacing inherited startup choices");
	profile.StageLegacySettings(source, source);
	const auto beforeDiffuse = feature->settings;
	feature->settings["MinDiffuseVisibility"] = .75f;
	profile.RecordUserEdits("Skylighting", beforeDiffuse, feature->settings);
	feature->settings["MinDiffuseVisibility"] = .87f;
	auto beforeManual = feature->settings;
	beforeManual["MinSpecularVisibility"] = .9f;
	profile.RecordUserEdits("Skylighting", beforeManual, feature->settings);
	globals::state->pbrMetalReflectionScale = .2f;
	scenes->savedEdits = Json::array({ Json{ { "feature", "Other" }, { "setting", "value" }, { "value", .4 }, { "paused", true } } });
	scenes->state.edits = Json::array({ Json{ { "feature", "Other" }, { "setting", "value" }, { "value", .9 }, { "paused", false } } });
	auto changed = source;
	changed["Other"]["quality"] = 3;
	Require(!profile.PrepareLegacySave(changed, error) && changed["Other"]["quality"] == 3,
		"migration cannot overwrite a source replaced after loading");
	changed["Presets"] = { { "csxLookSchema", 2 } };
	Require(!profile.PrepareLegacySave(changed, error) && changed["Presets"]["csxLookSchema"] == 2,
		"an externally installed profile schema cannot bypass legacy source protection");
	auto saved = source;
	Require(profile.PrepareLegacySave(saved, error), "legacy saved baseline prepares");
	saved["Skylighting"] = feature->settings;
	Require(profile.PrepareSave(saved, error, feature), "first feature save creates the current profile layout");
	Require(saved["Presets"]["csxLookSchema"] == 1 && saved["Presets"]["activePackId"] == "" &&
				saved["Other"] == source["Other"] && saved["Unavailable"] == source["Unavailable"] && !saved.contains("Advanced"),
		"migration preserves unrelated saved values and does not capture an unsaved core edit");
	Require(saved["Presets"]["csxInteriorEdits"] == scenes->savedEdits,
		"a feature save migrates other features' saved interior entries without their unsaved edits");
	Require(saved["Presets"]["csxProfiles"][""]["manualEdits"]["Skylighting"]["MinSpecularVisibility"] == feature->settings["MinSpecularVisibility"],
		"a legacy manual choice equal to its baseline retains explicit ownership");
	Require(saved["Presets"]["csxProfiles"][""]["manualEdits"]["Skylighting"]["MinDiffuseVisibility"] == .87f,
		"migration refreshes owned values changed through another settings path");
	Require(!profile.IsManaged(), "preparing migration cannot commit runtime ownership before the file write");
	Require(profile.AcceptSavedSettings(saved, error) && profile.IsManaged() && scenes->state.edits[0]["value"] == .9,
		"successful save adopts metadata without changing pending scene edits");
	const auto firstSave = saved;
	Require(profile.PrepareSave(saved, error, feature) && saved == firstSave, "second feature save is stable");
	for (Feature* owner : { feature, static_cast<Feature*>(nullptr) }) {
		auto future = saved;
		future["Presets"]["csxLookSchema"] = 2;
		const auto originalFuture = future;
		Require(!profile.PrepareSave(future, error, owner) && future == originalFuture,
			"feature and global saves protect a newer profile installed after loading");
	}
	feature->settings = originalSettings;
	globals::state->pbrMetalReflectionScale = 1.f;
	Presets::LookProfiles restored;
	restored.CaptureFactorySettings();
	restored.Load(Json::object(), saved);
	Require(restored.GetLoadError().empty() && feature->settings["MinDiffuseVisibility"] == .87f &&
				globals::state->pbrMetalReflectionScale == 1.f && scenes->state.edits == scenes->savedEdits,
		"reloading migration restores the saved feature and saved scenes, not unrelated unsaved values");
	feature->settings = originalSettings;
	scenes->state = originalScenes;
	scenes->savedEdits = Json::array();
	feature->loaded = false;
	Presets::LookProfiles unavailable;
	unavailable.CaptureFactorySettings();
	auto unavailableSource = source;
	unavailableSource["Skylighting"]["MinDiffuseVisibility"] = "retained unavailable schema";
	unavailable.Load(Json::object(), unavailableSource);
	unavailable.StageLegacySettings(unavailableSource, unavailableSource);
	auto unavailableSave = unavailableSource;
	Require(unavailable.PrepareSave(unavailableSave, error) && unavailableSave["Skylighting"] == unavailableSource["Skylighting"] &&
				!unavailableSave["Presets"]["csxProfiles"][""]["edits"].contains("Skylighting"),
		"unavailable settings remain opaque until their native loader can validate or migrate them");
	feature->loaded = true;
}

void TestProfilePersistence(const std::filesystem::path& root)
{
	Util::PathHelpers::testRoot = root / "Runtime";
	const auto library = Presets::LookProfiles::RootPath();
	auto* feature = Feature::GetFeatureList().front();
	const auto factory = feature->settings;
	Presets::LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	feature->settings["MinSpecularVisibility"] = .65f;
	std::string error;
	Require(profiles.Import(root / "Example", "Imported", error), "supported profile imports and selects");
	Require(profiles.HasUnsavedImport() && profiles.Inspect()["importPendingSave"] == true, "Import status explicitly requires a save");
	profiles.OnSettingsSaved(feature);
	Require(profiles.HasUnsavedImport(), "Saving only one feature cannot clear the pending import message");
	Require(!profiles.Import(root / "Missing", "Missing", error) && profiles.HasUnsavedImport(), "A failed import cannot clear earlier unsaved import feedback");
	Require(profiles.ActiveId() == "Imported" && feature->settings["MinDiffuseVisibility"] == .7f, "import applies authored appearance");
	Require(feature->settings["MinSpecularVisibility"] == .65f, "partial visual profiles retain unspecified appearance values");
	const auto authored = ReadLookPack(library, "Imported", { { "Skylighting", factory } });
	Require(authored.IsCompatible(), "imported profile is independently readable");

	feature->settings["MinDiffuseVisibility"] = .81f;
	feature->settings["ProbeGridQuality"] = 1;
	Json saved = { { "Skylighting", feature->settings }, { "Unrelated", { { "value", 42 } } } };
	Require(profiles.PrepareSave(saved, error), "full settings save records profile selection and edits");
	Require(profiles.HasUnsavedImport(), "Preparing a save does not claim that the import was persisted");
	saved["Presets"]["csxProfiles"]["Imported"]["edits"]["FutureFeature"] = { { "value", 7 } };
	Save(root / "SettingsUser.json", saved);
	profiles.OnSettingsSaved();
	Require(!profiles.HasUnsavedImport(), "Only a completed full save clears the pending import message");
	const auto disk = ReadProfileDocument(root / "SettingsUser.json");
	Require(disk["Presets"]["activePackId"] == "Imported" && disk["Skylighting"]["ProbeGridQuality"] == 1, "selection and performance survive serialization");

	feature->settings = factory;
	Presets::LookProfiles restored;
	restored.CaptureFactorySettings();
	restored.Load(Json::object(), disk);
	Require(restored.GetLoadError().empty() && restored.ActiveId() == "Imported", "saved selection reloads");
	Require(feature->settings["MinDiffuseVisibility"] == .81f && feature->settings["ProbeGridQuality"] == 1, "personal appearance and performance reload separately");
	Json resaved = { { "Skylighting", feature->settings } };
	Require(restored.PrepareSave(resaved, error), "reloaded profile can be saved again");
	Require(resaved["Presets"]["csxProfiles"]["Imported"]["edits"]["FutureFeature"]["value"] == 7, "unavailable personal feature edits survive save and reload");

	feature->settings["MinSpecularVisibility"] = .65f;
	Require(restored.PrepareSave(resaved, error, feature), "feature-only save retains the active profile");
	Require(resaved["Presets"]["csxProfiles"]["Imported"]["edits"]["Skylighting"]["MinSpecularVisibility"] == .65f, "feature save updates its personal profile edits");
	Require(resaved["Presets"]["csxProfiles"]["Imported"]["edits"]["FutureFeature"]["value"] == 7, "feature save preserves another feature's unavailable data");

	const auto before = feature->settings;
	Json beforeSelection;
	restored.SaveSelection(beforeSelection);
	const auto beforeScenes = Presets::LookSceneRuntime::testScenes;
	Require(!restored.Import(root / "PP", "RejectedPP", error) && error.starts_with("Requires Post Processing."), "PP import returns an unavailable requirement");
	Require(!std::filesystem::exists(library / "RejectedPP") && feature->settings == before, "rejected PP import publishes nothing and changes no feature values");
	Require(!restored.Import(root / "Bad", "RejectedInvalid", error) && error.starts_with("Invalid profile."), "malformed import returns an invalid-profile error");
	Json afterSelection;
	restored.SaveSelection(afterSelection);
	Require(afterSelection == beforeSelection && Presets::LookSceneRuntime::testScenes == beforeScenes, "failed imports preserve selection, personal edits and scene ownership");

	Save(library / "Failing" / "Baseline" / "Skylighting.json", { { "MinDiffuseVisibility", .1f } });
	feature->throwNext = true;
	Require(!restored.Select("Failing", error) && feature->settings == before && restored.ActiveId() == "Imported", "partial feature application rolls back values and selection");

	feature->transient = { { "MinDiffuseVisibility", .05f } };
	Require(restored.Export("Exported", error, root), "authored profile exports while a scene overrides the live appearance");
	const auto exported = ReadLookPack(root, "Exported", { { "Advanced", { { "Refraction Scale", 1.f }, { "PBR Metal Reflection Scale", 1.f }, { "PBR Metal Highlight Scale", 1.f } } }, { "Skylighting", factory } });
	Require(exported.IsCompatible() && exported.baseline["Skylighting"]["MinDiffuseVisibility"] == .81f, "export uses authored settings rather than temporary scene values");
	Require(exported.featureSwitches.at("Skylighting") == true, "visual export records the feature switch");
	Require(exported.sceneOverrides.at("Skylighting")["MinDiffuseVisibility"] == .81f,
		"visual export preserves personal priority over inherited scene rules");
	feature->settings["EnableSkylighting"] = false;
	feature->restoreVisualOnEnable = true;
	Require(restored.Import(root / "Exported", "SwitchLook", error), "visual switch profile imports");
	Require(feature->settings["EnableSkylighting"] == true && feature->settings["MinDiffuseVisibility"] == .81f && restored.ControlsFeatureSwitch("Skylighting"),
		"visual import applies authored settings after restoring an enabled configuration");
	const auto editedBefore = feature->settings;
	feature->settings["MinDiffuseVisibility"] = .91f;
	restored.RecordUserEdits("Skylighting", editedBefore, feature->settings);
	Require(restored.PersonalAppearance("Skylighting", feature->settings)["MinDiffuseVisibility"] == .91f,
		"manual appearance edits take priority over scene values");
	feature->settings["MinDiffuseVisibility"] = .93f;
	Json manualSaved = { { "Skylighting", feature->settings } };
	Require(restored.PrepareSave(manualSaved, error), "manual scene overrides save with the profile");
	Presets::LookProfiles manualReload;
	manualReload.CaptureFactorySettings();
	manualReload.Load(Json::object(), manualSaved);
	Require(feature->settings["MinDiffuseVisibility"] == .93f && manualReload.PersonalAppearance("Skylighting", feature->settings)["MinDiffuseVisibility"] == .93f,
		"later changes to owned values survive save and reload");
	const auto editedAgain = feature->settings;
	feature->settings["MinDiffuseVisibility"] = .81f;
	restored.RecordUserEdits("Skylighting", editedAgain, feature->settings);
	Require(restored.PersonalAppearance("Skylighting", feature->settings)["MinDiffuseVisibility"] == .81f,
		"an explicit value equal to the baseline still overrides scene rules");
	feature->settings["EnableSkylighting"] = false;
	Require(restored.ControlsFeatureSwitch("Skylighting") && !feature->IsPerformanceToggleEnabled(), "manual feature changes do not surrender visual ownership");
	Json manualSwitchSettings = { { "Skylighting", feature->settings } };
	Require(restored.PrepareSave(manualSwitchSettings, error), "manual visual feature switches save");
	Presets::LookProfiles switchReload;
	switchReload.CaptureFactorySettings();
	switchReload.Load(Json::object(), manualSwitchSettings);
	Require(switchReload.ControlsFeatureSwitch("Skylighting") && !feature->IsPerformanceToggleEnabled(),
		"manual feature choices remain effective and protected after reload");
	Require(restored.Import(library / "SwitchLook", "SwitchLook", error) && feature->IsPerformanceToggleEnabled() && feature->settings["MinDiffuseVisibility"] == .81f,
		"explicit reimport reapplies visual settings and feature switch");
	feature->restoreVisualOnEnable = false;
	Require(exported.scenes == authored.scenes && exported.periodicContexts == authored.periodicContexts, "weather, time and location rules survive import and export");
	Require(exported.documents.at("Baseline/PostProcessing.json") == authored.documents.at("Baseline/PostProcessing.json"), "unsupported inactive settings survive full import and export");
	Require(ReadLookPack(library, "Imported", { { "Skylighting", factory } }).baseline == authored.baseline, "personal edits never rewrite the source pack");
	feature->transient = Json::object();

	Save(library / "PP" / "Baseline" / "PostProcessing.json", { { "Exposure", 1.f } });
	Save(library / "Invalid" / "Baseline" / "Skylighting.json", { { "MinDiffuseVisibility", "wrong" } });
	const auto catalog = restored.Inspect();
	Require(catalog["postProcessingAvailable"] == false, "inspection cannot advertise PP support");
	for (const auto& pack : catalog["packs"]) {
		if (pack["id"] == "PP")
			Require(pack["status"] == "unavailable" && pack["summary"] == "Requires Post Processing." && !pack["unavailable"].empty(), "UI and API receive the unavailable requirement");
		if (pack["id"] == "Invalid")
			Require(pack["status"] == "invalid" && pack["summary"] == "Invalid profile." && !pack["errors"].empty(), "UI and API receive malformed-profile feedback");
	}
	Require(restored.Import(root / "Exported" / "Exported.json", "Reimported", error) &&
				restored.ActiveId() == "Reimported" && feature->settings["MinDiffuseVisibility"] == .81f,
		"a freshly exported manifest can be imported from a different folder and applied");
	Require(restored.Import(library / "Reimported" / "Reimported.json", "Reimported", error),
		"reopening an installed manifest selects it without replacing its folder");
}
