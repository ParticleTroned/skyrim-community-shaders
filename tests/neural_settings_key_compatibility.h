#pragma once

void CheckNormalizationAndKeys()
{
	const std::pair<float, bool> coverageCases[] = {
		{ -1.0f, true }, { 0.0f, true }, { 0.25f, true }, { 0.8f, true },
		{ std::nextafter(0.999f, 0.0f), true }, { 0.999f, false },
		{ std::nextafter(0.999f, 1.0f), false }, { 1.0f, false }, { 2.0f, false },
		{ std::numeric_limits<float>::quiet_NaN(), false },
		{ std::numeric_limits<float>::infinity(), false },
		{ -std::numeric_limits<float>::infinity(), false }
	};
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (bool foveation : { false, true }) {
			for (uint mode : { 0u, 1u, 2u, 99u, std::numeric_limits<uint>::max() }) {
				for (unsigned flags = 0; flags != 4; ++flags) {
					for (const auto& [coverage, active] : coverageCases) {
						Upscaling::Settings requested;
						requested.neuralRenderingMode = mode;
						requested.neuralRenderingFovOnly = (flags & 1) != 0;
						requested.neuralRenderingRenderscaleFov = (flags & 2) != 0;
						requested.foveatedVendorDispatch = foveation;
						requested.foveatedCenterArea = coverage;
						auto normalized = requested;
						NeuralRendering::NormalizeRenderingCoverage(normalized, vr);
						Require(normalized.neuralRenderingMode == (mode == 2 ? 2u : 0u));
						Require(normalized.neuralRenderingFovOnly == (vr && foveation && active));
						Require(normalized.neuralRenderingRenderscaleFov == (vr && foveation && active));
						for (bool enabled : { false, true }) {
							requested.neuralRenderingEnabled = normalized.neuralRenderingEnabled = enabled;
							for (bool crop : { false, true })
								Require(CheckedKey(requested, crop) == CheckedKey(normalized, crop));
						}
					}
				}
			}
		}
	}
	globals::game::isVR = true;
	Upscaling::Settings disabled;
	disabled.neuralRenderingEnabled = false;
	disabled.neuralRenderingMode = 2;
	disabled.foveatedVendorDispatch = false;
	disabled.foveatedCenterArea = 0.8f;
	const auto reduced = CheckedKey(disabled);
	disabled.neuralRenderingMode = 0;
	Require(CheckedKey(disabled) != reduced);
	const auto unmasked = CheckedKey(disabled);
	disabled.foveatedVendorDispatch = true;
	Require(CheckedKey(disabled) != unmasked);
}

