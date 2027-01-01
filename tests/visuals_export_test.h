#pragma once

#include "Features/SeasonalWeatherConfig.h"
#include "Features/SnowCover/Config.h"
#include "Features/TerrainTessellationSettings.h"

void TestFeatureFieldLifecycle(const std::filesystem::path& root, Json authored)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	auto* skylighting = Feature::GetFeatureList().front();
	const auto originalSettings = skylighting->settings;
	const auto originalUpscaling = globals::features::upscaling.settings;
	globals::features::upscaling.settings.renderScaleStartupTargets = true;
	authored["ScreenSpaceGI"]["EnableGI"] = true;
	authored["ScreenSpaceGI"]["EnableExperimentalSpecularGI"] = false;
	authored["Upscaling"] = CaptureUpscalingAppearance(globals::features::upscaling.settings);
	authored["Upscaling"]["sharpnessFSR"] = .75;
	authored["Upscaling"]["dlssSharpener"] = 2;
	authored["NeuralRendering"]["rendering"]["neuralRenderingCentralAreaPercent"] = 50u;
	authored["NeuralRendering"]["rendering"]["neuralRenderingCentralFeatherPixels"] = 64u;
	std::map<std::string, Feature> features;
	Feature::additional.clear();
	for (const auto& [name, values] : authored.items()) {
		auto* feature = name == "Skylighting" ? skylighting : &features[name];
		feature->name = feature->shortName = name;
		feature->settings = values;
		feature->settings["enabled"] = true;
		if (name == "NeuralRendering") {
			feature->settings["rendering"]["neuralRenderingMode"] = 2u;
			feature->settings["rendering"]["neuralRenderingModelResolutionPercent"] = 75u;
		}
		if (feature != skylighting)
			Feature::additional.push_back(feature);
	}
	ApplyUpscalingAppearance(globals::features::upscaling.settings, authored["Upscaling"], 2);
	const auto snapshot = [&] {
		Json values = Json::object();
		for (auto* feature : Feature::GetFeatureList()) values[feature->GetName()] = feature->settings;
		values["Upscaling"] = CaptureUpscalingAppearance(globals::features::upscaling.settings);
		return values;
	};
	const auto check = [&](const Json& expected) {
		const auto current = snapshot();
		Require(globals::features::upscaling.settings.renderScaleStartupTargets &&
					!current.at("Upscaling").contains("renderScaleStartupTargets"),
			"Visual profiles must leave startup target sizing local");
		for (const auto& [name, values] : expected.items())
			Require(SelectDomain(name, current.at(name), SettingsDomain::Appearance) == values, "Feature lifecycle differs: " + name);
		Require(current["NeuralRendering"]["rendering"]["neuralRenderingMode"] == 2u &&
					current["NeuralRendering"]["rendering"]["neuralRenderingModelResolutionPercent"] == 75u,
			"Coverage exchange preserves the local NR route and model resolution");
	};
	Util::PathHelpers::testRoot = root / "FeatureLifecycle";
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	std::string error;
	const auto fullSettings = root / "AllFields.SettingsUser.json";
	auto importedSettings = snapshot();
	importedSettings["Upscaling"]["renderScaleStartupTargets"] = false;
	Save(fullSettings, importedSettings);
	Require(profiles.ExportModlist("AllFields", error, root / "FeatureLifecycleExports", true, false), error.c_str());
	Require(profiles.ImportModlist(root / "FeatureLifecycleExports/AllFields", "AllFields", error), error.c_str());
	check(authored);
	auto edited = authored;
	for (auto& [name, values] : edited.items()) {
		const auto fields = values.flatten();
		for (const auto& [path, value] : fields.items()) {
			if (value.is_number_float())
				values[Json::json_pointer(path)] = value.get<double>() * .5;
			else if (value.is_boolean())
				values[Json::json_pointer(path)] = !value.get<bool>();
			else if (value.is_number_integer())
				values[Json::json_pointer(path)] = 1;
		}
	}
	edited["NeuralRendering"]["rendering"]["neuralRenderingCentralAreaPercent"] = 75u;
	edited["NeuralRendering"]["rendering"]["neuralRenderingCentralFeatherPixels"] = 128u;
	for (auto* feature : Feature::GetFeatureList()) {
		const auto before = feature->settings;
		Overlay(feature->settings, edited.at(feature->GetShortName()));
		profiles.RecordUserEdits(feature->GetShortName(), before, feature->settings);
	}
	ApplyUpscalingAppearance(globals::features::upscaling.settings, edited["Upscaling"], 2);
	edited["Upscaling"] = CaptureUpscalingAppearance(globals::features::upscaling.settings);
	Json saved = snapshot();
	Require(profiles.PrepareSave(saved, error), error.c_str());
	Save(Util::PathHelpers::testRoot / "SettingsUser.json", saved);
	const bool importedFull = profiles.ImportModlist(fullSettings, "FullSettingsFields", error);
	Require(importedFull, error);
	check(authored);
	Require(profiles.Restore(error, "AllFields"), error.c_str());
	check(authored);
	auto& neural = features.at("NeuralRendering");
	neural.settings["rendering"]["neuralRenderingCentralAreaPercent"] = 100u;
	neural.settings["rendering"]["neuralRenderingCentralFeatherPixels"] = 256u;
	Require(profiles.ExportModlist("CoverageOff", error, root / "FeatureLifecycleExports", true, false), error.c_str());
	neural.settings["rendering"]["neuralRenderingCentralAreaPercent"] = 25u;
	neural.settings["rendering"]["neuralRenderingCentralFeatherPixels"] = 0u;
	const auto coverageExport = root / "FeatureLifecycleExports/CoverageOff";
	Require(profiles.ImportModlist(coverageExport, "CoverageOff", error), error.c_str());
	auto unlimited = authored;
	unlimited["NeuralRendering"]["rendering"]["neuralRenderingCentralAreaPercent"] = 100u;
	unlimited["NeuralRendering"]["rendering"]["neuralRenderingCentralFeatherPixels"] = 256u;
	check(unlimited);
	const auto legacyPath = coverageExport / "SKSE/Plugins/CommunityShaders/Presets/CoverageOff/Baseline/NeuralRendering.json";
	auto legacy = ReadProfileDocument(legacyPath);
	legacy["rendering"].erase("neuralRenderingCentralAreaPercent");
	legacy["rendering"].erase("neuralRenderingCentralFeatherPixels");
	Save(legacyPath, legacy);
	neural.settings["rendering"]["neuralRenderingCentralAreaPercent"] = 25u;
	neural.settings["rendering"]["neuralRenderingCentralFeatherPixels"] = 0u;
	Require(profiles.ImportModlist(coverageExport, "LegacyCoverage", error), error.c_str());
	auto legacyExpected = authored;
	legacyExpected["NeuralRendering"]["rendering"]["neuralRenderingCentralAreaPercent"] = 25u;
	legacyExpected["NeuralRendering"]["rendering"]["neuralRenderingCentralFeatherPixels"] = 0u;
	check(legacyExpected);
	const auto beforeFailure = snapshot();
	neural.throwNext = true;
	Require(profiles.Restore(error, "AllFields") && snapshot().at("NeuralRendering") == beforeFailure.at("NeuralRendering") && profiles.ActiveId() == "AllFields" && !profiles.GetOptionalSettingsWarning().empty(),
		"Failed NR coverage application retains NR values while selecting the preset");
	Require(profiles.Restore(error, "AllFields"), error.c_str());
	check(authored);
	profiles.Load(Json::object(), saved);
	Require(profiles.GetLoadError().empty(), profiles.GetLoadError());
	check(edited);
	const bool importedSnapshot = profiles.ImportModlist(Util::PathHelpers::testRoot / "SettingsUser.json", "SavedFields", error);
	Require(importedSnapshot, error.c_str());
	check(edited);
	Require(profiles.ExportModlist("EditedFields", error, root / "FeatureLifecycleExports", true, false), error.c_str());
	Require(profiles.ImportModlist(root / "FeatureLifecycleExports/EditedFields", "EditedFields", error), error.c_str());
	check(edited);
	Require(profiles.Restore(error, "AllFields"), error.c_str());
	check(authored);
	skylighting->settings = originalSettings;
	globals::features::upscaling.settings = originalUpscaling;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestNeuralProviderNormalization(const std::filesystem::path& root)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	Feature neural;
	neural.name = "Neural Rendering";
	neural.shortName = "NeuralRendering";
	neural.settings = { { "enabled", false }, { "schemaVersion", 1 },
		{ "rendering", { { "neuralRenderingIntensity", .5f }, { "neuralRenderingLocalTone", .5f },
						   { "neuralRenderingLocalStructure", .5f }, { "neuralRenderingSkinStructure", .5f },
						   { "neuralRenderingMode", 2u }, { "neuralRenderingModelResolutionPercent", 75u } } } };
	neural.normalizeSettings = [](Json& settings) {
		for (const auto* key : { "neuralRenderingIntensity", "neuralRenderingLocalStructure", "neuralRenderingSkinStructure" }) {
			auto& value = settings["rendering"][key];
			value = std::min(value.get<float>(), 1.f);
		}
	};
	Feature::additional = { &neural };
	Util::PathHelpers::testRoot = root / "NeuralNormalization";
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	auto authored = neural.settings;
	auto& rendering = authored["rendering"];
	rendering["neuralRenderingIntensity"] = 1.75f;
	rendering["neuralRenderingLocalTone"] = 1.25f;
	rendering["neuralRenderingLocalStructure"] = 1.5f;
	rendering["neuralRenderingSkinStructure"] = 1.3f;
	rendering["neuralRenderingMode"] = 0u;
	rendering["neuralRenderingModelResolutionPercent"] = 90u;
	const auto path = root / "ProviderSettings.json";
	Save(path, { { "Neural Rendering", authored } });
	std::string error;
	const bool imported = profiles.ImportModlist(path, "Provider", error, true, false);
	Require(imported, error);
	const auto normalized = neural.settings;
	Require(normalized["rendering"]["neuralRenderingIntensity"] == 1.f &&
				normalized["rendering"]["neuralRenderingLocalTone"] == 1.25f &&
				normalized["rendering"]["neuralRenderingLocalStructure"] == 1.f &&
				normalized["rendering"]["neuralRenderingSkinStructure"] == 1.f,
		"Import accepts provider-normalized appearance");
	Require(normalized["rendering"]["neuralRenderingMode"] == 2u &&
				normalized["rendering"]["neuralRenderingModelResolutionPercent"] == 75u,
		"Provider normalization preserves local rendering choices");
	neural.settings["rendering"]["neuralRenderingIntensity"] = .25f;
	profiles.RecordUserEdits(neural.shortName, normalized, neural.settings);
	Json saved{ { neural.name, neural.settings } };
	Require(profiles.PrepareSave(saved, error), error.c_str());
	Require(profiles.Restore(error, "Provider"), error.c_str());
	Require(neural.settings == normalized, "Restore reapplies provider-normalized defaults");
	profiles.Load(Json::object(), saved);
	Require(profiles.GetLoadError().empty(), profiles.GetLoadError());
	Require(neural.settings["rendering"]["neuralRenderingIntensity"] == .25f, "User edits survive reload after normalization");
	const auto edited = neural.settings;
	const auto selection = profiles.ActiveId();
	neural.throwNext = true;
	Require(profiles.Restore(error, "Provider") && neural.settings == edited && profiles.ActiveId() == selection && !profiles.GetOptionalSettingsWarning().empty(),
		"Rejected NR application retains its settings without blocking profile restoration");
	Require(profiles.Restore(error, "Provider"), error.c_str());
	Require(profiles.ExportModlist("Normalized", error, root / "NeuralExports", true, false), error.c_str());
	Require(profiles.ImportModlist(root / "NeuralExports/Normalized", "Normalized", error), error.c_str());
	Require(neural.settings == normalized, "Normalized appearance survives export and import");
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestOptionalNeuralSettings(const std::filesystem::path& root, bool installed)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	auto* skylighting = Feature::GetFeatureList().front();
	const auto originalSky = skylighting->settings;
	Feature neural;
	neural.name = "Neural Rendering";
	neural.shortName = "NeuralRendering";
	neural.settings = { { "enabled", true }, { "schemaVersion", 1 },
		{ "rendering", { { "neuralRenderingEnabled", true }, { "neuralRenderingIntensity", 1.75f } } } };
	Feature::additional = { &neural };
	Util::PathHelpers::testRoot = root / "WithNeuralRuntime";
	skylighting->settings["MinDiffuseVisibility"] = .6f;
	LookProfiles author;
	author.CaptureFactorySettings();
	author.Load(Json::object(), Json::object());
	std::string error;
	Require(author.ExportModlist("OptionalNR", error, root / "OptionalNRExports", true, false), error);
	const auto source = root / "OptionalNRExports/OptionalNR/SKSE/Plugins/CommunityShaders";
	const auto pack = source / "Presets/OptionalNR";
	auto manifest = ReadProfileDocument(pack / "OptionalNR.json");
	if (!installed) {
		Util::PathHelpers::testRoot = source;
		Json disabled;
		SetLookSelection(disabled["Presets"], "OptionalNR", false);
		disabled["Presets"]["csxProfiles"]["OptionalNR"]["featureSwitches"]["NeuralRendering"] = false;
		NeuralRendering::Runtime::installed = false;
		LookProfiles offline;
		offline.CaptureFactorySettings();
		offline.Load(Json::object(), disabled);
		Json resaved;
		offline.SaveSelection(resaved);
		Require(offline.GetLoadError().empty() && !offline.ControlsFeatureSwitch("NeuralRendering") &&
					resaved["Presets"]["csxProfiles"]["OptionalNR"]["featureSwitches"]["NeuralRendering"] == false,
			"an absent NR runtime must not erase a saved personal switch");
		NeuralRendering::Runtime::installed = true;
		const auto before = neural.settings;
		LookProfiles restored;
		restored.CaptureFactorySettings();
		restored.Load(Json::object(), resaved);
		Require(restored.GetLoadError().empty() && restored.ControlsFeatureSwitch("NeuralRendering") && !neural.IsPerformanceToggleEnabled(),
			"the personal switch must override the authored switch when NR returns");
		neural.settings = before;
	}
	manifest["csx"]["featureSwitches"]["NeuralRendering"] = "ignored without provider";
	manifest["csx"]["sceneOverrides"]["NeuralRendering"] = { { "colour", { { "mode", "unknown" } } } };
	manifest["csx"]["compositeFeatures"].push_back("NeuralRendering");
	Save(pack / "OptionalNR.json", manifest);
	for (const auto* layer : { "Baseline", "InteriorOnly", "Weather/0x1~Test.esm" })
		Save(pack / layer / "NeuralRendering.json", { { "rendering", { { "neuralRenderingIntensity", "ignored without provider" } } } });
	NeuralRendering::Runtime::installed = installed;
	Util::PathHelpers::testRoot = root / "OptionalNeuralRuntime";
	neural.throwNext = true;
	const auto priorNeural = neural.settings;
	const auto priorLoads = neural.loads;
	skylighting->settings["MinDiffuseVisibility"] = .2f;
	LookProfiles recipient;
	recipient.CaptureFactorySettings();
	recipient.Load(Json::object(), Json::object());
	const bool imported = recipient.ImportModlist(source, "OptionalNR", error);
	Require(imported, error);
	Require(skylighting->settings["MinDiffuseVisibility"] == .6f && neural.settings == priorNeural && neural.loads == priorLoads,
		"Absent NR runtime cannot block applying the remaining visual settings");
	Require(!recipient.ControlsFeatureSwitch("NeuralRendering") && recipient.VisualFeatureOverrides().empty(),
		"Ignored NR switches are not owned by the selected Visuals profile");
	const auto supplied = skylighting->settings;
	skylighting->settings["MinDiffuseVisibility"] = .4f;
	recipient.RecordUserEdits("Skylighting", supplied, skylighting->settings);
	Json saved{ { "Skylighting", skylighting->settings }, { neural.name, priorNeural } };
	Require(recipient.PrepareSave(saved, error), error);
	saved["Presets"]["csxInteriorEdits"].push_back({ { "feature", "NeuralRendering" }, { "setting", false } });
	saved["Presets"]["csxProfiles"]["OptionalNR"]["interior"].push_back({ { "feature", "NeuralRendering" } });
	saved["Presets"]["csxProfiles"]["OptionalNR"]["manualEdits"]["NeuralRendering"] = "ignored without provider";
	saved["Presets"]["csxProfiles"]["OptionalNR"]["featureSwitches"]["NeuralRendering"] = "ignored without provider";
	Require(recipient.Restore(error, "OptionalNR"), error);
	Require(skylighting->settings == supplied, "Restore works without the optional NR runtime");
	recipient.Load(Json::object(), saved);
	Require(recipient.GetLoadError().empty(), recipient.GetLoadError());
	Require(skylighting->settings["MinDiffuseVisibility"] == .4f, "User edits reload without the optional NR runtime");
	Save(Util::PathHelpers::testRoot / "SettingsUser.json", saved);
	Require(recipient.ImportModlist(Util::PathHelpers::testRoot / "SettingsUser.json", "WithoutNRSaved", error), error);
	Require(recipient.ExportModlist("WithoutNR", error, root / "OptionalNRExports", true, false), error);
	Require(recipient.ImportModlist(root / "OptionalNRExports/WithoutNR", "WithoutNR", error), error);
	const auto settingsPath = root / "OptionalNRSettings.json";
	Save(settingsPath, { { "Skylighting", supplied }, { neural.name, { { "rendering", { { "neuralRenderingEnabled", "ignored" } } }, { "colour", { { "mode", "unknown" } } } } } });
	Require(recipient.ImportModlist(settingsPath, "WithoutNRSettings", error), error);
	Require(skylighting->settings == supplied && neural.settings == priorNeural && neural.loads == priorLoads && neural.throwNext,
		"JSON import, restore, reload and exchange never apply absent-provider settings");
	Save(settingsPath, { { neural.name, { { "rendering", { { "neuralRenderingEnabled", "ignored" } } } } } });
	Require(recipient.ImportModlist(settingsPath, "OnlyOptionalNR", error), error);
	Require(recipient.Restore(error, "OnlyOptionalNR"), error);
	Require(skylighting->settings == supplied && neural.settings == priorNeural, "An optional-only preset is a safe no-op when its settings cannot apply");
	NeuralRendering::Runtime::installed = true;
	skylighting->settings = originalSky;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestNeuralImportFailureIsolation(const std::filesystem::path& root)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	const auto originalCore = globals::stateStorage;
	const auto originalMenu = globals::menu->settings;
	auto* sky = Feature::GetFeatureList().front();
	const auto originalSky = sky->settings;
	for (const auto* failure : { "upscaling", "hardware", "backend", "persistent-backend", "invalid-colour", "invalid-type", "invalid-schema", "success" }) {
		Feature neural;
		neural.name = "Neural Rendering";
		neural.shortName = "NeuralRendering";
		neural.settings = { { "enabled", false }, { "schemaVersion", 1 },
			{ "rendering", { { "neuralRenderingEnabled", false }, { "neuralRenderingIntensity", .5f } } } };
		const auto prior = neural.settings;
		Feature::additional = { &neural };
		Util::PathHelpers::testRoot = root / failure;
		SceneSettingsManager::GetSingleton()->state = {};
		sky->settings = originalSky;
		sky->settings["MinDiffuseVisibility"] = .2f;
		globals::state->refractionScale = .2f;
		LookProfiles profiles;
		profiles.CaptureFactorySettings();
		profiles.Load(Json::object(), Json::object());
		auto authored = prior;
		authored["rendering"]["neuralRenderingEnabled"] = true;
		authored["rendering"]["neuralRenderingIntensity"] = 1.75f;
		const std::string mode = failure;
		globals::features::upscaling.neuralAvailable = mode != "upscaling";
		neural.toggleSupported = mode != "hardware";
		neural.throwNext = mode == "backend";
		if (mode == "persistent-backend") {
			neural.normalizeSettings = [prior](Json& values) {
				if (values != prior)
					throw std::runtime_error("NR configuration rejected");
			};
		}
		if (mode == "invalid-colour")
			authored["colour"] = { { "mode", "unknown" } };
		if (mode == "invalid-type")
			authored["rendering"]["neuralRenderingIntensity"] = "invalid";
		if (mode == "invalid-schema")
			authored["schemaVersion"] = 999;
		auto supplied = sky->settings;
		supplied["MinDiffuseVisibility"] = .7f;
		const auto source = root / (mode + ".json");
		Save(source, { { "Advanced", { { "Refraction Scale", 1.3f }, { "PBR Metal Reflection Scale", 1.4f }, { "PBR Metal Highlight Scale", 1.5f } } },
						 { "Skylighting", supplied }, { neural.name, authored }, { "Menu", { { "GlobalScale", .75f } } } });
		std::string error;
		const bool imported = profiles.ImportModlist(source, "OptionalNR", error, true, true);
		Require(imported, mode + ": " + error);
		Require(sky->settings == supplied && globals::state->refractionScale == 1.3f &&
					globals::state->pbrMetalReflectionScale == 1.4f && globals::state->pbrMetalHighlightScale == 1.5f &&
					globals::menu->settings["GlobalScale"] == .75f,
			"NR cannot block Advanced, other visuals or interface import");
		if (mode == "success")
			Require(neural.IsPerformanceToggleEnabled() && neural.settings["rendering"]["neuralRenderingIntensity"] == 1.75f,
				"Available NR activates and applies tuning with the preset");
		else
			Require(neural.settings == prior && (mode.starts_with("invalid-") || !profiles.GetOptionalSettingsWarning().empty()),
				"Rejected optional application retains NR state and reports the reason");
		const auto appliedNeural = neural.settings;
		Json saved{ { "Advanced", { { "Refraction Scale", .8f }, { "PBR Metal Reflection Scale", .9f }, { "PBR Metal Highlight Scale", 1.1f } } },
			{ "Skylighting", supplied }, { neural.name, appliedNeural }, { "Menu", globals::menu->settings } };
		globals::state->refractionScale = .8f;
		globals::state->pbrMetalReflectionScale = .9f;
		globals::state->pbrMetalHighlightScale = 1.1f;
		Require(profiles.PrepareSave(saved, error), error);
		profiles.Load(Json::object(), saved);
		Require(profiles.GetLoadError().empty() && globals::state->refractionScale == .8f, "User Advanced edits save and reload after optional failures");
		Require(profiles.Restore(error), error);
		Require(globals::state->refractionScale == 1.3f && sky->settings == supplied, "Restore recovers authored Advanced values after optional failures");
		// A mandatory feature failure must still roll back the profile transaction.
		const auto selected = profiles.ActiveId();
		sky->throwNext = true;
		supplied["MinDiffuseVisibility"] = .9f;
		Save(source, { { "Skylighting", supplied }, { neural.name, authored } });
		Require(!profiles.ImportModlist(source, "MustRollback", error) && profiles.ActiveId() == selected && sky->settings["MinDiffuseVisibility"] == .7f,
			"Optional isolation never swallows other feature failures");
	}
	globals::features::upscaling.neuralAvailable = true;
	globals::stateStorage = originalCore;
	globals::menu->settings = originalMenu;
	sky->settings = originalSky;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestLegacyVisualsActivationImport(const std::filesystem::path& root)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	VisualsSerialization::Settings defaults;
	defaults.locationOverrides.push_back({ "0x1~Test.esm", "Test", "Cell", "", defaults.globalProfile, true, Json::object() });
	defaults.locationOverrides.push_back({ "0x2~Test.esm", "Second", "Cell", "", defaults.globalProfile, true, Json::object() });
	const Json native = defaults;
	const auto profiles = [](Json& values, const auto& visit) {
		visit(values["globalProfile"]);
		for (auto& profile : values["profiles"]) visit(profile);
		for (auto& place : values["locationOverrides"]) visit(place["profile"]);
	};
	const auto flags = [&](Json values) {
		Json result = Json::array();
		profiles(values, [&](const Json& profile) {
			result.push_back({ profile.value("advanced", Json{}), profile.value("bloomAdvanced", Json{}), profile.value("waterAdvanced", Json{}) });
		});
		return result;
	};
	Feature visuals;
	visuals.name = "Visuals";
	visuals.shortName = "AdaptiveBrightness";
	Feature::additional = { &visuals };
	std::string error;
	{
		auto missing = native;
		missing["locationOverrides"][0]["key"] = "0x3~Test.esm";
		profiles(missing, [](Json& profile) {
			for (const auto* flag : { "advanced", "bloomAdvanced", "waterAdvanced" }) profile.erase(flag);
		});
		missing["locationOverrides"].erase(1);
		missing["globalProfile"]["water"]["ParallaxQuality"] = 32;
		auto inherited = InheritLegacyVisualsFlags("AdaptiveBrightness", native, missing);
		Require(inherited["locationOverrides"].size() == 1 && !inherited["locationOverrides"][0]["profile"].contains("advanced"),
			"A new place cannot inherit another place's flags or invent activation from the global layer");
		Require(inherited["globalProfile"]["water"]["ParallaxQuality"] == 32,
			"Flag inheritance leaves explicit quality values intact");
		missing["locationOverrides"] = Json::array();
		Require(InheritLegacyVisualsFlags("AdaptiveBrightness", native, missing)["locationOverrides"].empty(),
			"Flag inheritance preserves explicit removal of all places");
		Require(InheritLegacyVisualsFlags("Unrelated", native, missing) == missing,
			"Visuals compatibility cannot change another feature's patch");
	}
	for (const bool enabled : { true, false }) {
		for (const auto* owner : { "root", "edits", "baseline" }) {
			const auto id = std::string(owner) + (enabled ? "On" : "Off");
			const auto source = root / "LegacyActivationSource" / id;
			auto authored = native;
			profiles(authored, [&](Json& profile) {
				profile["advanced"] = enabled;
				profile["bloomAdvanced"] = enabled;
				profile["waterAdvanced"] = enabled;
				profile["ambientMult"] = .75;
			});
			authored["profiles"][1]["advanced"] = !enabled;
			authored["profiles"][2]["bloomAdvanced"] = !enabled;
			authored["locationOverrides"][1]["profile"]["advanced"] = !enabled;
			authored["locationOverrides"][0]["profile"]["waterAdvanced"] = !enabled;
			auto expected = authored;
			std::reverse(expected["locationOverrides"].begin(), expected["locationOverrides"].end());
			auto legacy = SelectDomain("AdaptiveBrightness", expected, SettingsDomain::Appearance);
			profiles(legacy, [](Json& profile) {
				for (const auto* flag : { "advanced", "bloomAdvanced", "waterAdvanced" }) profile.erase(flag);
			});
			LookPack pack;
			pack.id = "Legacy";
			pack.baseline["AdaptiveBrightness"] = std::string_view(owner) == "baseline" ?
			                                          SelectDomain("AdaptiveBrightness", authored, SettingsDomain::Appearance) :
			                                          legacy;
			pack.sceneOverrides["AdaptiveBrightness"] = legacy;
			Require(WriteLookPack(source / "Presets", pack, { { "AdaptiveBrightness", native } }, error), error);
			Json document = Json::object();
			SetLookSelection(document["Presets"], pack.id, false);
			auto& personal = document["Presets"]["csxProfiles"][pack.id];
			personal["manualEdits"]["AdaptiveBrightness"] = legacy;
			if (std::string_view(owner) == "root")
				document["Visuals"] = authored;
			else if (std::string_view(owner) == "edits")
				personal["edits"]["AdaptiveBrightness"] = SelectDomain("AdaptiveBrightness", authored, SettingsDomain::Appearance);
			else
				document["Visuals"] = legacy;
			document["Visuals"]["globalProfile"]["water"]["ParallaxQuality"] = 32;
			if (document["Visuals"].contains("profiles"))
				for (auto& profile : document["Visuals"]["profiles"]) profile["water"]["ParallaxQuality"] = 32;
			Save(source / "SettingsUser.json", document);
			if (std::string_view(owner) == "baseline") {
				visuals.settings = native;
				profiles(visuals.settings, [&](Json& profile) { profile["advanced"] = !enabled; });
				Util::PathHelpers::testRoot = source;
				LookProfiles loaded;
				loaded.CaptureFactorySettings();
				loaded.Load(Json::object(), document);
				Require(loaded.GetLoadError().empty(), loaded.GetLoadError());
				Require(flags(visuals.settings) == flags(expected), id + ": loading legacy arrays retains baseline flags by profile identity");
				Require(visuals.settings["profiles"][0]["water"]["ParallaxQuality"] == 32,
					"Loading legacy flags must still accept explicit personal quality values");
				auto opposite = pack;
				opposite.id = "Opposite";
				profiles(opposite.baseline["AdaptiveBrightness"], [&](Json& profile) { profile["advanced"] = !enabled; });
				Require(WriteLookPack(source / "Presets", opposite, { { "AdaptiveBrightness", native } }, error), error);
				auto switching = document;
				switching.erase("Visuals");
				SetLookSelection(switching["Presets"], opposite.id, false);
				loaded.Load(Json::object(), switching);
				Require(loaded.GetLoadError().empty() && loaded.Select(pack.id, error), error);
				Require(flags(visuals.settings) == flags(expected), id + ": tile selection retains authored flags over older personal arrays");
			}
			visuals.settings = native;
			profiles(visuals.settings, [&](Json& profile) {
				profile["advanced"] = !enabled;
				profile["bloomAdvanced"] = !enabled;
				profile["waterAdvanced"] = !enabled;
			});
			Util::PathHelpers::testRoot = root / "LegacyActivationRecipient" / id;
			LookProfiles recipient;
			recipient.CaptureFactorySettings();
			recipient.Load(Json::object(), Json::object());
			Require(recipient.ImportModlist(source / "SettingsUser.json", "Imported", error), error);
			Require(visuals.settings == expected, id + ": legacy array edits retain explicit lighting and display flags during import");
			const auto imported = ReadLookPack(LookProfiles::RootPath(), "Imported", { { "AdaptiveBrightness", native } });
			Require(imported.baseline.at("AdaptiveBrightness") == SelectDomain("AdaptiveBrightness", expected, SettingsDomain::Appearance),
				id + ": imported baseline owns the recovered activation flags");
			Json saved{ { "Visuals", visuals.settings } };
			Require(recipient.PrepareSave(saved, error), error);
			visuals.settings = native;
			recipient.Load(Json::object(), saved);
			Require(recipient.GetLoadError().empty() && visuals.settings == expected, id + ": flags survive save/reload");
			profiles(visuals.settings, [&](Json& profile) { profile["advanced"] = !profile.at("advanced").get<bool>(); });
			const auto edited = visuals.settings;
			recipient.RecordUserEdits("AdaptiveBrightness", expected, edited);
			saved = { { "Visuals", edited } };
			Require(recipient.PrepareSave(saved, error), error);
			recipient.Load(Json::object(), saved);
			Require(recipient.GetLoadError().empty() && visuals.settings == edited, id + ": imported flags remain editable and persistent");
			Require(recipient.Restore(error, "Imported") && visuals.settings == expected, id + ": Restore recovers imported activation");
			Require(ReadProfileDocument(source / "SettingsUser.json") == document, "Import preserves its source settings");
			if (enabled && std::string_view(owner) == "root") {
				for (const auto& invalid : { Json("invalid"), Json(1), Json(nullptr) }) {
					auto malformed = document;
					malformed["Visuals"]["profiles"][0]["advanced"] = invalid;
					Save(source / "SettingsUser.json", malformed);
					Require(!recipient.ImportModlist(source / "SettingsUser.json", "Rejected", error) && !error.empty() &&
								visuals.settings == expected && recipient.ActiveId() == "Imported" &&
								!std::filesystem::exists(LookProfiles::RootPath() / "Rejected"),
						"Malformed source flags cannot disappear behind legacy arrays or change the active profile");
				}
				Save(source / "SettingsUser.json", document);
			}
		}
	}
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestVisualsSerializationRoundTrip(const std::filesystem::path& root)
{
	VisualsSerialization::Settings values;
	values.locationOverrides.push_back({ "0x1~Test.esm", "Test", "Cell", "", values.globalProfile, true,
		{ { "MinShadowElevation", 1.0 }, { "HorizonFadeHours", .25 } } });
	Json authored = values;
	const auto originalLeaves = authored.flatten();
	// Non-default values expose omissions across all five contexts and saved places.
	for (const auto& [path, value] : originalLeaves.items()) {
		if (value.is_number_float())
			authored[Json::json_pointer(path)] = value.get<double>() * .75 + .125;
		else if (value.is_boolean())
			authored[Json::json_pointer(path)] = !value.get<bool>();
	}
	authored["globalProfile"]["grassPlacement"]["modelOffsets"] = { { "landscape\\grass\\test.nif", -3.0 }, { "landscape\\grass\\leaves.nif", 2.0 } };
	authored["locationOverrides"][0]["profile"]["grassPlacement"]["modelOffsets"] = { { "landscape\\grass\\cell.nif", -2.0 } };
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	Feature visuals;
	visuals.name = "Visuals";
	visuals.shortName = "AdaptiveBrightness";
	visuals.settings = values;
	Feature::additional = { &visuals };
	Util::PathHelpers::testRoot = root / "AllVisualsAuthor";
	LookProfiles author;
	author.CaptureFactorySettings();
	author.Load(Json::object(), Json::object());
	visuals.settings = authored;
	std::string error;
	Require(author.ExportModlist("AllVisuals", error, root / "AllVisualsExports"), error.c_str());
	const auto package = root / "AllVisualsExports/AllVisuals/SKSE/Plugins/CommunityShaders";
	const auto exported = ReadProfileDocument(package / "Presets/AllVisuals/Baseline/AdaptiveBrightness.json");
	std::size_t leaves = 0;
	const auto authoredLeaves = authored.flatten();
	for (const auto& [path, value] : authoredLeaves.items()) {
		if (path == "/enabled" || path.ends_with("/ParallaxQuality")) {
			Require(!exported.contains(Json::json_pointer(path)), "Performance controls stay outside the appearance baseline");
			continue;
		}
		const Json::json_pointer pointer(path);
		Require(exported.at(pointer) == authored.at(pointer), ("Visuals export lost " + path).c_str());
		++leaves;
	}
	Require(ReadProfileDocument(package / "SettingsModlist.json").contains("interface"), "Default Visuals package includes interface preferences");
	visuals.settings = values;
	Util::PathHelpers::testRoot = package;
	LookProfiles recipient;
	recipient.CaptureFactorySettings();
	Json defaults = Json::object();
	recipient.LoadModlistDefaults(defaults);
	recipient.Load(defaults, Json::object());
	Require(recipient.GetLoadError().empty(), recipient.GetLoadError().c_str());
	Require(visuals.settings == authored, "Every serialized Visuals control survives fresh-user installation");
	Json saved = Json::object();
	Require(recipient.PrepareSave(saved, error), error.c_str());
	visuals.settings = values;
	recipient.Load(defaults, saved);
	Require(recipient.GetLoadError().empty() && visuals.settings == authored, "Every Visuals control survives save and reload");
	for (const bool clearAll : { false, true }) {
		auto edited = authored;
		auto& models = edited["globalProfile"]["grassPlacement"]["modelOffsets"];
		if (clearAll)
			models.clear();
		else
			models.erase("landscape\\grass\\test.nif");
		if (!clearAll)
			recipient.RecordUserEdits("AdaptiveBrightness", visuals.settings, edited);
		visuals.settings = edited;
		Json editedSave{ { "Visuals", edited } };
		Require(recipient.PrepareSave(editedSave, error), error.c_str());
		visuals.settings = values;
		recipient.Load(defaults, editedSave);
		Require(recipient.GetLoadError().empty() && visuals.settings == edited, "Removed mesh corrections stay removed after save and reload");
	}
	auto edited = authored;
	for (const auto& [path, value] : authoredLeaves.items()) {
		if (value.is_number_float())
			edited[Json::json_pointer(path)] = value.get<double>() * .8 + .05;
		else if (value.is_boolean())
			edited[Json::json_pointer(path)] = !value.get<bool>();
	}
	edited["locationOverrides"] = Json::array();
	recipient.RecordUserEdits("AdaptiveBrightness", visuals.settings, edited);
	visuals.settings = edited;
	Json editedSave{ { "Visuals", edited } };
	Require(recipient.PrepareSave(editedSave, error), error.c_str());
	visuals.settings = values;
	recipient.Load(defaults, editedSave);
	Require(recipient.GetLoadError().empty() && visuals.settings == edited, "User edits to every Visuals control survive reload");
	visuals.settings["globalProfile"]["ambientMult"] = .86;
	edited = visuals.settings;
	const bool exportedEdits = recipient.ExportModlist("EditedVisuals", error, root / "EditedVisualsExports");
	Require(exportedEdits, error.c_str());
	Require(ReadProfileDocument(root / "EditedVisualsExports/EditedVisuals/SKSE/Plugins/CommunityShaders/Presets/EditedVisuals/Baseline/AdaptiveBrightness.json") == SelectDomain("AdaptiveBrightness", edited, SettingsDomain::Appearance),
		"Export captures current user edits to all Visuals controls");
	Require(ReadProfileDocument(root / "EditedVisualsExports/EditedVisuals/SKSE/Plugins/CommunityShaders/Presets/EditedVisuals/EditedVisuals.json")["csx"]["sceneOverrides"]["AdaptiveBrightness"]["globalProfile"]["ambientMult"] == .86,
		"Export refreshes explicit scene ownership from current values, including edits made outside the menu");
	Require(recipient.Restore(error, "AllVisuals") && visuals.settings == authored, "Tile restoration recovers every authored Visuals control and deleted location");
	Json restoredSave{ { "Visuals", visuals.settings } };
	Require(recipient.PrepareSave(restoredSave, error), error.c_str());
	visuals.settings = values;
	recipient.Load(defaults, restoredSave);
	Require(recipient.GetLoadError().empty() && visuals.settings == authored, "Restored Visuals values remain restored after save and reload");
	Save(package / "SettingsUser.json", restoredSave);
	globals::features::adaptiveBrightness.migrationFixture = Json(values);
	const bool importedSaved = recipient.ImportModlist(package / "SettingsUser.json", "SavedVisuals", error);
	globals::features::adaptiveBrightness.migrationFixture = nullptr;
	Require(importedSaved, error.c_str());
	Require(visuals.settings == authored, "Saved deltas retain inherited authored values instead of filling legacy defaults");
	Require(!ValidatePatch(Json{ { "../outside.nif", 1.0 } }, Json::object(), error, "/AdaptiveBrightness/globalProfile/grassPlacement/modelOffsets"),
		"Visuals rejects unsafe mesh identities");
	Require(!ValidatePatch(Json{ { "grass/test.nif", 33.0 } }, Json::object(), error, "/AdaptiveBrightness/globalProfile/grassPlacement/modelOffsets"),
		"Visuals rejects out-of-range mesh offsets");
	std::cout << "Visuals: " << leaves << " appearance leaves exported, edited, saved, reloaded and restored\n";
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
}

