#include "Features/Upscaling/NeuralRendering/ColorPolicy.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "upscaling_settings_fixture.h"

#include <algorithm>
#include <array>
#include <cstdint>
#include <format>
#include <limits>
#include <nlohmann/json.hpp>
#include <source_location>
#include <stdexcept>
#include <string>
#include <string_view>
#include <utility>

namespace NeuralRendering::Color
{
	struct Registry
	{
		Configuration state{};
		unsigned changes = 0;
		static Registry& Instance()
		{
			static Registry value;
			return value;
		}
		Configuration Snapshot() const { return state; }
		bool Configure(const Settings& settings, const Experiments& experiments)
		{
			state.settings = settings;
			state.experiments = experiments;
			++changes;
			return true;
		}
	};
}
namespace globals::features
{
	struct RenderingBackend
	{
		nlohmann::json rendering = { { "neuralRenderingMode", 1 } };
		NeuralRendering::TuningLimits limits;
		unsigned resets = 0, applies = 0;
		bool accept = true;
		nlohmann::json GetNeuralRenderingConfiguration() const { return rendering; }
		bool ApplyNeuralRenderingConfiguration(const nlohmann::json& value, std::string& error)
		{
			++applies;
			if (!accept) {
				error = "retirement failed";
				return false;
			}
			auto merged = rendering;
			merged.update(value);
			auto candidate = merged.get<Upscaling::Settings>();
			limits.Sanitize(candidate);
			const nlohmann::json normalized = candidate;
			NeuralRendering::ValidateRenderingSettingsNormalization(value, normalized, limits);
			// Keep omitted fields observable without injecting the parser's defaults.
			for (auto& [name, field] : merged.items())
				field = normalized.at(name);
			rendering = std::move(merged);
			return true;
		}
		bool ResetNeuralRenderingConfiguration()
		{
			++resets;
			return accept;
		}
	} upscaling;
}
struct NeuralRenderingFeature
{
	void LoadSettings(nlohmann::json&);
	void LoadSettingsChecked(const nlohmann::json&);
	void SaveSettings(nlohmann::json&);
	void RestoreDefaultSettings();
};

#include "neural_feature_settings_under_test.h"

