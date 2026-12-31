#include "Menu/PerformanceProfiles.h"
#include "Presets/LookPack.h"
#include "Presets/LookProfileState.h"
#include "Presets/LookScenes.h"
#include "SettingsSerialization.h"
#include "look_scene_json_test.h"
#include <chrono>
#include <crtdbg.h>
#include <fstream>
#include <iostream>
#include <numeric>
#include <source_location>
#include <stdexcept>

// The pack tests exercise document contents and publication; atomic writes have separate tests.
bool SettingsSerialization::WriteFileAtomic(const std::filesystem::path& path, const nlohmann::json& value, std::string& error)
{
	std::ofstream output(path, std::ios::binary);
	output << value.dump(2);
	output.close();
	if (output.fail()) {
		error = "Test file write failed";
		return false;
	}
	return true;
}
using namespace Presets;
void Require(bool value, std::string message, const std::source_location location = std::source_location::current())
{
	if (!value)
		throw std::runtime_error(message + " at " + location.file_name() + ":" + std::to_string(location.line()));
}
void Save(const std::filesystem::path& path, const Json& value)
{
	std::filesystem::create_directories(path.parent_path());
	std::string error;
	Require(SettingsSerialization::WriteFileAtomic(path, value, error), "fixture write");
}

void CheckBaselineCompatibility(const std::filesystem::path& root)
{
	const Json foreign{ { "EnableLocalShadows", true }, { "LocalShadowFilterScale", 1.0 },
		{ "LocalShadowResolution", 0 }, { "LocalShadowSamples", 8 }, { "LocalShadowSlots", 16 } };
	const Json supported{ { "ParticleBrightness", 1.5 }, { "EnableContactShadows", true }, { "EnableParticleLights", false } };
	const Json schemas{ { "LightLimitFix", { { "ParticleBrightness", 1.0 }, { "EnableContactShadows", false },
											   { "EnableParticleLights", true }, { "Nested", Json::object() } } },
		{ "Skylighting", { { "MinDiffuseVisibility", 1.0 } } } };
	const auto load = [&](const char* id, const Json& values, const char* feature = "LightLimitFix", const char* layer = "Baseline") {
		Save(root / id / layer / (std::string(feature) + ".json"), values);
		return ReadLookPack(root, id, schemas);
	};

	auto mixed = foreign;
	mixed.update(supported);
	mixed["EnableParticleLights"] = false;
	mixed["_metadata"] = { { "label", "Shared lighting" } };
	auto pack = load("Shadow-compat", mixed);
	Require(pack.IsCompatible() && pack.baseline["LightLimitFix"] == supported,
		"Foreign shadow fields must not reject supported appearance or apply local settings");
	Require(pack.documents.at("Baseline/LightLimitFix.json") == mixed,
		"Compatibility filtering must preserve the original document");
	pack.id = "Shadow-compat-export";
	std::string error;
	Require(WriteLookPack(root, pack, schemas, error), "Compatible lighting baseline exports");
	const auto restored = ReadLookPack(root, pack.id, schemas);
	Require(restored.IsCompatible() && restored.baseline == pack.baseline,
		"Compatible lighting appearance must survive export and import");
	Require(ReadProfileDocument(root / "Shadow-compat" / "Baseline" / "LightLimitFix.json") == mixed,
		"Import and export must leave the source preset unchanged");

	auto ignoredOnly = load("Shadow-only", foreign);
	Require(!ignoredOnly.IsCompatible() && ignoredOnly.baseline.empty() && ignoredOnly.errors.size() == 1 &&
				ignoredOnly.errors.front().find("no supported Visuals settings") != std::string::npos,
		"A pack with no supported appearance must retain the empty-pack rejection");
	const Json otherAppearance{ { "MinDiffuseVisibility", .8 } };
	Save(root / "Shadow-only" / "Baseline" / "Skylighting.json", otherAppearance);
	ignoredOnly = ReadLookPack(root, "Shadow-only", schemas);
	Require(ignoredOnly.IsCompatible() && ignoredOnly.baseline == Json{ { "Skylighting", otherAppearance } },
		"An ignored-only lighting document must not add an override to a supported pack");
	ignoredOnly.id = "Shadow-only-export";
	Require(WriteLookPack(root, ignoredOnly, schemas, error), "Ignored-only baseline exports");
	const auto ignoredRoundTrip = ReadLookPack(root, ignoredOnly.id, schemas);
	Require(ignoredRoundTrip.IsCompatible() && ignoredRoundTrip.baseline == ignoredOnly.baseline &&
				ReadProfileDocument(root / ignoredOnly.id / "Baseline" / "LightLimitFix.json") == foreign,
		"Ignored-only documents must stay preserved and inactive after export");

	auto typo = mixed;
	typo["LocalShadowSlot"] = 16;
	Require(load("Shadow-typo", typo).IsCompatible(), "Unknown baseline spellings must not reject valid siblings");
	auto malformed = mixed;
	malformed["ParticleBrightness"] = "invalid";
	const auto malformedPack = load("Shadow-malformed", malformed);
	Require(malformedPack.IsCompatible() && !malformedPack.baseline["LightLimitFix"].contains("ParticleBrightness"),
		"Wrongly typed values must be ignored without rejecting valid siblings");
	Require(!load("Shadow-other-feature", foreign, "Skylighting").IsCompatible(),
		"A document with no supported appearance must not create an override");
	Require(!load("Shadow-scene", foreign, "LightLimitFix", "InteriorOnly").IsCompatible(),
		"The baseline compatibility exception must not apply to scene rules");
	Require(!load("Shadow-nested", { { "Nested", foreign } }).IsCompatible(),
		"Pruning all nested fields must not leave an empty override");

	auto futureSchemas = schemas;
	futureSchemas["LightLimitFix"].update(foreign);
	Require(ReadLookPack(root, "Shadow-compat", futureSchemas).IsCompatible(),
		"Recognized shadow settings must remain valid");
	for (const auto& [key, value] : foreign.items()) {
		auto invalid = mixed;
		invalid[key] = "invalid";
		Save(root / "Shadow-future" / "Baseline" / "LightLimitFix.json", invalid);
		const auto future = ReadLookPack(root, "Shadow-future", futureSchemas);
		Require(future.IsCompatible() && future.ignoredBaselineSettings.at("Baseline/LightLimitFix.json").at(key) == "invalid",
			"A recognized field with an invalid type must be retained for recovery but not applied");
	}
}

