#pragma once

#include "Presets/LookProfileState.h"

#include <future>
#include <mutex>
#include <thread>

namespace FeatureSettingsSaveTest
{
	using json = nlohmann::json;
	struct Feature
	{
		std::string name;
		bool loaded = true;
		int notified = 0;
		json settings;
		bool rejectDraft = false;
		static inline std::vector<Feature*> features;
		static const auto& GetFeatureList() { return features; }
		const std::string& GetName() const { return name; }
		const std::string& GetShortName() const { return name; }
		const std::string& GetDisplayName() const { return name; }
		bool HasFeatureSettings() const { return true; }
		void Save(json& root) { root[name] = settings; }
		void SaveSettings(json& value) { value = settings; }
		void SaveBaseSettings(json& value) { value = settings; }
		void OnSettingsSaved() { ++notified; }
		void ValidateSettingsForSave(const json&) const
		{
			if (rejectDraft)
				throw std::invalid_argument("Invalid personal settings draft");
		}
	};
	namespace Presets
	{
		struct LookProfiles
		{
			bool rejectSave = false;
			bool throwOnSave = false;
			int completedFullSaves = 0;
			void OnSettingsSaved(Feature* feature)
			{
				if (!feature)
					++completedFullSaves;
			}
			static LookProfiles& Get()
			{
				static LookProfiles instance;
				return instance;
			}
			bool IsManaged() const { return false; }
			bool PrepareLegacySave(json& settings, std::string& error) const { return ::Presets::ValidateSavedLookSchema(settings, error); }
			void AcceptLegacySettingsPatch(const json&, const json&) {}
			bool AcceptSavedSettings(const json&, std::string&) { return true; }
			bool PrepareSave(json&, std::string& error, Feature*)
			{
				if (throwOnSave)
					throw std::runtime_error("Cannot collect Visuals profile");
				if (rejectSave)
					error = "The saved Look is unavailable";
				return !rejectSave;
			}
		};
	}
	namespace globals
	{
		struct Menu
		{
			int resets = 0;
			std::string accepted;
			std::string message;
			bool PrepareSettingsMutation() { return true; }
			void ReportSettingsSaveResult(bool, std::string value) { message = std::move(value); }
			void AcceptCurrentFeatureSettingsAsClean(const std::string& name) { accepted = name; }
			void AcceptSavedProfileMetadata(const json&) {}
			void CaptureFeatureMenuSettings(const std::string&, json&) const {}
			void ResetSettingsDirtyState() { ++resets; }
		} storage;
		auto* menu = &storage;
	}
	struct PerformanceTuningRenderer
	{
		static inline bool busy = false;
		static bool HasActiveMeasurements() { return busy; }
		static bool BlocksSettingsInteraction() { return HasActiveMeasurements(); }
	};
	struct WeatherManager
	{
		static WeatherManager* GetSingleton()
		{
			static WeatherManager manager;
			return &manager;
		}
		int GetActiveVariablesForFeature(const std::string&) { return 0; }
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
			void SerializeFeatureUserSettings(const std::string&, int, const std::function<void()>& save) { save(); }
		};
	}
	namespace Plugin
	{
		constexpr std::string_view VERSION_LABEL = "CSX 3.21.0-VR";
	}
	namespace PresetCompatibility = ::PresetCompatibility;
	namespace Util::FileHelpers
	{
		enum class JsonFileReadResult
		{
			Success,
			NotFound,
			Error
		};
		json file;
		JsonFileReadResult result = JsonFileReadResult::Success;
		JsonFileReadResult ReadJsonFile(const std::filesystem::path&, json& value, std::string& error)
		{
			if (result == JsonFileReadResult::Success)
				value = file;
			error = result == JsonFileReadResult::Error ? "Cannot read settings" : "";
			return result;
		}
	}
	namespace Util
	{
		using ::Util::IsSettingsSaveBlocked;
	}
	namespace SettingsSerialization
	{
		int writes = 0;
		bool fail = false;
		bool WriteFileAtomic(const std::filesystem::path&, const json& value, std::string& error)
		{
			++writes;
			if (fail) {
				error = "Cannot write settings";
				return false;
			}
			Util::FileHelpers::file = value;
			return true;
		}
		int checkedWrites = 0;
		bool WriteCheckedPatchAtomic(const std::filesystem::path& path, const json& original, const json& value, std::string& error)
		{
			++checkedWrites;
			if (original != Util::FileHelpers::file) {
				error = "Source changed";
				return false;
			}
			return WriteFileAtomic(path, value, error);
		}
		int backups = 0;
		bool WriteMigratedFileAtomic(const std::filesystem::path& path, const json& original, const json& value, std::string& error)
		{
			++backups;
			return WriteCheckedPatchAtomic(path, original, value, error);
		}
	}
	Feature* overrideFeature = nullptr;
	bool overrideFailure = false;
	std::string globalSection;
	json overrideValues;
	namespace SettingsMigrations
	{
		bool MigrateAdaptiveBalanceRootLayer(json&) { return false; }
		using ::SettingsMigrations::HasMalformedBootSettings;
		using ::SettingsMigrations::MigrateEditorSettingsRootLayer;
		using ::SettingsMigrations::MigrateReverseZStartup;
		constexpr std::string_view kAdaptiveBalanceFeatureName = "AdaptiveBrightness";
	}
	struct SettingsOverrideManager
	{
		static SettingsOverrideManager* GetSingleton()
		{
			static SettingsOverrideManager manager;
			return &manager;
		}
		bool IsEnabled() const { return true; }
		bool HasFeatureOverrides(const std::string&) const { return true; }
		bool HasUserOverride(const std::string&) const { return true; }
		json GetMergedOverrideSettings(const std::string&, const json&) { return json::object(); }
		bool SaveUserOverride(const std::string& name, const json& values, const json&, const std::string& section = {})
		{
			overrideValues[name] = values;
			if (name == "Global")
				globalSection = section;
			else
				for (auto* feature : Feature::features)
					if (feature->name == name)
						overrideFeature = feature;
			return !overrideFailure;
		}
	};
	std::string JoinSettingLayerNames(const std::vector<std::string>& names) { return names.empty() ? "" : names[0]; }
	namespace logger
	{
		template <class... T>
		void warn(T&&...)
		{}
		template <class... T>
		void info(T&&...)
		{}
	}
	struct State
	{
		enum class ConfigMode
		{
			USER,
			DEFAULT
		};
		bool blocked = false;
		std::mutex settingsPersistenceMutex;
		bool startupComplete = true;
		bool startupSaveReady = true;
		bool CanSaveSettingsDuringStartup() const { return startupSaveReady; }
		bool IsStartupMenuInitializationComplete() const { return startupComplete; }
		bool Save(ConfigMode mode = ConfigMode::USER, Feature* feature = nullptr);
		bool SaveFirstTimeSetupSettings(const json& values, std::string& error);
		bool SaveUIPreferences(const json& values, std::string& error);
		bool SaveSettingsPatch(const json& values, std::string& error);
		bool IsPersistentMutationBlocked() const { return blocked; }
		bool IsSaveLoadSafeModeActive() const { return blocked; }
		bool IsEngineSaveLoadActivityActive() const { return blocked; }
		bool isLoadingMenuOpen = false, pendingPostLoadRuntimeReset = false;
		json globalSettings = json::object();
		std::filesystem::path GetConfigPath(ConfigMode) { return "SettingsUser.json"; }
		void SaveToJson(json& values, bool)
		{
			values.update(globalSettings);
			for (auto* feature : Feature::GetFeatureList()) feature->Save(values);
		}
	};
	namespace globals
	{
		State* state = nullptr;
		namespace game
		{
			struct Prefs
			{
				int writes = 0;
				int* GetSetting(const char*) { return &writes; }
				void WriteSetting(int*) { ++writes; }
			};
			Prefs* iniPrefSettingCollection = nullptr;
		}
	}
	namespace REL
	{
		struct Module
		{
			static bool IsVR() { return true; }
		};
	}
	namespace Util
	{
		int nativeWrites = 0;
		void SaveGameSettings(int) { ++nativeWrites; }
	}
	struct DynamicCubemaps
	{
		int iniVRCubeMapSettings = 0;
		void OnSettingsSaved();
	};
	struct Upscaling
	{
		void OnSettingsSaved();
	};
