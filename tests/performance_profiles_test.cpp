#include "Features/FoveatedCommon.h"
#include "Features/ScreenSpaceGIFoveationPolicy.h"
#include "Menu/PerformanceProfiles.h"

#include "legacy_preset_fixtures.h"
#include "performance_profile_application_test.h"
#include "ssgi_presets_under_test.h"
#include <iostream>
#include <stdexcept>
#include <tuple>

using nlohmann::json;

namespace
{
	void Require(bool a_value, const char* a_message)
	{
		if (!a_value)
			throw std::runtime_error(a_message);
	}
}

namespace VRToggleTest
{
	namespace globals::features
	{
		struct Ssgi
		{
			bool loaded = true, maskActive = true;
			SsgiPresetTest::ScreenSpaceGI::Settings settings;
			auto GetFoveationStatus() const
			{
				return ScreenSpaceGIFoveation::Resolve(settings, maskActive, loaded && settings.Enabled);
			}
		} screenSpaceGI;
	}

	struct VR : ::Feature
	{
		int toggleWrites = 0;
		VR() : Feature("VR") {}
		std::vector<std::string> GetPerformancePresetNames() const override { return {}; }
		std::string GetPerformancePresetName() const override { return {}; }
		bool IsPerformanceToggleEnabled() const override;
		bool IsPerformanceCostMeasurementEnabled() const
		{
			const auto& gi = globals::features::screenSpaceGI;
			return gi.GetFoveationStatus().IsActive() || (gi.loaded && gi.settings.Enabled && gi.settings.EnableStereoSync);
		}
		void SetPerformanceToggleEnabled(bool value) override
		{
			++toggleWrites;
			globals::features::screenSpaceGI.settings.EnableFoveated = value;
		}
	};

#include "vr_profile_toggle_under_test.h"
}

void TestBypassedSsgiRequestInVRProfiles()
{
	using namespace MenuUI::PerformancePage;
	VRToggleTest::VR vr;
	auto& gi = VRToggleTest::globals::features::screenSpaceGI;
	Feature::features = { &vr };
	const bool upscalingLoaded = globals::features::upscaling.loaded;
	globals::features::upscaling.loaded = false;
	Presets::LookProfiles::Get().switches.clear();
	PerformanceTuningRenderer::configurations.clear();
	for (int mode = 0; mode < 6; ++mode) {
		Load(json::object());
		gi.settings = {};
		gi.settings.Enabled = true;
		gi.maskActive = mode != 5;
		gi.settings.EnableGI = mode == 0;
		gi.settings.EnableTemporalDenoiser = mode == 1;
		gi.settings.ResolutionMode = mode == 2 ? 1 : 0;
		gi.settings.EnableStereoSync = mode == 3;
		gi.settings.ExperimentalOCUEffectFoveation = mode == 4;
		vr.toggleWrites = 0;
		Require(vr.IsPerformanceCostMeasurementEnabled() == (mode == 3) && vr.IsPerformanceToggleEnabled(),
			"bypassed SSGI FOV remains a selected VR preference independently of current masked or stereo work");
		Require(Capture("VR")["accepted"] && user.choices["features"]["VR"] == true,
			"MyPerformance capture must preserve a temporarily bypassed FOV request");
		json saved;
		Save(saved);
		gi.settings.EnableGI = gi.settings.EnableTemporalDenoiser = gi.settings.EnableStereoSync = gi.settings.ExperimentalOCUEffectFoveation = false;
		gi.settings.ResolutionMode = 0;
		gi.maskActive = true;
		Load(saved);
		Require(Apply("MyPerformance")["accepted"] && gi.settings.EnableFoveated && vr.toggleWrites == 0,
			"saved VR choices must not clear FOV when Visuals or mask availability restores compatible AO");
	}
	Load(json::object());
	Feature::features.clear();
	globals::features::upscaling.loaded = upscalingLoaded;
}

void TestSsgiVisualsAndNativePresets()
{
	using SsgiPresetTest::ScreenSpaceGI;
	auto& look = Presets::LookProfiles::Get();
	for (const bool enabled : { false, true }) {
		ScreenSpaceGI effect;
		Feature::features = { &effect };
		look.switches["ScreenSpaceGI"] = enabled;
		effect.LatchResourceProfile();
		effect.SetGIEnabled(true);
		effect.settings.AOPower = .65f;
		auto initial = json(effect.settings);
		initial["Enabled"] = enabled;
		effect.LoadSettings(initial);
		for (const auto preset : { "AO only", "AO + GI", "Reference", "Automatic" }) {
			effect.SetGIEnabled(true);
			Require(MenuUI::FeaturePresets::Apply(effect, preset), "native SSGI performance preset applies through its real settings serializer");
			Require(effect.settings.EnableGI && effect.settings.ResourceProfile == effect.kResourceProfileFullGI &&
						effect.IsResourceProfileRestartPending() && effect.IsEnabledRequested() == enabled && effect.settings.AOPower == .65f,
				"Performance presets preserve Visuals GI, enabled preference, appearance and restart-latched resources");
			Require(!SsgiPresetTest::ResolveSharedMask(effect.settings).status.IsActive(), "Visuals GI blocks masked AO independently of the sampling preset");
			json saved;
			effect.SaveSettings(saved);
			Require(!saved.contains("CenterFullResMaskScale") && saved.value("EnableFoveated", false),
				"SSGI serialization retains requested VR FOV without exporting derived coverage");
			auto appearance = Presets::SelectDomain("ScreenSpaceGI", saved, Presets::SettingsDomain::Appearance);
			appearance["EnableGI"] = false;
			auto ao = Presets::ReplaceAppearance("ScreenSpaceGI", saved, appearance);
			effect.LoadSettings(ao);
			json restored;
			effect.SaveSettings(restored);
			Require(Presets::SelectDomain("ScreenSpaceGI", restored, Presets::SettingsDomain::Performance) ==
							Presets::SelectDomain("ScreenSpaceGI", saved, Presets::SettingsDomain::Performance) &&
						SsgiPresetTest::ResolveSharedMask(effect.settings).status.IsActive(),
				"Visuals appearance changes preserve performance choices and reactivate compatible saved FOV");
		}
	}
	look.switches.clear();
	Feature::features.clear();
}

void TestHistoricalSsgiPerformanceProfiles()
{
	using namespace MenuUI::PerformancePage;
	const bool upscalingLoaded = globals::features::upscaling.loaded;
	globals::features::upscaling.loaded = false;
	auto& look = Presets::LookProfiles::Get();
	look.switches.clear();
	LegacyPresetFixtures::ForEach([&](const auto&, const json& source, const auto&) {
		SsgiPresetTest::ScreenSpaceGI effect;
		Feature::features = { &effect };
		Load(json::object());
		PerformanceTuningRenderer::configurations.clear();
		auto historical = source.at("Screen Space GI");
		effect.LoadSettings(historical);
		effect.LatchResourceProfile();
		json original;
		effect.SaveSettings(original);
		// The frozen fixture has one obsolete option. All 31 supported settings must round-trip exactly.
		Require(original.size() == 31 && !effect.IsResourceProfileRestartPending(),
			"historical VR SSGI settings must retain the full supported profile");
		for (const auto& [key, value] : original.items())
			Require(historical.at(key) == value, "historical SSGI settings must retain saved quality, FOV and resource choices");
		Require(CaptureCurrentSettings()["accepted"], "historical SSGI settings can be captured in MyPerformance");
		json saved;
		Save(saved);
		PerformanceProfiles::UserProfile exchanged;
		Require(PerformanceProfiles::ReadExport(PerformanceProfiles::MakeExport(user, "test"), exchanged) &&
					exchanged.Save() == saved.at("Performance Profiles"),
			"historical SSGI performance choices survive profile export and import");

		auto edited = original;
		edited["AOPower"] = .65f;
		edited["EnableFoveated"] = false;
		edited["NumSlices"] = 8;
		edited["ResolutionMode"] = 0;
		effect.LoadSettings(edited);
		Load({ { "Performance Profiles", exchanged.Save() } });
		Require(Apply("MyPerformance")["accepted"], "reloaded historical SSGI performance choices apply");
		json restored;
		effect.SaveSettings(restored);
		auto expected = original;
		expected["AOPower"] = .65f;
		Require(restored == expected && !effect.IsResourceProfileRestartPending(),
			("MyPerformance restores historical sampling and requested FOV while preserving current appearance: " +
				json::diff(expected, restored).dump())
				.c_str());
		Feature::features.clear();
	});
	Load(json::object());
	Feature::features.clear();
	globals::features::upscaling.loaded = upscalingLoaded;
}

