#include "Features/FoveatedCommon.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/NeuralRendering/ConfigurationSerialization.h"
#include "Features/Upscaling/NeuralRendering/Renderer.h"
#include "Features/Upscaling/NeuralRendering/Runtime.h"
#include "Features/VR.h"
#include "Menu.h"
#include "Menu/SettingsPage.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/UI.h"
#include <cstdint>
#include <optional>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	constexpr const char* kFoveatedUpscalingSetupInstructions = R"(Automatic setup:
1) Select FOV only, then press Automatic Headset Setup. 100% Outer Coverage fits a hard, full-quality boundary around the view supplied by your headset.
2) Turn FOV Mask Visualization on. Yellow-and-black stripes begin outside that hard boundary; there is no outer fade.
3) Lower Outer Coverage until stripes just enter your view, then increase slightly to leave a small margin beyond your visible edges and corners. Release after each change; the masks and centre refit automatically. You do not need Calibrate Masks for automatic setup or Outer Coverage changes.
4) Check each eye separately, then both eyes open, including edges and corners. Turn visualization off and check for flicker. Increase coverage slightly if needed.
5) For a mask smaller than the full eye image, click Mask setup finished to confirm your checked fit, then Save settings. Yellow means that fit needs confirmation. Full-eye coverage needs no confirmation; save it directly. FOV + TAA requires a smaller confirmed mask.

Manual adjustments (optional alternative or fine-tuning):
Manual adjustments may give a closer fit and greater savings than automatic setup alone. Keep the outer edges and corners clear in each eye and with both eyes open.
1) Select FOV only, turn visualization on and expand Manual adjustments. You can fine-tune the automatic fit or start manually without Automatic Headset Setup.
2) Use FOV Only Visible Scale for size, Expand FOV Scale R/L for width, and each eye's X/Y sliders for position. Fit each eye so stripes sit beyond your visible edges and corners with a small safety margin.
3) Use Calibrate Masks inside Manual adjustments to refit the centre and cover shared-view gaps after manual changes. It keeps your chosen Outer Coverage percentage. If the VR runtime cannot supply calibration data, finish the fit manually. Check each eye and both eyes together again.
4) Turn visualization off and check for flicker. Adjust again if needed. Confirm a smaller mask with Mask setup finished, then Save settings, including after changing a previously confirmed fit. Full-eye coverage can be saved directly.

Optional: after confirming a smaller FOV mask, select FOV + TAA for further performance savings (not compatible with NR). Adjust centre size and the smooth centre-to-TAA transition inside the visible image; your hard outer borders stay fixed.

Recheck older fits that used an outer fade. Saved full-quality mask geometry is retained, but the faded area outside it is no longer included.)";
}

void Upscaling::DrawFovSettingsLink() const
{
	const bool linkFitsInline = ImGui::GetContentRegionAvail().x >= ImGui::CalcTextSize("Configure in VR > FOV").x + ImGui::GetStyle().ItemSpacing.x;
	ImGui::TextWrapped("Configure in");
	if (linkFitsInline)
		ImGui::SameLine();
	{
		auto& vr = globals::features::vr;
		auto disabled = Util::DisableGuard(!vr.loaded || (globals::state && globals::state->IsFeatureDisabled(vr.GetShortName())));
		if (ImGui::TextLink("VR > FOV"))
			vr.OpenFovSettings();
	}
	if (auto tooltip = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Open VR settings on the FOV tab to configure foveated upscaling.");
	}
}

void Upscaling::DrawNeuralRenderingFovWarning(bool a_neuralRenderingMenu) const
{
	const bool usesFov = NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly,
		globals::game::isVR, settings.neuralRenderingRenderscaleFov);
	if (a_neuralRenderingMenu && globals::game::isVR && usesFov && NeuralRendering::Runtime::IsInstalled() &&
		!IsNeuralRenderingFovConfigurationAvailable(GetUpscaleMethod())) {
		Util::Text::WrappedWarning("Shared FOV is unavailable. Check VR > FOV and select DLSS or FSR.");
		DrawFovSettingsLink();
		return;
	}
	if (!globals::game::isVR || !IsNeuralRenderingEnabled(settings) || !usesFov)
		return;
	if (a_neuralRenderingMenu && (!neuralRenderingReplacedFovTaa ||
									 !NeuralRendering::RequiresFoveatedMask(GetNeuralRenderingMode(), settings.neuralRenderingFovOnly, globals::game::isVR, settings.neuralRenderingRenderscaleFov) ||
									 !IsNeuralRenderingFovConfigurationAvailable(GetUpscaleMethod())))
		return;
	Util::Text::WrappedError("NR uses the FOV centre without TAA. Fit both masks to cover your visible headset view.");
}