void CheckPartialBaselines(const std::filesystem::path& root)
{
	Save(root / "Switch-only" / "Switch-only.json", { { "csx", { { "featureSwitches", { { "Skylighting", true } } } } } });
	Require(ReadLookPack(root, "Switch-only", { { "Skylighting", { { "EnableSkylighting", false } } } }).IsCompatible(),
		"a visual profile containing only an explicit feature switch must be importable");
	Require(Classify("LightLimitFix", "/EnableParticleLights") == SettingsDomain::Appearance &&
				Classify("LightLimitFix", "/UseParticleLights087LegacyMode") == SettingsDomain::Appearance &&
				Classify("LightLimitFix", "/JsonPlacedLightsInteriorsOnly") == SettingsDomain::Appearance &&
				Classify("LightLimitFix", "/JsonPlacedLightsPortalStrictOnly") == SettingsDomain::Appearance &&
				Classify("LODBlending", "/EnableWaterReflectionStrength") == SettingsDomain::Appearance,
		"visual effect switches must accompany the appearance they enable");
	Json schema = Json::object();
	schema["AdaptiveBrightness"] = {
		{ "enabled", true },
		{ "imageSpaceTint", { { "enabled", false }, { "amount", 0.0 }, { "color", { 1.0, 1.0, 1.0 } } } },
		{ "locationOverrides", Json::array({ Json{ { "key", "" }, { "profile", { { "brightness", 1.0 } } } } }) }
	};
	schema["ImageBasedLighting"] = { { "SkyIBLScale", 1.0 }, { "VRDiffuseSupersampling", false } };
	const Json original{ { "enabled", "wrong type" }, { "ForeignSetting", { { "keep", "raw" } } },
		{ "imageSpaceTint", { { "enabled", true }, { "amount", 1 }, { "ForeignTint", 7 }, { "color", { 0.1, "bad", 0.3 } } } } };
	Save(root / "Partial" / "Baseline" / "AdaptiveBrightness.json", original);
	Save(root / "Partial" / "Baseline" / "ImageBasedLighting.json", { { "SkyIBLScale", 1.5 }, { "VRDiffuseSupersampling", true } });
	auto pack = ReadLookPack(root, "Partial", schema);
	const Json appearance{ { "imageSpaceTint", { { "enabled", true }, { "amount", 1.0 } } } };
	Require(pack.IsCompatible() && pack.baseline.at("AdaptiveBrightness") == appearance,
		"Nested valid siblings survive while incompatible arrays are removed atomically");
	Require(pack.baseline.at("ImageBasedLighting") == Json{ { "SkyIBLScale", 1.5 } },
		"Partial baseline loading retains local performance-setting ownership");
	Require(pack.notices.size() == 5 && pack.documents.at("Baseline/AdaptiveBrightness.json") == original,
		"Each ignored field and retained local preference is reported without modifying the original");
	Require(pack.ignoredBaselineSettings.at("Baseline/AdaptiveBrightness.json").at("imageSpaceTint").at("color") == original["imageSpaceTint"]["color"],
		"Invalid arrays retain every element and index for recovery");
	pack.id = "Partial-export";
	std::string error;
	Require(WriteLookPack(root, pack, schema, error), "Partially compatible baselines export");
	const auto exported = ReadLookPack(root, pack.id, schema);
	Require(exported.IsCompatible() && exported.baseline == pack.baseline &&
				exported.documents.at("Baseline/AdaptiveBrightness.json") == original,
		"Partial application and ignored fields survive export and import");
	Require(ReadProfileDocument(root / "Partial" / "Baseline" / "AdaptiveBrightness.json") == original,
		"Export never rewrites the source");
	pack.baseline["AdaptiveBrightness"]["imageSpaceTint"]["enabled"] = false;
	pack.baseline["AdaptiveBrightness"]["imageSpaceTint"]["color"] = { 0.5, 0.6, 0.7 };
	pack.id = "Partial-repaired";
	Require(WriteLookPack(root, pack, schema, error), "Repaired appearance exports");
	const auto repaired = ReadLookPack(root, pack.id, schema);
	Require(repaired.IsCompatible() && repaired.baseline == pack.baseline &&
				repaired.documents.at("Baseline/AdaptiveBrightness.json").at("ForeignSetting") == original.at("ForeignSetting"),
		"Valid current appearance replaces invalid source values while foreign data stays preserved");
	auto invalidExport = pack;
	invalidExport.id = "Partial-invalid-export";
	invalidExport.baseline["AdaptiveBrightness"]["enabled"] = "bad";
	Require(!WriteLookPack(root, invalidExport, schema, error),
		"Partial import compatibility must not hide an invalid current appearance during export");
	for (const Json invalid : { Json(true), Json("bad"), Json(nullptr), Json(1e12) }) {
		Save(root / "Partial-invalid" / "Baseline" / "AdaptiveBrightness.json", { { "imageSpaceTint", { { "enabled", true }, { "amount", invalid } } } });
		const auto result = ReadLookPack(root, "Partial-invalid", schema);
		Require(result.IsCompatible() && result.baseline.at("AdaptiveBrightness") == Json{ { "imageSpaceTint", { { "enabled", true } } } } && !result.notices.empty(),
			"Type, null and numeric bounds remain enforced without discarding valid settings");
	}
	for (const auto* layer : { "InteriorOnly", "TimeOfDay/Night", "Weather/0x2~Test.esm", "Locations/0x1~Test.esm" }) {
		Save(root / "Partial-scene" / layer / "AdaptiveBrightness.json", original);
		Require(!ReadLookPack(root, "Partial-scene", schema).IsCompatible(), "Scene layers retain strict validation");
		std::filesystem::remove(root / "Partial-scene" / layer / "AdaptiveBrightness.json");
	}
	Save(root / "Partial-duplicate" / "Baseline" / "AdaptiveBrightness.json", { { "imageSpaceTint", { { "enabled", true } } },
																				  { "locationOverrides", Json::array({ Json{ { "key", "duplicate" } }, Json{ { "key", "duplicate" } } }) } });
	const auto duplicate = ReadLookPack(root, "Partial-duplicate", schema);
	Require(duplicate.IsCompatible() && duplicate.baseline.at("AdaptiveBrightness") == Json{ { "imageSpaceTint", { { "enabled", true } } } },
		"Invalid location identities reject the whole array without applying a partial list");
	Save(root / "Partial-conflict" / "Baseline" / "a_AdaptiveBrightness.json", { { "imageSpaceTint", { { "enabled", true } } }, { "Foreign", 1 } });
	Save(root / "Partial-conflict" / "Baseline" / "b_AdaptiveBrightness.json", { { "Foreign", 2 } });
	auto conflict = ReadLookPack(root, "Partial-conflict", schema);
	Require(conflict.IsCompatible(), "Conflicting ignored fields do not affect accepted appearance");
	conflict.id = "Partial-conflict-export";
	Require(!WriteLookPack(root, conflict, schema, error) && error.find("Conflicting ignored baseline settings") != std::string::npos,
		"Export reports conflicting ignored source data instead of silently losing it");
}
#include "legacy_preset_profiles_test.h"
#include "look_profile_persistence_test.h"
#include "modlist_profiles_test.h"
#include "preset_restore_test.h"
#include "visuals_export_test.h"

