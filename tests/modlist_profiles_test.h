#pragma once

void TestModlistProfiles(const std::filesystem::path& root)
{
	auto* feature = Feature::GetFeatureList().front();
	const auto originalFeature = feature->settings;
	const auto originalMenu = globals::menu->settings;
	const auto originalRoot = Util::PathHelpers::testRoot;
	Util::PathHelpers::testRoot = root / "ModlistGame";
	Feature vr;
	vr.name = vr.shortName = "VR";
	vr.settings = { { "VRMenuScale", 1.0 }, { "VRMenuOpenKeys", Json::array({ Json{ { "Device", "Primary" }, { "Key", 7 } } }) },
		{ "EnableDepthBufferCullingInterior", true }, { "VRControllerBindingsVersion", 1 }, { "WandAimPitchTrimDegrees", -26.0 } };
	Feature::additional = { &vr };
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	feature->settings["MinDiffuseVisibility"] = .75;
	feature->settings["EnableSkylighting"] = true;
	globals::menu->settings["ToggleKey"] = 42;
	std::string error;
	const auto exports = root / "ModlistExports";
	Require(profiles.ExportModlist("Both", error, exports, true, true), error.c_str());
	const auto package = exports / "Both" / "SKSE" / "Plugins" / "CommunityShaders";
	const auto schema = ModlistSettings::SelectInterface(Json{ { "Menu", globals::menu->settings }, { "VR", vr.settings } });
	const auto descriptor = ModlistSettings::Read(package / ModlistSettings::FileName, schema);
	Require(descriptor.at("visualProfile") == "Both" && descriptor.at("interface").at("Menu").at("ToggleKey") == 42, "Combined package contains selected domains");
	Require(descriptor.at("interface").at("VR").at("WandAimPitchTrimDegrees") == -26.0, "Modlist exports retain authored wand calibration");
	Require(!descriptor.at("interface").at("Menu").contains("FirstTimeSetupCompleted") &&
				!descriptor.at("interface").at("VR").contains("EnableDepthBufferCullingInterior"),
		"Package excludes setup and rendering settings");
	Require(!std::filesystem::exists(package / "SettingsUser.json") && std::filesystem::exists(package / "Presets" / "Both" / "Both.json"), "Package has installable layout without personal settings");
	Require(!profiles.ExportModlist("Both", error, exports, true, true), "Exports never overwrite a package");
	Require(!profiles.ExportModlist("../Escape", error, exports, true, true), "Export rejects traversal");
	Require(!profiles.ExportModlist("Empty", error, exports, false, false), "Export rejects an empty selection");
	std::filesystem::create_directories(exports / ".Occupied.exporting");
	Save(exports / ".Occupied.exporting" / "keep.json", Json{ { "owned", true } });
	Require(!profiles.ExportModlist("Occupied", error, exports, true, false) && std::filesystem::exists(exports / ".Occupied.exporting" / "keep.json"), "Failed export preserves pre-existing staging folders");
	Require(profiles.ExportModlist("Interface", error, exports, false, true), error.c_str());
	Require(profiles.ExportModlist("Visuals", error, exports, true, false), error.c_str());
	const auto uiOnly = ModlistSettings::Read(exports / "Interface/SKSE/Plugins/CommunityShaders/SettingsModlist.json", schema);
	const auto visualsOnly = ModlistSettings::Read(exports / "Visuals/SKSE/Plugins/CommunityShaders/SettingsModlist.json", schema);
	Require(!uiOnly.contains("visualProfile") && !visualsOnly.contains("interface"), "Optional domains are absent from export");
	Require(LookProfiles::ExportPath() == Util::PathHelpers::GetLogPath().parent_path() / "CSX/Visuals", "Default export follows runtime log location");

	std::filesystem::create_directories(Util::PathHelpers::testRoot);
	std::filesystem::copy(package, Util::PathHelpers::testRoot, std::filesystem::copy_options::recursive);
	feature->settings["ProbeGridQuality"] = 9;
	feature->settings["MinDiffuseVisibility"] = .2;
	feature->settings["EnableSkylighting"] = false;
	Json defaults = Json::object();
	profiles.LoadModlistDefaults(defaults);
	Require(profiles.HasModlistDefaults() && profiles.GetModlistError().empty() && defaults.at("Menu").at("ToggleKey") == 42, "Installed defaults are discovered");
	Require(defaults.at("VR").at("WandAimPitchTrimDegrees") == -26.0, "Installed presets supply wand calibration");
	profiles.Load(defaults, Json::object());
	Require(profiles.GetLoadError().empty() && profiles.ActiveId() == "Both" && feature->settings["MinDiffuseVisibility"] == .75 &&
				feature->settings["ProbeGridQuality"] == 9 && feature->IsPerformanceToggleEnabled(),
		"Automatic visual selection preserves machine quality and applies authored switches");
	Json saved{ { "Menu", globals::menu->settings }, { "VR", vr.settings }, { "Skylighting", feature->settings } };
	Require(profiles.PrepareSave(saved, error), error.c_str());
	Require(saved.at("Presets").at("followModlist") == true && !saved.at("Menu").contains("ToggleKey") &&
				saved.at("Menu").contains("FirstTimeSetupCompleted") && saved.at("VR").contains("EnableDepthBufferCullingInterior"),
		"Save retains modlist following and strips only inherited preferences");
	feature->settings["EnableSkylighting"] = false;
	profiles.Load(defaults, Json{ { "Skylighting", { { "EnableSkylighting", false } } } });
	Require(!feature->IsPerformanceToggleEnabled() && profiles.GetLoadError().empty(), "Explicit personal switch overrides installed defaults");
	Require(profiles.Clear(error), error.c_str());
	saved = Json::object();
	profiles.SaveSelection(saved);
	profiles.Load(defaults, saved);
	Require(profiles.ActiveId().empty(), "Explicit personal profile clear survives modlist auto-selection");

	const auto originalFile = root / "OriginalSettings.json";
	Save(originalFile, Json{ { "Menu", { { "ToggleKey", 55 }, { "FirstTimeSetupCompleted", true } } },
						   { "Skylighting", { { "EnableSkylighting", true }, { "ProbeGridQuality", 1 }, { "MinDiffuseVisibility", .6 } } } });
	const auto beforeSource = ReadProfileDocument(originalFile);
	Require(profiles.ImportModlist(originalFile, "Imported", error, true, true), error.c_str());
	Require(globals::menu->settings["ToggleKey"] == 55 && globals::menu->settings["FirstTimeSetupCompleted"] == originalMenu["FirstTimeSetupCompleted"] &&
				feature->settings["MinDiffuseVisibility"] == .6 && feature->settings["ProbeGridQuality"] == 9,
		"Original settings import separates appearance, preferences and performance");
	Require(ReadProfileDocument(originalFile) == beforeSource, "Import keeps its original source unchanged");
	const auto beforeVisuals = feature->settings;
	Require(profiles.ImportModlist(exports / "Interface", "", error, false, true), error.c_str());
	Require(feature->settings == beforeVisuals && globals::menu->settings["ToggleKey"] == 42, "Interface-only import preserves rendering");
	Require(profiles.ImportModlist(package / "Presets/Both/Both.json", "PackFile", error, true, false), error.c_str());
	Require(!profiles.ImportModlist(package, "Both", error, true, true), "An external package cannot overwrite a same-named installed profile");
	Require(profiles.ImportModlist(Util::PathHelpers::testRoot, "Both", error, true, true), error.c_str());
	Require(!profiles.ImportModlist(exports / "Interface", "WrongDomain", error, true, false), "Missing selected domain is reported");
	const auto beforeFailure = feature->settings;
	const auto menuBeforeFailure = globals::menu->settings;
	feature->throwNext = true;
	Require(!profiles.ImportModlist(originalFile, "ApplyFailure", error, true, true) && feature->settings == beforeFailure &&
				globals::menu->settings == menuBeforeFailure,
		"A failed visual apply rolls back both imported domains");
	Require(!std::filesystem::exists(LookProfiles::RootPath() / "ApplyFailure"), "A failed import leaves its profile name available for retry");
	Require(profiles.ImportModlist(originalFile, "ApplyFailure", error, true, true), error.c_str());
	globals::menu->settings["SelectedThemePreset"] = "Named";
	globals::menu->settings["Theme"]["TestColor"] = .8;
	Require(profiles.ImportModlist(originalFile, "", error, false, true) && globals::menu->settings["Theme"]["TestColor"] == .8,
		"A shortcut-only import preserves unsaved named-theme edits");
	const auto embeddedTheme = root / "EmbeddedTheme.json";
	Save(embeddedTheme, Json{ { "Menu", { { "Theme", { { "TestColor", .7 } } } } } });
	Require(profiles.ImportModlist(embeddedTheme, "", error, false, true) && globals::menu->settings["Theme"]["TestColor"] == .7 &&
				globals::menu->settings["SelectedThemePreset"] == "",
		"Legacy embedded themes override the previously selected named theme");
	Require(!profiles.ImportModlist(originalFile, "../Unsafe", error, true, true), "Import validates its destination identifier before accessing it");
	Feature visual;
	visual.name = "Visuals";
	visual.shortName = "AdaptiveBrightness";
	visual.settings = { { "enabled", true }, { "globalProfile", { { "brightness", 1.0 } } }, { "locationOverrides", Json::array() } };
	Feature::additional.push_back(&visual);
	LookProfiles legacyProfiles;
	legacyProfiles.CaptureFactorySettings();
	legacyProfiles.Load(Json::object(), Json::object());
	for (const auto* oldName : { "Visuals", "Adaptive Balance", "Adaptive Brightness", "AdaptiveBalance", "AdaptiveBrightness" }) {
		const auto file = root / (std::string(oldName) + ".json");
		Save(file, Json{ { oldName, { { "globalProfile", { { "brightness", 1.4 } } } } }, { "Menu", { { "ToggleKey", 54 } } } });
		const auto previousMigrations = globals::features::adaptiveBrightness.migrations;
		Require(legacyProfiles.ImportModlist(file, std::string(oldName) + "-import", error, true, true), error.c_str());
		Require(globals::features::adaptiveBrightness.migrations == previousMigrations + 1, "Full settings use the native Visuals migration before appearance filtering");
		Require(visual.settings["globalProfile"]["brightness"] == 1.4 && globals::menu->settings["ToggleKey"] == 54, "Legacy root aliases migrate alongside optional preferences");
	}
	auto& legacyReader = globals::features::adaptiveBrightness;
	const auto numericSwitchFile = root / "NumericSwitch.json";
	Save(numericSwitchFile, Json{ { "Visuals", { { "enabled", 0 }, { "globalProfile", { { "brightness", 1.9 } } } } }, { "Menu", { { "ToggleKey", 53 } } } });
	legacyReader.migrationFixture = { { "enabled", true }, { "globalProfile", { { "brightness", 1.9 } } } };
	Require(legacyProfiles.ImportModlist(numericSwitchFile, "NumericSwitch", error, true, true), error.c_str());
	Require(!visual.IsPerformanceToggleEnabled() && visual.settings["globalProfile"]["brightness"] == 1.9,
		"Numeric visual switches are preserved before native normalization supplies defaults");
	legacyReader.migrationFixture = nullptr;
	legacyReader.legacyFixture = visual.settings;
	unsigned ordinal = 0;
	for (const auto& legacy : { Json{ { "profiles", Json::array() } }, Json{ { "settings", { { "profiles", Json::array() } } } },
			 Json{ { "profile", Json::object() }, { "scope", Json::object() } }, Json{ { "locationOverrides", Json::array() } }, Json::array() }) {
		const auto file = root / "LegacyExport.json";
		Save(file, legacy);
		const auto previousReads = legacyReader.legacyReads;
		Require(legacyProfiles.ImportModlist(file, "Legacy-" + std::to_string(++ordinal), error, true, false), error.c_str());
		Require(legacyReader.legacyReads == previousReads + 1 && ReadProfileDocument(file, true) == legacy, "Standalone legacy formats retain the established importer and source");
	}
	for (const auto* oldName : { "Visuals", "Adaptive Balance", "Adaptive Brightness", "AdaptiveBalance", "AdaptiveBrightness" }) {
		const auto file = root / "WrappedLegacy.json";
		const Json legacy{ { "Version", "1.0" }, { oldName, { { "profiles", Json::array() }, { "locationOverrides", Json::array() } } } };
		Save(file, legacy);
		const auto previousReads = legacyReader.legacyReads;
		Require(legacyProfiles.ImportModlist(file, "Wrapped-" + std::to_string(++ordinal), error, true, false), error.c_str());
		Require(legacyReader.legacyReads == previousReads + 1 && ReadProfileDocument(file) == legacy,
			"Wrapped historical exports keep the native base/place importer and preserve the source");
	}
	legacyReader.legacyFixture = nullptr;
	Feature::additional = { &vr };

	Require(ModlistSettings::HasOnlyPreferences(Json{ { "Menu", { { "FirstTimeSetupCompleted", true }, { "ToggleKey", 42 } } } }), "Preference-only files permit hardware initialization");
	Require(!ModlistSettings::HasOnlyPreferences(beforeSource) && !ModlistSettings::HasOnlyPreferences(Json{ { "Unknown", Json::object() } }), "Explicit or unrecognized settings cannot trigger automatic performance changes");
	auto invalid = schema;
	invalid["VR"]["EnableDepthBufferCullingInterior"] = false;
	Require(!ModlistSettings::ValidateInterface(invalid, schema, error), "Interface payload cannot smuggle performance fields");
	invalid = schema;
	invalid["Menu"]["ToggleKey"] = -1;
	Require(!ModlistSettings::ValidateInterface(invalid, schema, error), "Invalid bindings are rejected");
	Require(ModlistSettings::ValidateInterface(schema, schema, error), "Native negative menu zoom and controller bindings round-trip");
	invalid = descriptor;
	invalid["visualProfile"] = "../Escape";
	Save(Util::PathHelpers::testRoot / ModlistSettings::FileName, invalid);
	defaults = Json{ { "Menu", { { "ToggleKey", 77 } } } };
	const auto beforeDefaults = defaults;
	profiles.LoadModlistDefaults(defaults);
	Require(!profiles.HasModlistDefaults() && !profiles.GetModlistError().empty() && defaults == beforeDefaults, "Rejected defaults leave existing settings intact");
	feature->settings = originalFeature;
	globals::menu->settings = originalMenu;
	Feature::additional.clear();
	Util::PathHelpers::testRoot = originalRoot;
}
