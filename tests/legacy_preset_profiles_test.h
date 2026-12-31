#pragma once

#include "legacy_preset_fixtures.h"
#include "look_profile_persistence_test.h"

void TestLegacyPresetProfiles(const std::filesystem::path& root)
{
	auto* feature = Feature::GetFeatureList().front();
	const auto originalSettings = feature->settings;
	const auto originalFeatures = Feature::additional;
	const auto originalRoot = Util::PathHelpers::testRoot;
	const auto originalScenes = SceneSettingsManager::GetSingleton()->state;
	const auto originalUpscaling = globals::features::upscaling.settings;
	const auto originalCore = *globals::state;
	std::size_t fixtureIndex = 0;
	LegacyPresetFixtures::ForEach([&](const auto& path, const Json& source, const Json& fixture) {
		const auto id = fixture.at("presetId").get<std::string>();
		const auto fixtureRoot = root / ("legacy-" + std::to_string(fixtureIndex++));
		std::string error;
		auto converted = source;
		Require(PresetCompatibility::Evaluate(source, Plugin::VERSION_LABEL).ShouldApply(), id + " accepts its historical marker");
		const bool migrated = SettingsMigrations::PrepareUserSettingsLayer(converted, error);
		Require(migrated, id + ": " + error);
		Require(converted.at("Upscaling") == source.at("Upscaling") && converted.at("Disable at Boot") == source.at("Disable at Boot"),
			id + " migration preserves explicit hardware and startup choices");
		const auto& water = converted.at("Unified Water");
		const auto strengthKey = fixture.at("revision") == 34 ? "ShallowFallbackStrength" : "ShallowWaterStrength";
		Require(water.at("ShallowWaterStrength") == source.at("Unified Water").at(strengthKey) &&
					!water.contains("ShallowFallbackStrength") && !water.contains("DeepConnectionProbeReachUnits"),
			id + " preserves shallow-water strength in the current format");
		auto repeated = converted;
		Require(SettingsMigrations::PrepareUserSettingsLayer(repeated, error) && repeated == converted, id + " conversion is idempotent");

		Util::PathHelpers::testRoot = fixtureRoot / "FullSettings";
		feature->settings = converted.at("Skylighting");
		LookProfiles loaded;
		loaded.CaptureFactorySettings();
		loaded.Load(Json::object(), converted);
		Require(loaded.GetLoadError().empty(), id + ": " + loaded.GetLoadError());
		loaded.StageLegacySettings(source, converted);
		auto saved = source;
		Require(loaded.PrepareLegacySave(saved, error) && saved == converted, id + " keeps the effective saved legacy baseline");
		const bool prepared = PresetCompatibility::PrepareUserSave(saved, "CSX 3.21.2-VR", true, error);
		Require(prepared, id + ": " + error);
		const bool collected = loaded.PrepareSave(saved, error, feature);
		Require(collected, id + ": " + error);
		Require(saved.at("Upscaling") == source.at("Upscaling") && saved.at("Disable at Boot") == source.at("Disable at Boot") &&
					saved.at("Seasonal Weather") == converted.at("Seasonal Weather"),
			id + " first feature save preserves unrelated settings");
		for (const auto* section : { "Screen Space GI", "Screen Space Shadows", "Volumetric Shadows" })
			Require(saved.at(section) == converted.at(section), id + " first feature save preserves " + section);
		Require(saved.at("Preset Source") == source.at("Preset Compatibility") && !saved.contains("Preset Compatibility") &&
					saved.at("Presets").at("csxLookSchema") == 1,
			id + " adopts the current profile layout with source provenance");
		auto upgraded = saved;
		upgraded["Version"] = Plugin::VERSION_LABEL;
		Require(!PresetCompatibility::NeedsUserMigration(saved) && PresetCompatibility::Evaluate(saved, Plugin::VERSION_LABEL).ShouldApply() &&
					PresetCompatibility::PrepareUserSave(saved, Plugin::VERSION_LABEL, true, error) && saved == upgraded,
			id + " patch upgrades must preserve every setting and the original source marker");
		LookProfiles reloaded;
		reloaded.CaptureFactorySettings();
		reloaded.Load(Json::object(), saved);
		Require(reloaded.GetLoadError().empty(), id + " migrated profile reloads: " + reloaded.GetLoadError());

		Util::PathHelpers::testRoot = fixtureRoot / "VisualsImport";
		Feature waterFeature;
		waterFeature.name = "Unified Water";
		waterFeature.shortName = "UnifiedWater";
		waterFeature.settings = Json::object();
		Feature::additional = { &waterFeature };
		std::map<std::string, Feature> effects;
		for (const auto& [shortName, name] : { std::pair{ "ScreenSpaceGI", "Screen Space GI" },
				 std::pair{ "ScreenSpaceShadows", "Screen Space Shadows" }, std::pair{ "VolumetricShadows", "Volumetric Shadows" } }) {
			auto& effect = effects[shortName];
			effect.name = name;
			effect.shortName = shortName;
			effect.settings = converted.at(name);
			const auto* switchKey = effect.settings.contains("Enabled") ? "Enabled" : "Enable";
			const Json& savedSwitch = effect.settings.at(switchKey);
			effect.settings["enabled"] = !(savedSwitch.is_boolean() ? savedSwitch.get<bool>() : savedSwitch.get<int>() != 0);
			effect.settings.erase(switchKey);
			Feature::additional.push_back(&effect);
		}
		auto& gi = effects.at("ScreenSpaceGI");
		gi.settings.update({ { "AOPower", .65 }, { "NumSlices", 8 }, { "ResolutionMode", 0 }, { "EnableFoveated", false } });
		auto& shadows = effects.at("ScreenSpaceShadows");
		shadows.settings.update({ { "ShadowContrast", .75 }, { "SampleCount", 2 }, { "EnableFoveated", 0 }, { "EnableStereoSync", true } });
		std::map<std::string, Json> recipientEffects;
		for (const auto& [shortName, effect] : effects)
			recipientEffects[shortName] = effect.settings;
		feature->settings = Json::object();
		for (const auto& [owner, field] : serializedVisualFields) {
			if (owner == "Skylighting" && converted.at("Skylighting").contains(field))
				feature->settings[field] = converted.at("Skylighting").at(field);
			if (owner == "UnifiedWater" && water.contains(field))
				waterFeature.settings[field] = water.at(field);
		}
		feature->settings.update({ { "EnableSkylighting", true }, { "ProbeGridQuality", 9 },
			{ "MinDiffuseVisibility", .123 }, { "MinSpecularVisibility", .456 } });
		waterFeature.settings["ShallowWaterStrength"] = .123;
		waterFeature.settings["UseOptimisedMeshes"] = !water.at("UseOptimisedMeshes").get<bool>();
		const auto localWaterMeshes = waterFeature.settings.at("UseOptimisedMeshes");
		globals::features::upscaling.settings.renderScaleMode = 7;
		LookProfiles imported;
		imported.CaptureFactorySettings();
		imported.Load(Json::object(), Json::object());
		const bool accepted = imported.ImportModlist(path, id, error, true, false);
		Require(accepted, id + " Visuals import: " + error);
		Require(feature->settings.at("MinDiffuseVisibility") == source.at("Skylighting").at("MinDiffuseVisibility") &&
					feature->settings.at("MinSpecularVisibility") == source.at("Skylighting").at("MinSpecularVisibility"),
			id + " imports the authored appearance");
		Require(feature->settings.at("ProbeGridQuality") == 9 && globals::features::upscaling.settings.renderScaleMode == 7,
			id + " Visuals import preserves recipient hardware choices");
		Require(waterFeature.settings.at("ShallowWaterStrength") == water.at("ShallowWaterStrength") &&
					waterFeature.settings.at("UseOptimisedMeshes") == localWaterMeshes,
			id + " Visuals import migrates water appearance while retaining local mesh choices");
		std::map<std::string, Json> importedEffects;
		for (const auto& [shortName, effect] : effects) {
			Require(SelectDomain(shortName, effect.settings, SettingsDomain::Appearance) ==
							SelectDomain(shortName, converted.at(effect.name), SettingsDomain::Appearance) &&
						effect.IsPerformanceToggleEnabled() != recipientEffects.at(shortName).at("enabled").get<bool>(),
				id + " Visuals imports " + shortName + " appearance and its explicit feature switch");
			for (const auto& [key, value] : recipientEffects.at(shortName).items())
				if (!IsFeatureSwitchSetting(key) && Classify(shortName, "/" + key) != SettingsDomain::Appearance)
					Require(effect.settings.at(key) == value, id + " Visuals preserves local " + shortName + "/" + key);
			importedEffects[shortName] = effect.settings;
		}
		Json effectSave;
		for (auto* savedFeature : Feature::GetFeatureList())
			effectSave[savedFeature->GetName()] = savedFeature->settings;
		Require(imported.PrepareSave(effectSave, error), id + " saves imported effects: " + error);
		const auto beforeEffectSave = effectSave;
		gi.settings["AOPower"] = .45;
		shadows.settings["ShadowContrast"] = .5;
		effectSave[gi.name] = gi.settings;
		Require(imported.PrepareSave(effectSave, error, &gi) &&
					effectSave.at(shadows.name) == beforeEffectSave.at(shadows.name) &&
					effectSave["Presets"]["csxProfiles"][id]["edits"][gi.shortName]["AOPower"] == .45,
			id + " scoped SSGI save preserves unrelated unsaved shadow appearance");
		for (auto& [shortName, effect] : effects)
			effect.settings = importedEffects.at(shortName);
		const auto importedSkylighting = feature->settings;
		const auto importedWater = waterFeature.settings;
		const auto exports = fixtureRoot / "Exports";
		const bool exported = imported.ExportModlist("LegacyVisuals", error, exports, true, false);
		Require(exported, id + " Visuals export: " + error);
		feature->settings["MinDiffuseVisibility"] = .123;
		waterFeature.settings["ShallowWaterStrength"] = .123;
		gi.settings["AOPower"] = .123;
		shadows.settings["ShadowContrast"] = .5;
		Util::PathHelpers::testRoot = fixtureRoot / "Reimport";
		LookProfiles roundTrip;
		roundTrip.CaptureFactorySettings();
		roundTrip.Load(Json::object(), Json::object());
		const bool reimported = roundTrip.ImportModlist(exports / "LegacyVisuals", "Reimported", error, true, false);
		Require(reimported, id + " Visuals re-import: " + error);
		Require(feature->settings == importedSkylighting && waterFeature.settings == importedWater &&
					globals::features::upscaling.settings.renderScaleMode == 7,
			id + " legacy appearance survives current Visuals exchange without changing hardware choices");
		for (const auto& [shortName, effect] : effects)
			Require(effect.settings == importedEffects.at(shortName), id + " " + shortName + " survives current Visuals export and re-import");
		Require(ReadProfileDocument(path, true) == source, id + " loading and migration leave the fixture unchanged");
		Feature::additional = originalFeatures;
	});
	feature->settings = originalSettings;
	Util::PathHelpers::testRoot = originalRoot;
	SceneSettingsManager::GetSingleton()->state = originalScenes;
	globals::features::upscaling.settings = originalUpscaling;
	*globals::state = originalCore;
}