void TestTransactionTimingFeedback()
{
	Feature observed("Skylighting"), unrelated("GrassLighting");
	PerformanceTuningRenderer::configurations.clear();
	g_featureTimingFeedback = { &observed };
	settingsNotifications.clear();
	Require(PerformanceTuningRenderer::ApplyFeatureSettingsTransaction({ &unrelated, &observed }, [&] {
		observed.settings["tint"] = 0.5;
		return true; }), "accepted transaction");
	Require(g_featureTimingFeedback.edits == 1 && settingsNotifications == std::vector<Feature*>{ &unrelated, &observed },
		"successful transactions notify their actual targets and record the visible feature once");
	Require(PerformanceTuningRenderer::ApplyFeatureSettingsTransaction({ &observed }, [] { return true; }) && g_featureTimingFeedback.edits == 1,
		"unchanged transactions must not restart timing feedback");
	Require(PerformanceTuningRenderer::ApplyFeatureSettingsTransaction({ &unrelated }, [&] {
		unrelated.settings["tint"] = 0.2;
		return true; }) && g_featureTimingFeedback.edits == 1,
		"other features must not start feedback on the visible feature");
	for (const bool throws : { false, true }) {
		g_featureTimingFeedback = { &observed };
		bool threw = false;
		try {
			Require(!PerformanceTuningRenderer::ApplyFeatureSettingsTransaction({ &observed }, [&]() -> bool {
				Require(PerformanceTuningRenderer::SetFeatureEnabled(&observed, false), "intermediate toggle succeeds");
				Require(g_featureTimingFeedback.edits == 0, "intermediate toggles cannot publish timing feedback");
				if (throws)
					throw std::runtime_error("injected transaction failure");
				return false; }), "rejected transaction");
		} catch (const std::runtime_error& error) {
			if (std::string_view(error.what()) != "injected transaction failure")
				throw;
			threw = true;
		}
		Require(threw == throws && observed.IsPerformanceToggleEnabled() && !g_featureTimingFeedback.feature,
			"rejection and exceptions restore settings and discard the interrupted comparison");
	}
}

void TestSavedSettingsSurviveAutomaticDetection()
{
	using namespace MenuUI;
	using Util::Hardware::Tier;
	Feature sky("Skylighting"), streaming("TextureStreaming"), wet("Wetterness"), gi("ScreenSpaceGI"), shadows("ScreenSpaceShadows");
	auto& upscaling = globals::features::upscaling;
	Feature::features = { &sky, &streaming, &wet, &gi, &shadows, &upscaling };
	globals::stateStorage.disabled = { { "Wetterness", true } };
	upscaling.rejectTransition = false;
	upscaling.compatibilityBlock = nullptr;
	upscaling.desired = {};
	upscaling.currentMethod = Upscaling::UpscaleMethod::kDLSS;
	const json bootFlags = globals::stateStorage.disabled;
	Util::Hardware::Assessment hardware;
	hardware.inventory.hostReady = true;
	hardware.rendering = Tier::Balanced;
	hardware.textureMemory = Tier::Performance;
	for (const bool streamingEnabled : { false, true }) {
		for (const auto selection : { "", "Quality", "Automatic", "MyPerformance", "invalid" }) {
			sky.settings = { { "enabled", false }, { "preset", "Quality" }, { "tint", 0.81 }, { "ProbeGridQuality", 2 } };
			streaming.settings = { { "enabled", streamingEnabled }, { "preset", "Custom" }, { "maximumMipDrop", 1 },
				{ "modes", { { "continuous", false }, { "onPressure", true } } },
				{ "options", { { "minimumSize", 2048 }, { "ramCacheMiB", 3072 } } } };
			wet.settings = { { "enabled", false }, { "preset", "Hoshipa" }, { "customDetail", 0.33 } };
			gi.settings = { { "enabled", true }, { "preset", streamingEnabled ? "AO + GI" : "AO only" },
				{ "fullResolution", true }, { "ResourceProfile", streamingEnabled ? 0 : 1 } };
			shadows.settings = { { "enabled", false }, { "preset", "Quality" } };
			upscaling.currentMethod = streamingEnabled ? Upscaling::UpscaleMethod::kDLSS : Upscaling::UpscaleMethod::kNONE;
			upscaling.selections = { { "upscaleMethod", streamingEnabled ? 3 : 0 }, { "upscaleMethodNoDLSS", streamingEnabled ? 2 : 0 }, { "qualityMode", 2 },
				{ "dlssPreset", 5 }, { "fsr4RuntimeEnable", false } };
			upscaling.settings = upscaling.selections;
			const auto originalSelections = upscaling.selections;
			upscaling.settings["renderScaleStartupTargets"] = true;
			auto saved = json::object();
			for (auto* feature : Feature::features)
				saved[feature->GetName()] = feature->settings;
			saved["Disable at Boot"] = bootFlags;
			if (std::string_view(selection) == "invalid")
				saved["Performance Selection"] = 42;
			else if (std::string_view(selection) != "")
				saved["Performance Selection"] = { { "profile", selection },
					{ "features", { { "Skylighting", "Quality" }, { streaming.GetName(), "" } } } };
			if (std::string_view(selection) == "MyPerformance")
				saved["Performance Profiles"] = { { "version", 1 }, { "base", "Quality" },
					{ "choices", { { "features", { { "TextureStreaming", streamingEnabled } } } } } };
			const auto original = saved;
			hardware.inventory.gpu.valid = false;
			Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
			PerformancePage::QueueAutomaticDefaults(true);
			PerformancePage::ApplyStartupDefaults();
			PerformancePage::Load(saved);
			hardware.inventory.gpu.valid = true;
			for (const auto tier : { Tier::Performance, Tier::Balanced, Tier::Quality }) {
				hardware.rendering = hardware.textureMemory = tier;
				Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
				PerformancePage::ApplyStartupDefaults();
				PerformancePage::ApplyStartupDefaults();
				for (auto* feature : Feature::features)
					Require(feature->settings == original.at(feature->GetName()), "saved feature switches and every custom value must survive hardware reassessment");
				Require(saved == original && json(globals::stateStorage.disabled) == bootFlags && upscaling.selections == originalSelections,
					"legacy, named, custom and Automatic metadata cannot rewrite source, boot flags or upscaling choices");
			}
		}
	}
	hardware.rendering = Tier::Balanced;
	hardware.textureMemory = Tier::Performance;
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	const auto beforeEmpty = streaming.settings;
	PerformancePage::QueueAutomaticDefaults(true);
	PerformancePage::Load(json::object());
	PerformancePage::ApplyStartupDefaults();
	Require(streaming.settings == beforeEmpty, "an empty loaded document cancels older startup work without becoming a fresh install");
	PerformancePage::QueueAutomaticDefaults(true);
	Require(PerformancePage::ApplyFeaturePreset("Skylighting", "Quality")["accepted"], "manual feature selection is accepted");
	PerformancePage::ApplyStartupDefaults();
	Require(sky.settings["preset"] == "Quality" && streaming.settings == beforeEmpty, "manual feature choice cancels pending startup presets");
	PerformancePage::QueueAutomaticDefaults(true);
	Require(PerformancePage::Apply("Quality")["accepted"], "manual global Quality is accepted");
	PerformancePage::ApplyStartupDefaults();
	Require(sky.settings["preset"] == "Quality" && PerformancePage::Status()["selected"] == "Quality", "manual global Quality cannot be overwritten by queued Balanced defaults");
	Require(PerformancePage::Apply("Automatic")["accepted"] && sky.settings["preset"] == "Balanced" &&
				streaming.settings["enabled"] == false && streaming.settings["preset"] == "Performance" && upscaling.selections["qualityMode"] == 3,
		"explicit Automatic still replaces saved choices using rendering and memory tiers");
	for (const bool enabled : { false, true }) {
		upscaling.settings["renderScaleStartupTargets"] = enabled;
		Require(PerformancePage::CaptureCurrentSettings()["accepted"], "capture startup preferences");
		auto document = PerformanceProfiles::MakeExport(PerformancePage::user, "test");
		auto& profile = document["profile"];
		Require(!profile.contains(json::json_pointer("/settings/Upscaling/renderScaleStartupTargets")) &&
					!profile.contains(json::json_pointer("/choices/upscaling/renderScaleStartupTargets")),
			"Startup target sizing must stay local to this installation");
		profile["settings"]["Upscaling"]["renderScaleStartupTargets"] = !enabled;
		Require(PerformancePage::StageImportedProfile(document)["accepted"], "import detailed performance settings");
		for (const auto name : PerformanceProfiles::Names)
			Require(PerformancePage::Apply(name)["accepted"] && upscaling.settings.at("renderScaleStartupTargets") == enabled,
				"Performance selections must preserve the startup target setting");
	}
	PerformancePage::Load(json::object());
	globals::stateStorage.disabled.clear();
	Feature::features.clear();
}

