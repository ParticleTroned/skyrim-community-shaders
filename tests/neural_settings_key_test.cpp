#include "Features/Upscaling/FSRTemporalTuningSerialization.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/FoveatedMaskCalibrationJson.h"
#include "Features/Upscaling/NeuralRendering/CharacterSettingsJson.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/ModelResolutionPolicy.h"
#include "Features/Upscaling/NeuralRendering/Style.h"
#include "Presets/SettingsDomains.h"
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <format>
#include <limits>
#include <new>
#include <source_location>
#include <tuple>
#include <utility>

#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace globals::game
{
	bool isVR = true;
}

using uint = unsigned int;
using std::int64_t;
using std::uint64_t;
using json = nlohmann::json;

namespace REL
{
	struct Module
	{
		static bool IsVR() { return globals::game::isVR; }
	};
}
namespace logger
{
	template <class... Args>
	void info(const char*, Args&&...)
	{}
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

#include "neural_settings_key_under_test.h"

namespace
{
	std::atomic_size_t allocations{};
}
void* operator new(std::size_t size)
{
	++allocations;
	if (auto* memory = std::malloc(size ? size : 1))
		return memory;
	throw std::bad_alloc{};
}
void operator delete(void* memory) noexcept { std::free(memory); }
void operator delete(void* memory, std::size_t) noexcept { std::free(memory); }

void Require(bool value, std::source_location location = std::source_location::current())
{
	if (!value) {
		std::fprintf(stderr, "key invariant at %s:%u\n", location.file_name(), location.line());
		std::exit(1);
	}
}

#include "neural_settings_key_reference.h"

uint64_t CheckedKey(const Upscaling::Settings& settings, bool includeCropMode = true)
{
	const auto expected = NeuralSettingsKeyReference::BuildNeuralRenderingSettingsKey(settings, includeCropMode);
	const auto actual = BuildNeuralRenderingSettingsKey(settings, includeCropMode);
	Require(actual == expected);
	return actual;
}

#include "neural_settings_key_compatibility.h"

void CheckPartialNeuralFusionAdmission()
{
	Require(FoveatedBlendPolicy::CanFusePartialNeural(false, 0.0f));
	Require(FoveatedBlendPolicy::CanFusePartialNeural(false, -0.0f));
	for (const float feather : { 1e-7f, 0.02f, -0.02f, std::numeric_limits<float>::quiet_NaN(),
			 std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity() }) {
		// Fractional blends need their intermediate typed store; malformed coverage fails closed.
		Require(!FoveatedBlendPolicy::CanFusePartialNeural(false, feather));
		// Full-image composition overrides mask geometry, including legacy feather metadata.
		Require(FoveatedBlendPolicy::CanFusePartialNeural(true, feather));
	}
}

void CheckHardBoundaryKeyInvariance()
{
	for (const bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (const uint mode : { 0u, 2u }) {
			Upscaling::Settings baseline;
			baseline.neuralRenderingEnabled = true;
			baseline.neuralRenderingMode = mode;
			baseline.foveatedVendorDispatch = true;
			baseline.foveatedCenterArea = 0.65f;
			baseline.periphery_taa_enable = false;
			baseline.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(baseline);
			FoveatedMaskCalibration::InheritFovOnlyBoundary(baseline);
			baseline = json(baseline).get<Upscaling::Settings>();
			NeuralRendering::NormalizeRenderingCoverage(baseline, vr);
			const auto key = CheckedKey(baseline);
			for (const float metadata : { 0.0f, 0.02f, 0.1f }) {
				auto saved = json(baseline);
				saved["foveatedOuterBlendFeather"] = metadata;
				saved["foveatedMaskSetup"]["feather"] = metadata;
				saved["neuralRenderingBlendFeather"] = metadata;
				saved["foveatedDisableOuterFeather"] = false;
				auto restored = saved.get<Upscaling::Settings>();
				FoveatedMaskCalibration::InheritFovOnlyBoundary(restored);
				NeuralRendering::NormalizeRenderingCoverage(restored, vr);
				Require(restored.foveatedDisableOuterFeather && restored.foveatedCenterArea == baseline.foveatedCenterArea);
				Require(FoveatedMaskCalibration::HasFovOnlySetup(restored));
				Require(CheckedKey(restored) == key);
			}
			auto dormantCurve = baseline;
			dormantCurve.foveatedBlendCurveEnabled = true;
			dormantCurve.foveatedBlendFalloff = FoveatedBlendPolicy::MaxFalloff;
			Require(CheckedKey(dormantCurve) == key);
			auto rawLegacyFlag = baseline;
			rawLegacyFlag.foveatedDisableOuterFeather = false;
			Require(CheckedKey(rawLegacyFlag) == key);
			auto activeChange = baseline;
			activeChange.neuralRenderingIntensity = 1.5f;
			Require(CheckedKey(activeChange) != key);
			if (vr) {
				activeChange = baseline;
				activeChange.foveatedCenterArea = 0.7f;
				Require(CheckedKey(activeChange) != key);
			}
		}
	}
	globals::game::isVR = true;
}

int main()
{
	CheckPartialNeuralFusionAdmission();
	CheckHardBoundaryKeyInvariance();
	CheckNormalizationAndKeys();
	CheckKeyBranches();
	CheckVisualsRenderingExchange();
	for (bool enabled : { false, true }) {
		for (auto mode : { NeuralRendering::RenderingMode::FullResolution, NeuralRendering::RenderingMode::Foveated,
				 NeuralRendering::RenderingMode::ReducedResolution }) {
			Upscaling::Settings baseline{};
			baseline.neuralRenderingEnabled = enabled;
			baseline.neuralRenderingMode = static_cast<uint>(mode);
			baseline.neuralRenderingModelResolutionPercent = 100;
			baseline.neuralRenderingCentralAreaPercent = 100;
			baseline.neuralRenderingCentralFeatherPixels = 64;
			const auto key = CheckedKey(baseline);
			auto guided = baseline;
			guided.neuralRenderingGuidedReconstruction = !baseline.neuralRenderingGuidedReconstruction;
			Require((CheckedKey(guided) != key) == enabled);
			auto confidence = baseline;
			confidence.neuralRenderingConfidenceRejectionPercent = 50;
			Require((CheckedKey(confidence) != key) == enabled);
#ifdef DEVBENCH_BRIDGE_ENABLED
			for (unsigned control = 0; control < 4; ++control) {
				auto comparison = baseline;
				auto& tuning = comparison.neuralReconstructionTuning;
				switch (control) {
				case 0:
					tuning.shadowTransferPercent = 0;
					break;
				case 1:
					tuning.footprintSubdivisions = 4;
					break;
				case 2:
					tuning.perChannelClamping = false;
					break;
				case 3:
					tuning.depthSampleMotion = false;
					break;
				}
				Require((CheckedKey(comparison) != key) == enabled);
			}
#endif
			auto faceProtection = baseline;
			faceProtection.neuralRenderingFaceDetailProtectionPercent = 75;
			Require((CheckedKey(faceProtection) != key) == enabled);
			auto peripheral = baseline;
			peripheral.neuralRenderingPeripheralCompressionPercent = 20;
			Require((CheckedKey(peripheral) != key) == enabled);
			auto combat = baseline;
			combat.neuralRenderingPauseInCombat = !baseline.neuralRenderingPauseInCombat;
			Require((CheckedKey(combat) != key) == enabled);
			auto parallel = baseline;
			parallel.neuralRenderingParallelEyes = !baseline.neuralRenderingParallelEyes;
			Require(CheckedKey(parallel) == key);
			auto prewarm = baseline;
			prewarm.neuralRenderingPrewarmEnabled = !baseline.neuralRenderingPrewarmEnabled;
			Require(CheckedKey(prewarm) == key);
			auto central = baseline;
			central.neuralRenderingCentralAreaPercent = 50;
			Require((CheckedKey(central) != key) == enabled);
			auto feather = baseline;
			feather.neuralRenderingCentralFeatherPixels = 256;
			Require(CheckedKey(feather) == key);
			feather.neuralRenderingCentralAreaPercent = 50;
			Require((CheckedKey(feather) != CheckedKey(central)) == enabled);
			for (uint percent : { 30u, 33u, 67u, 99u }) {
				auto changed = baseline;
				changed.neuralRenderingModelResolutionPercent = percent;
				Require((CheckedKey(changed) != key) ==
						enabled);
			}
		}
	}
	{
		Upscaling::Settings central{};
		central.neuralRenderingEnabled = true;
		central.neuralRenderingCentralAreaPercent = 50;
		central.neuralRenderingCentralFeatherPixels = 64;
		central.neuralRenderingModelResolutionPercent = 100;
		central.foveatedVendorDispatch = false;
		central.neuralRenderingFovOnly = false;
		central.neuralRenderingRenderscaleFov = false;
		globals::game::isVR = true;
		const auto key = CheckedKey(central);
		for (auto member : { &Upscaling::Settings::foveatedCenterArea, &Upscaling::Settings::foveatedCenterHorizontalScale,
				 &Upscaling::Settings::foveatedLeftEyeMaskOffsetX, &Upscaling::Settings::foveatedRightEyeMaskOffsetY }) {
			auto moved = central;
			moved.*member += 0.05f;
			Require(CheckedKey(moved) != key);
		}
	}
	Upscaling::Settings foveated{};
	foveated.neuralRenderingCentralAreaPercent = 100;
	foveated.neuralRenderingEnabled = true;
	foveated.foveatedVendorDispatch = true;
	foveated.foveatedCenterArea = 0.8f;
	foveated.neuralRenderingMode = static_cast<uint>(NeuralRendering::RenderingMode::Foveated);
	const auto foveatedKey = CheckedKey(foveated);
	{
		auto output = foveated;
		output.neuralRenderingMode = 0;
		output.neuralRenderingFovOnly = false;
		output.neuralRenderingRenderscaleFov = true;
		Require(CheckedKey(output) == foveatedKey);
	}
	{
		auto outer = foveated;
		outer.foveatedOuterBlendFeather = 0.05f;
		const auto original = CheckedKey(outer);
		auto hard = outer;
		hard.foveatedDisableOuterFeather = false;
		Require(CheckedKey(hard) == original);
		outer.foveatedOuterBlendFeather = 0.01f;
		Require(CheckedKey(outer) == original);
		outer.periphery_taa_enable = true;
		const auto taaKey = CheckedKey(outer);
		hard = outer;
		hard.foveatedDisableOuterFeather = false;
		Require(CheckedKey(hard) == taaKey);
		outer.foveatedOuterBlendFeather = 0.08f;
		Require(CheckedKey(outer) == taaKey);
	}

	for (bool vr : { false, true }) {
		globals::game::isVR = vr;
		for (uint mode : { 0u, 1u, 2u }) {
			auto actor = foveated;
			actor.neuralRenderingMode = mode;
			actor.neuralCharacterRenderingEnabled = true;
			const auto compositorKey = CheckedKey(actor);
			auto savedScenePreference = actor;
			savedScenePreference.neuralCharacterSceneStrengthsEnabled = true;
			Require(CheckedKey(savedScenePreference) == compositorKey);
			for (const auto field : { &Upscaling::Settings::neuralCharacterArmorStrength, &Upscaling::Settings::neuralCharacterWeaponsStrength }) {
				auto changed = actor;
				changed.*field = 0.375f;
				Require(CheckedKey(changed) != compositorKey);
				changed.neuralCharacterRenderingEnabled = false;
				auto inactive = changed;
				inactive.*field = 1.0f;
				Require(CheckedKey(changed) == CheckedKey(inactive));
			}
			actor.neuralCharacterProviderBlending = true;
			Require(CheckedKey(actor) != compositorKey);
			actor.neuralCharacterRenderingEnabled = false;
			const auto ordinaryKey = CheckedKey(actor);
			actor.neuralCharacterSceneStrengthsEnabled = true;
			const auto sceneKey = CheckedKey(actor);
			Require(sceneKey != ordinaryKey);
			for (const auto field : { &Upscaling::Settings::neuralCharacterMaximumDistanceMeters,
					 &Upscaling::Settings::neuralCharacterFocusScale, &Upscaling::Settings::neuralCharacterRoiMargin,
					 &Upscaling::Settings::neuralCharacterDepthThreshold }) {
				auto changed = actor;
				changed.*field += 0.25f;
				Require(CheckedKey(changed) == sceneKey);
			}
			for (const auto field : { &Upscaling::Settings::neuralCharacterMinimumFacePixelSize,
					 &Upscaling::Settings::neuralCharacterCropMode, &Upscaling::Settings::neuralCharacterRoiHoldFrames,
					 &Upscaling::Settings::neuralCharacterFeatherRadius }) {
				auto changed = actor;
				++(changed.*field);
				Require(CheckedKey(changed) == sceneKey);
			}
			for (const auto field : { &Upscaling::Settings::neuralCharacterPackedCrops,
					 &Upscaling::Settings::neuralCharacterAdaptiveRoiSelectionEnabled,
					 &Upscaling::Settings::neuralCharacterDepthAwareFeatherEnabled,
					 &Upscaling::Settings::neuralCharacterVisibilityDepthTestEnabled
#ifdef DEVBENCH_BRIDGE_ENABLED
					 ,
					 &Upscaling::Settings::neuralCharacterCurrentContextEnabled,
					 &Upscaling::Settings::neuralCharacterGpuMaskSupportEnabled
#endif
				 }) {
				auto changed = actor;
				changed.*field = !(changed.*field);
				Require(CheckedKey(changed) == sceneKey);
				changed.neuralCharacterRenderingEnabled = true;
				auto restricted = actor;
				restricted.neuralCharacterRenderingEnabled = true;
				Require(CheckedKey(changed) != CheckedKey(restricted));
			}
			for (const auto field : { &Upscaling::Settings::neuralCharacterFaceStrength, &Upscaling::Settings::neuralCharacterSkinStrength,
					 &Upscaling::Settings::neuralCharacterHairStrength, &Upscaling::Settings::neuralCharacterArmorStrength,
					 &Upscaling::Settings::neuralCharacterWeaponsStrength }) {
				auto changed = actor;
				changed.*field = 0.375f;
				Require(CheckedKey(changed) != sceneKey);
			}
		}
	}
	globals::game::isVR = true;
	for (const uint legacy : { 0u, 1u, 99u }) {
		foveated.neuralRenderingInsertionPoint = legacy;
		Require(CheckedKey(foveated) == foveatedKey);
	}
	foveated.neuralRenderingBlendFeather = 0.1f;
	Require(CheckedKey(foveated) == foveatedKey);
	auto curved = foveated;
	curved.foveatedBlendFalloff = 1.5f;
	Require(CheckedKey(curved) == CheckedKey(foveated));
	curved.foveatedBlendCurveEnabled = true;
	Require(CheckedKey(curved) == CheckedKey(foveated));
	curved.foveatedBlendFalloff = 1.0f;
	Require(CheckedKey(curved) == CheckedKey(foveated));
	curved.foveatedBlendFalloff = 1.5f;
	globals::game::isVR = false;
	Require(CheckedKey(curved) == CheckedKey(foveated));
	globals::game::isVR = true;
	for (const auto mode : { NeuralRendering::RenderingMode::FullResolution, NeuralRendering::RenderingMode::ReducedResolution }) {
		Upscaling::Settings baseline{};
		baseline.neuralRenderingCentralAreaPercent = 100;
		baseline.neuralRenderingCentralFeatherPixels = 64;
		baseline.neuralRenderingEnabled = true;
		baseline.neuralRenderingMode = static_cast<uint>(mode);
		baseline.foveatedVendorDispatch = true;
		baseline.foveatedCenterArea = 0.3f;
		baseline.foveatedCenterHorizontalScale = 1.0f;
		const auto key = CheckedKey(baseline);
		for (auto field : { &Upscaling::Settings::foveatedCenterArea, &Upscaling::Settings::foveatedLeftEyeMaskOffsetX,
				 &Upscaling::Settings::foveatedRightEyeMaskOffsetY, &Upscaling::Settings::foveatedCenterHorizontalScale }) {
			auto changed = baseline;
			changed.*field += 0.1f;
			Require(CheckedKey(changed) != key);
		}
		auto changed = baseline;
		changed.neuralRenderingInsertionPoint = 1;
		Require(CheckedKey(changed) == key);
		baseline.foveatedPeripheryMaskVisualization = true;
		changed = baseline;
		changed.foveatedCenterArea = 0.5f;
		Require(CheckedKey(changed) != CheckedKey(baseline));
		baseline.foveatedVendorDispatch = false;
		changed = baseline;
		changed.foveatedCenterArea = 0.5f;
		Require(CheckedKey(changed) == CheckedKey(baseline));
		changed = baseline;
		changed.neuralRenderingRenderscaleFov = true;
		Require(CheckedKey(changed) == CheckedKey(baseline));
		changed.foveatedVendorDispatch = true;
		Require(CheckedKey(changed) != CheckedKey(baseline));
		changed = baseline;
		changed.foveatedCenterArea = 0.5f;
		globals::game::isVR = false;
		Require(CheckedKey(changed) == CheckedKey(baseline));
		globals::game::isVR = true;
	}
	CheckNoAllocations();
	std::puts("NR settings key: normalization, exact compatibility, Visuals exchange and zero allocations passed");
}