#include "feature_settings_save_under_test.h"

	void RunStartup(auto require)
	{
		State state;
		state.blocked = true;
		state.startupComplete = false;
		state.globalSettings = {
			{ "Menu", { { "GlobalScale", 1.25 }, { "ToggleKey", { 17, 35 } }, { "SelectedThemePreset", "Custom" } } },
			{ "Disable at Boot", { { "TerrainTessellation", true } } },
			{ "Advanced", { { "Compiler Threads", 8 } } }
		};
		Feature vr{ "VR", true, 0, { { "VRMenuScale", 1.75 }, { "KeepDesktopWindowFocusedForVRMenu", false } } };
		Feature overlay{ "Performance Overlay", true, 0, { { "TextSize", 1.5 } } };
		Feature::features = { &vr, &overlay };
		Util::FileHelpers::file = { { "Unknown", { 0, false, nullptr } } };
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		require(state.Save() && Util::FileHelpers::file.at("Menu") == state.globalSettings.at("Menu") &&
					Util::FileHelpers::file.at("Disable at Boot") == state.globalSettings.at("Disable at Boot") &&
					Util::FileHelpers::file.at("Advanced") == state.globalSettings.at("Advanced") &&
					Util::FileHelpers::file.at("VR") == vr.settings && Util::FileHelpers::file.at("Performance Overlay") == overlay.settings &&
					Util::FileHelpers::file.at("Unknown") == json::array({ 0, false, nullptr }),
			"startup saves global UI, bindings, startup choices and feature settings while preserving unknown data");
		const auto saved = Util::FileHelpers::file;
		state.startupSaveReady = false;
		state.blocked = false;
		require(!state.Save() && !state.Save(State::ConfigMode::USER, &vr) && Util::FileHelpers::file == saved,
			"initialization blocks all settings saves even without engine transition signals");
		state.startupSaveReady = true;
		state.blocked = true;
		{
			std::promise<void> locked, release;
			auto released = release.get_future();
			std::jthread initializer([&] {
				const std::lock_guard lock(state.settingsPersistenceMutex);
				locked.set_value();
				released.wait();
			});
			locked.get_future().wait();
			std::string error;
			const bool fullSaved = state.Save();
			const bool featureSaved = state.Save(State::ConfigMode::USER, &vr);
			const bool patchSaved = state.SaveUIPreferences(json{ { "Menu", { { "SkipConstraintWarning", true } } } }, error);
			release.set_value();
			initializer.join();
			require(!fullSaved && !featureSaved && !patchSaved && !error.empty() && Util::FileHelpers::file == saved,
				"concurrent initialization or persistence rejects writes without modifying disk");
		}
		require(state.Save(), "save can retry after the persistence owner releases its lock");
		PerformanceTuningRenderer::busy = true;
		require(!state.Save() && Util::FileHelpers::file == saved, "startup cannot persist temporary performance settings");
		PerformanceTuningRenderer::busy = false;
		state.startupComplete = true;
		require(!state.Save() && !state.Save(State::ConfigMode::USER, &vr) && Util::FileHelpers::file == saved,
			"global and scoped writers retain world-transition guards after startup");
		state.startupComplete = false;
		vr.settings["VRMenuScale"] = 2.0;
		overlay.settings["TextSize"] = 2.0;
		require(state.Save(State::ConfigMode::USER, &vr) && Util::FileHelpers::file.at("VR") == vr.settings &&
					Util::FileHelpers::file.at("Performance Overlay") == saved.at("Performance Overlay"),
			"startup feature saves retain their scope");
		globals::state = &state;
		globals::game::Prefs prefs;
		globals::game::iniPrefSettingCollection = &prefs;
		DynamicCubemaps cubemaps;
		Upscaling upscaling;
		cubemaps.OnSettingsSaved();
		upscaling.OnSettingsSaved();
		require(Util::nativeWrites == 0 && prefs.writes == 0, "startup configuration saves cannot overwrite uninitialized Skyrim INI settings");
		state.startupComplete = true;
		cubemaps.OnSettingsSaved();
		upscaling.OnSettingsSaved();
		require(Util::nativeWrites == 1 && prefs.writes == 1, "native INI writes resume after initialization");
		globals::game::iniPrefSettingCollection = nullptr;
		globals::state = nullptr;
		Feature::features.clear();
	}

	void RunSetup(auto require)
	{
		State state;
		std::string error;
		const json saved = {
			{ "Menu", { { "Theme", "saved theme" }, { "FirstTimeSetupCompleted", false } } },
			{ "Feature", { { "value", 7 } } }, { "Unknown", { false, 0, nullptr } }
		};
		const int resets = globals::menu->resets;
		const json single{ { "FirstTimeSetupCompleted", true }, { "ToggleKey", 35 }, { "CSEditorToggleKey", 0 } };
		const json chord{ { "FirstTimeSetupCompleted", true }, { "ToggleKey", { 17, 35 } }, { "CSEditorToggleKey", { 17, 16, 35 } } };
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
		const int checks = SettingsSerialization::checkedWrites;
		for (const auto& setup : { single, chord }) {
			Util::FileHelpers::file = saved;
			require(state.SaveFirstTimeSetupSettings(setup, error) && error.empty(), "setup accepts canonical single-key and chord encodings");
			auto expected = saved;
			expected["Menu"].update(setup);
			require(Util::FileHelpers::file == expected && globals::menu->resets == resets,
				"setup changes only its three fields without clearing unrelated dirty state");
			const int writes = SettingsSerialization::writes;
			require(state.SaveFirstTimeSetupSettings(setup, error) && SettingsSerialization::writes == writes, "unchanged setup avoids another disk write");
		}
		require(SettingsSerialization::checkedWrites == checks, "ordinary setup needs no extra source read");
		auto recoverable = saved;
		recoverable["Settings Format"] = { { "version", 1u }, { "settingsRevision", PresetCompatibility::kSettingsContractRevision }, { "runtime", "VR" } };
		recoverable["Disable at Boot"] = nullptr;
		Util::FileHelpers::file = recoverable;
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(recoverable, Plugin::VERSION_LABEL));
		const int backups = SettingsSerialization::backups;
		auto expected = recoverable;
		expected["Menu"].update(single);
		SettingsSerialization::fail = true;
		require(!state.SaveFirstTimeSetupSettings(single, error) && !error.empty() && Util::FileHelpers::file == recoverable,
			"failed setup writes retain the recoverable source for retry");
		SettingsSerialization::fail = false;
		require(state.SaveFirstTimeSetupSettings(single, error) && Util::FileHelpers::file == expected &&
					SettingsSerialization::checkedWrites == checks + 2 && SettingsSerialization::backups == backups,
			"invalid boot flags must not block setup or widen its menu patch");
		require(PresetCompatibility::Evaluate(Util::FileHelpers::file, Plugin::VERSION_LABEL).ShouldApply(),
			"setup completion must remain readable on restart before a full save");
		state.globalSettings["Disable at Boot"] = { { "Upscaling", true } };
		require(state.Save() && SettingsSerialization::backups == backups + 1 &&
					Util::FileHelpers::file.at("Disable at Boot") == state.globalSettings.at("Disable at Boot") &&
					Util::FileHelpers::file.at("Menu") == expected.at("Menu") && Util::FileHelpers::file.at("Unknown") == saved.at("Unknown") &&
					!PresetCompatibility::NeedsUserMigration(Util::FileHelpers::file),
			"explicit save backs up even a current-format file before repairing the boot section");
		for (const json malformed : { json::array(), json{ { "Menu", nullptr } }, json{ { "Preset Compatibility", false } } }) {
			Util::FileHelpers::file = malformed;
			const int writes = SettingsSerialization::writes;
			require(!state.SaveFirstTimeSetupSettings(single, error) && !error.empty() &&
						Util::FileHelpers::file == malformed && SettingsSerialization::writes == writes,
				"setup protects malformed and rejected on-disk settings");
		}
		Util::FileHelpers::file = saved;
		for (const json badKey : { json("End"), json(-1), json(0x100000000ULL), json{ 17, "End" } }) {
			auto invalid = single;
			invalid["ToggleKey"] = badKey;
			require(!state.SaveFirstTimeSetupSettings(invalid, error) && Util::FileHelpers::file == saved, "setup rejects malformed shortcut storage");
		}
		auto extra = single;
		extra["Theme"] = "unsaved theme";
		require(!state.SaveFirstTimeSetupSettings(extra, error) && Util::FileHelpers::file == saved, "setup cannot persist extra Menu fields");
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Error;
		require(!state.SaveFirstTimeSetupSettings(single, error) && Util::FileHelpers::file == saved, "setup retains unreadable settings");
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
		SettingsSerialization::fail = true;
		require(!state.SaveFirstTimeSetupSettings(single, error) && Util::FileHelpers::file == saved, "failed setup write preserves the saved document");
		SettingsSerialization::fail = false;
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json{ { "Preset Compatibility", false } }, Plugin::VERSION_LABEL));
		require(!state.SaveFirstTimeSetupSettings(single, error) && Util::FileHelpers::file == saved, "setup honors a rejected loaded profile");
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::NotFound;
		require(state.SaveFirstTimeSetupSettings(single, error) && Util::FileHelpers::file == json{ { "Menu", single } }, "new setup writes only its owned values");
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
	}

	void RunUIPreferences(auto require)
	{
		State state;
		std::string error;
		const json saved{
			{ "Menu", { { "Theme", "saved theme" }, { "SkipConstraintWarning", false } } },
			{ "Performance Overlay", { { "ShowInOverlay", true }, { "TextSize", 1.5 } } },
			{ "Unknown", { false, 0, nullptr } }
		};
		const json patch{ { "Menu", { { "SkipConstraintWarning", true }, { "SkipClearCacheConfirmation", true } } },
			{ "Performance Overlay", { { "ShowInOverlay", false } } } };
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
		Util::FileHelpers::file = saved;
		auto expected = saved;
		expected.merge_patch(patch);
		require(state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == expected,
			"UI preference transaction preserves all unrelated saved data");
		const int writes = SettingsSerialization::writes;
		require(state.SaveUIPreferences(patch, error) && SettingsSerialization::writes == writes,
			"identical disk values avoid an atomic replacement");
		for (const json invalid : { json::array(), json::object(), json{ { "Menu", json::object() } },
				 json{ { "Menu", { { "Theme", false } } } }, json{ { "Menu", { { "SkipConstraintWarning", 1 } } } },
				 json{ { "Performance Overlay", { { "ShowInOverlay", nullptr } } } } }) {
			require(!state.SaveUIPreferences(invalid, error) && !error.empty() && Util::FileHelpers::file == expected,
				"invalid UI fields or types cannot mutate disk");
		}
		for (const json invalidDisk : { json::array(), json{ { "Menu", nullptr } },
				 json{ { "Performance Overlay", 42 } }, json{ { "Preset Compatibility", false } } }) {
			Util::FileHelpers::file = invalidDisk;
			require(!state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == invalidDisk,
				"malformed saved owners retain their original file");
		}
		Util::FileHelpers::file = saved;
		state.blocked = true;
		require(!state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == saved, "busy writer retains settings");
		state.blocked = false;
		SettingsSerialization::fail = true;
		require(!state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == saved, "failed replacement retains settings");
		SettingsSerialization::fail = false;
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Error;
		require(!state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == saved, "failed read retains settings");
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json{ { "Preset Compatibility", false } }, Plugin::VERSION_LABEL));
		require(!state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == saved, "loaded rejection blocks preference saves");
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		require(state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == expected, "valid retry applies the complete patch");
		state.blocked = true;
		state.startupComplete = false;
		Util::FileHelpers::file = saved;
		require(state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == expected,
			"startup preference persistence retains its normal scope");
		state.startupSaveReady = false;
		require(!state.SaveUIPreferences(patch, error) && Util::FileHelpers::file == expected,
			"preference writes pause during initialization");
	}

	void Run(auto require)
	{
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		{
			State sourceGuard;
			Feature upscaling{ "Upscaling", true, 0, { { "upscaleMethod", 2 }, { "qualityMode", 1 } } };
			Feature::features = { &upscaling };
			for (const auto& malformed : { json(false), json::array({ 1, 2 }) }) {
				for (auto* owner : { &upscaling, static_cast<Feature*>(nullptr) }) {
					Util::FileHelpers::file = { { "Settings Format", { { "version", 1u },
																		 { "settingsRevision", PresetCompatibility::kSettingsContractRevision }, { "runtime", "VR" } } },
						{ "Upscaling", malformed } };
					const auto source = Util::FileHelpers::file;
					const auto writes = SettingsSerialization::writes;
					const auto backups = SettingsSerialization::backups;
					const auto resets = globals::menu->resets;
					require(!sourceGuard.Save(State::ConfigMode::USER, owner) && Util::FileHelpers::file == source &&
								SettingsSerialization::writes == writes && SettingsSerialization::backups == backups &&
								globals::menu->resets == resets && upscaling.notified == 0,
						"source validation must precede snapshots that would replace an invalid settings section");
				}
			}
		}
		{
			State waterState;
			Feature visuals{ "Visuals", true, 0, { { "enabled", true } } };
			Feature water{ "Unified Water", true, 0, { { "UseOptimisedMeshes", false }, { "ShallowWaterStrength", .35 }, { "ShallowSurfaceDepthRangeUnits", 512.0 } } };
			Feature::features = { &visuals, &water };
			Util::FileHelpers::file = { { "Visuals", { { "enabled", false } } },
				{ "Unified Water", { { "UseOptimisedMeshes", true }, { "ShallowWaterStrength", .2 }, { "ShallowSurfaceDepthRangeUnits", 256.0 } } } };
			require(waterState.Save(State::ConfigMode::USER, &visuals) &&
						Util::FileHelpers::file["Unified Water"]["UseOptimisedMeshes"] == true &&
						Util::FileHelpers::file["Unified Water"]["ShallowSurfaceDepthRangeUnits"] == 512.0 &&
						overrideValues["Unified Water"] == Util::FileHelpers::file["Unified Water"],
				"Visuals saves appearance in both settings layers without capturing pending mesh changes");
			water.settings["ShallowWaterStrength"] = .9;
			require(waterState.Save(State::ConfigMode::USER, &water) &&
						Util::FileHelpers::file["Unified Water"]["UseOptimisedMeshes"] == false &&
						Util::FileHelpers::file["Unified Water"]["ShallowWaterStrength"] == .35 &&
						overrideValues["Unified Water"] == Util::FileHelpers::file["Unified Water"],
				"Unified Water saves meshes in both settings layers without capturing pending appearance changes");
		}
		Feature selected{ "Selected", true, 0, { { "value", 2 } } };
		Feature other{ "Other", true, 0, { { "value", 99 } } };
		Feature::features = { &selected, &other };
		Util::FileHelpers::file = { { "Selected", { { "value", 1 } } }, { "Other", { { "value", 3 } } }, { "Unknown", "retain" } };
		State state;
		require(state.Save(State::ConfigMode::USER, &selected), "scoped persistence succeeds");
		require(Util::FileHelpers::file["Selected"]["value"] == 2 && Util::FileHelpers::file["Other"]["value"] == 3 && Util::FileHelpers::file["Unknown"] == "retain", "feature save preserves unrelated persisted and unknown sections");
		require(other.settings["value"] == 99 && other.notified == 0 && selected.notified == 1, "only selected feature receives post-save handling");
		require(globals::menu->message == "Selected settings saved successfully to SettingsUser.json.", "scoped save feedback names the feature without claiming unrelated settings were saved");
		require(globals::menu->accepted == "Selected" && globals::menu->resets == 0 && overrideFeature == &selected && globalSection == "Selected", "feature save scopes clean state and both override layers");
		globals::menu->accepted.clear();
		overrideFailure = true;
		require(!state.Save(State::ConfigMode::USER, &selected) && globals::menu->accepted.empty(), "failed override persistence keeps the feature dirty");
		overrideFailure = false;
		const auto before = Util::FileHelpers::file;
		const auto writesBeforeValidation = SettingsSerialization::writes;
		selected.rejectDraft = true;
		require(!state.Save(State::ConfigMode::USER, &selected) && !state.Save(), "feature and global saves reject invalid drafts");
		require(SettingsSerialization::writes == writesBeforeValidation && Util::FileHelpers::file == before && globals::menu->accepted.empty() && globals::menu->resets == 0,
			"invalid drafts cannot write files or clear unsaved state");
		selected.rejectDraft = false;
		SettingsSerialization::fail = true;
		selected.settings["value"] = 7;
		require(!state.Save(State::ConfigMode::USER, &selected) && Util::FileHelpers::file == before && globals::menu->accepted.empty(), "failed writes preserve saved values and dirty state");
		SettingsSerialization::fail = false;
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Error;
		const int writes = SettingsSerialization::writes;
		require(!state.Save(State::ConfigMode::USER, &selected) && SettingsSerialization::writes == writes, "unreadable saved settings are protected");
		Util::FileHelpers::result = Util::FileHelpers::JsonFileReadResult::Success;
		state.blocked = true;
		require(!state.Save(State::ConfigMode::USER, &selected) && SettingsSerialization::writes == writes, "save/load activity blocks scoped persistence");
		state.blocked = false;
		const json marker = {
			{ "contractVersion", 1u }, { "presetId", "custom-older-modlist" }, { "presetVersion", "d2026.10.15.1" },
			{ "target", { { "runtime", "VR" }, { "minimumVersion", "3.18" }, { "maximumVersionExclusive", "3.19" } } },
			{ "settingsContract", { { "revision", 6u }, { "sourceTreeSha256", std::string(64, 'A') } } }
		};
		Util::FileHelpers::file["Preset Compatibility"] = marker;
		Util::FileHelpers::file["Version"] = "CSX 3.20.1-VR";
		Util::FileHelpers::file["Upscaling"] = { { "upscaleMethod", 2 }, { "upscaleMethodNoDLSS", 2 }, { "qualityMode", 1 } };
		Util::FileHelpers::file["Performance Profiles"] = { { "version", 1 }, { "base", "Quality" },
			{ "choices", { { "upscaling", { { "upscaleMethod", 2 }, { "qualityMode", 1 } } } } } };
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(Util::FileHelpers::file, Plugin::VERSION_LABEL));
		const auto beforeMigration = Util::FileHelpers::file;
		const int resetsBeforeMigration = globals::menu->resets;
		const int writesBeforePreparation = SettingsSerialization::writes;
		for (bool* failure : { &Presets::LookProfiles::Get().rejectSave, &Presets::LookProfiles::Get().throwOnSave }) {
			*failure = true;
			require(!state.Save(State::ConfigMode::USER, &selected) && Util::FileHelpers::file == beforeMigration &&
						SettingsSerialization::writes == writesBeforePreparation && globals::menu->resets == resetsBeforeMigration &&
						PresetCompatibility::GetPublished().settingsContractRevision == 6,
				"failed Visuals preparation preserves the legacy file, identity and dirty state");
			*failure = false;
		}
		SettingsSerialization::fail = true;
		require(!state.Save(State::ConfigMode::USER, &selected) && Util::FileHelpers::file == beforeMigration &&
					PresetCompatibility::GetPublished().settingsContractRevision == 6,
			"failed migration writes preserve the old profile and its loaded identity");
		SettingsSerialization::fail = false;
		require(state.Save(State::ConfigMode::USER, &selected) && !Util::FileHelpers::file.contains("Preset Compatibility") &&
					Util::FileHelpers::file["Preset Source"] == marker && Util::FileHelpers::file["Version"].get<std::string>() == Plugin::VERSION_LABEL &&
					Util::FileHelpers::file["Settings Format"]["settingsRevision"] == PresetCompatibility::kSettingsContractRevision &&
					Util::FileHelpers::file["Other"] == beforeMigration["Other"] && globals::menu->resets == resetsBeforeMigration,
			"first feature save upgrades legacy MGO metadata without saving another feature's edits");
		require(Util::FileHelpers::file["Upscaling"] == beforeMigration["Upscaling"] &&
					Util::FileHelpers::file["Performance Profiles"]["version"] == 2 &&
					Util::FileHelpers::file["Performance Profiles"]["choices"] == beforeMigration["Performance Profiles"]["choices"],
			"migration upgrades the saved performance format while retaining explicit FSR and Ultra Quality choices");
		const auto converted = Util::FileHelpers::file;
		for (Feature* owner : { &selected, static_cast<Feature*>(nullptr) }) {
			Util::FileHelpers::file["Performance Profiles"]["version"] = 3;
			const auto futureProfile = Util::FileHelpers::file;
			const int writesBeforeFutureProfile = SettingsSerialization::writes;
			require(!state.Save(State::ConfigMode::USER, owner) && Util::FileHelpers::file == futureProfile &&
						SettingsSerialization::writes == writesBeforeFutureProfile,
				"future performance formats cannot be downgraded by feature or global saves");
			Util::FileHelpers::file = converted;
		}
		const auto backupsAfterMigration = SettingsSerialization::backups;
		for (Feature* owner : { &selected, static_cast<Feature*>(nullptr) }) {
			Util::FileHelpers::file["Presets"] = { { "csxLookSchema", 2 } };
			const auto futureLook = Util::FileHelpers::file;
			require(!state.Save(State::ConfigMode::USER, owner) && Util::FileHelpers::file == futureLook,
				"source schema validation precedes full snapshots and partial profile updates");
			Util::FileHelpers::file = converted;
		}
		require(state.Save(State::ConfigMode::USER, &selected) && Util::FileHelpers::file == converted &&
					SettingsSerialization::backups == backupsAfterMigration,
			"repeated feature saves do not repeat migration or backup");
		overrideFailure = true;
		const int completedFullSaves = Presets::LookProfiles::Get().completedFullSaves;
		require(!state.Save() && !Util::FileHelpers::file.contains("Preset Compatibility") &&
					PresetCompatibility::GetPublished().disposition == PresetCompatibility::Disposition::kUnmarked &&
					globals::menu->resets == resetsBeforeMigration,
			"partial saves publish the written identity but keep failed overrides dirty");
		require(Presets::LookProfiles::Get().completedFullSaves == completedFullSaves, "Failed full saves retain pending import feedback");
		overrideFailure = false;
		require(state.Save() && !Util::FileHelpers::file.contains("Preset Compatibility") &&
					Util::FileHelpers::file["Version"].get<std::string>() == Plugin::VERSION_LABEL && Util::FileHelpers::file["Unknown"] == "retain",
			"full saves convert 3.20.1 profiles while retaining unknown settings");
		require(globals::menu->resets == resetsBeforeMigration + 1 &&
					PresetCompatibility::GetPublished().disposition == PresetCompatibility::Disposition::kUnmarked,
			"successful migrated saves clear the dirty state and publish user-owned settings");
		require(globals::menu->message == "Settings saved successfully to SettingsUser.json.", "full save feedback confirms global persistence");
		require(Presets::LookProfiles::Get().completedFullSaves == completedFullSaves + 1, "Completed full saves notify the profile owner once");
		Util::FileHelpers::file["Preset Compatibility"] = marker;
		Util::FileHelpers::file["Preset Compatibility"]["settingsContract"]["revision"] = PresetCompatibility::kSettingsContractRevision + 1;
		const auto replacedFile = Util::FileHelpers::file;
		const int writesBeforeRejectedSave = SettingsSerialization::writes;
		require(!state.Save() && Util::FileHelpers::file == replacedFile && SettingsSerialization::writes == writesBeforeRejectedSave,
			"a newer preset installed after loading cannot bypass save protection");
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(Util::FileHelpers::file, Plugin::VERSION_LABEL));
		require(!state.Save() && SettingsSerialization::writes == writesBeforeRejectedSave, "rejected loaded settings remain protected");
		PresetCompatibility::Publish(PresetCompatibility::Evaluate(json::object(), Plugin::VERSION_LABEL));
		Feature vr{ "VR", true, 0, { { "value", 2 } } };
		Feature reverseZ{ "Reverse Z", true, 0, { { "EnableReverseZBuffer", true } } };
		const int otherNotifications = other.notified;
		Feature::features = { &vr, &reverseZ, &other };
		Util::FileHelpers::file = { { "VR", { { "value", 1 } } }, { "Reverse Z", { { "EnableReverseZBuffer", false } } },
			{ "Other", { { "value", 3 } } }, { "Disable at Boot", { { "ReverseZ", true }, { "Other", true } } } };
		for (const bool enabled : { true, false }) {
			reverseZ.settings["EnableReverseZBuffer"] = enabled;
			require(state.Save(State::ConfigMode::USER, &vr), "VR page saves its embedded Reverse Z switch");
			require(Util::FileHelpers::file["Reverse Z"]["EnableReverseZBuffer"] == enabled &&
						Util::FileHelpers::file["VR"]["value"] == 2 && Util::FileHelpers::file["Other"]["value"] == 3,
				"VR page persists both switch directions without saving unrelated pending settings");
			require(!Util::FileHelpers::file["Disable at Boot"].contains("ReverseZ") && Util::FileHelpers::file["Disable at Boot"]["Other"] == true,
				"VR save removes the obsolete Reverse Z startup gate while retaining other startup choices");
		}
		require(vr.notified == 2 && reverseZ.notified == 2 && other.notified == otherNotifications && overrideFeature == &reverseZ,
			"both VR page sections receive post-save handling and scoped override persistence");
		reverseZ.loaded = false;
		reverseZ.settings["EnableReverseZBuffer"] = true;
		require(state.Save(State::ConfigMode::USER, &vr) && Util::FileHelpers::file["Reverse Z"]["EnableReverseZBuffer"] == false && reverseZ.notified == 2,
			"saving VR preserves retained Reverse Z settings when its package is unavailable");
		RunSetup(require);
		RunUIPreferences(require);
		Feature::features.clear();
	}
}