void TestStreamingConflictInProfiles(Feature& sky, Feature& streaming, bool savedEnabled)
{
	using namespace MenuUI::PerformancePage;
	streaming.profileConflictReason = "SPS is active";
	streaming.toggleBlockReason = "Texture Streaming is unavailable";
	streaming.settings = { { "enabled", true }, { "preset", "Custom" }, { "MaximumMipDrop", 2 } };
	const auto original = streaming.settings;
	const auto section = streaming.GetName();
	auto profile = PerformanceProfiles::UserProfile{}.Save();
	profile["choices"] = { { "features", { { streaming.name, savedEnabled } } }, { "presets", { { streaming.name, "Quality" } } } };
	profile["settings"][section] = { { "MaximumMipDrop", 1 } };
	Load({ { "Performance Profiles", profile } });
	auto document = PerformanceProfiles::MakeExport(user, "test");
	document["profile"]["choices"].clear();
	const auto settingsOnly = StageImportedProfile(document);
	Require(settingsOnly["accepted"] && settingsOnly["unavailableFeatures"] == json::array({ streaming.name }),
		"an imported settings section without a switch must still report the SPS conflict");
	document["profile"] = profile;
	const auto imported = StageImportedProfile(document);
	Require(imported["accepted"] && imported["unavailableFeatures"] == json::array({ streaming.name }) && user.Save() == profile,
		"import must keep the profile intact and report the SPS conflict once");
	document["profile"]["choices"]["presets"][streaming.name] = "Unknown";
	for (const auto& settings : { json::object(), json{ { section, json::object() } }, json{ { section, nullptr } } }) {
		document["profile"]["settings"] = settings;
		Require(!StageImportedProfile(document)["accepted"] && user.Save() == profile,
			"an absent or empty section must not hide an invalid preset until SPS is removed");
	}
	for (const auto name : PerformanceProfiles::Names) {
		sky.settings["preset"] = "Custom";
		const auto result = Apply(name);
		Require(result["accepted"], "SPS must not prevent switching performance profiles");
		Require(std::ranges::count(result["skippedUnavailableFeatures"], json(streaming.name)) == 1 &&
					streaming.settings == original && sky.settings["preset"] != "Custom" && Matches(Resolve(name)),
			"profiles must skip only the conflicted streaming choices, including detailed settings, and still match");
	}
	sky.settings["preset"] = "Custom";
	QueueAutomaticDefaults(true);
	ApplyStartupDefaults();
	Require(sky.settings["preset"] != "Custom" && streaming.settings == original,
		"Automatic startup must respect SPS while applying other defaults");
	streaming.settings["enabled"] = false;
	Require(Apply("Quality")["accepted"] && streaming.settings["preset"] == "Custom" && Matches(Resolve("Quality")),
		"SPS must also skip a quality change when the streaming switch already matches");
	streaming.settings = original;
	const auto tiles = IncludedFeaturesStatus()["features"];
	const auto tile = std::ranges::find_if(tiles, [&](const auto& entry) { return entry["feature"] == streaming.name; });
	Require(tile != tiles.end() && !(*tile)["editable"] && !(*tile)["currentEnabled"] && !(*tile)["selected"] &&
				(*tile)["readOnlyReason"] == streaming.profileConflictReason && streaming.IsPerformanceToggleEnabled(),
		"the tile must explain why streaming is inactive without clearing the requested switch");
	Require(!SelectIncludedFeature(streaming.name, false)["accepted"] && !ApplyFeaturePreset(streaming.name, "Balanced")["accepted"] &&
				!Capture(streaming.name)["accepted"] && !BeginFeatureEdit(streaming.name)["accepted"],
		"direct profile actions must respect SPS ownership");
	Require(BeginFeatureEdit(sky.name)["accepted"], "SPS must allow editing unrelated features");
	const auto openingSky = sky.settings;
	const auto openingSelections = MenuUI::FeaturePresets::Save();
	const auto openingHistory = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
	sky.settings["tint"] = .27;
	streaming.settings["MaximumMipDrop"] = 3;
	MenuUI::FeaturePresets::Clear(streaming);
	PerformanceTuningRenderer::configurations[streaming.name] = PerformanceTuningController::DisabledConfiguration{ original, streaming.settings };
	const auto editedHistory = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
	Require(RestoreFeatureEdit()["accepted"] && sky.settings == openingSky && streaming.settings["MaximumMipDrop"] == 3 &&
				MenuUI::FeaturePresets::Save().at(section) == "" && PerformanceTuningRenderer::CaptureFeatureToggleHistory() == editedHistory &&
				EndFeatureEdit()["accepted"],
		"restoring another editor must leave blocked streaming preferences alone");
	MenuUI::FeaturePresets::Load(openingSelections);
	PerformanceTuningRenderer::RestoreFeatureToggleHistory(openingHistory);
	streaming.settings = original;
	const auto batch = CaptureAll();
	Require(batch["accepted"] && batch["skippedFeatures"][streaming.name] == streaming.profileConflictReason &&
				RestoreIncludedFeatures()["accepted"] && SaveIncludedFeatures()["accepted"] && CaptureCurrentSettings()["accepted"] &&
				user.choices["features"][streaming.name] == savedEnabled && user.choices["presets"][streaming.name] == "Quality" &&
				user.settings[section] == profile["settings"][section],
		"editing other features must retain saved streaming choices for a later session");
	json saved;
	Save(saved);
	Load(saved);
	Require(Apply("User defined")["accepted"] && streaming.settings == original,
		"reloading a profile and applying its legacy alias must still respect SPS");
	const auto priorSky = sky.settings;
	const auto history = PerformanceTuningRenderer::CaptureFeatureToggleHistory();
	auto& upscaling = globals::features::upscaling;
	const auto transitions = upscaling.transitions;
	upscaling.rejectTransition = true;
	const auto failed = Apply("Performance");
	upscaling.rejectTransition = false;
	Require(!failed["accepted"] && upscaling.transitions == transitions + 1 && sky.settings == priorSky && streaming.settings == original &&
				PerformanceTuningRenderer::CaptureFeatureToggleHistory() == history && activeProfile == "MyPerformance",
		"a rejected upscaling transition must still roll back the other features when SPS is active");
	streaming.profileConflictReason = nullptr;
	globals::stateStorage.disabled[streaming.name] = true;
	Require(Apply("MyPerformance")["accepted"] && streaming.settings == original,
		"startup-disabled streaming must be skipped in the snapshot as well as the feature choices");
	globals::stateStorage.disabled.erase(streaming.name);
	Require(!Apply("Balanced")["accepted"] && streaming.settings == original,
		"ordinary toggle failures must still reject the transaction");
	streaming.toggleBlockReason = nullptr;
	Load(saved);
	streaming.settings["enabled"] = !savedEnabled;
	Require(Apply("MyPerformance")["accepted"] && streaming.IsPerformanceToggleEnabled() == savedEnabled && streaming.settings["MaximumMipDrop"] == 1,
		"saved streaming settings must apply again without SPS");
}

