#pragma once

void TestInterfaceFieldLifecycle(const std::filesystem::path& root)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalMenu = globals::menu->settings;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	std::map<std::string, Feature> features;
	Feature::additional.clear();
	std::size_t count = 0;
	for (const auto& [section, key] : serializedVisualFields) {
		if (!ModlistSettings::Owns(section, key))
			continue;
		++count;
		auto& feature = features[section];
		feature.name = feature.shortName = section;
		auto& settings = section == "Menu" ? globals::menu->settings : feature.settings;
		// Field routing uses sentinel values; native widget and range tests cover their concrete types.
		if (!settings.contains(key))
			settings[key] = key.ends_with("Keys") ? Json::array({ 35 }) : key.ends_with("Key") ? Json(35) :
			                                                                                     Json(.5);
	}
	for (auto& [section, feature] : features)
		if (section != "Menu")
			Feature::additional.push_back(&feature);
	const auto snapshot = [&] {
		Json values{ { "Menu", globals::menu->settings } };
		for (const auto& [section, feature] : features)
			if (section != "Menu")
				values[section] = feature.settings;
		return ModlistSettings::SelectInterface(values);
	};
	const auto authored = snapshot();
	Util::PathHelpers::testRoot = root / "InterfaceLifecycle";
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	std::string error;
	Require(profiles.ExportModlist("InterfaceFields", error, root / "InterfaceLifecycleExports"), error.c_str());
	Require(profiles.ImportModlist(root / "InterfaceLifecycleExports/InterfaceFields", "InterfaceFields", error, true, true), error.c_str());
	Require(snapshot() == authored, "Every supported interface field survives export and import");
	auto edited = authored;
	const auto fields = edited.flatten();
	for (const auto& [path, value] : fields.items()) {
		if (value.is_number_float())
			edited[Json::json_pointer(path)] = value.get<double>() * .5;
		else if (value.is_boolean())
			edited[Json::json_pointer(path)] = !value.get<bool>();
		else if (value.is_number_integer())
			edited[Json::json_pointer(path)] = value.get<int>() + 1;
	}
	Overlay(globals::menu->settings, edited.at("Menu"));
	for (auto& [section, feature] : features)
		if (section != "Menu")
			Overlay(feature.settings, edited.at(section));
	Json saved = snapshot();
	Require(profiles.PrepareSave(saved, error), error.c_str());
	Require(profiles.Restore(error, "InterfaceFields") && snapshot() == authored, "Restore recovers every supplied interface field");
	profiles.Load(Json::object(), saved);
	Require(profiles.GetLoadError().empty() && snapshot() == edited, "Every interface edit survives save and reload");
	Require(profiles.ExportModlist("EditedInterface", error, root / "InterfaceLifecycleExports"), error.c_str());
	Require(profiles.ImportModlist(root / "InterfaceLifecycleExports/EditedInterface", "EditedInterface", error, true, true) && snapshot() == edited,
		"Interface re-export captures the user's current settings");
	std::cout << "Interface: " << count << " fields exported, edited, saved, reloaded and restored\n";
	globals::menu->settings = originalMenu;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestEditableModlistProfiles(const std::filesystem::path& root)
{
	auto* feature = Feature::GetFeatureList().front();
	const auto originalSettings = feature->settings;
	const auto originalMenu = globals::menu->settings;
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	Feature vr;
	vr.name = vr.shortName = "VR";
	vr.settings = { { "VRMenuScale", 1.2 }, { "StabilizeRenderScaleDesktopMirror", true }, { "EnableDepthBufferCullingInterior", true } };
	Feature overlay;
	overlay.name = "Performance Overlay";
	overlay.shortName = "PerformanceOverlay";
	overlay.settings = { { "TextSize", 1.0 }, { "BackgroundOpacity", .5 }, { "FrameHistorySize", 256 } };
	Feature::additional = { &vr, &overlay };
	Util::PathHelpers::testRoot = root / "EditableAuthor";
	LookProfiles author;
	author.CaptureFactorySettings();
	author.Load(Json::object(), Json::object());
	feature->settings["MinDiffuseVisibility"] = .75;
	feature->settings["EnableSkylighting"] = true;
	globals::menu->settings["ToggleKey"] = 42;
	globals::menu->settings["GlobalScale"] = -.25;
	globals::menu->settings["SelectedThemePreset"] = "";
	globals::menu->settings["Theme"]["TestColor"] = .7;
	const auto authoredMenu = globals::menu->settings;
	const auto authoredVR = vr.settings;
	const auto authoredOverlay = overlay.settings;
	std::string error;
	const auto exports = root / "EditableExports";
	Require(author.ExportModlist("Authored", error, exports), error.c_str());
	const auto package = exports / "Authored/SKSE/Plugins/CommunityShaders";
	Util::PathHelpers::testRoot = package;
	LookProfiles recipient;
	recipient.CaptureFactorySettings();
	Json defaults = Json::object();
	recipient.LoadModlistDefaults(defaults);
	recipient.Load(defaults, Json::object());
	Require(recipient.GetLoadError().empty(), recipient.GetLoadError().c_str());
	const auto before = feature->settings;
	feature->settings["MinDiffuseVisibility"] = .55;
	feature->settings["EnableSkylighting"] = false;
	feature->settings["ProbeGridQuality"] = 9;
	recipient.RecordUserEdits("Skylighting", before, feature->settings);
	globals::menu->settings["ToggleKey"] = 60;
	globals::menu->settings["GlobalScale"] = .5;
	globals::menu->settings["Theme"]["TestColor"] = .9;
	vr.settings["VRMenuScale"] = 1.8;
	vr.settings["StabilizeRenderScaleDesktopMirror"] = false;
	vr.settings["EnableDepthBufferCullingInterior"] = false;
	overlay.settings["TextSize"] = 1.5;
	const auto editedMenu = globals::menu->settings;
	const auto editedVR = vr.settings;
	const auto editedOverlay = overlay.settings;
	const auto snapshot = [&] { return Json{ { "Menu", globals::menu->settings }, { "VR", vr.settings }, { "Performance Overlay", overlay.settings }, { "Skylighting", feature->settings } }; };
	Json saved = snapshot();
	Require(recipient.PrepareSave(saved, error), error.c_str());
	const auto editedSave = saved;
	Save(package / "SettingsUser.json", saved);
	overlay.settings["BackgroundOpacity"] = .8;
	Require(recipient.ImportModlist(package / "SettingsUser.json", "", error, false, true), error);
	Require(overlay.settings == editedOverlay && globals::menu->settings == editedMenu && vr.settings == editedVR,
		"Interface-only saved imports reconstruct inherited preferences alongside personal edits");
	const auto interfaceCompanion = root / "InterfaceCompanion";
	auto interfaceManifest = ReadProfileDocument(package / "Presets/Authored/Authored.json");
	interfaceManifest["requiredFeatures"] = Json::array({ "UnavailableFeature" });
	Save(interfaceCompanion / "Presets/Authored/preset.json", interfaceManifest);
	auto interfaceSave = saved;
	interfaceSave["Presets"]["csxProfiles"]["Authored"]["interfaceEdits"]["Menu"]["ToggleKey"] = 61;
	Save(interfaceCompanion / "SettingsUser.json", interfaceSave);
	overlay.settings["BackgroundOpacity"] = .8;
	Require(recipient.ImportModlist(interfaceCompanion / "SettingsUser.json", "", error, false, true), error);
	Require(overlay.settings == editedOverlay && globals::menu->settings == editedMenu && vr.settings == editedVR,
		"Interface-only import uses companion preferences without visual assets and gives explicit settings precedence over profile edits");
	const auto beforeInvalidInterface = snapshot();
	interfaceManifest["csx"]["interface"]["Menu"]["ToggleKey"] = -1;
	Save(interfaceCompanion / "Presets/Authored/preset.json", interfaceManifest);
	Require(!recipient.ImportModlist(interfaceCompanion / "SettingsUser.json", "", error, false, true) && snapshot() == beforeInvalidInterface,
		"Invalid companion interface values are rejected even when explicit saved values would cover them");
	recipient.Load(defaults, saved);
	Require(recipient.GetLoadError().empty() && globals::menu->settings == editedMenu && vr.settings == editedVR && overlay.settings == editedOverlay &&
				feature->settings["MinDiffuseVisibility"] == .55 && !feature->IsPerformanceToggleEnabled(),
		"All imported domains remain editable across save/reload");
	Require(recipient.ExportModlist("Edited", error, exports), error.c_str());
	const auto editedPackage = exports / "Edited/SKSE/Plugins/CommunityShaders";
	Require(std::filesystem::exists(editedPackage / "SettingsModlist.json"), "Re-export must publish its descriptor: " + editedPackage.string());
	const auto descriptor = ReadProfileDocument(editedPackage / "SettingsModlist.json");
	Require(descriptor["interface"]["Menu"]["ToggleKey"] == 60 && descriptor["interface"]["VR"]["VRMenuScale"] == 1.8,
		"Re-export captures current interface edits");
	Require(recipient.ImportModlist(editedPackage, "Second", error), error.c_str());
	Require(recipient.Select("Authored", error) && !feature->IsPerformanceToggleEnabled() && globals::menu->settings == editedMenu,
		"Ordinary tile selection preserves personal feature switches and interface edits");
	Require(recipient.Restore(error, "Authored"), error.c_str());
	auto expectedVR = authoredVR;
	expectedVR["EnableDepthBufferCullingInterior"] = false;
	Require(feature->settings["MinDiffuseVisibility"] == .75 && feature->IsPerformanceToggleEnabled() && feature->settings["ProbeGridQuality"] == 9 &&
				globals::menu->settings == authoredMenu && vr.settings == expectedVR && overlay.settings == authoredOverlay,
		"Restore resets supplied appearance, switches and interface while retaining performance choices");
	saved = snapshot();
	Require(recipient.PrepareSave(saved, error), error.c_str());
	vr.settings = editedVR;
	globals::menu->settings = editedMenu;
	recipient.Load(defaults, saved);
	Require(recipient.GetLoadError().empty() && globals::menu->settings == authoredMenu && vr.settings == expectedVR,
		"Restored interface preferences survive reload");
	Require(recipient.Select("Second", error) && !feature->IsPerformanceToggleEnabled(), "Other presets retain their supplied switch state");
	const auto failureSnapshot = snapshot();
	Json failureSelection;
	recipient.SaveSelection(failureSelection);
	globals::menu->throwNext = true;
	Require(!recipient.Restore(error, "Authored") && snapshot() == failureSnapshot && recipient.ActiveId() == "Second",
		"A failing interface apply rolls back appearance, switches and interface together");
	Json afterFailure;
	recipient.SaveSelection(afterFailure);
	Require(afterFailure == failureSelection, "A failed restore preserves profile ownership and edits");
	Require(recipient.Restore(error, "Authored"), error.c_str());
	Require(recipient.ImportModlist(package / "Presets/Authored/Authored.json", "RawBoth", error, true, true), error.c_str());
	globals::menu->settings["ToggleKey"] = 77;
	Require(recipient.Restore(error, "RawBoth") && globals::menu->settings["ToggleKey"] == 42, "Raw packs retain their optional interface baseline");
	globals::menu->settings["ToggleKey"] = 77;
	Require(recipient.ImportModlist(package / "Presets/Authored", "RawVisuals", error, true, false) && globals::menu->settings["ToggleKey"] == 77,
		"Deselecting interface excludes it from both raw-pack application and persistence");
	globals::menu->settings["ToggleKey"] = 88;
	Require(recipient.Restore(error, "RawVisuals") && globals::menu->settings["ToggleKey"] == 88, "Visual-only tile restore preserves interface choices");
	Require(recipient.ImportModlist(package / "SettingsUser.json", "SavedSnapshot", error, true, true), error.c_str());
	Require(feature->settings["MinDiffuseVisibility"] == .55 && !feature->IsPerformanceToggleEnabled() &&
				globals::menu->settings == editedMenu && vr.settings == editedVR && overlay.settings == editedOverlay,
		"Managed saved JSON reconstructs its companion baseline, personal edits, switches and interface");
	const auto snapshotBeforeFailure = snapshot();
	Require(!recipient.ImportModlist(package / "Presets/Authored", "Authored", error, true, false) &&
				error.find("new profile name") != std::string::npos && snapshot() == snapshotBeforeFailure,
		"Changing an installed pack's imported domains requires a distinct tile");
	Save(root / "MissingCompanion/SettingsUser.json", editedSave);
	Require(!recipient.ImportModlist(root / "MissingCompanion/SettingsUser.json", "Incomplete", error, true, true) &&
				error.find("matching Presets folder") != std::string::npos && snapshot() == snapshotBeforeFailure && recipient.ActiveId() == "SavedSnapshot",
		"A saved delta without its companion baseline is rejected before mutation");
	Require(!recipient.ImportModlist(package / "SettingsUser.json", "Authored", error, true, true) && snapshot() == snapshotBeforeFailure,
		"Reconstructed saved settings cannot silently reselect or overwrite their source baseline");
	auto manifest = ReadProfileDocument(package / "Presets/Authored/Authored.json");
	manifest["csx"].erase("interface");
	Save(package / "Presets/Authored/Authored.json", manifest);
	Require(recipient.Restore(error, "Authored") && globals::menu->settings == authoredMenu,
		"Older installed packages restore the interface supplied by their matching descriptor");
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	feature->settings = originalSettings;
	globals::menu->settings = originalMenu;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}