void TestSerializedFeatureCoverage(const std::filesystem::path& root)
{
	const std::map<std::string, std::set<std::string>> excluded{
		{ "Upscaling", { "fsrSharedGuideInputs", "fsrTemporalTuning", "upscaleMethod", "upscaleMethodNoDLSS", "qualityMode", "dlssPreset", "renderScaleMode", "renderScaleLinkedToUpscaling", "renderScaleStartupTargets", "perfMode", "streamlineLogLevel", "fsr4RuntimeEnable", "fsr4RuntimeSelectionSchemaVersion", "foveatedVendorDispatch", "foveatedOuterBlendFeather", "foveatedDisableOuterFeather", "foveatedCenterArea", "foveatedCenterHorizontalScale", "foveatedBlendCurveEnabled", "foveatedBlendFalloff", "foveatedLeftEyeMaskOffsetX", "foveatedLeftEyeMaskOffsetY", "foveatedRightEyeMaskOffsetX", "foveatedRightEyeMaskOffsetY", "periphery_taa_center_area", "foveatedMaskSetup", "foveatedCalibrationReference", "foveatedAutomaticMaskScaling", "periphery_taa_enable", "periphery_taa_outer_scale", "periphery_taa_center_blend_feather", "reflexLowLatencyMode", "reflexLowLatencyBoost", "reflexUseMarkersToOptimize", "reflexUseFPSLimit", "reflexFPSLimit" } },
		{ "NeuralRendering", { "rendering/neuralRenderingEnabled", "rendering/neuralRenderingMode", "rendering/neuralRenderingFovOnly", "rendering/neuralRenderingRenderscaleFov", "rendering/neuralRenderingInsertionPoint", "rendering/neuralRenderingBatchedStereo", "rendering/neuralRenderingDirectCommit", "rendering/neuralRenderingPeripheralCompressionPercent", "rendering/neuralRenderingPauseInCombat", "rendering/neuralRenderingGuidedReconstruction", "rendering/neuralRenderingModelResolutionPercent", "rendering/neuralRenderingParallelEyes", "rendering/neuralRenderingPrewarmEnabled", "rendering/neuralRenderingPressureResolutionEnabled", "rendering/neuralRenderingSingleSubrectScale", "rendering/neuralCharacterPackedCrops", "rendering/neuralCharacterMaximumDistanceMeters", "rendering/neuralCharacterAdaptiveRoiSelectionEnabled", "rendering/neuralCharacterFocusScale", "rendering/neuralCharacterMinimumFacePixelSize", "rendering/neuralCharacterCropMode", "rendering/neuralCharacterRoiMargin", "rendering/neuralCharacterRoiHoldFrames", "rendering/neuralCharacterVisibilityDepthTestEnabled" } },
		{ "DetailMaps", { "FadeStart", "FadeEnd" } },
		{ "Menu", { "EnableShaderBlocking", "FirstTimeSetupCompleted", "SmartClearShaderCacheDefault", "BackgroundShaderCompilationOnBoot" } },
		{ "Performance Overlay", { "UpdateInterval", "FrameHistorySize" } },
		{ "DynamicCubemaps", { "CubemapResolution" } },
		{ "InteriorSun", { "ForceSingleShadowCascade" } },
		{ "FurShells", { "ShellCount", "FadeStart", "FadeEnd", "MinFurPixels", "ContactLimit", "ContactRange", "DistanceShellBudget", "ShowTouchEdges" } },
		{ "LightLimitFix", { "ContactShadowClusterBudget", "ContactShadowQuality", "EnableLightsVisualisation", "EnableParticleLightsCulling", "EnableParticleLightsDetection", "EnableParticleLightsOptimization", "LightAttachRefreshFrames", "LightsVisualisationMode", "MaxParticleDistance", "MaxParticlesPerEmitter", "ParticleClusterThreshold", "ParticleContactShadowBudget", "ShadowCulling", "SkipRedundantLightAttach", "StrictContactShadowBudget" } },
		{ "ScreenSpaceGI", { "NumSlices", "NumSteps", "EnableAdaptiveSampling", "ResolutionMode", "ResourceProfile", "VRCullDistance", "EnableFoveated", "ExperimentalOCUEffectFoveation", "EnableStereoSync", "UseStereoReproject", "EnableTemporalDenoiser", "EnableBlur", "DepthDisocclusion", "NormalDisocclusion", "MaxAccumFrames", "BlurRadius" } },
		{ "ScreenSpaceShadows", { "SampleCount", "VRBaseSamplesAtReference", "VRCullDistance", "EnableFoveated" } },
		{ "Skylighting", { "ProbeGridQuality", "ProbeFieldSize", "IncludeMarkedRoofOccluders", "EnableIncrementalProbeUpdates", "EnableReceiverCulling", "StableSliceCount", "EnableReducedUpdateFrequency", "OcclusionUpdateInterval", "ProbeUpdateInterval" } },
		{ "SnowCover", { "EnableBoundsCulling", "EnableExpensiveFoliage" } },
		{ "SubsurfaceScattering", { "BurleySamples" } },
		{ "TerrainBlending", { "TerrainCullDistance" } },
		{ "UnifiedWater", { "UseOptimisedMeshes", "SurfaceVisibilityModelVersion" } },
		{ "VolumetricLighting", { "ExteriorQuality", "InteriorQuality", "ExteriorCustomSize", "InteriorCustomSize" } },
		{ "Wetterness", { "RaindropFxRangeWorldUnits", "RaindropGridSize", "RaindropInterval", "RaindropChance", "SplashesLifetime", "RippleLifetime", "WetnessDistanceFadeRange", "WetternessFadeRange" } },
		{ "VR", { "EnableDepthBufferCullingInterior", "EnableDepthBufferCullingExterior", "DepthCullingLegacyMode", "MinOccludeeBoxExtentExterior", "MinOccludeeBoxExtentInterior", "EnableLightingFoveation", "EnableLightingFoveationHardCutoff", "EnableSSRFoveation", "EnableSSRFoveationHardCutoff", "EnableWaterParallaxFoveation", "EnableWaterParallaxFoveationHardCutoff", "EnableWetternessFoveation", "EnableWetternessFoveationHardCutoff", "EnableDynamicCubemapFoveation", "EnableDynamicCubemapVisibilityThrottle" } }
	};
	LookPack pack;
	pack.id = "AllFeatureFields";
	Json schemas = Json::object();
	std::size_t count = 0;
	for (const auto& [feature, field] : serializedVisualFields) {
		const bool separateSwitch = IsFeatureSwitchSetting(field) && HasVisualFeatureSwitch(feature);
		const bool omitted = separateSwitch || (excluded.contains(feature) && excluded.at(feature).contains(field));
		const bool interface = ModlistSettings::Owns(feature, field);
		const bool appearance = Classify(feature, "/" + field) == SettingsDomain::Appearance;
		Require(appearance == (!omitted && !interface), ("Unreviewed export ownership: " + feature + "/" + field).c_str());
		if (interface) {
			const Json preference{ { feature, { { field, .75 } } } };
			Require(ModlistSettings::SelectInterface(preference) == preference, "Every interface preference survives selection");
		}
		if (appearance) {
			schemas[feature][Json::json_pointer("/" + field)] = .25;
			pack.baseline[feature][Json::json_pointer("/" + field)] = .75;
			++count;
		}
	}
	std::string error;
	Require(WriteLookPack(root, pack, schemas, error), error.c_str());
	const auto imported = ReadLookPack(root, pack.id, schemas);
	Require(imported.IsCompatible() && imported.baseline == pack.baseline, "All reviewed feature fields survive pack exchange");
	TestFeatureFieldLifecycle(root, pack.baseline);
	std::cout << "Feature serializers: " << serializedVisualFields.size() << " fields reviewed, " << count << " appearance fields round-tripped\n";
}