void TestUnavailableProfileFeatures()
{
	using namespace MenuUI::PerformancePage;
	Feature sky("Skylighting"), terrain("TerrainTessellation"), sync("SkySync"), helper("TerrainHelper"),
		neural("NeuralRendering"), weather("SeasonalWeather"), lights("LightLimitFix"), unsupported("NoToggle");
	auto& upscaling = globals::features::upscaling;
	Feature::features = { &sky, &terrain, &sync, &helper, &neural, &weather, &lights, &unsupported, &upscaling };
	terrain.loaded = sync.loaded = false;
	terrain.profileConflictReason = "SmoothTerrain.dll";
	sync.profileConflictReason = "EVLaS.dll";
	helper.profileToggle = neural.profileToggle = unsupported.profileToggle = false;
	helper.profileConflictReason = "Missing companion";
	neural.profileConflictReason = "Missing runtime";
	weather.profileConflictReason = weather.toggleBlockReason = "Unavailable selector";
	upscaling.compatibilityBlock = "Incompatible runtime";
	const auto transitions = upscaling.transitions;
	PerformanceProfiles::UserProfile profile;
	for (auto* feature : { &terrain, &sync, &helper, &neural, &weather }) {
		feature->settings["enabled"] = false;
		profile.choices["features"][feature->name] = true;
	}
	profile.choices["upscaling"] = { { "qualityMode", 5 } };
	profile.settings[terrain.GetName()] = { { "Enabled", true } };
	profile.settings[helper.GetName()] = { { "EnableTerrainHelper", true } };
	lights.settings["ShadowCulling"] = { { "sunDistanceMeters", 47 } };
	profile.settings[lights.GetName()] = { { "ShadowCulling", { { "sunDistanceMeters", 20 } } } };
	Load({ { "Performance Profiles", profile.Save() } });
	const auto tiles = IncludedFeaturesStatus()["features"];
	for (const auto* feature : { &terrain, &sync, &helper, &neural, &weather }) {
		const auto tile = std::ranges::find_if(tiles, [&](const auto& entry) { return entry["feature"] == feature->name; });
		Require(tile != tiles.end() && !(*tile)["editable"] && !(*tile)["selected"] &&
					(*tile)["readOnlyReason"] == feature->profileConflictReason,
			"conflicting controls must explain their inactive state without changing the saved switch");
	}
	const auto* failure = weather.profileConflictReason;
	weather.profileConflictReason = weather.toggleBlockReason = nullptr;
	Require(SelectIncludedFeature(weather.name, false)["accepted"], "a working selector can be edited in a draft");
	weather.profileConflictReason = weather.toggleBlockReason = failure;
	Require(SaveIncludedFeatures()["accepted"] && user.choices["features"][weather.name] == true,
		"a newly unavailable selector must retain its saved choice without blocking other edits");
	weather.profileConflictReason = weather.toggleBlockReason = nullptr;
	Require(BeginFeatureEdit(weather.name)["accepted"], "a working selector opens its editor");
	weather.profileConflictReason = weather.toggleBlockReason = failure;
	const auto beforeFailure = user.Save();
	Require(!ApplyFeatureEdit()["accepted"] && !RestoreFeatureEdit()["accepted"] && user.Save() == beforeFailure &&
				EndFeatureEdit()["accepted"],
		"an editor must stop applying and restoring a control that became unavailable");
	Require(CaptureCurrentSettings()["accepted"] && user.choices["features"][terrain.name] == true &&
				user.settings[terrain.GetName()] == profile.settings[terrain.GetName()] &&
				!user.settings.contains(lights.GetName()) &&
				user.choices["upscaling"] == profile.choices["upscaling"],
		"capturing around disabled features must preserve saved switches, settings and upscaling");
	auto document = PerformanceProfiles::MakeExport(profile, "test");
	auto settingsOnly = document;
	settingsOnly["profile"]["choices"].clear();
	Require(StageImportedProfile(settingsOnly)["accepted"], "unavailable settings-only profiles must import");
	const auto settingsResult = Apply("MyPerformance");
	Require(settingsResult["accepted"] &&
				std::ranges::count(settingsResult["skippedUnavailableFeatures"], json(terrain.name)) == 1 &&
				std::ranges::count(settingsResult["skippedUnavailableFeatures"], json(helper.name)) == 1,
		"settings-only sections must be reported when skipped during application");
	const auto imported = StageImportedProfile(document);
	Require(imported["accepted"] && imported["unavailableFeatures"].size() == 6 && user.Save() == profile.Save(),
		"portable profiles must accept and identify each unavailable control once");
	auto invalid = document;
	invalid["profile"]["choices"]["presets"][sync.name] = "Unknown";
	Require(!StageImportedProfile(invalid)["accepted"] && user.Save() == profile.Save(),
		"a disabled but registered feature cannot hide an unsupported preset until the next session");
	document["profile"]["choices"]["features"][unsupported.name] = true;
	Require(!StageImportedProfile(document)["accepted"] && user.Save() == profile.Save(),
		"unavailable dependencies must not make unsupported controls importable");
	for (const auto name : PerformanceProfiles::Names) {
		sky.settings["preset"] = "Custom";
		const auto result = Apply(name);
		Require(result["accepted"] && sky.settings["preset"] != "Custom" && upscaling.transitions == transitions &&
					Matches(Resolve(name)) && std::ranges::count(result["skippedUnavailableFeatures"], json("Upscaling")) == 1,
			"external compatibility blocks must leave other profile controls usable");
	}
	for (auto* feature : { &terrain, &sync, &helper, &neural, &weather }) {
		Require(!feature->IsPerformanceToggleEnabled() && !feature->settings.contains("Enabled") &&
					!feature->settings.contains("EnableTerrainHelper") && !Capture(feature->name)["accepted"],
			"conflicting settings and switches must be left alone");
		feature->profileConflictReason = feature->toggleBlockReason = nullptr;
		feature->profileToggle = feature->loaded = true;
	}
	upscaling.compatibilityBlock = nullptr;
	Require(Apply("MyPerformance")["accepted"] && terrain.IsPerformanceToggleEnabled() && helper.IsPerformanceToggleEnabled() &&
				sync.IsPerformanceToggleEnabled() && neural.IsPerformanceToggleEnabled() && weather.IsPerformanceToggleEnabled() &&
				upscaling.transitions == transitions + 1,
		"the same profile must apply normally when the conflicts are gone");
	Require(lights.settings["ShadowCulling"]["sunDistanceMeters"] == 47 && !PortableSettings(user.settings).contains(lights.GetName()),
		"legacy profiles must not apply or re-export local LLF shadow-culling sliders");
}