void CheckVRProfileImport(const std::filesystem::path& root)
{
	const Json schema{ { "ScreenSpaceGI", { { "AOPower", 1.0 } } } };
	const Json appearance{ { "AOPower", 1.25 } };
	const Json saved{ { "AOPower", 1.25 }, { "EnableVanillaSSAO", false } };
	const Json preferences{
		{ "Performance Overlay", { { "ShowPreFGFrameTimeGraph", true } } },
		{ "Menu", { { "SelectedThemePreset", "" }, { "Theme", { { "ShowFooter", true } } } } }
	};
	auto previous = preferences;
	previous["Menu"]["Theme"]["BackgroundBlurEnabled"] = false;
	previous["Performance Overlay"]["ShowPostFGFrameTimeGraph"] = true;
	const auto descriptor = root / "VRModlist" / ModlistSettings::FileName;
	Save(descriptor, { { "format", "CSX.ModlistSettings" }, { "version", 1 }, { "interface", previous } });
	Require(ModlistSettings::Read(descriptor, preferences).at("interface") == preferences &&
				ModlistSettings::HasOnlyPreferences(previous),
		"Existing VR modlists retain supported preferences and automatic tuning eligibility");
	Save(root / "VRSettings" / "VRSettings.json", { { "csx", { { "interface", previous }, { "sceneOverrides", { { "ScreenSpaceGI", saved } } } } } });
	Save(root / "VRSettings" / "Baseline" / "ScreenSpaceGI.json", saved);
	Save(root / "VRSettings" / "InteriorOnly" / "ScreenSpaceGI.json", saved);
	const auto pack = ReadLookPack(root, "VRSettings", schema, preferences);
	Require(pack.IsCompatible() && pack.interfaceSettings == preferences && pack.sceneOverrides.at("ScreenSpaceGI") == appearance &&
				pack.baseline.at("ScreenSpaceGI") == appearance && pack.interior.at("ScreenSpaceGI") == appearance,
		"Earlier VR exports keep appearance, scene and interface settings");
	Require(ResolveInterface(Json::object(), previous, Json::object(), preferences) == preferences,
		"Saved interface edits retain supported preferences");
	Require(AvailableEdits(Json{ { "manualEdits", { { "ScreenSpaceGI", saved } } } }, schema).at("ScreenSpaceGI") == appearance,
		"Saved VR profile edits retain the active settings");
	const auto active = Json{ { "feature", "ScreenSpaceGI" }, { "setting", "AOPower" }, { "value", 1.25 }, { "paused", false } };
	const auto retired = Json{ { "feature", "ScreenSpaceGI" }, { "setting", "EnableVanillaSSAO" }, { "value", false }, { "paused", false } };
	Require(SupportedInteriorEdits(Json::array({ active, retired })) == Json::array({ active }),
		"Retired entries do not invalidate active interior edits");
	std::string error;
	auto exported = pack;
	exported.id = "UpdatedVR";
	Require(WriteLookPack(root, exported, schema, error, preferences), error);
	Require(ReadProfileDocument(root / "UpdatedVR" / "UpdatedVR.json").at("csx").at("interface") == preferences &&
				ReadProfileDocument(root / "UpdatedVR" / "Baseline" / "ScreenSpaceGI.json") == appearance &&
				!ReadProfileDocument(root / "UpdatedVR" / "InteriorOnly" / "ScreenSpaceGI.json").contains("EnableVanillaSSAO"),
		"Re-export writes only supported VR controls");
	previous["Menu"]["Theme"]["BackgroundBlurEnabled"] = true;
	Require(ResolveInterface(Json::object(), Json::object(), previous, preferences) == preferences,
		"Root settings retain supported theme fields after migration");
	const Json preset{ { "Menu", { { "SelectedThemePreset", "Default" } } } };
	auto legacyPreset = preset;
	legacyPreset["Menu"]["Theme"]["BackgroundBlurEnabled"] = true;
	Require(ModlistSettings::PortableInterface(ModlistSettings::ReadInterface(legacyPreset, preferences)) == preset,
		"A retired flag alone must not replace the selected preset with a custom theme");
	for (const auto& invalid : { Json{ { "BackgroundBlurEnabled", 1 } }, Json{ { "UnknownThemeKey", false } } }) {
		auto malformed = preferences;
		malformed["Menu"]["Theme"] = invalid;
		Require(!ModlistSettings::ValidateInterface(malformed, preferences, error) &&
					error.ends_with("/Menu/Theme/" + invalid.begin().key()),
			"Theme errors identify the unsupported field");
		Save(root / "VRSettings" / "VRSettings.json", { { "csx", { { "interface", malformed } } } });
		Require(!ReadLookPack(root, "VRSettings", schema, preferences).IsCompatible(),
			"Malformed or unknown theme fields are still rejected");
	}
	for (const auto& section : { Json::object(), Json::array(), Json(true), Json{ { "UnownedKey", 42 } } }) {
		const Json invalid{ { "Menu", section } };
		Require(!ModlistSettings::ValidateInterface(invalid, invalid, error),
			"Only nonempty, owned interface sections are valid even if the schema contains the field");
	}
	previous["Performance Overlay"]["ShowPostFGFrameTimeGraph"] = 1;
	Save(root / "VRSettings" / "VRSettings.json", { { "csx", { { "interface", previous } } } });
	Require(!ReadLookPack(root, "VRSettings", schema, preferences).IsCompatible(),
		"Malformed interface preferences are still rejected");
}

void CheckBootSettingsRecovery()
{
	const Json settings{ { "Menu", { { "ToggleKey", 35 } } }, { "Presets", { { "csxLookSchema", 1 } } } };
	std::string error;
	for (const auto& invalid : { Json(nullptr), Json(false), Json(1), Json("invalid"), Json::array({ "Upscaling" }) }) {
		auto layer = settings;
		layer["Disable at Boot"] = invalid;
		Require(SettingsMigrations::PrepareUserSettingsLayer(layer, error) && layer.at("Disable at Boot") == Json::object(),
			"Malformed boot switches should become an empty user overlay");
		Json inherited{ { "Disable at Boot", { { "Upscaling", true } } } };
		Overlay(inherited, layer);
		Require(inherited.at("Disable at Boot").at("Upscaling") == true && inherited.at("Menu") == settings.at("Menu"),
			"Managed profiles retain inherited boot switches and user shortcuts");
	}
	auto missing = settings;
	Require(SettingsMigrations::PrepareUserSettingsLayer(missing, error) && missing == settings,
		"Absent boot settings should stay absent");
}

void CheckWetternessMigration()
{
	Feature wet;
	wet.name = wet.shortName = "Wetterness";
	const auto previousFeatures = Feature::additional;
	Feature::additional = { &wet };
	const Json retired{ { "EnableWetnessEffects", true }, { "WetnessFadeRange", 15000.0 } };
	Json source{ { "Wetness Effects", retired }, { "Disable at Boot", { { "WetnessEffects", true } } } };
	std::string error;
	Require(SettingsMigrations::PrepareUserSettingsLayer(source, error) && !source.contains("Wetterness") &&
				ReadVisualSwitches(source, Json::object()).empty(),
		"Retired settings must not control Wetterness");
	source["Wetterness"] = { { "EnableWetnessEffects", false }, { "WetnessFadeRange", 5500.0 }, { "MaxRainWetness", .75 } };
	auto converted = source;
	Require(SettingsMigrations::PrepareUserSettingsLayer(converted, error) &&
				ReadVisualSwitches(converted, Json::object()) == Json{ { "Wetterness", false } } &&
				SelectDomain("Wetterness", converted["Wetterness"], SettingsDomain::Appearance) == Json{ { "MaxRainWetness", .75 } },
		"Visuals import keeps the old Wetterness switch separate from appearance and quality");
	PerformanceProfiles::UserProfile profile;
	profile.settings = source;
	Require(profile.Load(profile.Save()) && profile.settings == converted &&
				SelectDomain("Wetterness", profile.settings["Wetterness"], SettingsDomain::Performance) ==
					Json{ { "EnableWetterness", 0u }, { "WetternessFadeRange", 5500.0 } },
		"MyPerformance imports older Wetterness quality choices without changing retired sections");
	source["Wetterness"].update({ { "EnableWetterness", 1u }, { "WetternessFadeRange", 9000.0 } });
	Require(SettingsMigrations::PrepareUserSettingsLayer(source, error) &&
				source["Wetterness"] == Json{ { "EnableWetterness", 1u }, { "WetternessFadeRange", 9000.0 }, { "MaxRainWetness", .75 } },
		"Canonical Wetterness settings win over aliases within the same layer");
	Json malformed{ { "EnableWetnessEffects", "false" }, { "WetnessFadeRange", 1e100 }, { "MaxRainWetness", .75 } };
	SettingsMigrations::MigrateWetternessSettings(malformed);
	Require(malformed == Json{ { "MaxRainWetness", .75 } }, "Malformed aliases must not replace inherited settings");
	Feature::additional = previousFeatures;
}

