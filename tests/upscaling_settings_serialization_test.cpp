#include "legacy_preset_fixtures.h"
#include "upscaling_settings_fixture.h"

#include "Features/Upscaling/Foveation/SettingsKeys.h"
#include "Presets/SettingsDomains.h"
#include <cstdlib>
#include <iostream>
#include <limits>

namespace Presets
{
#include "presets_complete_map_under_test.h"
#include "presets_overlay_under_test.h"
}
#include "managed_feature_settings_overlay_under_test.h"

void Check(bool condition, const char* message)
{
	if (!condition) {
		std::cerr << message << '\n';
		std::exit(1);
	}
}

#include "foveated_settings_scope_test.h"

void CheckManagedFovLayerMigration()
{
	using namespace FoveatedMaskCalibration;

	for (const bool shared : { false, true }) {
		for (const bool explicitFlag : { false, true }) {
			Upscaling::Settings legacy;
			legacy.foveatedDisableOuterFeather = false;
			legacy.foveatedCenterArea = .8f;
			legacy.foveatedCenterHorizontalScale = 1.4f;
			legacy.foveatedLeftEyeMaskOffsetX = .06f;
			legacy.periphery_taa_enable = true;
			legacy.periphery_taa_center_area = .3f;
			legacy.periphery_taa_outer_scale = .9f;
			legacy.periphery_taa_center_blend_feather = .03f;
			legacy.sharpnessDLSS = .82f;
			if (shared) {
				legacy.foveatedCalibrationReference.version = kReferenceVersion;
				legacy.foveatedCalibrationReference.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
			}
			json personal = legacy;
			personal.erase("foveatedMaskSetup");
			personal.erase("sharpnessFSR");
			personal.erase("foveatedBlendFalloff");
			if (!shared)
				personal.erase("foveatedCalibrationReference");
			if (!explicitFlag)
				personal.erase("foveatedDisableOuterFeather");
			const auto original = personal;
			auto expected = personal.get<Upscaling::Settings>();
			json values = expected;
			values["sharpnessDLSS"] = .15f;
			values["sharpnessFSR"] = .55f;
			values["foveatedBlendFalloff"] = .71f;
			OverlayManagedFeatureSettings(values, personal, "Upscaling");
			expected.sharpnessFSR = .55f;
			expected.foveatedBlendFalloff = .71f;
			Check(values.get<Upscaling::Settings>() == expected && HasLegacyTaaProfile(expected),
				"Managed Visuals reload must retain migrated legacy geometry and unrelated author values");
			Check(personal == original, "Managed migration must leave the raw personal document unchanged");
			const auto first = values;
			OverlayManagedFeatureSettings(values, personal, "Upscaling");
			Check(values == first, "Reapplying a legacy personal layer must be idempotent");
			OverlayManagedFeatureSettings(values, { { "foveatedDisableOuterFeather", false } }, "Upscaling");
			Check(values == first && HasLegacyTaaProfile(values.get<Upscaling::Settings>()),
				"A partial retired flag must not invalidate an already hardened legacy snapshot");
			auto frozen = legacy;
			frozen.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(frozen, shared);
			auto explicitSnapshot = values;
			OverlayManagedFeatureSettings(explicitSnapshot,
				{ { "foveatedDisableOuterFeather", false }, { "foveatedMaskSetup", frozen.foveatedMaskSetup },
					{ "periphery_taa_outer_scale", frozen.periphery_taa_outer_scale } },
				"Upscaling");
			Check(explicitSnapshot.get<Upscaling::Settings>() == expected,
				"An explicit legacy snapshot patch must retain its old flag until native geometry validation and migration");

			auto modern = expected;
			modern.foveatedMaskSetup = CaptureSetupConfirmation(modern);
			InheritFovOnlyBoundary(modern);
			const json confirmed = modern;
			OverlayManagedFeatureSettings(values, confirmed, "Upscaling");
			Check(values.get<Upscaling::Settings>() == modern && !values["foveatedMaskSetup"].contains("legacyTaa"),
				"A confirmed personal mask must replace, not merge with, retired legacy metadata");
			const auto footerLegacy = FeatureSettingsScope::MergeSection("VR", "Upscaling", values, personal).get<Upscaling::Settings>();
			Check(HasLegacyTaaProfile(footerLegacy) && footerLegacy.foveatedMaskSetup == expected.foveatedMaskSetup &&
					  footerLegacy.foveatedDisableOuterFeather && footerLegacy.periphery_taa_outer_scale == expected.periphery_taa_outer_scale,
				"VR footer loading an old cohort must replace modern confirmation before native legacy migration");
			const auto retained = values;
			auto bad = personal;
			bad["periphery_taa_outer_scale"] = -1;
			bool rejected = false;
			try {
				OverlayManagedFeatureSettings(values, bad, "Upscaling");
			} catch (const std::exception&) {
				rejected = true;
			}
			Check(rejected && values == retained, "A malformed managed legacy mask must reject before mutating merged values");
		}
	}
	Upscaling::Settings fitted;
	fitted.foveatedCenterArea = .7f;
	fitted.foveatedCenterHorizontalScale = 1.2f;
	fitted.foveatedOuterBlendFeather = .08f;
	fitted.foveatedMaskSetup = CaptureSetupConfirmation(fitted);
	fitted.periphery_taa_enable = true;
	InheritFovOnlyBoundary(fitted);
	const json baseline = fitted;
	auto retainedHardBoundary = baseline;
	OverlayManagedFeatureSettings(retainedHardBoundary, { { "foveatedDisableOuterFeather", false } }, "Upscaling");
	Check(retainedHardBoundary == baseline && HasFovOnlySetup(retainedHardBoundary.get<Upscaling::Settings>()),
		"A partial retired flag must preserve a confirmed modern hard boundary without fabricating setup");
	for (const json invalid : { json(nullptr), json(0), json(1.0), json("false") }) {
		bool rejected = false;
		try {
			OverlayManagedFeatureSettings(retainedHardBoundary, { { "foveatedDisableOuterFeather", invalid } }, "Upscaling");
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected && retainedHardBoundary == baseline, "Malformed retired flag patches must reject atomically");
	}
	for (const json patch : { json{ { "sharpnessDLSS", .75f } }, json{ { "periphery_taa_center_blend_feather", .02f } },
			 json{ { "periphery_taa_center_area", .4f } }, json{ { "foveatedLeftEyeMaskOffsetX", .04f } } }) {
		auto expected = baseline;
		Presets::Overlay(expected, patch);
		auto actual = baseline;
		OverlayManagedFeatureSettings(actual, patch, "Upscaling");
		Check(actual == expected && actual.get<Upscaling::Settings>() == expected.get<Upscaling::Settings>(),
			"Partial personal fields must inherit the existing mask instead of constructing geometry from defaults");
	}
	json independent = fitted;
	independent.erase("foveatedMaskSetup");
	independent.erase("foveatedCalibrationReference");
	independent.erase("foveatedOuterBlendFeather");
	auto inherited = baseline;
	OverlayManagedFeatureSettings(inherited, independent, "Upscaling");
	Check(HasLegacyTaaProfile(inherited.get<Upscaling::Settings>()) && inherited["foveatedOuterBlendFeather"] == .08f,
		"An omitted legacy feather must inherit the author's remembered metadata when capturing compatibility");
	json other{ { "nested", { { "base", 1 }, { "override", 1 } } } };
	OverlayManagedFeatureSettings(other, { { "nested", { { "override", 2 } } } }, "OtherFeature");
	Check(other == json{ { "nested", { { "base", 1 }, { "override", 2 } } } },
		"Other features must retain recursive managed-profile overlay semantics");
}

