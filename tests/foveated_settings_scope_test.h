#pragma once

#include "FeatureSettingsScope.h"

void TestFoveatedSettingsScope()
{
	using namespace FeatureSettingsScope;
	for (const bool taa : { false, true }) {
		Upscaling::Settings fitted{};
		fitted.foveatedVendorDispatch = true;
		fitted.foveatedCenterArea = .6f;
		fitted.foveatedCenterHorizontalScale = 1.1f;
		fitted.foveatedLeftEyeMaskOffsetX = -.02f;
		fitted.foveatedRightEyeMaskOffsetY = .01f;
		fitted.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(fitted);
		fitted.periphery_taa_enable = taa;
		FoveatedMaskCalibration::InheritFovOnlyBoundary(fitted);
		const json incoming = fitted;
		for (const auto& [key, value] : incoming.items()) {
			if (key.starts_with("foveated") || key.starts_with("periphery_taa_"))
				Check(std::ranges::find(UpscalingFoveation::kSettingsKeys, key) != UpscalingFoveation::kSettingsKeys.end(),
					"VR footer must own every serialized FOV field, including calibration metadata");
		}
		auto previous = incoming;
		previous["foveatedCenterArea"] = .4f;
		previous["foveatedMaskSetup"] = json::object();
		previous["qualityMode"] = 4;
		previous["renderScaleMode"] = 1;
		previous["sharpnessDLSS"] = .75;
		previous["neuralRenderingEnabled"] = true;
		const json current{ { kVR, { { "value", 1 } } }, { kReverseZ, { { "enabled", true } } },
			{ kUpscaling, incoming }, { "Screen Space GI", { { "EnableFoveated", false }, { "ExperimentalOCUEffectFoveation", true }, { "NumSteps", 16 } } },
			{ "Screen Space Shadows", { { "EnableFoveated", 0 }, { "SampleCount", 64 } } } };
		json saved = current;
		saved[kUpscaling] = previous;
		saved["Screen Space GI"]["NumSteps"] = 8;
		saved["Screen Space Shadows"]["SampleCount"] = 32;
		Check(!MenuSettingsEqual(saved, current, kVR), "A changed fitted mask must mark the VR footer dirty");
		Copy(saved, current, kVR);
		Check(MenuSettingsEqual(saved, current, kVR), "Saving VR must mark its entire FOV cohort clean");
		Check(saved[kUpscaling]["qualityMode"] == 4 && saved[kUpscaling]["renderScaleMode"] == 1 &&
				  saved[kUpscaling]["sharpnessDLSS"] == .75 && saved[kUpscaling]["neuralRenderingEnabled"] == true,
			"VR save must preserve pending performance, render-scale, sharpening and NR choices");
		Check(saved["Screen Space GI"]["NumSteps"] == 8 && saved["Screen Space Shadows"]["SampleCount"] == 32,
			"VR save must preserve effect quality profile fields");
		Check(saved["Screen Space GI"]["ExperimentalOCUEffectFoveation"] == true,
			"VR save must retain the alternative OCU sampling control hosted on the FOV page");
		const auto loaded = saved[kUpscaling].get<Upscaling::Settings>();
		Check(FoveatedMaskCalibration::HasFovOnlySetup(loaded) && loaded.periphery_taa_enable == taa &&
				  loaded.foveatedCenterArea == fitted.foveatedCenterArea && loaded.foveatedMaskSetup == fitted.foveatedMaskSetup,
			"VR save/reload must retain the fitted hard geometry and its matching confirmation in either mode");
		Check(loaded.foveatedDisableOuterFeather, "VR save must retain the hard boundary policy");
		const auto reset = MergeSection(kVR, kUpscaling, saved.at(kUpscaling), json::object()).get<Upscaling::Settings>();
		Check(reset.foveatedMaskSetup == Upscaling::Settings{}.foveatedMaskSetup && !reset.periphery_taa_enable &&
				  !reset.foveatedVendorDispatch && reset.foveatedDisableOuterFeather && reset.qualityMode == loaded.qualityMode &&
				  reset.renderScaleMode == loaded.renderScaleMode && reset.sharpnessDLSS == loaded.sharpnessDLSS &&
				  reset.neuralRenderingEnabled == loaded.neuralRenderingEnabled,
			"VR defaults must clear only FOV state without changing the renderer, appearance or NR profile");
		auto effectEdit = current;
		effectEdit["Screen Space GI"]["EnableFoveated"] = true;
		Check(!MenuSettingsEqual(current, effectEdit, kVR), "Hosted SSGI FOV edits must mark VR dirty");
		effectEdit = current;
		effectEdit["Screen Space GI"]["ExperimentalOCUEffectFoveation"] = false;
		Check(!MenuSettingsEqual(current, effectEdit, kVR), "Hosted OCU sampling edits must mark VR dirty");
		Check(Includes(kVR, kUpscaling) && Includes(kVR, "Screen Space GI") &&
				  !IncludesAppearance(kVR, kUpscaling) && !IncludesAppearance(kVR, "Screen Space GI"),
			"VR's hosted FOV ownership must not capture Visuals appearance edits");
	}
}