void TestSettingsEnvelopes(const auto& require)
{
	using Json = nlohmann::json;
	NeuralRenderingFeature feature;
	auto& backend = globals::features::upscaling;
	auto& colour = NeuralRendering::Color::Registry::Instance();
	backend = {};
	colour = {};
	const auto load = [&](Json& document, bool checked) {
		if (checked)
			feature.LoadSettingsChecked(document);
		else
			feature.LoadSettings(document);
	};

	Json renderingOnly = { { "schemaVersion", 1 }, { "rendering", { { "neuralRenderingEnabled", true }, { "neuralRenderingMode", 2 },
																	  { "neuralRenderingIntensity", 1.0 }, { "neuralRenderingLocalTone", 1.25 },
																	  { "neuralRenderingLocalStructure", 1.0 }, { "neuralRenderingSkinStructure", 1.0 },
																	  { "neuralRenderingModelResolutionPercent", 90 } } } };
	for (const bool checked : { false, true }) {
		backend.rendering = Json::object();
		colour.state.settings.detailStrength = 1.5f;
		const auto warnings = logger::warnings;
		load(renderingOnly, checked);
		require(logger::warnings == warnings && backend.rendering == renderingOnly.at("rendering"));
		require(colour.Snapshot().settings == NeuralRendering::Color::Settings{});
		Json roundTrip;
		feature.SaveSettings(roundTrip);
		require(roundTrip.at("rendering") == renderingOnly.at("rendering") && roundTrip.at("colour").is_object());
		backend.rendering = Json::object();
		feature.LoadSettingsChecked(roundTrip);
		require(backend.rendering == renderingOnly.at("rendering"));
	}

	const Json legacy = { { "schemaVersion", 1 },
		{ "rendering", { { "neuralRenderingStyle", 3 }, { "neuralRenderingIntensity", 0.75 }, { "neuralRenderingPauseInCombat", false } } },
		{ "colour", { { "detailStrength", 1.25 }, { "lightingPreservation", 0.375 } } } };
	auto expectedRendering = legacy.at("rendering");
	expectedRendering.at("neuralRenderingStyle") = 2u;
	for (const bool checked : { false, true }) {
		backend.rendering = Json::object();
		colour.state = {};
		const auto warnings = logger::warnings;
		// JSON text produces unsigned positive integers, while an in-memory patch can supply signed ones.
		auto document = checked ? legacy : Json::parse(legacy.dump());
		load(document, checked);
		require(document == legacy && logger::warnings == warnings);
		require(backend.rendering == expectedRendering);
		require(colour.Snapshot().settings.detailStrength == 1.25f && colour.Snapshot().settings.lightingPreservation == 0.375f);

		Json saved;
		feature.SaveSettings(saved);
		require(saved.at("rendering") == expectedRendering && saved.at("rendering").at("neuralRenderingStyle").is_number_integer());
		require(saved.at("colour").at("detailStrength") == 1.25 && saved.at("colour").at("lightingPreservation") == 0.375);
		backend.rendering = Json::object();
		colour.state = {};
		feature.LoadSettingsChecked(Json::parse(saved.dump()));
		Json resaved;
		feature.SaveSettings(resaved);
		require(resaved == saved && logger::warnings == warnings);
	}

	Json malformedEnvelopes = Json::array();
	malformedEnvelopes.push_back(renderingOnly);
	malformedEnvelopes.back().erase("schemaVersion");
	for (const auto& invalid : { Json(nullptr), Json(true), Json("1"), Json(-1), Json(0), Json(2), Json(1.0), Json(1.5),
			 Json(std::uint64_t{ 0x100000001 }), Json(std::numeric_limits<std::uint64_t>::max()) }) {
		auto malformed = renderingOnly;
		malformed["schemaVersion"] = invalid;
		malformedEnvelopes.push_back(std::move(malformed));
	}
	for (const auto& invalid : { Json(nullptr), Json(false), Json(1), Json("invalid"), Json::array() }) {
		malformedEnvelopes.push_back(invalid);
		for (const auto* section : { "rendering", "colour" }) {
			auto malformed = renderingOnly;
			malformed[section] = invalid;
			malformedEnvelopes.push_back(std::move(malformed));
		}
	}
	for (const auto& patch : { Json{ { "colour", { { "detailStrength", 999 } } } }, Json{ { "unexpected", true } } }) {
		auto malformed = renderingOnly;
		malformed.update(patch);
		malformedEnvelopes.push_back(std::move(malformed));
	}
	const auto rejectWithoutMutation = [&](Json document, bool attemptsRendering, std::string_view expectedError = {}) {
		const auto original = document;
		for (const bool checked : { false, true }) {
			const auto beforeRendering = backend.rendering;
			const auto beforeColour = colour.Snapshot();
			const auto applies = backend.applies, changes = colour.changes, resets = backend.resets, warnings = logger::warnings;
			bool rejected = false;
			try {
				load(document, checked);
			} catch (const std::exception& failure) {
				rejected = true;
				require(expectedError.empty() || failure.what() == expectedError);
			}
			require(rejected == checked && logger::warnings == warnings + (checked ? 0u : 1u));
			require(backend.applies == applies + (attemptsRendering ? 1u : 0u) && colour.changes == changes && backend.resets == resets);
			require(document == original && backend.rendering == beforeRendering);
			require(colour.Snapshot().settings == beforeColour.settings && colour.Snapshot().experiments == beforeColour.experiments);
		}
	};
	for (const auto& malformed : malformedEnvelopes)
		rejectWithoutMutation(malformed, false);
	backend.rendering = { { "neuralRenderingStyle", 0u }, { "neuralRenderingIntensity", 0.5 } };
	colour.state.settings.detailStrength = 1.5f;
	colour.state.experiments.captureFrameEvidence = true;
	for (const auto& style : { Json(4), Json(3.0), Json(0x100000003ULL) }) {
		auto invalid = legacy;
		invalid.at("rendering").at("neuralRenderingStyle") = style;
		rejectWithoutMutation(invalid, true);
	}
	auto invalidTuning = legacy;
	invalidTuning.at("rendering").at("neuralRenderingIntensity") = 2.5;
	rejectWithoutMutation(invalidTuning, true);
	backend.accept = false;
	rejectWithoutMutation(renderingOnly, true, "retirement failed");
	backend.accept = true;
	for (Json colourOnly : { Json{ { "detailStrength", 1.25 } },
			 Json{ { "schemaVersion", 1 }, { "colour", { { "detailStrength", 1.25 } } } } }) {
		const auto applies = backend.applies;
		feature.LoadSettingsChecked(colourOnly);
		require(backend.applies == applies && colour.Snapshot().settings.detailStrength == 1.25f);
	}
}