struct FeatureLoadFixture
{
	Upscaling::Settings settings;
	unsigned resets = 0;
	const char* GetName() const { return "Upscaling"; }
	void LoadSettings(json& value) { from_json(value, settings); }
	void RestoreDefaultSettingsForLoad()
	{
		settings = {};
		++resets;
	}
	void Load(json o_json)
	{
#include "feature_settings_load_under_test.h"
	}
};

void CheckLegacyTaaMigration()
{
	using namespace FoveatedMaskCalibration;

	Upscaling::Settings legacy;
	legacy.foveatedVendorDispatch = true;
	legacy.foveatedDisableOuterFeather = false;
	legacy.foveatedCenterArea = 0.8f;
	legacy.periphery_taa_enable = true;
	legacy.periphery_taa_center_area = 0.3f;
	legacy.periphery_taa_outer_scale = 0.9f;
	legacy.periphery_taa_center_blend_feather = 0.03f;
	legacy.foveatedCenterHorizontalScale = 1.4f;
	legacy.foveatedLeftEyeMaskOffsetX = 0.06f;
	legacy.foveatedRightEyeMaskOffsetY = -0.02f;
	json old = legacy;
	old.erase("foveatedMaskSetup");
	old.erase("foveatedCalibrationReference");
	auto loaded = old.get<Upscaling::Settings>();
	Check(HasLegacyTaaProfile(loaded) && HasPeripheryTaaSetup(loaded) && !HasFovOnlySetup(loaded),
		"An old TAA profile must remain available without inventing user confirmation");
	Check(loaded.foveatedDisableOuterFeather && loaded.foveatedMaskSetup.legacyTaa.disableOuterFeather,
		"Legacy outer fading must migrate to the enforced hard boundary");
	{
		auto missingFlag = old;
		missingFlag.erase("foveatedDisableOuterFeather");
		Check(missingFlag.get<Upscaling::Settings>() == loaded,
			"A missing old flag must migrate with the same legacy convention as an explicit false value");
		auto frozen = legacy;
		frozen.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(frozen, false);
		Check(json(frozen).get<Upscaling::Settings>() == loaded,
			"A previously frozen independent legacy profile must migrate without changing its outer geometry");
	}
	for (int repeat = 0; repeat != 3; ++repeat) {
		InheritFovOnlyBoundary(loaded);
		Check(loaded.periphery_taa_enable && loaded.periphery_taa_center_area == 0.3f &&
				  loaded.periphery_taa_outer_scale == 0.9f && loaded.foveatedCenterArea == 0.8f &&
				  GetInnerFeather(loaded) == 0.03f && loaded.foveatedLeftEyeMaskOffsetX == 0.06f &&
				  loaded.foveatedRightEyeMaskOffsetY == -0.02f,
			"Loading must preserve the small vendor centre, independent outer boundary, feather and offsets");
		const json saved = loaded;
		const auto restored = saved.get<Upscaling::Settings>();
		Check(restored == loaded, "The migrated profile must survive save/reload without progressive changes");
		loaded = restored;
	}
	for (bool enabled : { false, true }) {
		loaded.periphery_taa_enable = enabled;
		InheritFovOnlyBoundary(loaded);
		Check(HasLegacyTaaProfile(loaded) && loaded.periphery_taa_enable == enabled,
			"Explicit mode switches must not lose the saved compatibility profile");
	}
	for (unsigned version : { 1u, 2u, FoveatedMaskCalibration::kReferenceVersion }) {
		auto calibrated = old;
		Reference reference;
		reference.version = FoveatedMaskCalibration::kReferenceVersion;
		reference.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		reference.peripheryTaa = true;
		calibrated["foveatedCalibrationReference"] = reference;
		calibrated["foveatedCalibrationReference"]["version"] = version;
		Check(!calibrated.get<Upscaling::Settings>().foveatedMaskSetup.legacyTaa.sharedBoundary,
			"Expiring old TAA calibration must not change its independent mask convention");
		calibrated["foveatedCalibrationReference"]["peripheryTaa"] = false;
		if (version == 1) {
			auto retained = loaded;
			bool rejected = false;
			try {
				from_json(calibrated, retained);
			} catch (const std::exception&) {
				rejected = true;
			}
			Check(rejected && retained == loaded, "Ambiguous old layouts must not guess eye positions or replace working settings");
			FeatureLoadFixture feature{ loaded };
			feature.Load({ { "Upscaling", calibrated } });
			Check(feature.settings == loaded && feature.resets == 0, "Feature loading must retain settings on ambiguous legacy layouts");
		} else {
			const auto shared = calibrated.get<Upscaling::Settings>();
			Check(shared.foveatedMaskSetup.legacyTaa.sharedBoundary && shared.foveatedDisableOuterFeather &&
					  HasLegacyTaaProfile(shared) && shared.periphery_taa_outer_scale == legacy.foveatedCenterArea &&
					  shared.foveatedMaskSetup.legacyTaa.geometry == CaptureSetupConfirmation(legacy).geometry,
				"Unambiguous shared-boundary profiles must retain their newer eye-centre convention");
			Check(json(shared).get<Upscaling::Settings>() == shared,
				"A migrated shared boundary must be idempotent on save/reload");
			auto missingFlag = calibrated;
			missingFlag.erase("foveatedDisableOuterFeather");
			Check(missingFlag.get<Upscaling::Settings>() == shared,
				"An absent legacy flag must be validated before the shared boundary is hardened");
			calibrated["periphery_taa_center_area"] = 0.9f;
			bool rejected = false;
			try {
				(void)calibrated.get<Upscaling::Settings>();
			} catch (const std::exception&) {
				rejected = true;
			}
			Check(rejected, "Shared layouts must not bypass the inherited centre bounds during migration");
		}
	}
	for (const json version : { json(0), json(-1), json(2), json(1.0), json(0x100000001ULL), json(true) }) {
		json bad = loaded;
		bad["foveatedMaskSetup"]["legacyTaa"]["version"] = version;
		auto retained = loaded;
		bool rejected = false;
		try {
			from_json(bad, retained);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected && retained == loaded, "Compatibility versions must be checked before narrowing integers");
	}
	for (const auto& field : { "foveatedCenterArea", "periphery_taa_center_area", "periphery_taa_outer_scale",
			 "foveatedCenterHorizontalScale", "foveatedLeftEyeMaskOffsetX", "foveatedLeftEyeMaskOffsetY",
			 "foveatedRightEyeMaskOffsetX", "foveatedRightEyeMaskOffsetY",
			 "foveatedOuterBlendFeather", "periphery_taa_center_blend_feather" }) {
		json changed = loaded;
		changed[field] = changed.at(field).get<float>() + 0.01f;
		auto retained = loaded;
		bool rejected = false;
		try {
			from_json(changed, retained);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected && retained == loaded, "Edited compatibility geometry must reject atomically");
		changed["periphery_taa_enable"] = false;
		const auto editable = changed.get<Upscaling::Settings>();
		Check(!HasLegacyTaaProfile(editable) && !editable.periphery_taa_enable &&
				  json(editable).at(field) == changed.at(field),
			"Explicitly disabling TAA must allow editing the FOV-only profile on reload");
	}
	for (const float invalid : { std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
		auto unsafe = loaded;
		unsafe.periphery_taa_center_area = invalid;
		unsafe.foveatedMaskSetup.legacyTaa = CaptureLegacyTaaProfile(unsafe, false);
		Check(!HasLegacyTaaProfile(unsafe), "Non-finite compatibility snapshots must never authorize dispatch");
	}
	for (const auto invalid : { json(-1.0), json(2.0), json(nullptr), json("0.3") }) {
		auto bad = old;
		bad["periphery_taa_center_area"] = invalid;
		auto retained = loaded;
		bool rejected = false;
		try {
			from_json(bad, retained);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected && retained == loaded, "Malformed legacy dimensions must not replace valid settings");
	}
	FeatureLoadFixture feature{ loaded };
	for (const json malformed : { json(nullptr), json::object(), json{ { "version", 2 } } }) {
		json bad = loaded;
		bad["foveatedMaskSetup"]["legacyTaa"] = malformed;
		const auto warnings = logger::warnings;
		feature.Load({ { "Upscaling", bad } });
		Check(feature.settings == loaded && feature.resets == 0 && logger::warnings == warnings + 1,
			"Feature loading must report rejected migrations without resetting the working profile");
	}
	{
		json bad = loaded;
		bad["periphery_taa_center_area"] = 0.4f;
		feature.Load({ { "Upscaling", bad } });
		Check(feature.settings == loaded && feature.resets == 0, "Feature loading must retain settings on a frozen-geometry mismatch");
		feature.Load({ { "Upscaling", { { "neuralRenderingStyle", -1 } } } });
		Check(feature.resets == 1, "Unrelated invalid settings must retain the existing default-restoration policy");
		feature.Load(json::object());
		Check(feature.resets == 2, "Missing feature settings must still restore defaults");
	}
	json modern = legacy;
	loaded = modern.get<Upscaling::Settings>();
	InheritFovOnlyBoundary(loaded);
	Check(!loaded.periphery_taa_enable && !HasLegacyTaaProfile(loaded), "Modern unconfirmed settings must not enter compatibility mode");
	old["periphery_taa_enable"] = false;
	Check(!HasLegacyTaaProfile(old.get<Upscaling::Settings>()), "Legacy TAA-off settings must remain off");
	old["periphery_taa_enable"] = true;
	loaded = old.get<Upscaling::Settings>();
	loaded.periphery_taa_enable = false;
	loaded.foveatedMaskSetup = CaptureSetupConfirmation(loaded);
	InheritFovOnlyBoundary(loaded);
	Check(HasFovOnlySetup(loaded) && !HasLegacyTaaProfile(loaded), "Explicit new setup must retire compatibility");
}

void CheckStartupRenderTargets()
{
	Check(!json::object().get<Upscaling::Settings>().renderScaleStartupTargets, "Smaller startup targets must be opt-in");
	LegacyPresetFixtures::ForEach([](const auto&, const json& preset, const auto&) {
		auto values = preset.at("Upscaling");
		const json original = values.get<Upscaling::Settings>();
		Check(original.at("renderScaleStartupTargets") == false, "Legacy presets should start at native resolution");
		values["renderScaleStartupTargets"] = true;
		json optedIn = values.get<Upscaling::Settings>();
		Check(optedIn.at("renderScaleStartupTargets") == true, "Explicit startup opt-in must round-trip");
		optedIn["renderScaleStartupTargets"] = false;
		Check(optedIn == original, "Startup sizing must preserve the rest of the migrated profile");
	});
}

int main()
{
	CheckStartupRenderTargets();
	CheckLegacyTaaMigration();
	CheckManagedFovLayerMigration();
	TestFoveatedSettingsScope();
	for (unsigned style : { 0u, 1u, 2u, 3u }) {
		Upscaling::Settings settings;
		from_json({ { "neuralRenderingStyle", style } }, settings);
		Check(settings.neuralRenderingStyle == std::min(style, 2u) &&
				  json(settings).at("neuralRenderingStyle") == std::min(style, 2u),
			"Styles must round-trip and legacy style 3 must migrate to Cinematic");
	}
	for (const auto& invalid : { json(-1), json(4), json(1.0), json(true), json("Natural"), json(nullptr), json(0x100000002ULL) }) {
		Upscaling::Settings settings;
		bool rejected = false;
		try {
			from_json({ { "neuralRenderingStyle", invalid } }, settings);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected, "Invalid styles must not reach settings");
	}
	{
		Upscaling::Settings settings;
		from_json(json::object(), settings);
		Check(settings.neuralRenderingPressureResolutionEnabled && settings.neuralRenderingGuidedReconstruction &&
				  settings.neuralRenderingPauseInCombat &&
				  settings.neuralRenderingPeripheralCompressionPercent == 100 && settings.neuralRenderingModelResolutionPercent == 90 &&
				  settings.neuralRenderingPreset == 4 && settings.neuralRenderingIntensity == 1.75f &&
				  settings.neuralRenderingLocalTone == 1.25f && settings.neuralRenderingLocalStructure == 1.5f &&
				  settings.neuralRenderingSkinStructure == 1.3f && settings.neuralRenderingStyle == 1,
			"Missing NR settings must use the requested defaults");
	}
	for (bool enabled : { false, true }) {
		Upscaling::Settings settings;
		from_json({ { "neuralRenderingGuidedReconstruction", enabled } }, settings);
		Check(settings.neuralRenderingGuidedReconstruction == enabled && json(settings).at("neuralRenderingGuidedReconstruction") == enabled, "Guided option did not round-trip");
		from_json(json::object(), settings);
		Check(settings.neuralRenderingGuidedReconstruction, "Missing guided settings must enable automatic reconstruction below native resolution");
	}
	for (unsigned percent : { 0u, 1u, 20u, 99u, 100u }) {
		Upscaling::Settings settings;
		from_json({ { "neuralRenderingPeripheralCompressionPercent", percent } }, settings);
		Check(settings.neuralRenderingPeripheralCompressionPercent == percent && json(settings).at("neuralRenderingPeripheralCompressionPercent") == percent, "Compression percent did not round-trip");
	}
	for (unsigned percent : { 0u, 1u, 75u, 100u }) {
		Upscaling::Settings settings, restored;
		settings.neuralRenderingConfidenceRejectionPercent = percent;
		const auto saved = NeuralRendering::PersistentRenderingSettings(NeuralRendering::RenderingSettings(json(settings)));
		from_json(saved, restored);
		Check(saved.at("neuralRenderingConfidenceRejectionPercent") == percent &&
				  restored.neuralRenderingConfidenceRejectionPercent == percent,
			"Saved confidence rejection must survive loading independently of UI visibility");
		from_json(json::object(), restored);
		Check(restored.neuralRenderingConfidenceRejectionPercent == 0, "Missing confidence rejection must default off");
	}
	for (unsigned percent : { 0u, 1u, 75u, 100u }) {
		Upscaling::Settings settings;
		from_json({ { "neuralRenderingFaceDetailProtectionPercent", percent } }, settings);
		Check(settings.neuralRenderingFaceDetailProtectionPercent == percent && json(settings).at("neuralRenderingFaceDetailProtectionPercent") == percent,
			"Face protection did not round-trip");
		from_json(json::object(), settings);
		Check(settings.neuralRenderingFaceDetailProtectionPercent == 0, "Missing face protection must default off");
	}
	for (const auto invalid : { json(-1), json(101), json(0.5), json(true), json(nullptr), json("75"), json(std::uint64_t{ 1 } << 32) }) {
		Upscaling::Settings settings;
		settings.neuralRenderingFaceDetailProtectionPercent = 75;
		bool rejected = false;
		try {
			from_json({ { "neuralRenderingFaceDetailProtectionPercent", invalid } }, settings);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected && settings.neuralRenderingFaceDetailProtectionPercent == 75, "Invalid face protection mutated settings");
	}
	for (bool enabled : { false, true }) {
		Upscaling::Settings settings;
		from_json({ { "neuralRenderingPeripheralCompression", enabled } }, settings);
		Check(settings.neuralRenderingPeripheralCompressionPercent == (enabled ? 20u : 0u), "Legacy compression was not migrated");
		Check(!json(settings).contains("neuralRenderingPeripheralCompression"), "Legacy toggle was written alongside the slider");
	}
	for (const auto invalid : { json(-1), json(101), json(0.5), json(true), json(nullptr), json("20") }) {
		Upscaling::Settings settings;
		bool rejected = false;
		try {
			from_json({ { "neuralRenderingPeripheralCompressionPercent", invalid } }, settings);
		} catch (const std::exception&) {
			rejected = true;
		}
		Check(rejected, "Invalid compression reached settings");
	}

	for (bool enabled : { false, true }) {
		Upscaling::Settings settings;
		from_json({ { "neuralRenderingPauseInCombat", enabled } }, settings);
		Check(settings.neuralRenderingPauseInCombat == enabled && json(settings).at("neuralRenderingPauseInCombat") == enabled, "Combat pause did not round-trip");
		from_json(json::object(), settings);
		Check(settings.neuralRenderingPauseInCombat, "Missing combat settings must default on");
	}
	{

		Upscaling::Settings settings;
		settings.foveatedPeripheryMaskVisualization = true;
		settings.foveatedCenterArea = .65f;
		settings.foveatedLeftEyeMaskOffsetX = -.08f;
		settings.foveatedRightEyeMaskOffsetY = .06f;
		settings.foveatedDisableOuterFeather = true;
		settings.foveatedAutomaticMaskScaling = 85;
		settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(settings);
		settings.foveatedCalibrationReference.version = FoveatedMaskCalibration::kReferenceVersion;
		settings.foveatedCalibrationReference.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		settings.foveatedCalibrationReference.coveragePercent = 85;
		settings.periphery_taa_enable = true;
		json saved = settings;
		Check(!saved.contains("foveatedPeripheryMaskVisualization"), "Saving must omit the session-only preview");
		Check(settings.foveatedPeripheryMaskVisualization, "Saving must not end the live setup preview");
		auto expected = settings;
		expected.foveatedPeripheryMaskVisualization = false;
		for (const json legacy : { json(true), json(false), json(nullptr), json("true") }) {
			auto input = saved;
			input["foveatedPeripheryMaskVisualization"] = legacy;
			from_json(input, settings);
			Check(settings == expected, "Legacy preview values must be ignored without altering saved mask controls");
			Check(FoveatedMaskCalibration::HasFovOnlySetup(settings), "Loading must retain the user's mask setup confirmation");
			Check(input["foveatedPeripheryMaskVisualization"] == legacy, "Loading must not modify the source profile");
		}
		settings.foveatedPeripheryMaskVisualization = true;
		from_json(saved, settings);
		Check(settings == expected, "Loading settings must disable preview and retain the fitted mask");
		for (bool present : { false, true }) {
			auto oldBoundary = saved;
			if (present)
				oldBoundary["foveatedDisableOuterFeather"] = false;
			else
				oldBoundary.erase("foveatedDisableOuterFeather");
			from_json(oldBoundary, settings);
			Check(settings == expected && FoveatedMaskCalibration::HasFovOnlySetup(settings),
				"Retiring a saved outer fade must preserve the fitted geometry, reference, confirmation and inner controls");
			Check(json(settings).get<Upscaling::Settings>() == expected,
				"The enforced boundary and preserved calibration must survive another save/reload");
		}
		auto extended = saved;
		extended["foveatedAutomaticMaskScaling"] = 130;
		from_json(extended, settings);
		Check(settings.foveatedAutomaticMaskScaling == 100 && settings.foveatedCalibrationReference.version == 0,
			"Legacy coverage above the new maximum must expire its reference without rejecting the profile");
		Check(settings.foveatedCenterArea == expected.foveatedCenterArea && settings.foveatedMaskSetup == expected.foveatedMaskSetup,
			"Migrating the old coverage range must preserve the fitted geometry and user confirmation");
		for (bool automatic : { false, true }) {
			auto fsrProfile = saved;
			fsrProfile["fsr4RuntimeEnable"] = automatic;
			fsrProfile["fsr4RuntimeSelectionSchemaVersion"] = 0;
			from_json(fsrProfile, settings);
			Check(settings.fsr4RuntimeEnable == automatic, "loading old FSR settings must preserve either explicit preference");
		}
		from_json(json::object(), settings);
		Check(!settings.foveatedPeripheryMaskVisualization && settings.foveatedDisableOuterFeather,
			"Defaults must retain the hard boundary without enabling visualization");
	}
	std::cout << "Upscaling settings serialization passed\n";
}