void CheckWaterMigration(const std::filesystem::path& root)
{
	const Json schemas{ { "UnifiedWater", { { "ShallowWaterStrength", 1.0 }, { "WaterTintStrength", 0.0 } } } };
	const Json legacy{ { "ShallowFallbackStrength", .35 }, { "DeepConnectionProbeReachUnits", 768.0 } };
	Save(root / "WaterMigration" / "Baseline" / "UnifiedWater.json", legacy);
	Save(root / "WaterMigration" / "TimeOfDay" / "Day" / "UnifiedWater.json", legacy);
	const auto pack = ReadLookPack(root, "WaterMigration", schemas);
	Require(pack.IsCompatible() && pack.baseline.at("UnifiedWater").at("ShallowWaterStrength") == .35 &&
				pack.scenes.at("TimeOfDay/Day").at("UnifiedWater").at("ShallowWaterStrength") == .35,
		"Legacy water strength survives baseline and scene schema validation");
	const auto personal = AvailableEdits(Json{ { "edits", { { "UnifiedWater", legacy } } } }, schemas);
	Require(personal.at("UnifiedWater") == Json{ { "ShallowWaterStrength", .35 } },
		"Legacy personal water edits retain their value and retire unused probes");
}

void CheckWaterPagePersistence()
{
	Feature visuals, water;
	visuals.name = "Visuals";
	visuals.shortName = "AdaptiveBrightness";
	visuals.settings = { { "enabled", true }, { "globalProfile", Json::object() }, { "locationOverrides", Json::array() } };
	water.name = "Unified Water";
	water.shortName = "UnifiedWater";
	water.settings = { { "UseOptimisedMeshes", true }, { "SurfaceVisibilityModelVersion", 12 },
		{ "ShallowWaterStrength", 1.0 }, { "ShallowSurfaceDepthRangeUnits", 256.0 }, { "WaterTintStrength", 0.0 } };
	const auto factory = water.settings;
	auto* other = Feature::GetFeatureList().front();
	const auto otherSaved = other->settings;
	Feature::additional = { &visuals, &water };
	for (const bool managed : { false, true }) {
		water.settings = factory;
		other->settings = otherSaved;
		Json source{ { "Visuals", visuals.settings }, { "Unified Water", factory }, { "Skylighting", otherSaved } };
		if (managed)
			source["Presets"] = { { "csxLookSchema", 1 }, { "baselinePackIds", Json::array() }, { "activePackId", "" } };
		LookProfiles profiles;
		profiles.CaptureFactorySettings();
		profiles.Load(Json::object(), source);
		Require(profiles.GetLoadError().empty(), "Water page fixture loads");
		if (!managed)
			profiles.StageLegacySettings(source, source);
		water.settings["UseOptimisedMeshes"] = false;
		water.settings["ShallowSurfaceDepthRangeUnits"] = 512.0;
		water.settings["ShallowWaterStrength"] = .35;
		profiles.RecordUserEdits("UnifiedWater", factory, water.settings);
		other->settings["MinDiffuseVisibility"] = .81;
		auto saved = source;
		std::string error;
		Require(profiles.PrepareLegacySave(saved, error), "Water scoped save prepares legacy migration");
		FeatureSettingsScope::Copy(saved, Json{ { "Visuals", visuals.settings }, { "Unified Water", water.settings } }, "Visuals");
		Require(profiles.PrepareSave(saved, error, &visuals), "Visuals saves water appearance and profile ownership");
		Require(saved["Unified Water"]["UseOptimisedMeshes"] == true &&
					saved["Presets"]["csxProfiles"][""]["manualEdits"]["UnifiedWater"]["ShallowSurfaceDepthRangeUnits"] == 512.0,
			"Visuals saves water metadata without saving pending mesh or other feature changes");
		water.settings = factory;
		other->settings = otherSaved;
		LookProfiles restored;
		restored.CaptureFactorySettings();
		restored.Load(Json::object(), Json::parse(saved.dump()));
		Require(restored.GetLoadError().empty() && water.settings["ShallowWaterStrength"] == .35 &&
					water.settings["ShallowSurfaceDepthRangeUnits"] == 512.0 && water.settings["UseOptimisedMeshes"] == true && other->settings == otherSaved,
			"Old and managed profiles round-trip hosted water settings under their original names");
		const auto appearanceBefore = water.settings;
		water.settings["UseOptimisedMeshes"] = false;
		water.settings["ShallowWaterStrength"] = .9;
		restored.RecordUserEdits("UnifiedWater", appearanceBefore, water.settings);
		auto meshSave = saved;
		FeatureSettingsScope::Copy(meshSave, Json{ { "Unified Water", water.settings } }, "Unified Water");
		Require(restored.PrepareSave(meshSave, error, &water) && meshSave["Presets"] == saved["Presets"] &&
					meshSave["Unified Water"]["ShallowWaterStrength"] == .35 && meshSave["Unified Water"]["UseOptimisedMeshes"] == false,
			"Mesh-only saves retain the saved appearance and profile metadata");
		saved["Unified Water"].erase("ShallowWaterStrength");
		auto& personal = saved["Presets"]["csxProfiles"][""];
		personal["edits"]["UnifiedWater"] = { { "ShallowFallbackStrength", .25 } };
		personal["manualEdits"]["UnifiedWater"].erase("ShallowWaterStrength");
		restored.Load(Json::object(), saved);
		Require(restored.GetLoadError().empty() && water.settings["ShallowWaterStrength"] == .25 &&
					water.settings["ShallowSurfaceDepthRangeUnits"] == 512.0,
			"Legacy water aliases migrate alongside the new saved depth range");
	}
	other->settings = otherSaved;
	Feature::additional.clear();
}

