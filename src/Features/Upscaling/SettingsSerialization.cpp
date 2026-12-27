#include "FSRTemporalTuningSerialization.h"
#include "Features/Upscaling.h"
#include "FoveatedMaskCalibrationJson.h"
#include "NeuralRendering/CharacterSettingsJson.h"
#include "NeuralRendering/ConfigurationSerialization.h"

#include <cmath>
#include <format>
#include <stdexcept>
#include <tuple>

namespace FSRTemporalTuningPolicy
{
	void from_json(const json& a_json, Settings& a_settings)
	{
		Settings candidate{};
		if (const auto* error = ApplySettingsPatch(a_json, candidate, false))
			logger::warn("[Upscaling] Invalid FSR temporal tuning profile: {}; restoring vendor defaults.", error);
		a_settings = candidate;
	}
}

#define UPSCALING_SETTINGS_JSON_FIELDS(OP)          \
	OP(fsrSharedGuideInputs)                        \
	OP(fsrTemporalTuning)                           \
	OP(motionAdaptiveRCAS)                          \
	OP(motionSharpnessAdjustment)                   \
	OP(motionSharpnessThreshold)                    \
	OP(motionSharpnessCap)                          \
	OP(upscaleMethod)                               \
	OP(upscaleMethodNoDLSS)                         \
	OP(qualityMode)                                 \
	OP(dlssPreset)                                  \
	OP(renderScaleMode)                             \
	OP(renderScaleLinkedToUpscaling)                \
	OP(perfMode)                                    \
	OP(frameLimitMode)                              \
	OP(frameGenerationMode)                         \
	OP(frameGenerationForceEnable)                  \
	OP(frameGenerationAllowInMenus)                 \
	OP(antiLag2Enabled)                             \
	OP(streamlineLogLevel)                          \
	OP(sharpnessFSR)                                \
	OP(sharpnessDLSS)                               \
	OP(dlssSharpener)                               \
	OP(fsr4RuntimeEnable)                           \
	OP(fsr4RuntimeSelectionSchemaVersion)           \
	OP(foveatedVendorDispatch)                      \
	OP(neuralRenderingEnabled)                      \
	OP(neuralRenderingMode)                         \
	OP(neuralRenderingFovOnly)                      \
	OP(neuralRenderingRenderscaleFov)               \
	OP(neuralRenderingInsertionPoint)               \
	OP(neuralRenderingBatchedStereo)                \
	OP(neuralRenderingDirectCommit)                 \
	OP(neuralRenderingPeripheralCompressionPercent) \
	OP(neuralRenderingFaceDetailProtectionPercent)  \
	OP(neuralRenderingPauseInCombat)                \
	OP(neuralRenderingGuidedReconstruction)         \
	OP(neuralRenderingConfidenceRejectionPercent)   \
	OP(neuralRenderingModelResolutionPercent)       \
	OP(neuralRenderingParallelEyes)                 \
	OP(neuralRenderingPrewarmEnabled)               \
	OP(neuralRenderingPressureResolutionEnabled)    \
	OP(neuralRenderingCentralAreaPercent)           \
	OP(neuralRenderingCentralFeatherPixels)         \
	OP(neuralRenderingPreset)                       \
	OP(neuralRenderingIntensity)                    \
	OP(neuralRenderingLocalTone)                    \
	OP(neuralRenderingLocalStructure)               \
	OP(neuralRenderingSkinStructure)                \
	OP(neuralRenderingStyle)                        \
	OP(neuralRenderingNetwork)                      \
	OP(neuralRenderingAutoMask)                     \
	OP(neuralRenderingUICorrection)                 \
	OP(neuralRenderingSingleSubrectScale)           \
	OP(neuralRenderingBlendFeather)                 \
	OP(foveatedOuterBlendFeather)                   \
	OP(foveatedDisableOuterFeather)                 \
	OP(foveatedCenterArea)                          \
	OP(foveatedCenterHorizontalScale)               \
	OP(foveatedBlendCurveEnabled)                   \
	OP(foveatedBlendFalloff)                        \
	OP(foveatedLeftEyeMaskOffsetX)                  \
	OP(foveatedLeftEyeMaskOffsetY)                  \
	OP(foveatedRightEyeMaskOffsetX)                 \
	OP(foveatedRightEyeMaskOffsetY)                 \
	OP(periphery_taa_center_area)                   \
	OP(foveatedMaskSetup)                           \
	OP(foveatedCalibrationReference)                \
	OP(foveatedAutomaticMaskScaling)                \
	OP(periphery_taa_enable)                        \
	OP(periphery_taa_outer_scale)                   \
	OP(periphery_taa_center_blend_feather)          \
	OP(reflexLowLatencyMode)                        \
	OP(reflexLowLatencyBoost)                       \
	OP(reflexUseMarkersToOptimize)                  \
	OP(reflexUseFPSLimit)                           \
	OP(reflexFPSLimit)

void to_json(json& a_json, const Upscaling::Settings& a_settings)
{
	a_json = json::object();
#define UPSCALING_WRITE_JSON_FIELD(name) a_json[#name] = a_settings.name;
	UPSCALING_SETTINGS_JSON_FIELDS(UPSCALING_WRITE_JSON_FIELD)
#undef UPSCALING_WRITE_JSON_FIELD
	NeuralRendering::WriteUpscalingCharacterSettingsJson(a_json, a_settings);
}