int main()
{
	using Json = nlohmann::json;
	const auto require = [](bool value, std::source_location location = std::source_location::current()) {
		if (!value)
			throw std::runtime_error(std::format("Neural Rendering feature settings invariant at line {}", location.line()));
	};
	const auto defaults = NeuralRendering::RenderingSettings(Upscaling::Settings{});
	require(defaults.at("neuralRenderingGuidedReconstruction") == true);
	require(defaults.at("neuralRenderingPeripheralCompressionPercent") == 100);
	require(defaults.at("neuralRenderingPauseInCombat") == true);
	require(NeuralRendering::PersistentRenderingSettings({ { "neuralRenderingGuidedReconstruction", true } }).at("neuralRenderingGuidedReconstruction") == true);
	require(defaults.at("neuralRenderingCentralAreaPercent") == 100 && defaults.at("neuralRenderingCentralFeatherPixels") == 64);
	const auto savedArea = NeuralRendering::PersistentRenderingSettings({ { "neuralRenderingCentralAreaPercent", 50 }, { "neuralRenderingCentralFeatherPixels", 256 } });
	require(savedArea.at("neuralRenderingCentralAreaPercent") == 50 && savedArea.at("neuralRenderingCentralFeatherPixels") == 256);
	for (std::uint32_t percent : { 30u, 33u, 50u, 75u, 100u }) {
		for (const auto& value : { Json(percent), Json(std::int64_t(percent)) })
			require(NeuralRendering::ParseModelResolutionPercent(value) == percent);
	}
	for (const auto& value : { Json(0), Json(29), Json(101), Json(-1), Json(75.0), Json(75.5), Json(true),
			 Json("75"), Json(nullptr), Json::array(), Json::object(), Json(std::numeric_limits<std::uint64_t>::max()),
			 Json(std::numeric_limits<std::int64_t>::min()), Json(std::numeric_limits<std::int64_t>::max()),
			 Json(std::numeric_limits<double>::infinity()), Json(std::numeric_limits<double>::quiet_NaN()) })
		require(!NeuralRendering::ParseModelResolutionPercent(value).has_value());
	for (const auto legacy : { Json(0u), Json(1u), Json(2u), Json(-1), Json(0.5), Json("invalid"), Json(false) }) {
		for (const unsigned resolved : { 0u, 1u }) {
			bool accepted = false;
			try {
				NeuralRendering::ValidateRenderingSettingsNormalization(
					{ { "neuralRenderingInsertionPoint", legacy } },
					{ { "neuralRenderingInsertionPoint", resolved } });
				accepted = true;
			} catch (const std::invalid_argument&) {
			}
			require(accepted == (legacy == 0u || legacy == 1u));
		}
	}
	NeuralRendering::ValidateRenderingSettingsNormalization(
		{ { "neuralRenderingMode", 1 }, { "neuralRenderingFovOnly", false }, { "neuralRenderingRenderscaleFov", false } },
		{ { "neuralRenderingMode", 0 }, { "neuralRenderingFovOnly", true }, { "neuralRenderingRenderscaleFov", true } });
	for (const auto invalidMode : { Json(-1), Json(3), Json(1.5), Json(true), Json("1") }) {
		bool accepted = false;
		try {
			NeuralRendering::ValidateRenderingSettingsNormalization({ { "neuralRenderingMode", invalidMode } }, { { "neuralRenderingMode", 0 } });
			accepted = true;
		} catch (const std::invalid_argument&) {
		}
		require(!accepted);
	}
	NeuralRendering::ValidateRenderingSettingsNormalization(
		{ { "neuralRenderingStyle", 3 } }, { { "neuralRenderingStyle", NeuralRendering::kMaximumStyle } });
	for (const auto& [style, normalized] : { std::pair{ Json(3), Json(1) }, std::pair{ Json(4), Json(2) },
			 std::pair{ Json(-1), Json(2) }, std::pair{ Json(2.5), Json(2) }, std::pair{ Json(3.0), Json(2) },
			 std::pair{ Json(true), Json(2) }, std::pair{ Json("3"), Json(2) } }) {
		bool accepted = false;
		try {
			NeuralRendering::ValidateRenderingSettingsNormalization({ { "neuralRenderingStyle", style } }, { { "neuralRenderingStyle", normalized } });
			accepted = true;
		} catch (const std::invalid_argument&) {
		}
		require(!accepted);
	}
	bool tuningRejected = false;
	try {
		NeuralRendering::ValidateRenderingSettingsNormalization(
			{ { "neuralRenderingIntensity", -1.0 } }, { { "neuralRenderingIntensity", 0.0 } });
	} catch (const std::invalid_argument&) {
		tuningRejected = true;
	}
	require(tuningRejected);
	for (unsigned minor : { 8u, 9u, 10u }) {
		const auto limits = NeuralRendering::GetTuningLimitsForVersion(310, minor);
		for (const auto& [field, maximum] : {
				 std::pair{ "neuralRenderingIntensity", limits.intensity },
				 std::pair{ "neuralRenderingLocalTone", limits.localToneStrength },
				 std::pair{ "neuralRenderingLocalStructure", limits.localStructureStrength },
				 std::pair{ "neuralRenderingSkinStructure", limits.skinStructureStrength } }) {
			for (const auto& value : { Json(-1.0), Json(0.5), Json(1.5), Json(2.0), Json(2.1),
					 Json(true), Json("1.5"), Json(nullptr), Json(std::numeric_limits<double>::infinity()),
					 Json(std::numeric_limits<double>::quiet_NaN()) }) {
				bool accepted = false;
				try {
					NeuralRendering::ValidateRenderingSettingsNormalization({ { field, value } }, { { field, maximum } }, limits);
					accepted = true;
				} catch (const std::invalid_argument&) {
				}
				require(accepted == (value.is_number() && value.get<double>() >= maximum && value.get<double>() <= 2.0));
			}
		}
	}
	NeuralRenderingFeature feature;
	auto& backend = globals::features::upscaling;
	auto& colour = NeuralRendering::Color::Registry::Instance();
	backend.rendering["neuralCharacterDebugView"] = 2;
	backend.rendering["neuralCharacterMaskTestMode"] = 1;
	colour.state.experiments.captureFrameEvidence = true;
	Json saved;
	feature.SaveSettings(saved);
	require(saved.at("rendering").size() == 1 && saved.at("rendering").at("neuralRenderingMode") == 0);
	require(!saved.contains("experiments") && !saved.at("colour").contains("experiments"));
	backend.rendering = Json::object();
	feature.LoadSettings(saved);
	require(backend.applies == 1 && backend.rendering.at("neuralRenderingMode") == 0);
	require(!colour.state.experiments.captureFrameEvidence);
	for (const bool masked : { true, false }) {
		backend.rendering["neuralRenderingFovOnly"] = !masked;
		backend.rendering["neuralRenderingRenderscaleFov"] = masked;
		Json roundTrip;
		feature.SaveSettings(roundTrip);
		backend.rendering = Json::object();
		feature.LoadSettings(roundTrip);
		require(!backend.rendering.contains("neuralRenderingRenderscaleFov") && !backend.rendering.contains("neuralRenderingFovOnly"));
	}
	const auto priorColour = colour.Snapshot();
	const auto priorChanges = colour.changes;
	backend.accept = false;
	saved["colour"]["detailStrength"] = 1.5;
	feature.LoadSettings(saved);
	require(backend.resets == 0 && colour.changes == priorChanges && colour.Snapshot().settings == priorColour.settings);
	feature.RestoreDefaultSettings();
	require(backend.resets == 1 && colour.changes == priorChanges);
	const auto priorApplies = backend.applies;
	saved["colour"]["detailStrength"] = 999;
	feature.LoadSettings(saved);
	require(backend.applies == priorApplies && backend.resets == 1 && colour.changes == priorChanges);
	require(logger::warnings == 3);

	for (const bool optimized : { false, true }) {
		backend.accept = true;
		Json legacy = { { "schemaVersion", 1 }, { "colour", Json::object() },
			{ "rendering", { { "neuralRenderingOptimizedStereoPath", optimized },
							   { "neuralRenderingDirectCommit", !optimized }, { "neuralRenderingIntensity", 1.25 },
							   { "neuralCharacterDebugView", 2 } } } };
		feature.LoadSettings(legacy);
		if constexpr (NeuralRendering::kDevelopmentDiagnostics) {
			require(backend.rendering.at("neuralRenderingBatchedStereo") == optimized);
			require(backend.rendering.at("neuralRenderingDirectCommit") == !optimized);
		} else {
			require(!backend.rendering.contains("neuralRenderingBatchedStereo") && !backend.rendering.contains("neuralRenderingDirectCommit"));
		}
		require(backend.rendering.at("neuralRenderingIntensity") == 1.25);
		require(!backend.rendering.contains("neuralRenderingOptimizedStereoPath"));
		require(!backend.rendering.contains("neuralCharacterDebugView"));
		const auto applies = backend.applies;
		legacy["rendering"]["neuralRenderingOptimizedStereoPath"] = "invalid";
		feature.LoadSettings(legacy);
		require(backend.applies == applies);
		legacy["rendering"]["neuralRenderingBatchedStereo"] = optimized;
		feature.LoadSettings(legacy);
		require(backend.applies == applies + 1);
		if constexpr (NeuralRendering::kDevelopmentDiagnostics)
			require(backend.rendering.at("neuralRenderingBatchedStereo") == optimized);
	}

	Upscaling::Settings live;
	live.qualityMode = 2;
	live.neuralRenderingEnabled = true;
	live.neuralRenderingStyle = 2u;
	live.neuralCharacterDebugView = 2;
	live.neuralCharacterMaskTestMode = 1;
	live.neuralRenderingModelResolutionPercent = 67;
	live.neuralRenderingGuidedReconstruction = true;
	live.neuralRenderingPressureResolutionEnabled = true;
#ifdef DEVBENCH_BRIDGE_ENABLED
	live.neuralReconstructionTuning = { .shadowTransferPercent = 50, .footprintSubdivisions = 4, .perChannelClamping = false, .depthSampleMotion = false };
#endif
	Upscaling::Settings upscalerEdit;
	upscalerEdit.qualityMode = 4;
	upscalerEdit.neuralRenderingIntensity = 0.0f;
	NeuralRendering::CopyRenderingSettings(upscalerEdit, live);
	require(upscalerEdit.qualityMode == 4 && upscalerEdit.neuralRenderingEnabled);
	require(upscalerEdit.neuralRenderingStyle == live.neuralRenderingStyle);
	require(upscalerEdit.neuralRenderingIntensity == live.neuralRenderingIntensity);
	require(upscalerEdit.neuralRenderingModelResolutionPercent == 67);
	require(upscalerEdit.neuralRenderingPressureResolutionEnabled && upscalerEdit.neuralRenderingGuidedReconstruction);
	require(upscalerEdit.neuralCharacterDebugView == 2 && upscalerEdit.neuralCharacterMaskTestMode == 1);
#ifdef DEVBENCH_BRIDGE_ENABLED
	require(upscalerEdit.neuralReconstructionTuning == live.neuralReconstructionTuning);
	require(!Json(upscalerEdit).contains("neuralReconstructionTuning"));
#endif
	require(NeuralRendering::RenderingSettings(Json{ { "qualityMode", 4 } }).empty());
	require(NeuralRendering::RenderingSettings(Json{ { "qualityMode", 4 }, { "neuralRenderingEnabled", false } }).size() == 1);

	backend.accept = true;
	for (const Json disabled : { Json(true), Json(false), Json("invalid"), Json(nullptr) }) {
		Json legacy = { { "Upscaling", { { "neuralRenderingEnabled", true } } },
			{ "Neural Rendering Colour", { { "enabled", true }, { "mode", "managed" }, { "detailStrength", 1.25 },
											 { "lightingPreservation", 0.37f } } },
			{ "Disable at Boot", { { "NeuralColor", disabled } } } };
		const auto migrated = NeuralRendering::LegacyColourSettings(legacy);
		require(migrated.at("enabled") == (disabled != Json(true)));
		require(migrated.at("mode") == "managed" && migrated.at("detailStrength") == 1.25);
		require(migrated.at("lightingPreservation").get<float>() == 0.37f);
		Json envelope = { { "schemaVersion", 1 }, { "rendering", NeuralRendering::RenderingSettings(legacy.at("Upscaling")) },
			{ "colour", migrated } };
		feature.LoadSettings(envelope);
		require(backend.rendering.at("neuralRenderingEnabled") == true);
		require(colour.Snapshot().settings.enabled == (disabled != Json(true)));
		require(colour.Snapshot().settings.mode == (NeuralRendering::kDevelopmentDiagnostics ? NeuralRendering::Color::Mode::Managed : NeuralRendering::Color::Mode::LegacyRaw));
		require(colour.Snapshot().settings.lightingPreservation == 0.37f);
		Json roundTrip;
		feature.SaveSettings(roundTrip);
		require(roundTrip.at("colour").at("lightingPreservation").get<float>() == 0.37f);
		feature.RestoreDefaultSettings();
		feature.LoadSettings(roundTrip);
		require(colour.Snapshot().settings.enabled == (disabled != Json(true)) &&
				colour.Snapshot().settings.lightingPreservation == 0.37f);
	}
	backend.limits = NeuralRendering::GetTuningLimitsForVersion(310, 9);
	Json authored{ { "schemaVersion", 1 }, { "colour", { { "mode", "managed" } } },
		{ "rendering", { { "neuralRenderingIntensity", 1.75f }, { "neuralRenderingLocalTone", 1.25f },
						   { "neuralRenderingLocalStructure", 1.5f }, { "neuralRenderingSkinStructure", 1.3f } } } };
	feature.LoadSettingsChecked(authored);
	require(backend.rendering["neuralRenderingIntensity"] == 1.f && backend.rendering["neuralRenderingLocalTone"] == 1.25f);
	require(backend.rendering["neuralRenderingLocalStructure"] == 1.f && backend.rendering["neuralRenderingSkinStructure"] == 1.f);
	require(colour.Snapshot().settings.mode == (NeuralRendering::kDevelopmentDiagnostics ? NeuralRendering::Color::Mode::Managed : NeuralRendering::Color::Mode::LegacyRaw));
	backend.accept = false;
	bool rejected = false;
	try {
		feature.LoadSettingsChecked(authored);
	} catch (const std::invalid_argument& error) {
		rejected = std::string_view(error.what()) == "retirement failed";
	}
	require(rejected);
	backend.accept = true;
	authored["rendering"]["neuralRenderingIntensity"] = 3.f;
	rejected = false;
	try {
		feature.LoadSettingsChecked(authored);
	} catch (const std::invalid_argument&) {
		rejected = true;
	}
	require(rejected && backend.rendering["neuralRenderingIntensity"] == 1.f);

	for (const bool vr : { false, true }) {
		REL::Module::vr = vr;
		TestSettingsEnvelopes(require);
	}
}