void TestDetectedHardwareWithStreamingOff()
{
	using namespace MenuUI;
	using namespace Util::Hardware;
	struct Machine
	{
		Gpu gpu;
		Cpu cpu;
		Tier rendering, textures;
	};
	const Cpu desktop{ "AMD Ryzen 7 9800X3D 8-Core Processor", "AuthenticAMD" };
	const Cpu laptop{ "Intel(R) Core(TM) i9-13900HX", "GenuineIntel" };
	const Machine machines[]{
		{ { true, "NVIDIA GeForce RTX 4090", 0x10DE, 1, 0, 0, 24 * GiB, Form::Desktop }, desktop, Tier::Quality, Tier::Quality },
		{ { true, "NVIDIA GeForce RTX 5080", 0x10DE, 1, 0, 0, 16 * GiB, Form::Desktop }, desktop, Tier::Quality, Tier::Balanced },
		{ { true, "NVIDIA GeForce RTX 3080 Ti", 0x10DE, 1, 0, 0, 12 * GiB, Form::Desktop }, desktop, Tier::Balanced, Tier::Performance },
		{ { true, "NVIDIA GeForce RTX 4090 Laptop GPU", 0x10DE, 1, 0, 0, 16 * GiB, Form::Laptop }, laptop, Tier::Balanced, Tier::Balanced },
		{ { true, "NVIDIA GeForce RTX 5090 Laptop GPU", 0x10DE, 1, 0, 0, 24 * GiB, Form::Laptop }, laptop, Tier::Balanced, Tier::Quality },
		{ { true, "NVIDIA GeForce RTX 4080 Laptop GPU", 0x10DE, 1, 0, 0, 12 * GiB, Form::Laptop }, laptop, Tier::Performance, Tier::Performance },
		{ { true, "NVIDIA GeForce RTX 4090 Laptop GPU", 0x10DE, 1, 0, 0, 16 * GiB, Form::Laptop }, { "Intel Core i7-11800H", "GenuineIntel" }, Tier::Performance, Tier::Balanced },
		{ { true, "AMD Radeon RX 7900 XTX", 0x1002, 1, 0, 0, 24 * GiB, Form::Desktop }, desktop, Tier::Balanced, Tier::Quality }
	};
	Feature sky("Skylighting"), streaming("TextureStreaming");
	auto& upscaling = globals::features::upscaling;
	Feature::features = { &sky, &streaming, &upscaling };
	globals::stateStorage.disabled.clear();
	upscaling.rejectTransition = false;
	upscaling.compatibilityBlock = nullptr;
	for (const auto& machine : machines) {
		for (const unsigned ram : { 16u, 32u, 64u, 128u }) {
			PerformancePage::Load(json::object());
			PerformanceTuningRenderer::configurations.clear();
			Inventory inventory{ true, machine.gpu, machine.cpu, ram * GiB, ram * GiB - GiB / 4 };
			const auto hardware = Classify(inventory);
			Require(hardware.rendering == machine.rendering && hardware.textureMemory == machine.textures,
				"real hardware classification must keep rendering and VRAM recommendations independent");
			testHardware = std::make_shared<const Assessment>(hardware);
			streaming.settings = { { "enabled", StreamingTextures::DefaultEnabled }, { "preset", "Custom" } };
			PerformancePage::QueueAutomaticDefaults(true);
			PerformancePage::ApplyStartupDefaults();
			Require(PerformancePage::Status()["selected"] == "Automatic" && !streaming.IsPerformanceToggleEnabled() &&
						streaming.settings["preset"] == Name(machine.textures) && sky.settings["preset"] == Name(machine.rendering) &&
						upscaling.settings["qualityMode"] == (machine.rendering == Tier::Performance ? 4 : machine.rendering == Tier::Balanced ? 3 :
																																				 2),
				"Automatic must apply hardware tiers and upscaling with streaming left off");
			const auto preset = StreamingTextures::MakePreset(streaming.settings["preset"].get<std::string>(), hardware, {});
			Require(preset.options.ramCacheMiB == (ram >= 64 ? 4096u : ram >= 32 ? 2048u :
																				   1024u) &&
						preset.modes.continuous == (machine.textures != Tier::Quality) && preset.modes.onPressure == (machine.textures == Tier::Quality),
				"disabled streaming retains the correct RAM cache size and VRAM-based trigger policy");
			Require(PerformanceTuningRenderer::SetFeatureEnabled(&streaming, true), "manually enabling the assigned streaming preset must succeed");
			const auto enabledSettings = streaming.settings;
			PerformancePage::ApplyStartupDefaults();
			Require(streaming.settings == enabledSettings && streaming.settings["preset"] == Name(machine.textures),
				"manual opt-in must retain assigned tuning and survive subsequent startup checks");
		}
	}
	for (const auto name : TierNames) {
		Require(PerformancePage::Apply(name)["accepted"] && !streaming.IsPerformanceToggleEnabled() && streaming.settings["preset"].get<std::string>() == name,
			"explicit global presets must prepare their own streaming tier while switching it off");
	}
	for (const auto version : { 1, 2 }) {
		for (const bool enabled : { false, true }) {
			auto profile = json{ { "version", version }, { "base", "Balanced" },
				{ "choices", { { "features", { { "TextureStreaming", enabled } } }, { "presets", { { "TextureStreaming", "Quality" } } } } } };
			if (version == 2)
				profile["settings"] = json::object();
			PerformancePage::Load({ { "Performance Profiles", profile } });
			Require(PerformancePage::Apply("MyPerformance")["accepted"] && streaming.IsPerformanceToggleEnabled() == enabled && streaming.settings["preset"] == "Quality",
				"personal profiles must override the new defaults with their saved streaming switch and preset");
		}
	}
	for (bool savedEnabled : { false, true })
		TestStreamingConflictInProfiles(sky, streaming, savedEnabled);
	TestUnavailableProfileFeatures();
	Feature::features = { &sky, &streaming, &upscaling };
	PerformancePage::Load(json::object());
	PerformanceTuningRenderer::configurations.clear();
	Feature::features.clear();
}

void TestSsgiPresets()
{
	using namespace SsgiPresetTest;
	ScreenSpaceGI feature;
	feature.settings.Enabled = false;
	Require(feature.GetPerformancePresetNames() == std::vector<std::string>{ "AO only", "AO + GI", "Reference" },
		"profile capture exposes all native SSGI presets in VR");
	for (const auto& name : feature.GetPerformancePresetNames()) {
		feature.recompileFlag = false;
		Require(feature.ApplyPerformancePreset(name) && feature.GetPerformancePresetName() == name &&
					!feature.settings.Enabled && feature.recompileFlag,
			"native profile presets preserve disabled state and match VR defaults");
		feature.settings.Enabled = true;
		Require(feature.ApplyPerformancePreset(name) && feature.settings.Enabled,
			"native profile presets preserve enabled state");
		feature.settings.Enabled = false;
	}
	feature.settings.ResourceProfile = feature.kResourceProfileFullGI;
	feature.ApplyPerformancePreset("AO only");
	Require(feature.settings.ResourceProfile == feature.kResourceProfileFullGI && feature.GetPerformancePresetName() == "AO only",
		"AO effect presets retain full resources and remain selected");
	feature.settings.EnableFoveated = true;
	feature.settings.EnableGI = true;
	Require(feature.GetPerformancePresetName() == "AO only" &&
				!ScreenSpaceGIFoveation::Resolve(feature.settings, true).IsActive(),
		"AO sampling preset labels cannot admit masked AO when Visuals requests GI");
	feature.settings.EnableGI = false;
	Require(ScreenSpaceGIFoveation::Resolve(feature.settings, true).IsActive() && feature.settings.EnableFoveated,
		"restoring compatible AO reactivates the saved FOV request only in VR");
	feature.settings.ResourceProfile = feature.kResourceProfileAOOnly;
	Require(feature.ResolveAutomaticPerformancePreset("AO + GI") == "AO only",
		"Automatic respects an explicit AO-only resource choice");
	feature.ApplyPerformancePreset(feature.ResolveAutomaticPerformancePreset("AO + GI"));
	Require(!feature.settings.EnableGI && feature.settings.ResourceProfile == feature.kResourceProfileAOOnly,
		"Automatic cannot re-enable GI resources");
	feature.ApplyPerformancePreset("AO + GI");
	Require(feature.settings.EnableGI && feature.settings.ResourceProfile == feature.kResourceProfileFullGI,
		"explicit GI presets request full resources");
	feature.recompileFlag = false;
	const auto before = feature.GetPerformancePresetName();
	Require(!feature.ApplyPerformancePreset("Unknown") && feature.GetPerformancePresetName() == before && !feature.recompileFlag,
		"an unknown preset preserves settings and shader state");

	for (int preset = 0; preset < 3; ++preset) {
		ScreenSpaceGI::Settings settings;
		settings.Enabled = false;
		settings.EnableAdaptiveSampling = false;
		settings.ExperimentalOCUEffectFoveation = true;
		settings.EnableExperimentalSpecularGI = true;
		settings.EnableTemporalDenoiser = true;
		settings.VRCullDistance = 17;
		settings.AOPower = .5f;
		const auto apply = preset == 0 ? ApplyAOOnlyPreset : preset == 1 ? ApplyAOGIPreset :
		                                                                   ApplyReferencePreset;
		const auto matches = preset == 0 ? IsAOOnlyPreset : preset == 1 ? IsAOGIPreset :
		                                                                  IsReferencePreset;
		apply(settings);
		Require(!settings.Enabled && matches(settings), "SSGI preset must match after application and preserve Enabled");
		settings.EnableGI = !settings.EnableGI;
		settings.EnableExperimentalSpecularGI = !settings.EnableExperimentalSpecularGI;
		settings.AOPower = .5f;
		settings.ResourceProfile = settings.ResourceProfile == ScreenSpaceGI::kResourceProfileFullGI ? ScreenSpaceGI::kResourceProfileAOOnly : ScreenSpaceGI::kResourceProfileFullGI;
		Require(matches(settings), "appearance and resource dependencies must not invalidate sampling quality");
		settings.CenterFullResMaskScale = .7f;
		Require(matches(settings), "Derived shared FOV cache must not invalidate a preset");
		settings.ExperimentalOCUEffectFoveation = true;
		Require(!matches(settings), "Experimental OCU sampling must invalidate the preset");
		apply(settings);
		settings.EnableAdaptiveSampling = false;
		Require(!matches(settings), "Changed adaptive sampling must invalidate the preset");
		apply(settings);
		settings.EnableTemporalDenoiser = true;
		Require(!matches(settings), "Changed denoising must invalidate the preset");
	}
}