void from_json(const json& a_json, Upscaling::Settings& a_settings)
{
	const Upscaling::Settings defaults{};
	auto parsed = defaults;
	if (const auto value = a_json.find("neuralRenderingModelResolutionPercent"); value != a_json.end()) {
		if (!NeuralRendering::ParseModelResolutionPercent(*value))
			throw std::invalid_argument("NR model resolution must be an integer from 30 to 100 percent");
	}
	if (const auto value = a_json.find("neuralRenderingPeripheralCompressionPercent"); value != a_json.end() &&
																					   !NeuralRendering::ParseBoundedInteger(*value, 0u, NeuralRendering::kMaximumPeripheralCompressionPercent))
		throw std::invalid_argument("NR peripheral compression must be an integer from 0 to 100 percent");
	if (const auto value = a_json.find("neuralRenderingStyle"); value != a_json.end() && !NeuralRendering::ParseBoundedInteger(*value, 0u, 3u))
		throw std::invalid_argument("NR style must be 0 (Standard), 1 (Natural) or 2 (Cinematic); legacy 3 maps to Cinematic");
	for (const auto& [name, minimum, maximum] : {
			 std::tuple{ "neuralRenderingFaceDetailProtectionPercent", 0u, NeuralRendering::kMaximumFaceDetailProtectionPercent },
			 std::tuple{ "neuralRenderingConfidenceRejectionPercent", 0u, NeuralRendering::kMaximumGuidedConfidenceRejectionPercent },
			 std::tuple{ "neuralRenderingCentralAreaPercent", NeuralRendering::kMinimumCentralAreaPercent, NeuralRendering::kMaximumCentralAreaPercent },
			 std::tuple{ "neuralRenderingCentralFeatherPixels", 0u, NeuralRendering::kMaximumCentralFeatherPixels } }) {
		if (const auto value = a_json.find(name); value != a_json.end() && !NeuralRendering::ParseBoundedInteger(*value, minimum, maximum))
			throw std::invalid_argument(std::format("{} must be an integer from {} to {}", name, minimum, maximum));
	}
#define UPSCALING_READ_JSON_FIELD(name) \
	parsed.name = a_json.value(#name, defaults.name);
	UPSCALING_SETTINGS_JSON_FIELDS(UPSCALING_READ_JSON_FIELD)
#undef UPSCALING_READ_JSON_FIELD
	parsed.neuralRenderingStyle = NeuralRendering::ClampStyle(parsed.neuralRenderingStyle);
	if (!a_json.contains("neuralRenderingPeripheralCompressionPercent")) {
		if (const auto legacy = a_json.find("neuralRenderingPeripheralCompression"); legacy != a_json.end()) {
			if (!legacy->is_boolean())
				throw std::invalid_argument("Legacy NR peripheral compression must be a boolean");
			parsed.neuralRenderingPeripheralCompressionPercent = legacy->get<bool>() ? NeuralRendering::kLegacyPeripheralCompressionPercent : 0u;
		}
	}
	NeuralRendering::ReadUpscalingCharacterSettingsJson(a_json, parsed);
	if (const auto value = a_json.find("foveatedOuterBlendFeather"); value != a_json.end() && !value->is_number())
		throw std::invalid_argument("FOV outer feather requires a numeric value");
	if (!std::isfinite(parsed.foveatedOuterBlendFeather) || parsed.foveatedOuterBlendFeather < Upscaling::kFoveatedBlendFeatherMin ||
		parsed.foveatedOuterBlendFeather > Upscaling::kFoveatedBlendFeatherMax)
		throw std::invalid_argument("FOV outer feather is outside the supported range");
	if ((parsed.foveatedCalibrationReference.version != 0 && !FoveatedMaskCalibration::IsValid(parsed.foveatedCalibrationReference)) ||
		!std::isfinite(parsed.foveatedAutomaticMaskScaling) || parsed.foveatedAutomaticMaskScaling < FoveatedMaskCalibration::kMinimumPercent ||
		parsed.foveatedAutomaticMaskScaling > FoveatedMaskCalibration::kMaximumReferencePercent)
		throw std::invalid_argument("Invalid FOV calibration reference or automatic scaling percentage");
	if (parsed.foveatedAutomaticMaskScaling > FoveatedMaskCalibration::kMaximumPercent) {
		parsed.foveatedCalibrationReference = {};
		parsed.foveatedAutomaticMaskScaling = FoveatedMaskCalibration::kMaximumPercent;
	}
	// Profiles predating the hard-boundary policy used false when this flag was absent.
	// Validate their frozen geometry under that convention before updating its policy.
	if (!a_json.contains("foveatedDisableOuterFeather"))
		parsed.foveatedDisableOuterFeather = false;
	FoveatedMaskCalibration::ReadLegacyTaaProfile(a_json, parsed, REL::Module::IsVR());
	FoveatedMaskCalibration::EnforceHardOuterBoundary(parsed);
	a_settings = parsed;
}

#undef UPSCALING_SETTINGS_JSON_FIELDS
