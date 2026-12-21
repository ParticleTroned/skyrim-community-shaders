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
	const auto beforeSelection = profiles.ActiveId();
	neural.throwNext = true;
	Require(!profiles.Restore(error, "AllFields") && snapshot() == beforeFailure && profiles.ActiveId() == beforeSelection,
		"Failed coverage application rolls back settings and profile ownership");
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
		{ "Upscaling", { "fsrSharedGuideInputs", "fsrTemporalTuning", "upscaleMethod", "upscaleMethodNoDLSS", "qualityMode", "dlssPreset", "renderScaleMode", "renderScaleLinkedToUpscaling", "perfMode", "frameLimitMode", "frameGenerationMode", "frameGenerationForceEnable", "frameGenerationAllowInMenus", "antiLag2Enabled", "streamlineLogLevel", "fsr4RuntimeEnable", "fsr4RuntimeSelectionSchemaVersion", "foveatedVendorDispatch", "foveatedOuterBlendFeather", "foveatedDisableOuterFeather", "foveatedCenterArea", "foveatedCenterHorizontalScale", "foveatedBlendCurveEnabled", "foveatedBlendFalloff", "foveatedLeftEyeMaskOffsetX", "foveatedLeftEyeMaskOffsetY", "foveatedRightEyeMaskOffsetX", "foveatedRightEyeMaskOffsetY", "periphery_taa_center_area", "foveatedMaskSetup", "foveatedCalibrationReference", "foveatedAutomaticMaskScaling", "periphery_taa_enable", "periphery_taa_outer_scale", "periphery_taa_center_blend_feather", "reflexLowLatencyMode", "reflexLowLatencyBoost", "reflexUseMarkersToOptimize", "reflexUseFPSLimit", "reflexFPSLimit" } },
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
		{ "WetnessEffects", { "RaindropFxRange", "RaindropGridSize", "RaindropInterval", "RaindropChance", "SplashesLifetime", "RippleLifetime" } },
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
