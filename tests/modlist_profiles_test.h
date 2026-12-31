#pragma once

void TestDetailedLightingModlistRoundTrip(const std::filesystem::path& root)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	Feature visuals;
	visuals.name = "Visuals";
	visuals.shortName = "AdaptiveBrightness";
	const Json profile{ { "advanced", false }, { "bloomAdvanced", false }, { "waterAdvanced", true },
		{ "ambientMult", 1.0 }, { "water", { { "ParallaxQuality", 16 } } } };
	const Json factory{ { "enabled", true }, { "globalProfile", profile },
		{ "profiles", Json::array({ profile, profile, profile, profile, profile }) }, { "locationOverrides", Json::array() } };
	Feature::additional = { &visuals };
	for (const bool enabled : { true, false }) {
		Util::PathHelpers::testRoot = root / "LightingAuthor";
		visuals.settings = factory;
		LookProfiles author;
		author.CaptureFactorySettings();
		author.Load(Json::object(), Json::object());
		Require(author.GetLoadError().empty(), "Detailed lighting author initializes");
		auto authoredProfile = profile;
		authoredProfile["advanced"] = enabled;
		authoredProfile["bloomAdvanced"] = true;
		authoredProfile["waterAdvanced"] = false;
		authoredProfile["ambientMult"] = .75;
		authoredProfile["water"]["ParallaxQuality"] = 64;
		visuals.settings["globalProfile"] = authoredProfile;
		for (auto& context : visuals.settings["profiles"]) context = authoredProfile;
		visuals.settings["locationOverrides"] = Json::array({ Json{ { "key", "0x1~Test.esm" }, { "name", "Test cell" },
			{ "type", "Cell" }, { "cocCode", "" }, { "layered", false }, { "skyLighting", Json::object() }, { "profile", authoredProfile } } });
		const auto id = enabled ? "Lighting-enabled" : "Lighting-disabled";
		std::string error;
		const auto exports = root / "LightingExports";
		Require(author.ExportModlist(id, error, exports, true, false), error.c_str());
		const auto package = exports / id / "SKSE" / "Plugins" / "CommunityShaders";
		const auto baseline = ReadProfileDocument(package / "Presets" / id / "Baseline" / "AdaptiveBrightness.json");
		const auto checkExport = [&](const Json& value) {
			Require(value.contains("advanced") && value.at("advanced") == enabled,
				"Detailed lighting activation survives modlist export in both states");
			Require(value.at("bloomAdvanced") == true && value.at("waterAdvanced") == false && !value.at("water").contains("ParallaxQuality"),
				"Modlist appearance includes display preferences and excludes water sample quality");
		};
		checkExport(baseline.at("globalProfile"));
		for (const auto& context : baseline.at("profiles")) checkExport(context);
		checkExport(baseline.at("locationOverrides").at(0).at("profile"));

		visuals.settings = factory;
		visuals.settings["globalProfile"]["advanced"] = !enabled;
		for (auto& context : visuals.settings["profiles"]) context["advanced"] = !enabled;
		Util::PathHelpers::testRoot = package;
		LookProfiles fresh;
		fresh.CaptureFactorySettings();
		Json defaults = Json::object();
		fresh.LoadModlistDefaults(defaults);
		fresh.Load(defaults, Json::object());
		Require(fresh.GetLoadError().empty() && fresh.ActiveId() == id, "A fresh user automatically selects the installed modlist look");
		auto expected = profile;
		expected["advanced"] = enabled;
		expected["bloomAdvanced"] = true;
		expected["waterAdvanced"] = false;
		expected["ambientMult"] = .75;
		Require(visuals.settings.at("globalProfile") == expected, "Fresh global lighting follows the preset and retains quality choices");
		for (const auto& context : visuals.settings.at("profiles"))
			Require(context == expected, "Every fresh context profile applies the authored lighting activation");
		Require(visuals.settings.at("locationOverrides").at(0).at("profile") == expected,
			"New location profiles apply authored lighting activation and retain sample quality");

		auto sparse = baseline;
		for (const auto* flag : { "advanced", "bloomAdvanced", "waterAdvanced" }) {
			sparse["globalProfile"].erase(flag);
			for (auto& context : sparse["profiles"]) context.erase(flag);
			sparse["locationOverrides"][0]["profile"].erase(flag);
		}
		Require(ReplaceAppearance("AdaptiveBrightness", visuals.settings, sparse) == visuals.settings,
			"Sparse presets retain the recipient's existing detailed lighting choices");
		Json saved = Json::object();
		fresh.SaveSelection(saved);
		const Json personalFlags{ { "advanced", !enabled }, { "bloomAdvanced", false }, { "waterAdvanced", true } };
		saved["Visuals"] = { { "globalProfile", personalFlags }, { "profiles", Json::array() } };
		for (size_t i = 0; i < 5; ++i) saved["Visuals"]["profiles"].push_back(personalFlags);
		saved["Presets"]["csxProfiles"][id]["manualEdits"]["AdaptiveBrightness"]["profiles"] = sparse.at("profiles");
		visuals.settings = factory;
		LookProfiles restored;
		restored.CaptureFactorySettings();
		restored.LoadModlistDefaults(defaults);
		restored.Load(defaults, saved);
		Require(restored.GetLoadError().empty() && visuals.settings.at("globalProfile").at("advanced") == !enabled,
			"Saved detailed lighting preferences override the supplied global value");
		for (const auto& context : visuals.settings.at("profiles"))
			for (const auto& [flag, value] : personalFlags.items())
				Require(context.at(flag) == value, "Legacy personal profile arrays cannot erase saved activation or display choices");
	}
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
}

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
	auto previousVR = descriptor;
	previousVR["interface"]["Menu"]["Theme"]["BackgroundBlurEnabled"] = false;
	Save(Util::PathHelpers::testRoot / ModlistSettings::FileName, previousVR);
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
	const auto isolatedFile = root / "IsolatedSettings/SettingsUser.json";
	Save(isolatedFile.parent_path() / ModlistSettings::FileName, { { "format", "CSX.ModlistSettings" }, { "version", 1 },
																	 { "visualProfile", "MissingVisuals" }, { "interface", { { "Menu", { { "GlobalScale", .25 } } } } } });
	for (const auto* activeId : { "MissingVisuals", "" }) {
		Json isolated{ { "Menu", { { "ToggleKey", 56 } } }, { "VR", { { "VRMenuScale", 1.25 } } },
			{ "Skylighting", { { "MinDiffuseVisibility", .9 } } } };
		SetLookSelection(isolated["Presets"], activeId, false);
		Save(isolatedFile, isolated);
		const auto currentVisuals = feature->settings;
		const auto currentSelection = profiles.ActiveId();
		globals::menu->settings["ToggleKey"] = 55;
		globals::menu->settings["GlobalScale"] = -.25;
		vr.settings["VRMenuScale"] = 1.0;
		Require(profiles.ImportModlist(isolatedFile, "", error, false, true), error);
		Require(globals::menu->settings["ToggleKey"] == 56 && globals::menu->settings["GlobalScale"] == .25 && vr.settings["VRMenuScale"] == 1.25 &&
					feature->settings == currentVisuals && profiles.ActiveId() == currentSelection &&
					ReadProfileDocument(isolatedFile) == isolated,
			"Interface-only saved JSON imports need no Visuals baseline and preserve rendering, selection and source");
		const auto currentMenu = globals::menu->settings;
		const auto currentVR = vr.settings;
		for (const bool includeInterface : { false, true })
			Require(!profiles.ImportModlist(isolatedFile, "NoBaseline", error, true, includeInterface) &&
						feature->settings == currentVisuals && profiles.ActiveId() == currentSelection &&
						globals::menu->settings == currentMenu && vr.settings == currentVR,
				"Visuals imports still require a baseline before changing either domain");
		isolated["Menu"]["ToggleKey"] = -1;
		Save(isolatedFile, isolated);
		Require(!profiles.ImportModlist(isolatedFile, "", error, false, true) && globals::menu->settings == currentMenu && vr.settings == currentVR,
			"Interface-only saved JSON imports still validate bindings before mutation");
		isolated.erase("Menu");
		isolated.erase("VR");
		isolated["Presets"]["csxProfiles"][activeId]["interfaceEdits"] = { { "Menu", { { "ToggleKey", 57 } } } };
		Save(isolatedFile, isolated);
		Require(profiles.ImportModlist(isolatedFile, "", error, false, true) && globals::menu->settings["ToggleKey"] == 57 &&
					feature->settings == currentVisuals && profiles.ActiveId() == currentSelection,
			"Interface-only saved imports retain profile interface edits without a visual baseline");
		const auto beforeInvalid = globals::menu->settings;
		isolated["Presets"]["csxProfiles"][activeId]["interfaceEdits"]["Menu"]["ToggleKey"] = -1;
		isolated["Menu"]["ToggleKey"] = 58;
		Save(isolatedFile, isolated);
		Require(!profiles.ImportModlist(isolatedFile, "", error, false, true) && globals::menu->settings == beforeInvalid && vr.settings == currentVR,
			"Invalid saved interface edits cannot be hidden by valid explicit preferences");
		isolated["Presets"]["csxProfiles"][activeId]["interfaceEdits"] = Json::object();
		isolated["VR"]["VRMenuScale"] = 1.75;
		Save(isolatedFile, isolated);
		vr.throwNext = true;
		Require(!profiles.ImportModlist(isolatedFile, "", error, false, true) && globals::menu->settings == beforeInvalid && vr.settings == currentVR,
			"Failed interface-only application rolls back all changed preferences");
		SetLookSelection(isolated["Presets"], "../Outside", false);
		Save(isolatedFile, isolated);
		Require(!profiles.ImportModlist(isolatedFile, "", error, false, true) && globals::menu->settings == beforeInvalid && vr.settings == currentVR,
			"Saved profile identifiers are validated before looking for companion preferences");
	}
	const auto embeddedTheme = root / "EmbeddedTheme.json";
	Save(embeddedTheme, Json{ { "Menu", { { "Theme", { { "TestColor", .7 } } } } } });
	Require(profiles.ImportModlist(embeddedTheme, "", error, false, true) && globals::menu->settings["Theme"]["TestColor"] == .7 &&
				globals::menu->settings["SelectedThemePreset"] == "",
		"Legacy embedded themes override the previously selected named theme");
	Save(embeddedTheme, Json{ { "Menu", { { "SelectedThemePreset", "Author-only theme" }, { "Theme", { { "TestColor", .9 } } } } } });
	Require(profiles.ImportModlist(embeddedTheme, "", error, false, true) && globals::menu->settings["Theme"]["TestColor"] == .9 &&
				globals::menu->settings["SelectedThemePreset"] == "",
		"Embedded appearance takes precedence over unavailable named theme files");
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