void TestAutomaticPresets()
{
	using Util::Hardware::Tier;
	using namespace MenuUI;
	Util::Hardware::Assessment hardware;
	hardware.rendering = Tier::Quality;
	hardware.textureMemory = Tier::Performance;
	Require(PerformancePresets::Resolve("Skylighting", "Automatic", hardware) == "Quality" &&
				PerformancePresets::Resolve("TextureStreaming", "Automatic", hardware) == "Performance",
		"render and memory tiers must remain independent");
	Require(PerformancePresets::Resolve("ScreenSpaceGI", "Automatic", hardware) == "AO only", "Automatic uses the VR resource profile");
	for (const auto tier : { Tier::Performance, Tier::Balanced, Tier::Quality }) {
		const auto profile = PerformanceProfiles::BuiltIn("Automatic", tier);
		Require(PerformanceProfiles::ValidateChoices(profile) && profile["features"]["TextureStreaming"] == false &&
					profile["presets"]["TextureStreaming"] == "Automatic",
			"Automatic leaves streaming off while retaining centralized feature tier resolution");
		auto assessed = hardware;
		assessed.rendering = tier;
		const auto native = PerformancePresets::Resolve("ScreenSpaceGI", "Automatic", assessed);
		const auto manual = PerformanceProfiles::BuiltIn(Util::Hardware::Name(tier), tier);
		Require(manual["features"]["TextureStreaming"] == false && manual["presets"]["TextureStreaming"] == Util::Hardware::Name(tier),
			"manual global presets leave streaming off and retain their class-specific tuning");
		Require(manual["presets"]["ScreenSpaceGI"].get<std::string>() == native, "manual tiers and Automatic share the VR SSGI policy");
		SsgiPresetTest::ScreenSpaceGI gi;
		Require(gi.ApplyPerformancePreset(native), "resolved SSGI preset must be supported by the native feature");
		Require(gi.settings.ResolutionMode == 0 && !gi.settings.EnableGI &&
					gi.settings.ResourceProfile == gi.kResourceProfileAOOnly,
			"VR tiers select full-resolution AO; effect presets retain platform resource defaults");
	}
	PerformanceProfiles::UserProfile vrUser;
	vrUser.base = "Quality";
	Require(vrUser.Resolve()["presets"]["ScreenSpaceGI"] == "AO only", "a personal VR profile inherits the safe Quality base");
	vrUser.choices["presets"]["ScreenSpaceGI"] = "AO + GI";
	Require(vrUser.Resolve()["presets"]["ScreenSpaceGI"] == "AO + GI", "explicit feature choices remain independent of the base");
	StreamingTextures::Options options;
	options.maximumSize = 1024;
	options.excludedPaths = StreamingTextures::PathExclusions({ "textures\\test.dds" });
	auto qualityWith16GiB = hardware;
	qualityWith16GiB.textureMemory = Tier::Balanced;
	const auto balancedStreaming = StreamingTextures::MakePreset(
		PerformancePresets::Resolve("TextureStreaming", "Automatic", qualityWith16GiB), qualityWith16GiB, options);
	Require(balancedStreaming.modes.continuous && !balancedStreaming.modes.onPressure && balancedStreaming.options.minimumSize == 512,
		"a Quality rendering GPU with Balanced VRAM keeps continuous streaming and Balanced texture sizes");
	for (auto ram : { 0u, 16u, 32u, 64u }) {
		hardware.ramClassGiB = ram;
		for (const auto name : Util::Hardware::TierNames) {
			const auto preset = StreamingTextures::MakePreset(name, hardware, options);
			StreamingTextures::ValidateOptions(preset.options);
			Require(preset.options.maximumReducedTextures == 0 && preset.options.maximumSize == 0 &&
						preset.options.excludedPaths == options.excludedPaths,
				"quality presets clear a prior size cap and retain exclusions, with automatic admission");
			Require(TextureStreamingPolicy::DesiredDrop(4096, 13, 4096.0, preset.maximumDrop, preset.options.minimumSize) == 0 &&
						TextureStreamingPolicy::CappedDrop(4096, 4096, 13, preset.options.maximumSize) == 0,
				"preset distance and cap policies must allow original detail when needed up close");
			Require(preset.modes.continuous == (name != "Quality") && preset.modes.onPressure == (name == "Quality"),
				"Quality streams under pressure only; Performance and Balanced stream continuously");
			Require(preset.options.ramCacheMiB == (ram >= 64 ? 4096u : ram >= 32 ? 2048u :
																   ram >= 16     ? 1024u :
																				   512u),
				"cache capacity follows host RAM");
			Require(name != "Performance" || preset.categories.Allows(StreamingTextures::KnownCategories), "Performance must enable all validated streaming coverage");
			const auto distantDrop = [&](std::uint32_t category) {
				return preset.categories.Allows(category) ? TextureStreamingPolicy::DesiredDrop(4096, 13, 1.0, preset.maximumDrop,
																StreamingTextures::MinimumSizeForCategories(preset.options, category)) :
				                                            0u;
			};
			Require(distantDrop(0) == (name == "Quality" ? 2u : 3u) &&
						distantDrop(StreamingTextures::Characters) == (name == "Performance" ? 2u : 0u) &&
						distantDrop(StreamingTextures::Clothing) == (name == "Quality" ? 0u : 2u),
				"distance streaming retains 512 world detail and 1K actor detail, with Quality and protected categories unchanged");
		}
	}
	Feature sky("Skylighting"), streaming("TextureStreaming");
	Feature::features = { &sky, &streaming };
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	FeaturePresets::Load(json::object());
	Require(FeaturePresets::Apply(sky, "Automatic") && FeaturePresets::Selected(sky) == "Automatic" && sky.settings["preset"] == "Quality", "Automatic applies native rendering preset");
	Require(FeaturePresets::Apply(streaming, "Automatic") && streaming.settings["preset"] == "Performance", "streaming resolves by VRAM");
	Feature constrained("ScreenSpaceGI");
	constrained.automaticPresetOverride = "AO only";
	Require(FeaturePresets::Apply(constrained, "Automatic") && constrained.settings["preset"] == "AO only" &&
				FeaturePresets::Selected(constrained) == "Automatic",
		"automatic application and selection use the same feature resource constraint");
	Require(FeaturePresets::Apply(constrained, "AO + GI") && constrained.settings["preset"] == "AO + GI",
		"explicit native presets remain available despite an automatic resource constraint");
	const auto automaticSettings = sky.settings;
	const auto readsBeforeDraw = sky.presetReads;
	FeaturePresets::Draw(sky, "Native preset test");
	Require(presetStyle && presetCards.size() == sky.GetPerformancePresetNames().size() &&
				std::ranges::none_of(presetCards, [](const auto& card) { return card.name == "Automatic"; }) &&
				presetCards[2].name == "Quality" && presetCards[2].selected && sky.presetReads == readsBeforeDraw + 1,
		"Automatic highlights the native card with standard preset styling and only one native match calculation");
	presetClick = 2;
	FeaturePresets::Draw(sky, "Native preset test");
	Require(FeaturePresets::Selected(sky).empty() && sky.settings == automaticSettings,
		"clicking the resolved Automatic card deselects without changing settings");
	presetClick = 0;
	FeaturePresets::Draw(sky, "Native preset test");
	Require(FeaturePresets::Selected(sky) == "Performance", "native cards still apply explicit feature presets");
	PerformanceTuningRenderer::busy = true;
	presetClick = 2;
	FeaturePresets::Draw(sky, "Native preset test");
	Require(std::ranges::none_of(presetCards, [](const auto& card) { return card.enabled; }) &&
				FeaturePresets::Selected(sky) == "Performance",
		"measurement ownership blocks native preset cards");
	PerformanceTuningRenderer::busy = false;
	presetClick = -1;
	Require(FeaturePresets::Apply(sky, "Automatic"), "Automatic can restore its native preset after a manual selection");
	sky.settings["tint"] = 0.3;
	const auto saved = FeaturePresets::Save();
	const auto custom = sky.settings;
	FeaturePresets::Load(saved);
	Require(sky.settings == custom && FeaturePresets::Selected(sky) == "Automatic", "loading selection metadata must not overwrite manual settings");
	FeaturePresets::Clear(sky);
	const auto deselected = FeaturePresets::Save();
	FeaturePresets::Load(deselected);
	Require(FeaturePresets::Selected(sky).empty() && sky.settings == custom, "deselection survives reload without changing values");
	Require(!FeaturePresets::Apply(sky, "Invalid") && sky.settings == custom, "unknown presets fail without changing settings");
	FeaturePresets::Apply(sky, "Automatic");
	sky.settings["preset"] = "Custom";
	Require(FeaturePresets::Selected(sky).empty(), "manual quality edits clear the feature highlight");
	Require(FeaturePresets::Save()["Skylighting"] == "Automatic" && FeaturePresets::Status()["Skylighting"] == "",
		"temporary weather or quality overrides must not erase saved selection metadata");
	FeaturePresets::Load(saved);
	sky.settings = custom;
	Require(FeaturePresets::Selected(sky) == "Automatic", "a retained selection resumes matching after an override ends");
	FeaturePresets::LoadFeature(sky, json{ { "Performance Selection", { { "features", { { "Skylighting", "" } } } } } });
	Require(FeaturePresets::Selected(sky).empty() && FeaturePresets::Selected(streaming) == "Automatic" && sky.settings == custom,
		"scoped load restores only its selection without applying a preset");
	FeaturePresets::LoadFeature(sky, json::object());
	Require(FeaturePresets::Selected(sky) == "Quality", "legacy feature saves without selection metadata infer their native preset");
	FeaturePresets::Load(json::object());
	Util::Hardware::testHardware.reset();
	Require(FeaturePresets::Apply(sky, "Automatic") && sky.settings["preset"] == "Performance", "missing hardware must fail conservatively");
	auto& upscaling = globals::features::upscaling;
	Feature::features.push_back(&upscaling);
	upscaling.rejectTransition = false;
	upscaling.compatibilityBlock = nullptr;
	Require(PerformancePage::Apply("Automatic")["accepted"] && PerformancePage::Status()["selected"] == "Automatic", "global Automatic is selectable");
	Require(PerformancePage::ApplyFeaturePreset("Skylighting", "Quality")["accepted"] && PerformancePage::Status()["selected"] == "Automatic", "global selection must allow an independent feature preset");
	sky.settings["tint"] = 0.91;
	Require(PerformancePage::ClearSelection()["accepted"] && PerformancePage::Status()["selected"] == "" && sky.settings["tint"] == 0.91, "global deselection preserves feature overrides");
	json savedSelection;
	PerformancePage::Save(savedSelection);
	const auto afterManual = sky.settings;
	PerformancePage::Load(savedSelection);
	Require(sky.settings == afterManual && PerformancePage::Status()["selected"] == "" && FeaturePresets::Selected(sky) == "Quality", "selection persistence does not reapply presets");
	auto legacySelection = savedSelection;
	legacySelection["Performance Selection"]["profile"] = "User defined";
	PerformancePage::Load(legacySelection);
	json normalized;
	PerformancePage::Save(normalized);
	legacySelection["Performance Selection"]["profile"] = "MyPerformance";
	Require(normalized == legacySelection && sky.settings == afterManual,
		"the legacy selection name must retain feature selections without reapplying them");
	PerformancePage::Load(savedSelection);
	const auto restores = sky.restores;
	Require(!PerformancePage::ApplyFeaturePreset("Skylighting", "Invalid")["accepted"] && sky.restores == restores && sky.settings == afterManual,
		"invalid preset requests must not capture or restore native resources");
	Require(PerformancePage::ApplyFeaturePreset("Skylighting", "")["accepted"] && sky.restores == restores && sky.settings == afterManual,
		"deselection changes only metadata");
	for (const auto& invalid : { json("bad"), json{ { "profile", 42 } }, json{ { "profile", "Unknown" } },
			 json{ { "features", { { "Skylighting", "Invalid" } } } }, json{ { "features", { { "Skylighting", false } } } } }) {
		auto malformed = savedSelection;
		malformed["Performance Selection"] = invalid;
		PerformancePage::Load(malformed);
		Require(sky.settings == afterManual && PerformancePage::Status()["selected"] == "" && FeaturePresets::Save().empty(),
			"malformed optional metadata must not reject or reset feature settings");
	}
	PerformancePage::Load(savedSelection);
	PerformanceTuningRenderer::busy = true;
	Require(!PerformancePage::ApplyFeaturePreset("Skylighting", "Performance")["accepted"] && sky.settings == afterManual, "measurements block individual preset mutations");
	PerformanceTuningRenderer::busy = false;
	globals::stateStorage.saving = true;
	Require(!PerformancePage::ApplyFeaturePreset("Skylighting", "Performance")["accepted"] && sky.settings == afterManual, "save/load boundaries block individual preset mutations");
	globals::stateStorage.saving = false;
	const auto previousStreaming = streaming.settings;
	const auto previousSelections = FeaturePresets::Save();
	upscaling.rejectTransition = true;
	upscaling.selections["qualityMode"] = 0;
	Require(!PerformancePage::Apply("Balanced")["accepted"] && streaming.settings == previousStreaming && FeaturePresets::Save() == previousSelections, "late global rejection restores streaming and selection metadata");
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	sky.settings["enabled"] = false;
	sky.rejectToggle = true;
	const auto beforeStartup = sky.settings;
	const auto beforeStartupSelections = FeaturePresets::Save();
	const auto beforeStartupUpscaling = upscaling.settings;
	const auto beforeStartupRestores = sky.restores;
	PerformancePage::QueueAutomaticDefaults(true);
	for (unsigned readiness = 0; readiness < 4; ++readiness) {
		Util::Hardware::testHardware.reset();
		if (readiness != 0) {
			auto incomplete = hardware;
			incomplete.inventory.hostReady = readiness == 2;
			incomplete.inventory.gpu.valid = readiness == 3;
			Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(incomplete);
		}
		PerformancePage::ApplyStartupDefaults();
		Require(sky.settings == beforeStartup && upscaling.settings == beforeStartupUpscaling &&
					FeaturePresets::Save() == beforeStartupSelections && sky.restores == beforeStartupRestores,
			"incomplete hardware must leave startup pending without settings or resource work");
	}
	hardware.inventory.hostReady = hardware.inventory.gpu.valid = true;
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	sky.rejectToggle = false;
	PerformancePage::ApplyStartupDefaults();
	Require(PerformancePage::Status()["selected"] == "Automatic" && sky.settings["preset"] == "Quality" &&
				upscaling.settings["qualityMode"] == 2 && streaming.settings["preset"] == "Performance" && streaming.settings["enabled"] == false,
		"startup must retain its pending request until the rendering GPU is ready and apply Ultra Quality upscaling");
	sky.settings = beforeStartup;
	FeaturePresets::Load(beforeStartupSelections);
	sky.rejectToggle = true;
	PerformancePage::QueueAutomaticDefaults(true);
	PerformancePage::ApplyStartupDefaults();
	Require(sky.settings == beforeStartup && FeaturePresets::Save() == beforeStartupSelections,
		"startup must roll back when a feature silently refuses its requested toggle");
	sky.rejectToggle = false;
	PerformancePage::QueueAutomaticDefaults(true);
	PerformancePage::ApplyStartupDefaults();
	Require(PerformancePage::Status()["selected"] == "Automatic" && sky.settings["preset"] == "Quality" &&
				streaming.settings["preset"] == "Performance" && streaming.settings["enabled"] == false,
		"fresh defaults wait for the published rendering and VRAM assessment");
	sky.settings["preset"] = "Custom";
	upscaling.settings["qualityMode"] = 0;
	PerformancePage::ApplyStartupDefaults();
	Require(sky.settings["preset"] == "Custom" && upscaling.settings["qualityMode"] == 0,
		"resource recreation never reapplies automatic defaults over manual feature or upscaling edits");
	hardware.inventory.gpu.valid = false;
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	PerformancePage::QueueAutomaticDefaults(true);
	PerformancePage::ApplyStartupDefaults();
	PerformancePage::QueueAutomaticDefaults(false);
	hardware.inventory.gpu.valid = true;
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	PerformancePage::ApplyStartupDefaults();
	Require(sky.settings["preset"] == "Custom" && upscaling.settings["qualityMode"] == 0,
		"saved settings hydration cancels pending defaults before later graphics readiness");
	FeaturePresets::Load(json::object());
	Feature::features.clear();
	upscaling.rejectTransition = false;
	Feature gi("ScreenSpaceGI");
	Feature::features = { &gi };
	hardware.rendering = hardware.textureMemory = Tier::Quality;
	Util::Hardware::testHardware = std::make_shared<const Util::Hardware::Assessment>(hardware);
	Require(PerformancePage::Apply("Quality")["accepted"] && gi.settings["preset"] == "AO only" && gi.settings["enabled"],
		"global Quality applies the VR AO-only preset and enables the feature");
	gi.settings["preset"] = "AO + GI";
	Require(PerformancePage::Apply("Automatic")["accepted"] && gi.settings["preset"] == "AO only",
		"global Automatic resolves VR Quality to AO only");
	gi.settings["preset"] = "AO + GI";
	PerformancePage::QueueAutomaticDefaults(true);
	PerformancePage::ApplyStartupDefaults();
	Require(gi.settings["preset"] == "AO only", "fresh Automatic startup defaults retain the VR AO-only resource contract");
	FeaturePresets::Load(json::object());
	Feature::features.clear();
}