void CheckKeyBranches()
{
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (uint mode : { 0u, 1u, 2u, 99u }) {
			for (unsigned branches = 0; branches != 256; ++branches) {
				Upscaling::Settings settings;
				settings.neuralRenderingEnabled = (branches & 1) != 0;
				settings.neuralRenderingMode = mode;
				settings.neuralCharacterRenderingEnabled = (branches & 2) != 0;
				settings.neuralCharacterSceneStrengthsEnabled = (branches & 4) != 0;
				settings.neuralRenderingCentralAreaPercent = (branches & 8) ? 50 : 100;
				settings.foveatedVendorDispatch = (branches & 16) != 0;
				settings.periphery_taa_enable = (branches & 32) != 0;
				settings.foveatedPeripheryMaskVisualization = (branches & 64) != 0;
				settings.foveatedDisableOuterFeather = (branches & 128) != 0;
				settings.foveatedBlendCurveEnabled = true;
				settings.foveatedBlendFalloff = 1.5f;
				settings.neuralCharacterCropMode = 1;
				const auto withCrop = CheckedKey(settings, true);
				const auto withoutCrop = CheckedKey(settings, false);
				settings.neuralCharacterCropMode = 2;
				Require(CheckedKey(settings, false) == withoutCrop);
				Require((CheckedKey(settings, true) != withCrop) ==
						(settings.neuralRenderingEnabled && settings.neuralCharacterRenderingEnabled));
			}
		}
	}
	globals::game::isVR = true;
	Upscaling::Settings settings;
	settings.neuralRenderingEnabled = true;
	settings.neuralCharacterRenderingEnabled = true;
	settings.foveatedVendorDispatch = true;
	settings.foveatedBlendCurveEnabled = true;
	settings.neuralRenderingCentralAreaPercent = 50;
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (uint mode : { 0u, 2u }) {
			settings.neuralRenderingMode = mode;
			for (bool taa : { false, true }) {
				settings.periphery_taa_enable = taa;
				for (const auto field : { &Upscaling::Settings::neuralRenderingIntensity,
						 &Upscaling::Settings::neuralRenderingLocalTone, &Upscaling::Settings::neuralRenderingLocalStructure,
						 &Upscaling::Settings::neuralRenderingSkinStructure, &Upscaling::Settings::neuralRenderingSingleSubrectScale,
						 &Upscaling::Settings::neuralRenderingBlendFeather, &Upscaling::Settings::neuralCharacterFaceStrength,
						 &Upscaling::Settings::neuralCharacterSkinStrength, &Upscaling::Settings::neuralCharacterHairStrength,
						 &Upscaling::Settings::neuralCharacterArmorStrength, &Upscaling::Settings::neuralCharacterWeaponsStrength,
						 &Upscaling::Settings::neuralCharacterMaximumDistanceMeters, &Upscaling::Settings::neuralCharacterFocusScale,
						 &Upscaling::Settings::neuralCharacterRoiMargin, &Upscaling::Settings::neuralCharacterDepthThreshold,
						 &Upscaling::Settings::foveatedCenterArea, &Upscaling::Settings::foveatedCenterHorizontalScale,
						 &Upscaling::Settings::foveatedLeftEyeMaskOffsetX, &Upscaling::Settings::foveatedLeftEyeMaskOffsetY,
						 &Upscaling::Settings::foveatedRightEyeMaskOffsetX, &Upscaling::Settings::foveatedRightEyeMaskOffsetY,
						 &Upscaling::Settings::foveatedBlendFalloff, &Upscaling::Settings::foveatedOuterBlendFeather,
						 &Upscaling::Settings::periphery_taa_center_area, &Upscaling::Settings::periphery_taa_outer_scale,
						 &Upscaling::Settings::periphery_taa_center_blend_feather }) {
					for (float value : { -2.0f, -0.0000051f, -0.0000049f, 0.0f, 0.0000049f, 0.0000051f,
							 0.1f, 0.25f, 0.999f, 1.0f, 2.0f, 3.0f,
							 std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity(),
							 -std::numeric_limits<float>::infinity() }) {
						auto changed = settings;
						changed.*field = value;
						for (bool crop : { false, true })
							(void)CheckedKey(changed, crop);
					}
				}
			}
		}
	}
	Require(QuantizeResourceCheckFloat(0.0000049f) == 0);
	Require(QuantizeResourceCheckFloat(0.0000051f) == 1);
	Require(QuantizeResourceCheckFloat(-0.0000051f) == std::numeric_limits<uint64_t>::max());
}

Upscaling::Settings SettingsWithCalibration()
{
	Upscaling::Settings settings;
	auto& reference = settings.foveatedCalibrationReference;
	reference.version = FoveatedMaskCalibration::kReferenceVersion;
	reference.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
	for (auto& outline : reference.headsetOutlines)
		outline = { { 0, 0 }, { 1, 0 }, { 1, 1 }, { 0, 1 } };
	settings.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(settings);
	return settings;
}

json ExportVisualRendering(const Upscaling::Settings& settings)
{
	return Presets::SelectDomain("NeuralRendering",
		{ { "rendering", NeuralRendering::PersistentRenderingSettings(NeuralRendering::RenderingSettings(settings)) } },
		Presets::SettingsDomain::Appearance);
}