void TestSnowOverrideLifecycle(const std::filesystem::path& root)
{
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalFeatures = Feature::additional;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	Feature snow;
	snow.name = "Snow Cover";
	snow.shortName = "SnowCover";
	snow.settings = { { "enabled", true }, { "Enable", 1 }, { "Global", { { "UVScale", 2.0 }, { "MinAngle", .2 }, { "MaxAngle", .8 } } }, { "Regions", Json::array() } };
	const auto authored = snow.settings;
	Feature::additional = { &snow };
	Util::PathHelpers::testRoot = root / "SnowLifecycle";
	LookProfiles profiles;
	profiles.CaptureFactorySettings();
	profiles.Load(Json::object(), Json::object());
	std::string error;
	Require(profiles.Export("Snow", error), error);
	Require(profiles.Select("Snow", error), error);
	for (const bool clearAll : { false, true }) {
		const auto before = snow.settings;
		if (clearAll)
			snow.settings["Global"].clear();
		else
			snow.settings["Global"].erase("UVScale");
		if (!clearAll)
			profiles.RecordUserEdits("SnowCover", before, snow.settings);
		const auto edited = snow.settings;
		Json saved{ { snow.name, edited } };
		Require(profiles.PrepareSave(saved, error), error);
		Require(saved.at(snow.name).at("Global") == edited.at("Global"), "Personal snow settings retain partial and empty overrides");
		Save(Util::PathHelpers::testRoot / "SettingsUser.json", saved);
		snow.settings = authored;
		profiles.Load(Json::object(), saved);
		Require(profiles.GetLoadError().empty() && snow.settings == edited, "Removed snow overrides stay removed after save and reload");
		Require(profiles.Clear(error) && profiles.Select("Snow", error) && snow.settings == edited,
			"Reselecting a profile preserves removed snow overrides");
		const auto id = clearAll ? "EmptySnow" : "PartialSnow";
		const auto exports = root / "SnowExports";
		Require(profiles.ExportModlist(id, error, exports, true, false), error);
		Require(profiles.Restore(error, "Snow") && snow.settings == authored, "Restoring a snow profile recovers its authored overrides");
		Require(profiles.ImportModlist(Util::PathHelpers::testRoot / "SettingsUser.json", std::string(id) + "Saved", error, true, false), error);
		Require(snow.settings == edited, "Saved JSON imports preserve removed snow overrides");
		Require(profiles.Restore(error, "Snow"), error);
		Require(profiles.ImportModlist(exports / id, id, error, true, false), error);
		Require(snow.settings == edited, "Modlist export and import preserve removed snow overrides");
		profiles.Load(Json::object(), saved);
		Require(profiles.GetLoadError().empty() && snow.settings == edited, "Reload retains explicit snow ownership before external edits");
	}
	Require(profiles.Restore(error, "Snow") && snow.settings == authored, "Restore clears personal ownership of removed overrides");
	Json restored{ { snow.name, snow.settings } };
	Require(profiles.PrepareSave(restored, error), error);
	profiles.Load(Json::object(), restored);
	Require(profiles.GetLoadError().empty() && snow.settings == authored, "Restored snow overrides survive save and reload");
	Feature::additional = originalFeatures;
	Util::PathHelpers::testRoot = originalRoot;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
}

