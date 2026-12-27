#include "LookProfileState.h"
#include "LookProfiles.h"
#include "ModlistSettings.h"

#include "Feature.h"
#include "Features/AdaptiveBrightness.h"
#include "Globals.h"
#include "Menu.h"
#include "PresetCompatibility.h"
#include "SettingsMigrations.h"
#include "SettingsSerialization.h"
#include "Utils/FileSystem.h"
#include "Utils/StringUtils.h"
#include <algorithm>
#include <stdexcept>

namespace Presets
{
	namespace
	{
		bool IsStandaloneLegacyVisuals(const Json& document)
		{
			if (document.is_array() || document.contains("profiles") || document.contains("settings") ||
				document.contains("locationOverrides") || (document.contains("profile") && document.contains("scope")))
				return true;
			bool wrapped = false;
			for (const auto& [key, value] : document.items()) {
				if (key == "Version" || key == "version" || key == "format")
					continue;
				if (key != SettingsMigrations::kAdaptiveBalanceSettingsName &&
					std::ranges::find(SettingsMigrations::kLegacyAppearanceSettingsNames, key) == SettingsMigrations::kLegacyAppearanceSettingsNames.end())
					return false;
				wrapped |= value.is_object() && (value.contains("profiles") || value.contains("locationOverrides"));
			}
			return wrapped;
		}
		Json ResolveInterface(Json baseline, const Json& edits, const Json& settings, const Json& schema)
		{
			std::string error;
			if (!ModlistSettings::ValidateInterface(edits, schema, error))
				throw std::runtime_error(error);
			Overlay(baseline, edits);
			Overlay(baseline, ModlistSettings::SelectInterface(settings));
			if (!ModlistSettings::ValidateInterface(baseline, schema, error))
				throw std::runtime_error(error);
			return baseline;
		}

		Json ReadVisualSwitches(const Json& document, const Json& schemas)
		{
			Json switches = Json::object();
			for (auto* feature : Feature::GetFeatureList()) {
				const auto name = feature->GetShortName();
				if (name == "NeuralRendering" && !IsLookFeatureAvailable(name, schemas))
					continue;
				const auto found = document.find(feature->GetName());
				if (found == document.end() || !found->is_object() || !HasVisualFeatureSwitch(name))
					continue;
				TryLookFeatureSettings(name, [&] {
				for (const auto& [key, value] : found->items())
					if (IsFeatureSwitchSetting(key)) {
						if (!value.is_boolean() && !(value.is_number_integer() && (value == 0 || value == 1)))
							throw std::runtime_error("Invalid visual feature switch: " + name);
						switches[name] = value.is_boolean() ? value.get<bool>() : value == 1;
					}
				if (name == "NeuralRendering" && found->contains("rendering") && (*found)["rendering"].contains("neuralRenderingEnabled")) {
					const auto& enabled = (*found)["rendering"]["neuralRenderingEnabled"];
					if (!enabled.is_boolean())
						throw std::runtime_error("Invalid Neural Rendering feature switch.");
					switches[name] = enabled;
				} }, [&](const auto& warning) {
					switches.erase(name);
					logger::warn("{}", warning); });
			}
			return switches;
		}

	}

	std::filesystem::path LookProfiles::ExportPath()
	{
		const auto log = Util::PathHelpers::GetLogPath();
		return log.empty() ? std::filesystem::path{} : log.parent_path() / "CSX" / "Visuals";
	}

	Json LookProfiles::CaptureInterface()
	{
		Json values = Json::object();
		globals::menu->Save(values["Menu"]);
		values["Menu"]["Theme"] = globals::menu->ExportTheme();
		for (auto* feature : Feature::GetFeatureList())
			if (ModlistSettings::OwnsSection(feature->GetName()))
				feature->SaveBaseSettings(values[feature->GetName()]);
		return ModlistSettings::SelectInterface(values);
	}

	std::function<void()> LookProfiles::CaptureInterfaceRollback()
	{
		auto values = CaptureInterface();
		values.erase("Menu");
		return [values = std::move(values), menu = globals::menu->CaptureInterfaceRollback()] {
			std::string error;
			try {
				ApplyInterface(values);
			} catch (const std::exception& failure) {
				error = failure.what();
			}
			try {
				menu();
			} catch (const std::exception& failure) {
				error += "\n" + std::string(failure.what());
			}
			if (!error.empty())
				throw std::runtime_error(error);
		};
	}

	LookPack LookProfiles::ReadInstalledPack(const std::string& id, const Json& schemas) const
	{
		auto pack = ReadLookPack(RootPath(), id, schemas, CaptureInterface());
		if (pack.interfaceSettings.empty() && id == modlistDefaults.value("visualProfile", std::string{}))
			pack.interfaceSettings = modlistDefaults.value("interface", Json::object());
		return pack;
	}

