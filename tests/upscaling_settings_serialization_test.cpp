#include "Features/Upscaling/FSRTemporalTuningSerialization.h"
#include "Features/Upscaling/FoveatedMaskCalibrationJson.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/PipelinePolicy.h"
#include "Features/Upscaling/NeuralRendering/Style.h"

#include <cstdlib>
#include <filesystem>
#include <format>
#include <fstream>
#include <iostream>
#include <tuple>

using uint = unsigned;
using json = nlohmann::json;
namespace REL
{
	struct Module
	{
		static inline bool vr = true;
		static bool IsVR() { return vr; }
	};
}
namespace logger
{
	template <class... Args>
	void warn(const char*, Args&&...)
	{}
}
struct Upscaling
{
#include "upscaling_settings_enums.h"
#include "upscaling_settings_members.h"
#include "upscaling_settings_sharpener.h"
};
#include "upscaling_settings_serialization_under_test.h"

void Check(bool condition, const char* message)
{
	if (!condition) {
		std::cerr << message << '\n';
		std::exit(1);
	}
}

void VerifyUnifiedPresetReload(const std::filesystem::path& root)
{
	for (const auto tier : { "Performance", "Balanced", "Quality" }) {
		const auto path = root / "MGO-Presets" /
		                  (std::string("CSX Unified- ") + tier + " - Press END on PC to Customize") /
		                  "SKSE/Plugins/CommunityShaders/SettingsUser.json";
		std::ifstream input(path);
		Check(input.is_open(), "Unified preset is missing");
		const auto preset = json::parse(input);
		Upscaling::Settings live;
		live.neuralRenderingEnabled = true;
		live.neuralRenderingGuidedReconstruction = false;
		live.neuralRenderingConfidenceRejectionPercent = 50;
		live.neuralRenderingFaceDetailProtectionPercent = 50;
		live.neuralRenderingPeripheralCompressionPercent = 0;
		live.neuralRenderingPauseInCombat = false;
		live.neuralRenderingNetwork = 1;
		const auto& upscaling = preset.at("Upscaling");
		auto restored = upscaling.get<Upscaling::Settings>();
		if (NeuralRendering::RenderingSettings(upscaling).empty())
			NeuralRendering::CopyRenderingSettings(restored, live);
		Check(!restored.neuralRenderingEnabled, "Legacy preset loading must disable NR before feature loading");
		const auto rendering = NeuralRendering::PersistentRenderingSettings(preset.at("Neural Rendering").at("rendering"));
		json merged = restored;
		for (const auto& [name, value] : rendering.items()) {
			Check(name.starts_with("neural") && merged.contains(name), "Strict NR reader received an unknown key");
			merged[name] = value;
		}
		restored = merged.get<Upscaling::Settings>();
		NeuralRendering::ValidateRenderingSettingsNormalization(rendering, json(restored));
		Check(!restored.neuralRenderingEnabled && restored.neuralRenderingGuidedReconstruction &&
				  restored.neuralRenderingConfidenceRejectionPercent == 0 && restored.neuralRenderingFaceDetailProtectionPercent == 0 &&
				  restored.neuralRenderingPeripheralCompressionPercent == 100 && restored.neuralRenderingPauseInCombat &&
				  restored.neuralRenderingNetwork == 0,
			"Reloading a unified preset retained previous NR settings");
	}
}

int main(int argc, char** argv)
{
	if (argc == 2) {
		try {
			VerifyUnifiedPresetReload(argv[1]);
		} catch (const std::exception& error) {
			std::cerr << error.what() << '\n';
			return 1;
		}
		std::cout << "Unified preset NR reload passed\n";
		return 0;
	}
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
	for (bool vr : { false, true }) {
		REL::Module::vr = vr;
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
		Check(!settings.foveatedPeripheryMaskVisualization, "Defaults must not enable visualization");
	}
	std::cout << "Upscaling settings serialization passed\n";
}