void TestDynamicVisualSettings(const std::filesystem::path& root)
{
	Json seasonal = SeasonalWeatherConfig::Serialize({});
	seasonal["SnowAssignments"] = Json::array({ { { "Region", "0x1~Test.esm" }, { "Weather", "0x2~Test.esm" }, { "Weight", 12.0 } } });
	seasonal["WeatherCategories"] = Json::array({ { { "Weather", "0x2~Test.esm" }, { "Category", 4 } } });
	seasonal["ExcludedRegions"] = Json::array({ "0x3~Test.esm" });
	const auto sample = [](auto&& self, const Json& schema) -> Json {
		const auto type = schema.at("type");
		if (type == "object") {
			Json result = Json::object();
			for (const auto& [key, child] : schema.at("properties").items()) result[key] = self(self, child);
			return result;
		}
		if (type == "array") {
			Json result = Json::array();
			for (size_t i = 0; i < schema.value("minItems", size_t{ 1 }); ++i) result.push_back(self(self, schema.at("items")));
			return result;
		}
		if (type == "boolean")
			return true;
		if (type == "string")
			return "snow/test.dds";
		const auto midpoint = (schema.at("minimum").get<double>() + schema.at("maximum").get<double>()) * .5;
		return type == "integer" ? Json(static_cast<int>(midpoint)) : Json(midpoint);
	};
	auto world = sample(sample, SnowConfig::Schemas().at("world"));
	world["MapMin"] = { -4096.0, -4096.0 };
	world["MapMax"] = { 4096.0, 4096.0 };
	world["MinAngle"] = .25;
	world["MaxAngle"] = .75;
	auto global = world;
	for (const auto& [key, value] : world.items())
		if (SnowConfig::IsRegional(key))
			global.erase(key);
	const Json snow{ { "Global", global }, { "Regions", Json::array({ { { "Worldspace", "TestWorld" }, { "Settings", world } } }) } };
	(void)SnowConfig::Overrides::Load(snow);
	const Json terrain = TerrainTessellationPolicy::Settings{};
	LookPack pack;
	pack.id = "DynamicVisuals";
	pack.baseline = { { "SeasonalWeather", SelectDomain("SeasonalWeather", seasonal, SettingsDomain::Appearance) }, { "SnowCover", snow },
		{ "WaterHorizon", { { "Enabled", true }, { "HazeDegrees", 1.5 } } },
		{ "TerrainTessellation", SelectDomain("TerrainTessellation", terrain, SettingsDomain::Appearance) } };
	const Json schemas{ { "SeasonalWeather", CompleteSettingsSchema("SeasonalWeather", SeasonalWeatherConfig::Serialize({})) },
		{ "SnowCover", CompleteSettingsSchema("SnowCover", Json::object()) }, { "WaterHorizon", { { "Enabled", false }, { "HazeDegrees", 0.0 } } }, { "TerrainTessellation", terrain } };
	std::string error;
	Require(WriteLookPack(root, pack, schemas, error), error.c_str());
	const auto imported = ReadLookPack(root, pack.id, schemas);
	Require(imported.IsCompatible() && imported.baseline == pack.baseline,
		(imported.CompatibilityDetails() + " Dynamic export difference: " + Json::diff(pack.baseline, imported.baseline).dump()).c_str());
	auto bad = seasonal;
	bad["SnowAssignments"][0]["Region"] = "../outside";
	Require(!ValidatePatch(bad, schemas.at("SeasonalWeather"), error, "/SeasonalWeather"), "Seasonal form references are validated");
	bad = snow.at("Regions");
	bad.push_back(bad[0]);
	Require(!ValidatePatch(bad, schemas.at("SnowCover").at("Regions"), error, "/SnowCover/Regions"), "Duplicate snow regions are rejected");
	bad = snow.at("Global");
	bad["UVScale"] = -1;
	Require(!ValidatePatch(bad, schemas.at("SnowCover").at("Global"), error, "/SnowCover/Global"), "Snow bounds are validated before import");
}