	void LookProfiles::StoreSelectionEdits(Json& state, const Json& current, const Json& preferences, const Json& interior) const
	{
		const auto id = ActiveId();
		StoreProfileEdits(state, id, Appearance(current), activeBase, interior);
		if (selected.empty())
			return;
		auto& personal = state["csxProfiles"][id];
		auto owned = selected.front().interfaceSettings;
		RefreshOwnedValues(owned, preferences);
		personal["interfaceEdits"] = Difference(owned, selected.front().interfaceSettings);
		auto& switches = personal["featureSwitches"];
		const auto previous = std::move(switches);
		switches = Json::object();
		// Optional NR switches are omitted from the active pack while its provider is absent.
		if (selected.front().hasOptionalSettings && !selected.front().featureSwitches.contains("NeuralRendering"))
			if (const auto saved = previous.find("NeuralRendering"); saved != previous.end() && saved->is_boolean())
				switches["NeuralRendering"] = *saved;
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			if (!selected.front().featureSwitches.contains(name))
				continue;
			if (HasVisualConflict(*feature, name)) {
				if (previous.contains(name))
					switches[name] = previous.at(name);
			} else if (feature->loaded && feature->IsPerformanceToggleEnabled() != selected.front().featureSwitches.at(name))
				switches[name] = feature->IsPerformanceToggleEnabled();
		}
	}

	Json LookProfiles::PresetInterface(const LookPack& pack, const Json& personal, const Json& userSettings)
	{
		if (pack.interfaceSettings.empty())
			return Json::object();
		return ResolveInterface(pack.interfaceSettings, personal.value("interfaceEdits", Json::object()), userSettings, CaptureInterface());
	}

	Json LookProfiles::ReadSavedInterface(const Json& document, const std::filesystem::path& source, const LookPack* pack) const
	{
		const auto schema = CaptureInterface();
		Json baseline = Json::object(), personal = Json::object();
		std::string error;
		if (!ValidateSavedLookSchema(document, error))
			throw std::runtime_error(error);
		if (const auto state = document.find("Presets"); state != document.end() && state->contains("csxLookSchema")) {
			const auto id = state->value("activePackId", std::string{});
			if ((!id.empty() && !IsPackId(id)) || state->value("baselinePackIds", Json::array()) != (id.empty() ? Json::array() : Json::array({ id })))
				throw std::runtime_error("Invalid saved interface profile selection.");
			const auto descriptor = source.parent_path() / ModlistSettings::FileName;
			if (std::filesystem::exists(descriptor))
				baseline = ModlistSettings::Read(descriptor, schema).value("interface", Json::object());
			if (!id.empty())
				Overlay(baseline, pack ? pack->interfaceSettings : ReadLookInterface(source.parent_path() / "Presets", id, schema));
			personal = state->value("csxProfiles", Json::object()).value(id, Json::object());
		}
		return ResolveInterface(std::move(baseline), personal.value("interfaceEdits", Json::object()), document, schema);
	}

	void LookProfiles::ApplyInterface(const Json& preferences)
	{
		if (preferences.contains("Menu")) {
			Json values;
			globals::menu->Save(values);
			values["Theme"] = globals::menu->ExportTheme();
			Overlay(values, preferences["Menu"]);
			const auto& menu = preferences["Menu"];
			if (menu.contains("Theme") && !menu.contains("SelectedThemePreset"))
				values["SelectedThemePreset"] = "";
			globals::menu->Load(values, menu.contains("Theme") || menu.contains("SelectedThemePreset"));
		}
		for (auto* feature : Feature::GetFeatureList()) {
			if (!feature->loaded || !preferences.contains(feature->GetName()))
				continue;
			Json values;
			feature->SaveBaseSettings(values);
			Overlay(values, preferences[feature->GetName()]);
			feature->LoadSettings(values);
		}
		globals::menu->RequestSettingsDirtyCheck();
	}

	void LookProfiles::LoadModlistDefaults(Json& defaults)
	{
		modlistDefaults = interfaceBaseline = Json::object();
		modlistError.clear();
		try {
			const auto path = Util::PathHelpers::GetCommunityShaderPath() / ModlistSettings::FileName;
			if (!std::filesystem::exists(path))
				return;
			auto document = ModlistSettings::Read(path, CaptureInterface());
			auto preferences = document.value("interface", Json::object());
			Overlay(defaults, preferences);
			modlistDefaults = std::move(document);
			interfaceBaseline = std::move(preferences);
		} catch (const std::exception& error) {
			modlistError = error.what();
			logger::error("Modlist defaults were not loaded: {}", modlistError);
		}
	}

	void LookProfiles::ApplyModlistSwitches(const Json& switches, const Json& userSettings, Json& candidate)
	{
		for (auto* feature : Feature::GetFeatureList()) {
			const auto name = feature->GetShortName();
			if (!feature->loaded || !switches.contains(name) || HasVisualConflict(*feature, name) || (name == "NeuralRendering" && !candidate.contains(name)))
				continue;
			const auto personal = userSettings.value(feature->GetName(), Json::object());
			bool explicitSwitch = false;
			if (personal.is_object())
				for (const auto& [key, value] : personal.items()) {
					(void)value;
					explicitSwitch |= IsFeatureSwitchSetting(key) || (name == "NeuralRendering" && key == "rendering" && personal[key].contains("neuralRenderingEnabled"));
				}
			if (explicitSwitch)
				continue;
			const bool enabled = switches[name];
			if (name == "NeuralRendering") {
				candidate[name]["rendering"]["neuralRenderingEnabled"] = enabled;
				continue;
			}
			if (feature->IsPerformanceToggleEnabled() != enabled) {
				if (!feature->SupportsPerformanceProfileToggle())
					throw std::runtime_error("Modlist feature switch is unavailable: " + name);
				feature->SetPerformanceToggleEnabled(enabled);
				if (feature->IsPerformanceToggleEnabled() != enabled)
					throw std::runtime_error("Modlist feature switch could not be applied: " + name);
				Json values;
				feature->SaveBaseSettings(values);
				candidate[name] = ReplaceAppearance(name, values, SelectDomain(name, candidate.at(name), SettingsDomain::Appearance));
			}
		}
	}

	bool LookProfiles::ExportModlist(const std::string& id, std::string& error, const std::filesystem::path& folder, bool visuals, bool includeInterface)
	{
		if (const auto* reason = MutationBlockReason()) {
			error = reason;
			return false;
		}
		std::filesystem::path staging;
		try {
			if (!visuals && !includeInterface)
				throw std::runtime_error("Choose visuals, interface and controls, or both.");
			if (!IsPackId(id))
				throw std::runtime_error("Use a valid export folder name.");
			const auto root = folder.empty() ? ExportPath() : folder;
			if (!root.is_absolute())
				throw std::runtime_error("Choose an absolute export folder.");
			std::filesystem::create_directories(root);
			const auto destination = root / Util::PathFromUtf8(id);
			if (!Util::IsPathWithinDirectory(root, destination) || std::filesystem::exists(destination))
				throw std::runtime_error("That export already exists or its destination is invalid. Choose a new name.");
			const auto work = root / Util::PathFromUtf8("." + id + ".exporting");
			if (!Util::IsPathWithinDirectory(root, work) || !std::filesystem::create_directory(work))
				throw std::runtime_error("An unfinished export exists. Choose a new name.");
			staging = work;
			const auto settingsFolder = staging / "SKSE" / "Plugins" / "CommunityShaders";
			std::filesystem::create_directories(settingsFolder);
			Json document{ { "format", "CSX.ModlistSettings" }, { "version", 1 } };
			const auto preferences = includeInterface ? ModlistSettings::PortableInterface(CaptureInterface()) : Json::object();
			if (visuals) {
				if (!ExportPack(id, error, settingsFolder / "Presets", preferences))
					throw std::runtime_error(error);
				document["visualProfile"] = id;
			}
			if (includeInterface) {
				document["interface"] = preferences;
			}
			if (!SettingsSerialization::WriteFileAtomic(settingsFolder / ModlistSettings::FileName, document, error))
				throw std::runtime_error(error);
			ModlistSettings::Read(settingsFolder / ModlistSettings::FileName, CaptureInterface());
			std::filesystem::rename(staging, destination);
			return true;
		} catch (const std::exception& failure) {
			error = failure.what();
			if (!staging.empty()) {
				std::error_code cleanup;
				std::filesystem::remove_all(staging, cleanup);
				if (cleanup)
					error += "\nCould not remove incomplete export: " + cleanup.message();
			}
			return false;
		}
	}

	bool LookProfiles::ImportModlist(const std::filesystem::path& source, const std::string& id, std::string& error, bool visuals, bool includeInterface)
	{
		if (const auto* reason = MutationBlockReason()) {
			error = reason;
			return false;
		}
		Json beforeInterface;
		std::function<void()> restoreInterface;
		bool interfaceTouched = false;
		try {
			if (includeInterface)
				restoreInterface = CaptureInterfaceRollback();
			beforeInterface = CaptureInterface();
			if (!visuals && !includeInterface)
				throw std::runtime_error("Choose visuals, interface and controls, or both.");
			if (visuals && !IsPackId(id))
				throw std::runtime_error("Use a valid visual profile name.");
			auto path = source;
			const bool directory = std::filesystem::is_directory(path);
			std::filesystem::path packFolder;
			if (!directory && (path.filename() == "preset.json" || path.stem() == path.parent_path().filename()))
				packFolder = path.parent_path();
			else if (directory && (std::filesystem::exists(path / "preset.json") || std::filesystem::exists(path / (path.filename().native() + std::filesystem::path(".json").native()))))
				packFolder = path;
			Json preferences = Json::object();
			LookPack pack;
			if (!packFolder.empty()) {
				pack = ReadLookPack(packFolder.parent_path(), Util::PathToUtf8(packFolder.filename()), Schemas(), beforeInterface);
				if (includeInterface)
					preferences = pack.interfaceSettings;
			} else {
				if (directory) {
					if (!std::filesystem::exists(path / ModlistSettings::FileName))
						path /= "SKSE/Plugins/CommunityShaders";
					path /= ModlistSettings::FileName;
				}
				auto document = ReadProfileDocument(path, true);
				if (document.is_object() && document.value("format", Json{}) == "CSX.ModlistSettings") {
					document = ModlistSettings::Read(path, beforeInterface);
					if (includeInterface)
						preferences = document.value("interface", Json::object());
					if (visuals) {
						const auto profile = document.value("visualProfile", std::string{});
						if (profile.empty())
							throw std::runtime_error("This package has no visuals. Deselect Visuals.");
						pack = ReadLookPack(path.parent_path() / "Presets", profile, Schemas(), beforeInterface);
					}
				} else {
					// Standalone legacy profiles use their established scoped/place migrations.
					if (IsStandaloneLegacyVisuals(document)) {
						if (includeInterface)
							throw std::runtime_error("This Visuals profile has no interface settings. Deselect Interface & controls.");
						return Import(source, id, error);
					}
					const auto compatibility = PresetCompatibility::Evaluate(document, Plugin::VERSION_LABEL);
					if (!compatibility.ShouldApply())
						throw std::runtime_error(compatibility.message);
					if (!SettingsMigrations::PrepareUserSettingsLayer(document, error))
						throw std::runtime_error(error);
					auto switches = visuals ? ReadVisualSwitches(document, Schemas()) : Json::object();
					// Legacy normalization fills defaults, which must not replace a saved delta's inherited values.
					if (visuals && !document.value("Presets", Json::object()).contains("csxLookSchema"))
						if (auto appearance = document.find(SettingsMigrations::kAdaptiveBalanceSettingsName.data()); appearance != document.end())
							*appearance = globals::features::adaptiveBrightness.MigrateProfileSettings(*appearance);
					if (visuals)
						pack = ReadSavedSettings(document, path);
					if (includeInterface) {
						preferences = ReadSavedInterface(document, path, visuals ? &pack : nullptr);
						preferences = ModlistSettings::PortableInterface(std::move(preferences));
					}
					if (visuals) {
						if (document.contains("Neural Rendering") && !pack.baseline.contains("NeuralRendering"))
							switches.erase("NeuralRendering");
						Overlay(pack.featureSwitches, switches);
						if (pack.baseline.empty() && !pack.hasOptionalSettings)
							throw std::runtime_error("No supported visual settings were found in this source.");
						pack.compositeFeatures = Json::array();
						for (const auto* name : { "ExtendedMaterials", "VolumetricLighting", "LightLimitFix" })
							if (pack.baseline.contains(name))
								pack.compositeFeatures.push_back(name);
					}
				}
			}
			if (includeInterface && preferences.empty())
				throw std::runtime_error("No supported interface settings were found in this source.");
			if (!ModlistSettings::ValidateInterface(preferences, beforeInterface, error))
				throw std::runtime_error(error);
			if (visuals) {
				pack.interfaceSettings = preferences;
				if (!pack.IsCompatible())
					throw std::runtime_error(pack.CompatibilityDetails());
				if (pack.manifest.empty())
					pack.manifest = { { "version", "1.0.0" }, { "description", "Imported modlist visuals" } };
			}
			if (!globals::menu->PrepareSettingsMutation())
				throw std::runtime_error("Could not preserve saved settings before import.");
			if (includeInterface && !visuals) {
				interfaceTouched = true;
				ApplyInterface(preferences);
			}
			if (visuals && !InstallAndSelect(std::move(pack), id, error))
				throw std::runtime_error(error);
			importPendingSave = true;
			return true;
		} catch (const std::exception& failure) {
			error = failure.what();
			if (interfaceTouched) {
				try {
					restoreInterface();
				} catch (const std::exception& rollback) {
					error += "\nInterface rollback failed: " + std::string(rollback.what());
				}
			}
			return false;
		}
	}
}