void Upscaling::DrawPeripheryTAAControl()
{
	NeuralRendering::NormalizeRenderingCoverage(settings, globals::game::isVR);
	const bool nrEnabled = IsNeuralRenderingEnabled(settings);
	const bool setupReady = FoveatedMaskCalibration::HasPeripheryTaaSetup(settings);
	if (auto combo = Util::Widgets::ComboBox("FOV mode", settings.periphery_taa_enable ? "FOV + TAA" : "FOV only")) {
		for (const bool taa : { false, true }) {
			const bool selected = settings.periphery_taa_enable == taa;
			const bool unavailable = taa && (nrEnabled || !setupReady);
			auto guard = Util::DisableGuard(unavailable);
			if (ImGui::Selectable(taa ? "FOV + TAA" : "FOV only", selected) && !selected) {
				pendingFoveatedMaskScaling.reset();
				settings.periphery_taa_enable = taa;
				FoveatedMaskCalibration::InheritFovOnlyBoundary(settings);
				InvalidateFrameScopedUpscalingState();
				RequestHistoryReset();
			}
			if (selected)
				ImGui::SetItemDefaultFocus();
			if (unavailable && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
				ImGui::SetTooltip("%s", nrEnabled ? "FOV + TAA is unavailable while Neural Rendering is enabled." :
													"Finish the FOV-only fit and click Mask setup finished first. TAA requires a smaller visible mask.");
		}
	}
	DrawNeuralRenderingFovWarning(false);
}

void Upscaling::DrawFoveatedBlendSettings()
{
	if (!settings.periphery_taa_enable)
		return;

	bool enabled = settings.foveatedBlendCurveEnabled;
	float falloff = settings.foveatedBlendFalloff;
	bool changed = Util::Widgets::Checkbox("FOV Blend Curve", &enabled);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Reshapes the smooth centre-to-TAA transition inside the visible image.");
		ImGui::TextUnformatted("Off restores the standard transition and remembers the curve value. The hard outer boundary stays fixed.");
	}
	{
		auto guard = Util::DisableGuard(!enabled);
		changed |= Util::Widgets::SliderFloat("FOV Blend Falloff", &falloff, FoveatedBlendPolicy::MinFalloff, FoveatedBlendPolicy::MaxFalloff, "%.2f");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("1.00 keeps current feathering; lower favors the center, higher favors the periphery.");
			ImGui::TextUnformatted("Mask shape and transition width stay the same.");
		}
	}
	if (changed)
		SetFoveatedBlendCurve(enabled, falloff);
}