int main()
try {
	_CrtSetReportMode(_CRT_ASSERT, _CRTDBG_MODE_FILE);
	_CrtSetReportFile(_CRT_ASSERT, _CRTDBG_FILE_STDERR);
	_set_abort_behavior(0, _WRITE_ABORT_MSG | _CALL_REPORTFAULT);
	const auto root = std::filesystem::current_path() / ("csx-look-test-" + std::to_string(std::chrono::steady_clock::now().time_since_epoch().count()));
	struct Cleanup
	{
		std::filesystem::path path;
		~Cleanup()
		{
			std::error_code error;
			std::filesystem::remove_all(path, error);
		}
	} cleanup{ root };
	std::filesystem::create_directories(root);
	CheckBaselineCompatibility(root);
	CheckBootSettingsRecovery();
	CheckWetternessMigration();
	CheckWaterMigration(root);
	CheckVRProfileImport(root);
	CheckPartialBaselines(root);
	{
		Upscaling::Settings settings;
		const auto original = CaptureUpscalingAppearance(settings);
		auto appearance = original;
		appearance["sharpnessDLSS"] = 2.0;
		appearance["motionSharpnessThreshold"] = 128.0;
		appearance["dlssSharpener"] = 2;
		ApplyUpscalingAppearance(settings, appearance, Upscaling::kDLSSSharpenerModeMaxIndex);
		Require(settings.sharpnessDLSS == 1.0f && settings.motionSharpnessThreshold == 64.0f && settings.dlssSharpener == 2 && settings.renderScaleMode == 7,
			"upscaling visual profiles clamp sharpening without loading render-scale settings");
		auto invalid = CaptureUpscalingAppearance(settings);
		invalid["motionAdaptiveRCAS"] = "invalid";
		try {
			ApplyUpscalingAppearance(settings, invalid, Upscaling::kDLSSSharpenerModeMaxIndex);
			Require(false, "invalid sharpening settings must be rejected");
		} catch (const std::exception&) {
			Require(settings.sharpnessDLSS == 1.0f && settings.motionSharpnessThreshold == 64.0f,
				"invalid sharpening settings must not partially apply");
		}
	}
	for (const auto* field : { "RaindropGridSize", "RaindropInterval", "RippleLifetime" }) {
		const std::string path = std::string("/Wetterness/") + field;
		std::string error;
		Require(!ValidatePatch(0.0, 1.0, error, path) && !ValidatePatch(-1.0, 1.0, error, path) &&
					ValidatePatch(0.5, 1.0, error, path),
			"Wetterness timing and grid divisors must be positive");
	}
	Require(Classify("Wetterness", "/WetternessFadeRange") == SettingsDomain::Performance,
		"Wetterness's serialized fade distance belongs to performance settings");
	{
		const Json water = { { "UseOptimisedMeshes", true }, { "WaterTintStrength", .5 }, { "ShoreDepthBlendRangeUnits", 10.0 } };
		const auto appearance = SelectDomain("UnifiedWater", water, SettingsDomain::Appearance);
		Require(appearance.contains("WaterTintStrength") && appearance.contains("ShoreDepthBlendRangeUnits") && !appearance.contains("UseOptimisedMeshes"),
			"water appearance is shared while mesh optimization stays local");
		const Json grass = { { "EnableGrassCollision", true }, { "CollisionStrength", .6 }, { "MaximumBend", 45.0 } };
		const auto bending = SelectDomain("GrassCollision", grass, SettingsDomain::Appearance);
		Require(bending.contains("CollisionStrength") && bending.contains("MaximumBend") && !bending.contains("EnableGrassCollision") && HasVisualFeatureSwitch("GrassCollision"),
			"grass bending exports appearance and its switch separately");
	}
	{
		const Json settings = { { "schemaVersion", 1 }, { "rendering", { { "backend", "local" }, { "neuralRenderingIntensity", .4 }, { "neuralRenderingCentralAreaPercent", 50 }, { "neuralRenderingCentralFeatherPixels", 64 } } },
			{ "colour", { { "strength", .5 } } } };
		const auto appearance = SelectDomain("NeuralRendering", settings, SettingsDomain::Appearance);
		Require(appearance == Json{ { "colour", { { "strength", .5 } } }, { "rendering", { { "neuralRenderingIntensity", .4 },
																							 { "neuralRenderingCentralAreaPercent", 50 }, { "neuralRenderingCentralFeatherPixels", 64 } } } },
			"neural appearance includes central coverage without local rendering configuration");
		LookPack pack;
		pack.id = "NR-central-coverage";
		pack.baseline["NeuralRendering"] = appearance;
		const Json schemas{ { "NeuralRendering", settings } };
		std::string error;
		Require(WriteLookPack(root, pack, schemas, error), error.c_str());
		const auto imported = ReadLookPack(root, pack.id, schemas);
		Require(imported.IsCompatible() && imported.baseline == pack.baseline,
			"50 percent central coverage and 64 pixel feather survive preset export and import");
		auto recipient = settings;
		recipient["rendering"]["neuralRenderingIntensity"] = .7;
		recipient["rendering"]["neuralRenderingCentralAreaPercent"] = 75;
		recipient["rendering"]["neuralRenderingCentralFeatherPixels"] = 0;
		recipient["colour"]["strength"] = .8;
		const auto changed = ReplaceAppearance("NeuralRendering", recipient, imported.baseline.at("NeuralRendering"));
		Require(changed == settings, "neural coverage import preserves the rendering route and schema");
		Save(root / pack.id / "InteriorOnly/NeuralRendering.json", appearance);
		const auto withScene = ReadLookPack(root, pack.id, schemas);
		Require(withScene.IsCompatible() && !withScene.interior.contains("NeuralRendering") && !withScene.notices.empty(),
			"NR scene settings are skipped without blocking the supported baseline");
	}
	{
		const Json settings{ { "imageSpaceTint", { { "enabled", true }, { "amount", 0.5 }, { "color", { 0.5, 0.6, 0.4 } } } } };
		const Json tintSchemas{ { "AdaptiveBrightness", settings } };
		LookPack tintPack;
		tintPack.id = "Tint-look";
		tintPack.baseline["AdaptiveBrightness"] = SelectDomain("AdaptiveBrightness", settings, SettingsDomain::Appearance);
		Require(tintPack.baseline["AdaptiveBrightness"] == settings, "Image-space tint belongs to appearance profiles");
		std::string error;
		Require(WriteLookPack(root, tintPack, tintSchemas, error), "Image-space tint profile exports");
		const auto restored = ReadLookPack(root, tintPack.id, tintSchemas);
		Require(restored.IsCompatible() && restored.baseline["AdaptiveBrightness"] == settings, "Image-space tint survives profile export and import");
	}
	{
		const Json settings{ { "EnableSkin", false }, { "EnableSkinDetail", true }, { "UseSSS", true },
			{ "F0", .0278f }, { "BaseColorMultiplier", 1.f }, { "SSSAmount", .8f }, { "WetResponse", .7f },
			{ "WetParams", { 512.f, .7f, 10.f, 4.f } }, { "FutureField", 9 } };
		const auto appearance = SelectDomain("Skin", settings, SettingsDomain::Appearance);
		Require(HasProfileSettings("Skin") && appearance.size() == 7 && !appearance.contains("EnableSkin") && !appearance.contains("FutureField"),
			"Advanced Skin packs share reviewed appearance and retain master/local settings");
		const auto changed = ReplaceAppearance("Skin", settings, Json{ { "F0", .05f }, { "WetParams", { 128.f, .8f, 8.f, 2.f } } });
		Require(changed["EnableSkin"] == false && changed["FutureField"] == 9 && changed["F0"] == .05f, "Skin appearance changes preserve the performance switch and local fields");
		const Json skinSchemas{ { "Skin", settings } };
		LookPack skinPack;
		skinPack.id = "Skin-look";
		skinPack.baseline["Skin"] = appearance;
		skinPack.featureSwitches["Skin"] = true;
		std::string error;
		Require(WriteLookPack(root, skinPack, skinSchemas, error), "Advanced Skin pack exports");
		const auto restored = ReadLookPack(root, skinPack.id, skinSchemas);
		Require(restored.IsCompatible() && restored.baseline["Skin"] == appearance && restored.featureSwitches["Skin"] == true,
			"Advanced Skin pack round trip preserves appearance and enabled state");
		Save(root / "Bad-switch" / "preset.json", { { "csx", { { "featureSwitches", { { "Skin", "yes" } } } } } });
		Require(!ReadLookPack(root, "Bad-switch", skinSchemas).IsCompatible(), "invalid feature switches reject the profile");
	}
	const Json schemas = { { "Advanced", { { "Refraction Scale", 1.f } } }, { "Skylighting", { { "EnableSkylighting", true }, { "ProbeGridQuality", 2 }, { "MinDiffuseVisibility", .3f }, { "MinSpecularVisibility", .4f } } } };
	Save(root / "Example" / "preset.json", { { "name", "Example" }, { "type", "CS" }, { "description", "Shared profile" } });
	Save(root / "Example" / "Baseline" / "Skylighting.json", { { "EnableSkylighting", false }, { "ProbeGridQuality", 0 }, { "MinDiffuseVisibility", .7f } });
	Save(root / "Example" / "TimeOfDay" / "Night" / "Night-values.json", { { "_feature", "Skylighting" }, { "MinDiffuseVisibility", .1f }, { "_metadata", { { "enabled", true }, { "label", "Night" } } } });
	Save(root / "Example" / "Locations" / "0x1~Test.esm" / "Example_Skylighting.json", { { "feature", "Skylighting" }, { "MinDiffuseVisibility", .8f }, { "_metadata", { { "timeOfDayEnabled", false } } } });
	Save(root / "Example" / "Weather" / "0x2~Test.esm" / "Example_Skylighting.json", { { "feature", "Skylighting" }, { "MinDiffuseVisibility", .6f }, { "_metadata", { { "label", "Rain" }, { "authorNotes", { { "future", "preserve me" } } } } } });
	Save(root / "Example" / "InteriorOnly" / "Disabled_Skylighting.json", { { "feature", "Skylighting" }, { "MinSpecularVisibility", .9f }, { "_metadata", { { "enabled", false } } } });
	std::ofstream(root / "Example" / "notes.txt") << "asset bytes";
	const std::string bitmapBytes("BM\0\xff\x7f", 5);
	std::ofstream(root / "Example" / "look.BMP", std::ios::binary).write(bitmapBytes.data(), bitmapBytes.size());
	const Json futureDocument = { { "futureSettings", { { "curve", { 1, 2, 3 } } } },
		{ "_metadata", { { "enabled", false }, { "entryTransitions", { { "curve", "future" } } } } } };
	Save(root / "Example" / "Baseline" / "PostProcessing.json", futureDocument);
	auto pack = ReadLookPack(root, "Example", schemas);
	Require(pack.IsCompatible(), "native pack reads");
	Require(!pack.baseline["Skylighting"].contains("ProbeGridQuality") && !pack.baseline["Skylighting"].contains("EnableSkylighting"), "appearance excludes quality and master switches");
	Require(pack.interior.empty(), "disabled scene document is not applied");
	Require(!pack.periodicContexts.at("Locations/0x1~Test.esm"), "native periodic-mode metadata");
	pack.id = "Shared";
	std::string error;
	if (!WriteLookPack(root, pack, schemas, error))
		throw std::runtime_error(error);
	auto shared = ReadLookPack(root, "Shared", schemas);
	Require(shared.IsCompatible() && shared.baseline == pack.baseline && shared.scenes == pack.scenes, "native pack round trip");
	Require(shared.documents.contains("InteriorOnly/Disabled_Skylighting.json"), "disabled context survives export");
	Require(shared.documents.at("TimeOfDay/Night/Skylighting.json")["_metadata"]["label"] == "Night", "scene metadata survives export");
	Require(shared.documents.at("TimeOfDay/Night/Skylighting.json").at("_feature") == "Skylighting", "scene exports identify features using the upstream contract");
	Require(shared.documents.at("Locations/0x1~Test.esm/Skylighting.json").at("_feature") == "Skylighting", "legacy CSX feature identifiers export in native format");
	Require(std::filesystem::file_size(root / "Shared" / "notes.txt") == 11, "assets survive export");
	std::ifstream bitmap(root / "Shared" / "look.BMP", std::ios::binary);
	Require(std::string(std::istreambuf_iterator<char>(bitmap), {}) == bitmapBytes, "BMP assets survive byte-for-byte");
	bitmap.close();
	Require(ReadProfileDocument(root / "Shared" / "Baseline" / "PostProcessing.json") == futureDocument, "inactive unknown settings and metadata survive export unchanged");
	Require(ReadProfileDocument(root / "Example" / "Baseline" / "PostProcessing.json") == futureDocument, "source document is never rewritten");
	Require(shared.documents.at("Weather/0x2~Test.esm/Skylighting.json")["_metadata"]["authorNotes"]["future"] == "preserve me", "uninterpreted descriptive metadata survives export");
	auto escapedAsset = pack;
	escapedAsset.id = "EscapedAsset";
	escapedAsset.assets.push_back("../outside.bmp");
	Require(!WriteLookPack(root, escapedAsset, schemas, error) && !std::filesystem::exists(root / escapedAsset.id), "BMP support retains export path containment");
	Require(!WriteLookPack(root, pack, schemas, error), "existing export is never replaced");
	auto invalidExport = pack;
	invalidExport.id = "InvalidManifestExport";
	invalidExport.manifest["locationTransitionSeconds"] = -1;
	Require(!WriteLookPack(root, invalidExport, schemas, error) && !std::filesystem::exists(root / invalidExport.id), "publication validates manifest semantics through the full importer");
	invalidExport = pack;
	invalidExport.id = "MissingRequirementExport";
	invalidExport.manifest["requiredFeatures"] = { "PostProcessing" };
	Require(!WriteLookPack(root, invalidExport, schemas, error) && !std::filesystem::exists(root / invalidExport.id), "publication cannot bypass unavailable requirements");
	invalidExport = pack;
	invalidExport.id = "InvalidSceneExport";
	invalidExport.scenes["TimeOfDay/Unknown"] = invalidExport.baseline;
	Require(!WriteLookPack(root, invalidExport, schemas, error) && !std::filesystem::exists(root / invalidExport.id), "publication rejects scene folders that cannot be imported");
	Save(root / "ConflictingFeature" / "Baseline" / "Skylighting.json", { { "_feature", "Skylighting" }, { "feature", "PostProcessing" }, { "MinDiffuseVisibility", .2f } });
	Require(ReadLookPack(root, "ConflictingFeature", schemas).CompatibilityStatus() == "invalid", "conflicting native and legacy feature identifiers are rejected");
	Require(SceneFormKey("0X000ABC~TeSt.EsM") == "0xabc~test.esm", "scene keys ignore case and hex padding");
	auto collision = pack;
	collision.id = "DisabledCollision";
	collision.documents["Baseline/Skylighting.json"] = { { "MinDiffuseVisibility", .2f }, { "_metadata", { { "enabled", false } } } };
	Require(WriteLookPack(root, collision, schemas, error), "disabled source may share an emitted feature filename");
	auto collisionRead = ReadLookPack(root, collision.id, schemas);
	Require(collisionRead.IsCompatible() && collisionRead.baseline == collision.baseline, "disabled source stays inactive after export");
	Save(root / "Deletion" / "Baseline" / "Skylighting.json", { { "MinDiffuseVisibility", .2f }, { "_metadata", { { "entryDeletions", { { "MinDiffuseVisibility", true } } } } } });
	const auto deletion = ReadLookPack(root, "Deletion", schemas);
	Require(deletion.CompatibilityStatus() == "unavailable" && !deletion.IsCompatible(), "unsupported deletion rules are unavailable, not malformed");
	Require(deletion.documents.at("Baseline/Skylighting.json")["_metadata"]["entryDeletions"]["MinDiffuseVisibility"] == true, "unsupported metadata stays intact for recovery");
	for (const auto* metadata : { "entryTransitions", "entryDefaults" }) {
		Save(root / metadata / "Baseline" / "Skylighting.json", { { "MinDiffuseVisibility", .2f }, { "_metadata", { { metadata, { { "MinDiffuseVisibility", .5f } } } } } });
		auto unsupported = ReadLookPack(root, metadata, schemas);
		unsupported.id = std::string(metadata) + "Export";
		Require(!WriteLookPack(root, unsupported, schemas, error) && !std::filesystem::exists(root / unsupported.id), "unsupported active behaviour cannot be silently exported as supported");
	}
	Save(root / "Misplaced" / "Baseline" / "Skylighting.json", { { "MinDiffuseVisibility", .2f } });
	Save(root / "Misplaced" / "TimeOfDay" / "Skylighting.json", { { "MinDiffuseVisibility", .3f } });
	Require(!ReadLookPack(root, "Misplaced", schemas).IsCompatible(), "unconsumed scene files are rejected");
	Require(!IsPackId("../bad") && !IsPackId("CON") && !IsPackId("bad.") && IsPackId("My Visuals"), "portable names");
	std::ofstream(root / "duplicate.json") << R"({"value":1,"value":2})";
	bool rejected = false;
	try {
		ReadProfileDocument(root / "duplicate.json");
	} catch (...) {
		rejected = true;
	}
	Require(rejected, "duplicate document keys rejected");
	Save(root / "E11" / "preset.json", { { "type", "E11" } });
	Require(!ReadLookPack(root, "E11", schemas).IsCompatible(), "E11 never supported");
	Save(root / "PP" / "Baseline" / "PostProcessing.json", { { "Exposure", 1.f } });
	Save(root / "PP" / "preset.json", { { "requiredFeatures", { "PostProcessing" } } });
	const auto pp = ReadLookPack(root, "PP", schemas);
	Require(!pp.IsCompatible() && pp.errors.empty() && pp.unavailable.size() == 1 && pp.CompatibilitySummary() == "Requires Post Processing.", "missing PP capability has a concise deduplicated requirement");
	auto futureSchemas = schemas;
	futureSchemas["PostProcessing"] = { { "Exposure", 1.f } };
	Require(!ReadLookPack(root, "PP", futureSchemas).IsCompatible(), "a future serializer alone cannot opt PP into profiles");
	Require(!HasProfileSettings("PostProcessing"), "PP waits for reviewed ownership rules");
	for (const auto* path : { "/Color Grading and Tone Mapping/settings/exposureTemperatureTint/0", "/Depth of Field/settings/GatherQuality", "/Display/PeakNits" })
		Require(Classify("PostProcessing", path) == SettingsDomain::Local, "unreviewed PP controls stay local");
	Save(root / "Bad" / "Baseline" / "Skylighting.json", { { "MinDiffuseVisibility", "oops" } });
	Require(ReadLookPack(root, "Bad", schemas).CompatibilityStatus() == "invalid", "invalid numeric setting is distinguished from unavailable features");
	Save(root / "Bad" / "Baseline" / "PostProcessing.json", { { "Exposure", 1.f } });
	Save(root / "Bad" / "Baseline" / "Skylighting.json", { { "_metadata", { { "enabled", "invalid" } } } });
	const auto mixedErrors = ReadLookPack(root, "Bad", schemas);
	Require(mixedErrors.CompatibilitySummary() == "Invalid profile." && !mixedErrors.unavailable.empty(), "malformed values take priority without hiding missing capabilities");
	auto current = schemas["Skylighting"];
	auto selected = ReplaceAppearance("Skylighting", current, pack.baseline["Skylighting"]);
	Require(selected["EnableSkylighting"] == true && selected["ProbeGridQuality"] == 2 && selected["MinDiffuseVisibility"] == .7f, "selection preserves performance");
	const Json mixed = { { "profiles", Json::array({ Json{ { "brightness", 1.f }, { "ParallaxQuality", 3 }, { "advanced", false }, { "bloomAdvanced", true } } }) } };
	const Json visual = { { "profiles", Json::array({ Json{ { "brightness", 2.f }, { "advanced", true } } }) } };
	const auto layered = ReplaceAppearance("AdaptiveBrightness", mixed, visual);
	Require(layered["profiles"][0]["ParallaxQuality"] == 3 && layered["profiles"][0]["bloomAdvanced"] == true &&
				layered["profiles"][0]["advanced"] == true && layered["profiles"][0]["brightness"] == 2.f,
		"mixed appearance arrays apply lighting activation while preserving quality and omitted UI fields");
	Json edits = Difference(Json{ { "x", .75f } }, Json{ { "x", .5f } });
	Require(edits["x"] == .75f, "personal edits are relative to authored values");
	Json personalState = Json::object();
	StoreProfileEdits(personalState, "A", { { "Skylighting", { { "MinDiffuseVisibility", .8f } } } }, { { "Skylighting", { { "MinDiffuseVisibility", .4f } } } }, Json::array());
	StoreProfileEdits(personalState, "B", { { "Skylighting", { { "MinDiffuseVisibility", .2f } } } }, { { "Skylighting", { { "MinDiffuseVisibility", .6f } } } }, Json::array());
	Require(personalState["csxProfiles"]["A"]["edits"]["Skylighting"]["MinDiffuseVisibility"] == .8f, "switching profiles retains independent A edits");
	Require(personalState["csxProfiles"]["B"]["edits"]["Skylighting"]["MinDiffuseVisibility"] == .2f, "switching profiles retains independent B edits");
	StoreProfileEdits(personalState, "A", { { "Skylighting", { { "MinDiffuseVisibility", .4f } } } }, { { "Skylighting", { { "MinDiffuseVisibility", .4f } } } }, Json::array());
	Require(personalState["csxProfiles"]["A"]["edits"].empty() && !personalState["csxProfiles"]["B"]["edits"].empty(), "restoring A does not reset B");
	const auto interiorEntry = [](const char* feature, const char* key, const Json& value, bool paused = false) {
		return Json{ { "feature", feature }, { "setting", key }, { "value", value }, { "paused", paused } };
	};
	const auto currentInterior = Json::array({ interiorEntry("ScreenSpaceGI", "NumSlices", 8), interiorEntry("ScreenSpaceGI", "AOPower", 1.f) });
	const auto sharedInterior = Json::array({ interiorEntry("ScreenSpaceGI", "NumSlices", 2), interiorEntry("ScreenSpaceGI", "AOPower", 2.f) });
	const auto switchedInterior = ReplaceInteriorAppearance(currentInterior, sharedInterior);
	Require(switchedInterior == Json::array({ currentInterior[0], sharedInterior[1] }), "Visuals selection preserves interior performance choices");
	Require(ReplaceInteriorAppearance(currentInterior, Json::array()) == Json::array({ currentInterior[0] }), "restoring profile appearance retains interior performance");
	StoreProfileEdits(personalState, "Interior", Json::object(), Json::object(), currentInterior);
	Require(personalState["csxProfiles"]["Interior"]["interior"] == Json::array({ currentInterior[1] }), "per-profile interior edits contain appearance only");
	const auto mixedInterior = Json::array({ interiorEntry("AdaptiveBrightness", "profiles", mixed["profiles"], true) });
	const auto visualInterior = Json::array({ interiorEntry("AdaptiveBrightness", "profiles", visual["profiles"]) });
	const auto mixedResult = ReplaceInteriorAppearance(mixedInterior, visualInterior);
	Require(mixedResult[0]["value"] == layered["profiles"] && mixedResult[0]["paused"] == true, "mixed interior fields retain local values, quality and shared pause state");
	const Json source = { { "Presets", { { "activePackId", "A" }, { "csxProfiles", { { "A", { { "edits", { { "Skylighting", { { "x", 2 } } }, { "Other", { { "x", 9 } } } } }, { "interior", Json::array() } } } } }, { "csxInteriorEdits", Json::array() } } } };
	auto target = source;
	target["Presets"]["csxProfiles"]["A"]["edits"]["Other"]["x"] = 1;
	target["Presets"]["csxProfiles"]["A"]["edits"]["Skylighting"]["x"] = 0;
	CopyFeatureProfileState(target, source, "Skylighting");
	Require(target["Presets"]["csxProfiles"]["A"]["edits"]["Other"]["x"] == 1, "feature save preserves other unsaved edits");
	Require(target["Presets"]["csxProfiles"]["A"]["edits"]["Skylighting"]["x"] == 2, "feature save accepts its profile edits");
	auto interfaceSource = source;
	interfaceSource["Presets"]["csxProfiles"]["A"]["interfaceEdits"] = {
		{ "Performance Overlay", { { "TextSize", 1.5 } } }, { "Menu", { { "ScreenshotKey", 42 }, { "ToggleKey", 60 } } }
	};
	target["Presets"]["csxProfiles"]["A"]["interfaceEdits"]["Menu"] = { { "ScreenshotKey", 35 }, { "ToggleKey", 55 } };
	CopyFeatureProfileState(target, interfaceSource, "PerformanceOverlay", "Performance Overlay");
	Require(target["Presets"]["csxProfiles"]["A"]["interfaceEdits"]["Performance Overlay"]["TextSize"] == 1.5 &&
				target["Presets"]["csxProfiles"]["A"]["interfaceEdits"]["Menu"]["ToggleKey"] == 55,
		"Feature save uses serialized interface names and retains other pending preferences");
	CopyFeatureProfileState(target, interfaceSource, "Screenshot");
	Require(target["Presets"]["csxProfiles"]["A"]["interfaceEdits"]["Menu"] == Json{ { "ScreenshotKey", 42 }, { "ToggleKey", 55 } },
		"Hosted screenshot controls keep their narrow interface save scope");
	auto waterSource = source;
	waterSource["Presets"]["csxProfiles"]["A"]["edits"]["UnifiedWater"] = { { "ShallowSurfaceDepthRangeUnits", 512 } };
	waterSource["Presets"]["csxProfiles"]["A"]["manualEdits"]["UnifiedWater"] = { { "WaterTintStrength", .4 } };
	waterSource["Presets"]["csxProfiles"]["A"]["edits"]["WaterHorizon"] = { { "HazeDegrees", 2.0 } };
	waterSource["Presets"]["csxProfiles"]["A"]["manualEdits"]["WaterHorizon"] = { { "HazeDegrees", 1.0 } };
	CopyFeatureProfileState(target, waterSource, "AdaptiveBrightness");
	Require(target["Presets"]["csxProfiles"]["A"]["edits"]["UnifiedWater"]["ShallowSurfaceDepthRangeUnits"] == 512 &&
				target["Presets"]["csxProfiles"]["A"]["manualEdits"]["UnifiedWater"]["WaterTintStrength"] == .4 &&
				target["Presets"]["csxProfiles"]["A"]["edits"]["Other"]["x"] == 1,
		"Visuals save accepts hosted water profile edits and preserves unrelated owners");
	Require(target["Presets"]["csxProfiles"]["A"]["edits"]["WaterHorizon"]["HazeDegrees"] == 2.0 &&
				target["Presets"]["csxProfiles"]["A"]["manualEdits"]["WaterHorizon"]["HazeDegrees"] == 1.0,
		"Visuals save accepts hosted horizon profile edits");
	const Json horizonSettings{ { "Enabled", false }, { "HazeDegrees", 1.0 } };
	Require(SelectDomain("WaterHorizon", horizonSettings, SettingsDomain::Appearance) == horizonSettings &&
				SelectDomain("WaterHorizon", horizonSettings, SettingsDomain::Performance).empty(),
		"Horizon haze and its hosted effect switch belong to Visuals");
	Require(ReplaceAppearance("WaterHorizon", horizonSettings, Json{ { "Enabled", true }, { "HazeDegrees", 2.0 } }) ==
				Json{ { "Enabled", true }, { "HazeDegrees", 2.0 } },
		"Applying a Visuals profile restores the authored horizon switch");
	Require(FeatureSettingsScope::IncludesAppearance("AdaptiveBrightness", "WaterHorizon") &&
				FeatureSettingsScope::IncludesAppearance("Visuals", "Water Horizon"),
		"Visuals recognizes both serialized and internal horizon owners");
	for (float hour = -24; hour < 48; hour += .125f) {
		const auto weights = ScenePeriodWeights({ 5, 7.5f, 10, 16, 18.5f, 21 }, hour, 1, 1);
		Require(std::abs(std::accumulate(weights.begin(), weights.end(), 0.f) - 1.f) < 1e-5f, "period weights sum to one across midnight");
		for (auto weight : weights) Require(std::isfinite(weight) && weight >= 0 && weight <= 1, "bounded period weights");
	}
	Json base = { { "F", { { "value", 1.f }, { "enabled", false }, { "color", { 1.f, 2.f, 3.f } } } } };
	auto blend = BlendSceneLayers(base, { { "F", { { "value", 3.f } } } }, Json::object(), .5f);
	Require(blend["F"]["value"] == 2.f, "missing endpoint restores baseline");
	blend = BlendSceneLayers(base, { { "F", { { "color", { 3.f, 4.f, 5.f } } } } }, Json::object(), .5f);
	Require(blend["F"]["color"].is_array() && blend["F"]["color"][2] == 4.f, "color arrays retain structure");
	LookSceneContext context;
	context.weather = "rain";
	context.previousWeather = "clear";
	context.weatherWeight = .5f;
	std::map<std::string, Json> layers{ { "TimeOfDay/Day", { { "F", { { "value", 2.f } } } } }, { "Weather/rain", { { "F", { { "value", 4.f } } } } }, { "Locations/world", { { "F", { { "value", 6.f } } } } }, { "Locations/cell", { { "F", { { "value", 8.f } } } } } };
	Require(ResolveLookScenes(layers, context, base)["F"]["value"] == 3.f, "weather blends above period baseline");
	layers["Weather/rain/Day"] = { { "F", { { "value", 10.f } } } };
	Require(ResolveLookScenes(layers, context, base)["F"]["value"] == 3.f, "flat weather mode excludes period entries by default");
	Require(ResolveLookScenes(layers, context, base, { { "Weather/rain", true } })["F"]["value"] == 6.f, "periodic mode excludes the flat weather layer");
	context.locations = { "world", "cell" };
	Require(ResolveLookScenes(layers, context, base)["F"]["value"] == 8.f, "specific place wins");
	context.interior = true;
	context.locations.clear();
	Require(ResolveLookScenes(layers, context, base).empty(), "interior excludes exterior weather and periods");
	using namespace PerformanceProfiles;
	UserProfile performance, imported;
	performance.base = "Quality";
	performance.choices = { { "features", { { "Wetterness", false } } } };
	auto document = MakeExport(performance, "test");
	Require(ReadExport(document, imported) && imported.Save() == performance.Save(), "MyPerformance round trip");
	const auto previous = imported.Save();
	document["format"] = "CSX.MyPreset";
	Require(!ReadExport(document, imported) && imported.Save() == previous, "no obsolete MyPreset alias");
	document = MakeExport(performance, "test");
	document["profile"]["choices"] = { { "appearance", { { "brightness", 2 } } } };
	Require(!ReadExport(document, imported) && imported.Save() == previous, "performance exchange rejects visual settings atomically");
	TestProfilePersistence(root);
	TestLegacyProfileMigration();
	CheckWaterPagePersistence();
	TestDetailedLightingModlistRoundTrip(root);
	TestVisualsSerializationRoundTrip(root);
	TestLegacyVisualsActivationImport(root);
	TestNeuralProviderNormalization(root);
	TestOptionalNeuralSettings(root / "NRAbsent", false);
	TestOptionalNeuralSettings(root / "NRInstalled", true);
	TestNeuralImportFailureIsolation(root / "NRFailures");
	TestSerializedFeatureCoverage(root);
	TestDynamicVisualSettings(root);
	TestSnowOverrideLifecycle(root);
	TestInterfaceFieldLifecycle(root);
	TestEditableModlistProfiles(root);
	TestModlistProfiles(root);
	TestInheritedModlistFeatureSave(root);
	TestConflictingVisualFeatures(root);
	TestRestoreNamedProfiles(root);
	TestLegacyPresetProfiles(root);
	LookSceneJsonTests::Run();
	std::cout << "Visuals pack, ownership, scene and exchange tests passed\n";
	return 0;
} catch (const std::exception& error) {
	std::cerr << error.what() << '\n';
	return 1;
}