void CheckVisualsRenderingExchange()
{
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (bool enabled : { false, true }) {
			for (bool characters : { false, true }) {
				auto authored = SettingsWithCalibration();
				authored.neuralRenderingEnabled = enabled;
				authored.neuralRenderingMode = 0;
				authored.neuralRenderingModelResolutionPercent = 67;
				authored.neuralRenderingPreset = 2;
				authored.neuralRenderingIntensity = 0.75f;
				authored.neuralRenderingCentralAreaPercent = 50;
				authored.neuralRenderingCentralFeatherPixels = 128;
				authored.neuralCharacterRenderingEnabled = characters;
				authored.neuralCharacterSceneStrengthsEnabled = !characters;
				authored.neuralCharacterFaceStrength = 0.375f;
				authored.foveatedVendorDispatch = !vr;
				const auto exported = ExportVisualRendering(authored);
				const json expectedAppearance{
					{ "neuralRenderingPreset", 2u }, { "neuralRenderingIntensity", 0.75f },
					{ "neuralRenderingCentralAreaPercent", 50u }, { "neuralRenderingCentralFeatherPixels", 128u },
					{ "neuralCharacterRenderingEnabled", characters }, { "neuralCharacterSceneStrengthsEnabled", !characters },
					{ "neuralCharacterFaceStrength", 0.375f }
				};
				for (const auto& [name, value] : expectedAppearance.items())
					Require(exported.at("rendering").contains(name) && exported.at("rendering").at(name) == value);
				for (const auto* local : { "neuralRenderingMode", "neuralRenderingModelResolutionPercent", "neuralRenderingEnabled",
						 "foveatedCalibrationReference", "foveatedMaskSetup", "foveatedVendorDispatch" })
					Require(!exported.at("rendering").contains(local));
				auto recipient = SettingsWithCalibration();
				recipient.neuralRenderingEnabled = !enabled;
				recipient.neuralRenderingMode = 2;
				recipient.neuralRenderingModelResolutionPercent = 75;
				recipient.foveatedVendorDispatch = vr;
				recipient.foveatedCenterArea = 0.65f;
				recipient.foveatedLeftEyeMaskOffsetX = 0.1f;
				for (auto& outline : recipient.foveatedCalibrationReference.headsetOutlines)
					outline = { { 0.1, 0.1 }, { 0.9, 0.1 }, { 0.9, 0.9 }, { 0.1, 0.9 } };
				recipient.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(recipient);
				Require(recipient.foveatedCalibrationReference != authored.foveatedCalibrationReference);
				Require(recipient.foveatedMaskSetup != authored.foveatedMaskSetup);
				auto expected = recipient;
				expected.neuralRenderingEnabled = enabled;
				expected.neuralRenderingPreset = authored.neuralRenderingPreset;
				expected.neuralRenderingIntensity = authored.neuralRenderingIntensity;
				expected.neuralRenderingCentralAreaPercent = authored.neuralRenderingCentralAreaPercent;
				expected.neuralRenderingCentralFeatherPixels = authored.neuralRenderingCentralFeatherPixels;
				expected.neuralCharacterRenderingEnabled = characters;
				expected.neuralCharacterSceneStrengthsEnabled = !characters;
				expected.neuralCharacterFaceStrength = authored.neuralCharacterFaceStrength;
				const auto merged = Presets::ReplaceAppearance("NeuralRendering",
					{ { "rendering", NeuralRendering::RenderingSettings(recipient) } }, json::parse(exported.dump()));
				json configuration = recipient;
				configuration.update(NeuralRendering::PersistentRenderingSettings(merged.at("rendering")));
				auto applied = configuration.get<Upscaling::Settings>();
				// Visuals transfers the feature switch separately from appearance fields.
				applied.neuralRenderingEnabled = authored.neuralRenderingEnabled;
				NeuralRendering::NormalizeRenderingCoverage(applied, vr);
				Require(ExportVisualRendering(applied) == exported);
				Require(applied.neuralRenderingMode == recipient.neuralRenderingMode);
				Require(applied.neuralRenderingModelResolutionPercent == recipient.neuralRenderingModelResolutionPercent);
				Require(applied.foveatedCalibrationReference == recipient.foveatedCalibrationReference);
				Require(applied.foveatedMaskSetup == recipient.foveatedMaskSetup);
				Require(applied.foveatedVendorDispatch == recipient.foveatedVendorDispatch);
				Require(applied.foveatedCenterArea == recipient.foveatedCenterArea);
				Require(applied.foveatedLeftEyeMaskOffsetX == recipient.foveatedLeftEyeMaskOffsetX);
				for (bool crop : { false, true })
					Require(CheckedKey(applied, crop) == NeuralSettingsKeyReference::BuildNeuralRenderingSettingsKey(expected, crop));
			}
		}
	}
	const auto persistent = NeuralRendering::PersistentRenderingSettings({ { "neuralRenderingMode", 1 }, { "neuralRenderingFovOnly", true },
		{ "neuralRenderingRenderscaleFov", false }, { "neuralCharacterDebugView", 2 },
		{ "neuralCharacterMaskTestMode", 1 }
#ifdef DEVBENCH_BRIDGE_ENABLED
		,
		{ "neuralCharacterCurrentContextEnabled", true }, { "neuralCharacterGpuMaskSupportEnabled", true }
#endif
	});
	Require(persistent == json{ { "neuralRenderingMode", 0 } });
}

void CheckNoAllocations()
{
	auto settings = SettingsWithCalibration();
	const auto copyStart = allocations.load();
	const auto snapshot = settings;
	const auto copyAllocations = allocations.load() - copyStart;
	Require(copyAllocations >= 2 && snapshot == settings);
	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (bool enabled : { false, true }) {
			for (uint mode : { 0u, 1u, 2u, 99u }) {
				settings.neuralRenderingEnabled = enabled;
				settings.neuralRenderingMode = mode;
				settings.foveatedVendorDispatch = true;
				settings.neuralCharacterRenderingEnabled = true;
				const auto before = settings;
				for (bool crop : { false, true }) {
					const auto expected = NeuralSettingsKeyReference::BuildNeuralRenderingSettingsKey(settings, crop);
					const auto start = allocations.load();
					const auto actual = BuildNeuralRenderingSettingsKey(settings, crop);
					const auto count = allocations.load() - start;
					Require(actual == expected && settings == before);
					if (count != 0)
						std::fprintf(stderr, "key call allocated %zu times\n", count);
					Require(count == 0);
				}
			}
		}
	}
}