void Upscaling::DrawFoveatedCalibration()
{
	using FoveatedMaskCalibration::CaptureMode;
	const bool headsetSetup = ImGui::Button("Automatic Headset Setup");
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("Fits a hard, full-quality boundary around each eye's view supplied by OpenVR and sets Outer Coverage to 100%%. Lower coverage to find your visible boundary, leaving a small safety margin. The masks and centre refit automatically; individual eye views may need X/Y fine-tuning. Without a visible-area mesh, the starting fit covers the full eye texture.");
	float percent = headsetSetup ? 100.0f : pendingFoveatedMaskScaling.value_or(settings.foveatedAutomaticMaskScaling);
	bool scaleChanged = false;
	{
		const bool compatible = FoveatedMaskCalibration::MatchesProfile(settings.foveatedCalibrationReference,
			false, settings.foveatedCenterArea, FoveatedCommon::GetOuterFeather(settings.foveatedOuterBlendFeather));
		if (!compatible)
			pendingFoveatedMaskScaling.reset();
		auto guard = Util::DisableGuard(!compatible);
		scaleChanged = Util::Widgets::SliderFloat("Outer Coverage", &percent,
			FoveatedMaskCalibration::kMinimumPercent, FoveatedMaskCalibration::kMaximumPercent, "%.1f%%");
		if (scaleChanged)
			pendingFoveatedMaskScaling = percent;
		scaleChanged = pendingFoveatedMaskScaling.has_value() && !ImGui::IsItemActive();
	}
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped(
			"Scales your saved outer view from 25%% to 100%%. After Automatic Headset Setup, 100%% is the maximum view supplied by OpenVR; your eyes may see less. This is a size control, not the percentage of area saved.\n\n"
			"Yellow-and-black stripes begin outside the hard boundary. Decrease until stripes just enter your view, then increase slightly to leave a small margin beyond the visible edges and corners. Release after each adjustment: the masks and centre refit automatically, without Calibrate Masks. Check each eye, then both eyes open, and check for flicker with visualization off. Confirm smaller masks with Mask setup finished, then Save settings. Full-eye coverage can be saved directly.");
	bool capture = false;
	if (ImGui::CollapsingHeader("Manual adjustments")) {
		ImGui::TextWrapped("Optional fine-tuning may give a closer fit and greater savings. Use Calibrate Masks after manual changes, then check both eyes and confirm any smaller mask with Mask setup finished.");
		auto manual = GetFoveatedMaskProfileParams(settings, false);
		bool manualChanged = Util::Widgets::SliderFloat("FOV Only Visible Scale", &manual.centerScale,
			FoveatedCommon::kCenterScaleMin, FoveatedCommon::kCenterScaleMax, "%.2f");
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Fits the hard, full-quality boundary around the visible headset area. Leave a small margin beyond each eye's visible edges and corners. Smaller values cover less; 1.00 covers the full eye image.");
		manualChanged |= Util::Widgets::SliderFloat("Expand FOV Scale R/L", &manual.centerHorizontalScale, FoveatedCommon::kCenterHorizontalScaleMin, FoveatedCommon::kCenterHorizontalScaleMax, "%.2f");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Widens the upscaling center mask horizontally.");
			ImGui::TextUnformatted("1.00 = no extra width; 2.00 = maximum extra width.");
		}

		auto drawEyeOffsetTooltip = [&](const char* eye, const char* axis, const char* direction) {
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::Text("%s-eye %s mask offset. Shared with FOV + TAA.", eye, axis);
				ImGui::TextUnformatted(direction);
			}
		};
		manualChanged |= Util::Widgets::SliderFloat("FOV Left Eye Offset X", &manual.leftOffsetX, kFoveatedMaskOffsetAdjustMin, kFoveatedMaskOffsetAdjustMax, "%.3f");
		drawEyeOffsetTooltip("Left", "horizontal", "+X moves right, -X moves left.");
		manualChanged |= Util::Widgets::SliderFloat("FOV Right Eye Offset X", &manual.rightOffsetX, kFoveatedMaskOffsetAdjustMin, kFoveatedMaskOffsetAdjustMax, "%.3f");
		drawEyeOffsetTooltip("Right", "horizontal", "+X moves right, -X moves left.");
		manualChanged |= Util::Widgets::SliderFloat("FOV Left Eye Offset Y", &manual.leftOffsetY, kFoveatedMaskOffsetAdjustMin, kFoveatedMaskOffsetAdjustMax, "%.3f");
		drawEyeOffsetTooltip("Left", "vertical", "+Y moves down, -Y moves up.");
		manualChanged |= Util::Widgets::SliderFloat("FOV Right Eye Offset Y", &manual.rightOffsetY, kFoveatedMaskOffsetAdjustMin, kFoveatedMaskOffsetAdjustMax, "%.3f");
		drawEyeOffsetTooltip("Right", "vertical", "+Y moves down, -Y moves up.");

		capture = ImGui::Button("Calibrate Masks");
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextWrapped("Refits a manual FOV-only setup using each eye's outer edges and fills the centre. Press after manual size, R/L expansion or X/Y changes. Automatic Headset Setup and Outer Coverage already refit automatically and do not need this step. Keeps your chosen coverage percentage; check both eyes, then confirm any smaller mask with Mask setup finished.");
		if (manualChanged) {
			const auto previousSettings = settings;
			settings.foveatedCenterArea = ClampFoveatedCenterScale(manual.centerScale);
			settings.foveatedCenterHorizontalScale = ClampFoveatedCenterHorizontalScale(manual.centerHorizontalScale);
			settings.foveatedLeftEyeMaskOffsetX = ClampFoveatedMaskOffsetAdjustment(manual.leftOffsetX);
			settings.foveatedLeftEyeMaskOffsetY = ClampFoveatedMaskOffsetAdjustment(manual.leftOffsetY);
			settings.foveatedRightEyeMaskOffsetX = ClampFoveatedMaskOffsetAdjustment(manual.rightOffsetX);
			settings.foveatedRightEyeMaskOffsetY = ClampFoveatedMaskOffsetAdjustment(manual.rightOffsetY);
			if (!HandleNeuralRenderingSettingsTransition(previousSettings, "VR FOV mask geometry")) {
				settings = previousSettings;
				foveatedCalibrationWarning = true;
				foveatedCalibrationMessage = "NR could not switch FOV coverage; previous settings retained.";
				capture = false;
			}
		}
	}
	if (headsetSetup || capture || scaleChanged) {
		pendingFoveatedMaskScaling.reset();
		const auto previous = settings;
		auto candidate = settings;
		foveatedCalibrationWarning = !PrepareFoveatedMaskCalibration(candidate, headsetSetup ? CaptureMode::Headset : capture ? CaptureMode::Manual :
																																CaptureMode::Reuse,
			percent, foveatedCalibrationMessage);
		if (!foveatedCalibrationWarning) {
			settings = candidate;
			InvalidateFrameScopedUpscalingState();
			RequestHistoryReset();
			foveatedCalibrationWarning = !HandleNeuralRenderingSettingsTransition(previous, "FOV mask calibration");
			if (foveatedCalibrationWarning) {
				settings = previous;
				foveatedCalibrationMessage = "NR could not switch FOV coverage; previous calibration retained. Check NR status.";
			} else
				foveatedCalibrationMessage = settings.foveatedCenterArea >= FoveatedCommon::kFullCoverageThreshold && !settings.periphery_taa_enable ?
				                                 "Headset view fitted. This needs full-eye coverage (0% area saved). Turn on visualization and lower Outer Coverage to find your visible boundary." :
				                                 "Coverage fitted. Check outer edges for flicker; increase Outer Coverage if needed.";
		}
	}
	{
		const bool setupRequired = FoveatedCommon::IsActiveCoverage(settings.foveatedCenterArea);
		const bool setupConfirmed = FoveatedMaskCalibration::HasFovOnlySetup(settings);
		auto guard = Util::DisableGuard(setupConfirmed || !setupRequired);
		const bool finishSetup = [&]() {
			if (setupConfirmed || !setupRequired)
				return ImGui::Button("Mask setup finished");
			const auto highlight = Util::StatusButtonStyle(globals::menu->GetTheme().StatusPalette.Warning);
			return ImGui::Button("Mask setup finished");
		}();
		if (finishSetup && setupRequired) {
			foveatedCalibrationWarning = !ConfirmFoveatedMaskSetup(settings, foveatedCalibrationMessage);
			if (!foveatedCalibrationWarning)
				foveatedCalibrationMessage.clear();
		}
	}
	if (auto _tt = Util::HoverTooltipWrapper())
		ImGui::TextWrapped("For a mask smaller than the full eye image, check each eye separately, then both eyes open, and click to confirm. Yellow means that fit needs confirmation. Unlocks FOV + TAA when NR is off; available shared-view checks must pass. Full-eye coverage needs no confirmation and can be saved directly. Changing a smaller outer mask requires confirmation again.");
	if (!FoveatedCommon::IsActiveCoverage(settings.foveatedCenterArea))
		ImGui::TextUnformatted("Full-eye coverage needs no mask confirmation. Save settings to keep it. FOV + TAA requires a smaller visible mask that still covers your headset view.");
	if (!foveatedCalibrationMessage.empty()) {
		if (foveatedCalibrationWarning)
			Util::Text::WrappedWarning("%s", foveatedCalibrationMessage.c_str());
		else
			ImGui::TextWrapped("%s", foveatedCalibrationMessage.c_str());
	}
	if (FoveatedMaskCalibration::HasFovOnlySetup(settings) && IsNeuralRenderingEnabled(settings))
		ImGui::TextUnformatted("FOV + TAA is unavailable while NR is enabled.");
}