int main()
{
	try {
		using namespace PerformanceProfiles;
		const std::array tiers{
			std::tuple{ "Performance", 4u, false, false },
			std::tuple{ "Balanced", 3u, true, false },
			std::tuple{ "Quality", 2u, true, true }
		};
		for (const auto& [name, quality, effects, gi] : tiers) {
			const auto choices = BuiltIn(name);
			Require(ValidateChoices(choices), "built-in profile contains only allowed choices");
			Require(choices.at("upscaling") == json{ { "upscaleMethod", 3 }, { "upscaleMethodNoDLSS", 2 },
												   { "qualityMode", quality }, { "dlssPreset", 1 }, { "fsr4RuntimeEnable", true } },
				"performance tiers retain vendor fallback and explicit quality choices");
			Require(choices.at("features") == json{ { "GrassCollision", effects }, { "ScreenSpaceGI", gi },
												  { "ScreenSpaceShadows", true }, { "Skylighting", effects }, { "TerrainBlending", true },
												  { "Wetterness", effects }, { "TextureStreaming", false } },
				"performance tiers retain feature switches");
			Require(choices.at("presets") == json{ { "Skylighting", name }, { "Wetterness", name },
												 { "TextureStreaming", name }, { "ScreenSpaceGI", "AO only" } },
				"quality choices preserve the VR AO-only resource contract");
		}
		UserProfile user;
		user.choices = { { "features", { { "ScreenSpaceGI", false } } }, { "presets", { { "Skylighting", "Hoshipa" } } } };
		user.settings = { { "Skylighting", { { "enabled", false }, { "value", 0 }, { "extension", nullptr } } } };
		const auto resolved = user.Resolve();
		Require(resolved["features"]["ScreenSpaceGI"] == false, "false selections survive base composition");
		Require(resolved["presets"]["Skylighting"] == "Hoshipa", "named feature preset replaces the base selection");
		Require(resolved["presets"]["Wetterness"] == "Balanced", "unmodified selections inherit the base");
		UserProfile loaded;
		Require(UserProfile::Validate(user.Save()) && loaded.Load(user.Save()) && loaded.Save() == user.Save(), "saved user profile round-trips");
		auto legacy = user.Save();
		legacy["version"] = 1;
		legacy.erase("settings");
		Require(UserProfile::Validate(legacy) && loaded.Load(legacy) && loaded.settings.empty() && loaded.choices == user.choices,
			"version one profiles remain readable without a settings snapshot");
		const auto previous = loaded.Save();
		auto missingSnapshot = previous;
		missingSnapshot.erase("settings");
		missingSnapshot["unknown"] = json::object();
		Require(!UserProfile::Validate(missingSnapshot) && !loaded.Load(missingSnapshot) && loaded.Save() == previous, "version two requires its settings field, not an arbitrary fourth field");
		for (const auto& patch : { json{ { "version", 3 } }, json{ { "settings", nullptr } },
				 json{ { "settings", json::array() } }, json{ { "base", "Automatic" } } }) {
			auto invalid = previous;
			invalid.update(patch);
			const auto original = invalid;
			Require(!UserProfile::Validate(invalid) && !loaded.Load(invalid) && invalid == original && loaded.Save() == previous,
				"validation and loading reject unsupported profiles without changing source or active state");
		}
		Require(!ValidateSettings(json{ { std::string("bad\0key", 7), true } }), "embedded nulls in setting names are rejected");
		for (const auto& invalid : {
				 json{ { "appearance", { { "brightness", 2 } } } },
				 json{ { "features", { { "Wetterness", { { "brightness", 2 } } } } } },
				 json{ { "presets", { { "Skylighting", { { "ProbeFieldSize", 512 } } } } } },
				 json{ { "upscaling", { { "sharpnessDLSS", 1 } } } },
				 json{ { "upscaling", { { "qualityMode", -1 } } } },
				 json{ { "upscaling", { { "qualityMode", 7 } } } },
				 json{ { "upscaling", { { "qualityMode", 2.0 } } } },
				 json{ { "features", { { "Skylighting", 1 } } } } }) {
			Require(!ValidateChoices(invalid), "visual, unchecked or incorrectly typed settings are rejected");
			auto document = previous;
			document["choices"] = invalid;
			Require(!UserProfile::Validate(document) && !loaded.Load(document) && loaded.Save() == previous, "invalid input preserves the last valid profile");
		}
		auto recursive = previous;
		recursive["base"] = "User defined";
		Require(!loaded.Load(recursive), "a user profile cannot inherit from itself");
		Require(!ValidateChoices(json{ { "upscaling", { { "qualityMode", UINT64_MAX } } } }), "oversized integers are rejected");
		Require(!ValidateChoices(json{ { "features", { { "Upscaling", false } } } }), "upscaling cannot bypass its selection boundary as a feature toggle");
		Require(!ValidateChoices(json{ { "presets", { { "Skylighting", "" } } } }), "empty preset names are rejected");
		TestProfileApplication();
		TestTransactionTimingFeedback();
		TestAutomaticPresets();
		TestSavedSettingsSurviveAutomaticDetection();
		TestDetectedHardwareWithStreamingOff();
		TestSsgiPresets();
		TestSsgiVisualsAndNativePresets();
		TestHistoricalSsgiPerformanceProfiles();
		TestBypassedSsgiRequestInVRProfiles();
		std::cout << "Performance profile policy and unified-tier checks passed\n";
		return 0;
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