void Upscaling::DrawFoveatedSetupInstructions()
{
	MenuUI::InstructionsPanel("Upscaling FOV Setup Instructions", "##UpscalingFOVSetupInstructions", kFoveatedUpscalingSetupInstructions);
}

void Upscaling::DrawFoveatedSettings()
{
	if (!globals::game::isVR) {
		MenuUI::AvailabilityNotice("VR FOV mask setup is available only in VR.");
		return;
	}
	if (!loaded) {
		MenuUI::AvailabilityNotice("VR FOV mask setup requires Upscaling.");
		return;
	}

	const uint64_t resourceSettingsKeyBefore = BuildUpscalingResourceMutationSettingsKey(settings);
	auto invalidateChangedSettings = ScopeExit([&]() {
		if (resourceSettingsKeyBefore != BuildUpscalingResourceMutationSettingsKey(settings))
			InvalidateFrameScopedUpscalingState();
	});
	SanitizeFoveatedSettings(settings);
	const UpscaleMethod upscaleMethod = GetUpscaleMethod();
	const bool foveatedDispatchSupportedForMethod = SupportsFoveatedVendorDispatch(upscaleMethod);

	if (foveatedDispatchSupportedForMethod) {
		bool fovEnabled = settings.foveatedVendorDispatch;
		if (Util::Widgets::Checkbox("Foveated Upscaling (FOV)", &fovEnabled))
			SetFoveatedUpscalingEnabled(fovEnabled);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Enables VR FOV-mask upscaling.");
			ImGui::TextUnformatted("Enable foveated upscaling controls and the shared mask for VR FOV effects.");
			ImGui::TextUnformatted("Also select SSGI FOV and Screen Space Shadows FOV, without enabling their parent effects.");
		}
	} else {
		ImGui::TextDisabled(kFoveatedUpscalingMethodAvailabilityText);
	}

	const bool foveatedDispatchRequestedForMethod = IsFoveatedVendorDispatchRequested(settings, upscaleMethod);
	auto drawInactiveSavedFoveatedProfile = [&](const char* a_reason) {
		const float savedFovOnlyVisibleScale = ClampFoveatedCenterScale(settings.foveatedCenterArea);
		const float savedTaaCenterScale = ClampFoveatedCenterScale(settings.periphery_taa_center_area);
		const float savedTaaVisibleScale = ClampPeripheryTAAOuterScaleForCenter(settings.periphery_taa_outer_scale, savedTaaCenterScale);
		if (settings.periphery_taa_enable) {
			ImGui::TextDisabled(
				"Saved FOV profile inactive (%s): FOV + TAA center %.2f, visible %.2f.",
				a_reason,
				savedTaaCenterScale,
				savedTaaVisibleScale);
		} else {
			ImGui::TextDisabled(
				"Saved FOV profile inactive (%s): FOV only visible %.2f.",
				a_reason,
				savedFovOnlyVisibleScale);
		}
	};
	if (!foveatedDispatchRequestedForMethod) {
		drawInactiveSavedFoveatedProfile(foveatedDispatchSupportedForMethod ? "enable Foveated Upscaling (FOV)" : "requires DLSS or FSR");
		return;
	}

	auto drawActiveFoveatedProfileStatus = [&]() {
		const auto activeFoveatedProfile = GetActiveUpscalingFoveatedProfile();
		if (activeFoveatedProfile.available && activeFoveatedProfile.mode == FoveatedUpscalingMode::PeripheralTAA) {
			ImGui::Text(
				"Active FOV mode: %s, center %.2f, visible %.2f",
				GetFoveatedUpscalingModeName(activeFoveatedProfile.mode),
				activeFoveatedProfile.vendorCenterScale,
				activeFoveatedProfile.sharedVisibleScale);
		} else if (activeFoveatedProfile.available) {
			ImGui::Text(
				"Active FOV mode: %s, visible %.2f",
				GetFoveatedUpscalingModeName(activeFoveatedProfile.mode),
				activeFoveatedProfile.sharedVisibleScale);
		} else if (IsFoveatedMaskConfigured(settings, upscaleMethod, settings.periphery_taa_enable && !Upscaling::IsNeuralRenderingEnabled(settings))) {
			MenuUI::AvailabilityNotice("FOV is configured; waiting for runtime upscaling.");
		} else {
			ImGui::TextDisabled("Active FOV mode: Off (full visible coverage).");
		}
	};

	DrawPeripheryTAAControl();
	DrawFoveatedSetupInstructions();

	if (IsDefaultFoveatedMaskGeometry(settings)) {
		Util::Text::WrappedWarning("Default FOV mask active. Tune it for your HMD for best image and performance.");
	}

	Util::Widgets::Checkbox("FOV Mask Visualization", &settings.foveatedPeripheryMaskVisualization);
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Temporary setup preview; it is not saved with your settings.");
		ImGui::TextUnformatted("Works at full coverage and with an in-game menu open. Pauses during loading; turns off when you close CSX.");
		ImGui::TextUnformatted("Each eye shows its own mask: magenta = left FOV, green = right FOV, charcoal = TAA.");
		ImGui::TextUnformatted("Yellow-and-black stripes (80% opaque) begin outside this eye's hard coverage boundary, including uncovered areas toward the centre.");
		ImGui::TextUnformatted("Fit that boundary beyond all visible edges and corners in each eye. FOV + TAA keeps its smooth centre transition inside the same outer boundary.");
		ImGui::TextUnformatted("Shared-view coverage gaps are checked automatically and reported separately below.");
		ImGui::TextUnformatted("Preview bypasses DLSS/FSR, TAA and NR; the scene may shimmer. Turn it off to check image quality.");
		ImGui::TextUnformatted(FoveatedMaskCalibration::HasLegacyTaaProfile(settings) && settings.periphery_taa_enable ?
								   "A legacy TAA profile is active with a hard outer boundary. Recheck older fits that used an outer fade." :
							   settings.periphery_taa_enable ? "The visible boundary is inherited from FOV only." :
															   "Run Automatic Headset Setup and adjust Outer Coverage, or fit each eye manually and press Calibrate Masks.");
	}

	if (!settings.periphery_taa_enable)
		DrawFoveatedCalibration();
	if (settings.foveatedVendorDispatch) {
		const auto binocular = GetFoveatedBinocularCoverage();
		if (!binocular.available)
			MenuUI::AvailabilityNotice("Shared-view check unavailable. Check each eye separately, then with both eyes open.");
		else if (binocular.hasGap)
			Util::Text::WrappedWarning("Shared-view coverage gap. Run Automatic Headset Setup, or refit the outer edges in FOV only and press Calibrate Masks.");
		else {
			ImGui::TextDisabled("Shared-view coverage: no gaps detected.");
			Util::AddTooltip("The outer regions may differ between eyes.");
		}
	}
	const auto coverage = GetFoveatedMaskCoverage();
	ImGui::Text("FOV area saved (approx.): L %.1f%% / R %.1f%%", coverage[0].savedPercent, coverage[1].savedPercent);
	Util::AddTooltip("Area saved estimates eye-texture pixels outside the hard boundary, including pixels hidden by headset lenses. The centre-to-TAA transition stays inside it. This is not a performance estimate.");

	MenuUI::SectionPanelScope sectionPanels;
	MenuUI::SectionHeading("Upscaling FOV Controls");

	if (settings.periphery_taa_enable && FoveatedMaskCalibration::HasLegacyTaaProfile(settings)) {
		Util::Text::WrappedWarning("A legacy FOV + TAA profile is active with a hard outer boundary. Recheck older fits that used an outer fade. To change its mask, select FOV only, fit both eyes and click Mask setup finished. Switching to FOV only can increase DLSS/FSR work.");
		DrawFoveatedBlendSettings();
		drawActiveFoveatedProfileStatus();
		return;
	}

	const auto previousSettings = settings;
	auto coverageTransition = ScopeExit([&]() {
		if (!HandleNeuralRenderingSettingsTransition(previousSettings, "VR FOV mask geometry")) {
			settings = previousSettings;
			Util::Text::WrappedError("NR could not switch FOV coverage; previous settings retained.");
		}
	});
	if (settings.periphery_taa_enable) {
		const float minimum = FoveatedMaskCalibration::MinimumInnerScale(settings);
		{
			auto guard = Util::DisableGuard(minimum >= settings.foveatedCenterArea);
			Util::Widgets::SliderFloat("Centre DLSS/FSR size", &settings.periphery_taa_center_area,
				minimum, settings.foveatedCenterArea, "%.2f");
		}
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Smaller = less DLSS/FSR processing and more TAA around the centre. TAA fills the rest of your confirmed mask; the visible boundary stays fixed. To change its outer edges, return to FOV only and finish setup again.");
		Util::Widgets::SliderFloat("Centre / TAA feather", &settings.periphery_taa_center_blend_feather,
			0.0f, FoveatedCommon::kMaximumFeather, "%.3f");
		if (auto _tt = Util::HoverTooltipWrapper())
			ImGui::TextUnformatted("Softens the transition from DLSS/FSR to TAA. The effective width is limited to keep it inside your outer mask.");
		DrawFoveatedBlendSettings();
		FoveatedMaskCalibration::InheritFovOnlyBoundary(settings);
		drawActiveFoveatedProfileStatus();
		return;
	}

	FoveatedMaskCalibration::InheritFovOnlyBoundary(settings);

	ImGui::Dummy(ImVec2(0.0f, 4.0f));
	drawActiveFoveatedProfileStatus();
}
