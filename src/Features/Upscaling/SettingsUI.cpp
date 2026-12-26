#include "Features/FoveatedCommon.h"
#include "Features/Upscaling.h"
#include "Features/Upscaling/Detail/Foveation.h"
#include "Features/Upscaling/Detail/RenderDoc.h"
#include "Features/Upscaling/Detail/ResourceKey.h"
#include "Features/Upscaling/Detail/ScopeExit.h"
#include "Features/Upscaling/Detail/Settings.h"
#include "Features/Upscaling/Detail/Sharpening.h"
#include "Features/Upscaling/Detail/VRLoading.h"
#include "Features/Upscaling/Detail/VRPolicy.h"
#include "Features/Upscaling/Detail/VRRelatch.h"
#include "Features/Upscaling/ReflexPolicy.h"
#include "Features/Upscaling/VRRenderScaleModePolicy.h"
#include "Menu.h"
#include "Menu/Fonts.h"
#include "Menu/SettingsPage.h"
#include "State.h"
#include "Utils/D3D.h"
#include "Utils/Game.h"
#include "Utils/OpenCompositeInterop.h"
#include "Utils/UI.h"
#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <format>
#include <optional>
#include <string>

using namespace UpscalingDetail;

namespace UpscalingDetail
{
	void DrawDLSSPresetTooltip(uint32_t preset)
	{
		ImGui::TextWrapped("K for DLAA, Quality and Balanced. L/M for Performance and Ultra Performance on newer RTX cards. RTX 3000 series: start with F; compare E.");
		switch (preset) {
		case Upscaling::kDLSSPresetJ:
			ImGui::TextUnformatted("DLAA/Quality/Balanced: less ghosting than K but more flicker, at similar speed. Use if K ghosts.");
			break;
		case Upscaling::kDLSSPresetK:
			ImGui::TextUnformatted("Recommended default for DLAA/Quality/Balanced: fast, stable image quality.");
			break;
		case Upscaling::kDLSSPresetL:
			ImGui::TextUnformatted("Ultra Performance default on newer RTX cards: sharper and steadier, but costs more than J/K/F.");
			ImGui::TextUnformatted("For RTX 3000-series cards, F is usually the better Performance/Ultra Performance choice.");
			break;
		case Upscaling::kDLSSPresetM:
			ImGui::TextUnformatted("Performance default on newer RTX cards: L-like quality improvements at speed closer to J/K.");
			ImGui::TextUnformatted("For RTX 3000-series cards, F is usually the better Performance/Ultra Performance choice.");
			break;
		case Upscaling::kDLSSPresetF:
			ImGui::TextUnformatted("Legacy/deprecated preset. Best Performance/Ultra Performance starting point for RTX 3000-series cards.");
			ImGui::TextUnformatted("If you want the adjacent legacy comparison profile, try E.");
			break;
		case Upscaling::kDLSSPresetE:
			ImGui::TextUnformatted("Legacy/deprecated preset. Secondary comparison option next to F for older DLSS behavior.");
			ImGui::TextUnformatted("RTX 3000 series: start with F, then compare legacy E.");
			break;
		default:
			ImGui::TextUnformatted("Recommended default for DLAA/Quality/Balanced: fast, stable image quality.");
			break;
		}
	}
}

namespace
{
	void DrawFrameGenerationEnabledToggle(Upscaling::Settings& a_settings)
	{
		bool enabled = a_settings.frameGenerationMode != 0;
		if (Util::Widgets::Checkbox("Frame Generation", &enabled)) {
			a_settings.frameGenerationMode = enabled ? 1u : 0u;
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Enables generated intermediate frames for higher apparent framerate.");
			ImGui::TextUnformatted("Toggling this setting requires a restart to work correctly.");
		}
	}

	void DrawFrameGenerationForceEnableToggle(Upscaling& a_upscaling)
	{
		bool forceEnabled = a_upscaling.settings.frameGenerationForceEnable != 0;
		if (Util::Widgets::Checkbox("Force Enable Frame Generation", &forceEnabled)) {
			a_upscaling.settings.frameGenerationForceEnable = forceEnabled ? 1u : 0u;
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Forces Frame Generation on unsupported/low-refresh setups.");
			ImGui::Text("Detected refresh rate: %.2f Hz", a_upscaling.refreshRate);
		}
	}
}

namespace
{
	void DrawVRRenderScaleModeTooltip()
	{
		ImGui::TextUnformatted("Can provide a strong performance boost, but it is not fully tested in all situations.");
		ImGui::TextUnformatted("DLSS/FSR VR only. Required while NR Before DLSS is enabled.");
		ImGui::TextUnformatted("CSX applies changes while render targets rebuild.");
		ImGui::TextUnformatted("Restart Skyrim VR if the change stays pending.");
	}

	void DrawVRRenderScaleModeSetting(
		Upscaling& a_upscaling,
		const Upscaling::VRRenderScaleDesiredProfile& a_profile)
	{
		const bool methodEligible = IsRenderScaleMethodEligible(a_profile.method);
		const bool qualityEligible = IsRenderScaleQualityMode(a_profile.qualityMode);
		const bool startupNativeFallbackActive = a_upscaling.IsVRStartupNativeFallbackRestartRequired();
		const auto renderScale = VRRenderScaleModePolicy::Resolve(
			methodEligible, qualityEligible,
			startupNativeFallbackActive ? a_upscaling.IsVRStartupNativeFallbackSavedIntentActive() : a_profile.renderScaleModePreference);
		const bool canEdit = methodEligible && qualityEligible &&
		                     !a_upscaling.IsOpenCompositeUpscalingBlocked() &&
		                     !(a_upscaling.IsNeuralRenderingRenderScaleRequired() && renderScale.enabled);
		bool renderScaleMode = renderScale.enabled;
		{
			auto disabledGuard = Util::DisableGuard(!canEdit);
			const bool renderScaleChanged = Util::Widgets::Checkbox("Render Scale", &renderScaleMode);
			const bool renderScaleEditCommitted = renderScaleChanged;
			const auto renderScaleEditDispatch = VRVendorRelatchPolicy::SelectMenuEditDispatch(
				renderScaleChanged, renderScaleEditCommitted);
			if (renderScaleEditDispatch.publishRequest) {
				const bool enableRenderScaleMode = renderScaleMode;
				const auto fallbackControl = startupNativeFallbackActive && !enableRenderScaleMode && renderScaleEditDispatch.directMenuEdit ?
				                                 VRVendorRelatchPolicy::StartupNativeFallbackControl::DisableSavedProfile :
				                                 VRVendorRelatchPolicy::StartupNativeFallbackControl::None;
				const auto applied = a_upscaling.ApplyCSMenuUpscalingTransition(
					a_profile.method,
					enableRenderScaleMode,
					a_profile.qualityMode,
					a_profile.dlssPreset,
					"render-scale menu mode change",
					Upscaling::VRUpscalingTransitionOrigin::CSMenu,
					0,
					a_profile.fsr4RuntimeEnabled,
					fallbackControl,
					renderScaleEditDispatch.directMenuEdit);
				if (applied.disposition != Upscaling::UpscalingTransitionApplyDisposition::Rejected && !enableRenderScaleMode)
					a_upscaling.SetRenderScaleLinkedToUpscaling(false);
			}
		}
		if (auto _tt = Util::HoverTooltipWrapper())
			DrawVRRenderScaleModeTooltip();
	}

	void DrawVRStartupNativeFallbackStatus(
		Upscaling& a_upscaling,
		Upscaling::UpscaleMethod a_method,
		uint32_t a_qualityMode,
		uint32_t a_dlssPreset)
	{
		if (!a_upscaling.IsVRStartupNativeFallbackRestartRequired())
			return;

		Util::Text::WrappedWarning(
			"Saved Render Scale: Enabled. Runtime: native/None because startup activation expired. Restart required.");
		const bool retryReady =
			a_upscaling.CanRetryVRStartupNativeFallbackFromCSMenu();
		{
			auto disabledGuard = Util::DisableGuard(!retryReady);
			if (ImGui::Button(
					"Retry Render Scale##VRStartupNativeFallback")) {
				a_upscaling.ApplyCSMenuUpscalingTransition(
					a_method,
					true,
					a_qualityMode,
					a_dlssPreset,
					"explicit startup native fallback retry",
					Upscaling::VRUpscalingTransitionOrigin::CSMenu,
					0,
					std::nullopt,
					VRVendorRelatchPolicy::StartupNativeFallbackControl::RetrySavedProfile,
					true);
			}
		}
		if (!retryReady) {
			ImGui::TextDisabled(
				"Retry requires stable native presentation and Normal/Elevated GPU pressure. Restart is recommended.");
		} else if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(
				"Start a new transition on request. The expired startup request is not replayed automatically.");
		}
	}
}

void Upscaling::DrawVRRenderScaleLinkSetting()
{
	bool linked = settings.renderScaleLinkedToUpscaling;
	{
		auto guard = Util::DisableGuard(!linked &&
										(IsOpenCompositeUpscalingBlocked() || IsRenderDocUpscalingBlocked() ||
											IsSubmitStageDeviceLost() || IsVRStartupNativeFallbackRestartRequired()));
		if (Util::Widgets::Checkbox("Link Render Scale to DLSS/FSR Upscaling", &linked)) {
			SetRenderScaleLinkedToUpscaling(linked);
		}
	}
	if (auto _tt = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Default on: DLSS/FSR and Upscale Preset choices enable Render Scale for below-native presets.");
		ImGui::TextUnformatted("DLAA/native AA suspends Render Scale; a below-native preset restores it.");
		ImGui::TextUnformatted("Unlinked restores the saved manual on/off choice. Turning Render Scale off also unlinks it.");
		ImGui::TextUnformatted("Keeps existing saved settings and explicit API/profiler on/off choices. DLSS Profile changes do not enable Render Scale.");
	}
	const auto desiredProfile = GetPendingVRRenderScaleDesiredProfile();
	if (IsRenderScaleMethodEligible(desiredProfile.method) &&
		!IsRenderScaleQualityMode(desiredProfile.qualityMode)) {
		ImGui::TextDisabled("Render Scale is off at native AA/DLAA. Select a below-native Upscale Preset to use it.");
	}
}

namespace
{
	bool DrawUpscalingQualitySelection(int& selected, Upscaling::UpscaleMethod method, bool requiresScaledQuality)
	{
		std::array<std::string, Upscaling::kQualityModeMaxIndex + 1> labels;
		for (uint32_t i = 0; i < labels.size(); ++i)
			labels[i] = std::format("{} ( {:.2f}x )", Upscaling::GetQualityModeName(i, method == Upscaling::UpscaleMethod::kDLSS), Upscaling::GetQualityModeResolutionScale(i));
		bool changed = false;
		if (auto combo = Util::Widgets::ComboBox("Upscale Preset", labels[std::clamp(selected, 0, static_cast<int>(labels.size()) - 1)].c_str())) {
			for (int i = 0; i < static_cast<int>(labels.size()); ++i) {
				auto disabled = Util::DisableGuard(requiresScaledQuality && i == 0);
				if (ImGui::Selectable(labels[i].c_str(), selected == i) && selected != i) {
					selected = i;
					changed = true;
				}
				if (selected == i)
					ImGui::SetItemDefaultFocus();
				if (requiresScaledQuality && i == 0 && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					ImGui::SetTooltip("The selected NR mode requires a scaled DLSS preset.");
			}
		}
		return changed;
	}

	bool DrawDLSSProfileSelection(int& selected)
	{
		std::array<const char*, kDLSSProfileDisplayOrder.size()> labels;
		for (size_t i = 0; i < labels.size(); ++i)
			labels[i] = Upscaling::GetDLSSPresetName(kDLSSProfileDisplayOrder[i]);
		return Util::Widgets::Combo("DLSS Profile", &selected, labels.data(), static_cast<int>(labels.size()));
	}

	void DrawFsrMethodTooltip()
	{
		ImGui::TextWrapped("%s keeps the FSR version fixed.", FidelityFX::GetFsrSelectionLabel(false).c_str());
		ImGui::TextWrapped("%s chooses a supported version: FSR 4 on supported AMD GPUs, or %s on NVIDIA GPUs.", FidelityFX::GetFsrSelectionLabel(true).c_str(), FidelityFX::GetFsrSelectionLabel(false).c_str());
		ImGui::TextUnformatted("Quality and Render Scale control rendering resolution. Frame generation is separate.");
	}

	bool DrawUpscalingMethodSelection(const char* label, int& selectedIndex, const auto& choices, const Upscaling& upscaling)
	{
		bool changed = false;
		if (auto combo = Util::Widgets::ComboBox(label, choices[selectedIndex].label)) {
			for (int i = 0; i < static_cast<int>(choices.size()); ++i) {
				const auto& choice = choices[i];
				const bool allowed = upscaling.IsNeuralRenderingUpscalingProfileAllowed(choice.method,
					upscaling.GetEffectiveUpscalingQualityMode(), upscaling.GetVRRenderScalePreferenceForSelection(choice.method));
				auto disabled = Util::DisableGuard(!allowed);
				if (ImGui::Selectable(choice.label, selectedIndex == i) && selectedIndex != i) {
					selectedIndex = i;
					changed = true;
				}
				if (selectedIndex == i)
					ImGui::SetItemDefaultFocus();
				if (!allowed && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
					ImGui::SetTooltip("Unavailable with this NR mode. Turn NR off or choose compatible upscaling and an NR mode.");
			}
		}
		return changed;
	}
}

void Upscaling::DrawSettingsHeaderControls()
{
	if (MenuUI::SettingsPage::Selected("Upscaling") != "mode")
		return;

	const auto upscaleMethod = GetUpscaleMethod();
	const bool showFovStatus = globals::game::isVR;
	if (!showFovStatus)
		return;

	{
		MenuFonts::FontRoleGuard infoFont(Menu::FontRole::Subtext);
		const float labelWidth = ImGui::CalcTextSize("FOV: unavailable").x;
		const float minimumTextWidth = ImGui::CalcTextSize("Configure in VR > FOV").x;
		const bool inlineLabels = ImGui::GetContentRegionAvail().x >= labelWidth + minimumTextWidth + ImGui::GetStyle().ItemSpacing.x * 2.0f;
		if (ImGui::BeginTable("##UpscalingOverview", inlineLabels ? 2 : 1, ImGuiTableFlags_SizingStretchProp | ImGuiTableFlags_NoPadOuterX)) {
			auto endTable = ScopeExit([]() { ImGui::EndTable(); });
			if (inlineLabels)
				ImGui::TableSetupColumn("Label", ImGuiTableColumnFlags_WidthFixed, labelWidth);
			ImGui::TableSetupColumn("Information", ImGuiTableColumnFlags_WidthStretch);

			auto drawLabel = [&](const char* a_label, bool a_active = false) {
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (a_active)
					Util::Text::WrappedSuccess("%s", a_label);
				else
					ImGui::TextWrapped("%s", a_label);
				ImGui::TableNextColumn();
			};

			if (showFovStatus) {
				const char* fovNotice = nullptr;
				if (SupportsFoveatedVendorDispatch(upscaleMethod)) {
					const auto foveatedProfile = GetActiveUpscalingFoveatedProfile();
					const bool fovActive = foveatedProfile.available && FoveatedCommon::IsActiveCoverage(foveatedProfile.sharedVisibleScale);
					const bool fovConfigured = IsFoveatedMaskConfigured(settings, upscaleMethod, settings.periphery_taa_enable && !Upscaling::IsNeuralRenderingEnabled(settings));
					drawLabel(fovActive ? "FOV: active" : fovConfigured ? "FOV: configured" :
																		  "FOV: inactive",
						fovActive);
					if (!fovActive && fovConfigured)
						fovNotice = "FOV is configured; waiting for runtime upscaling.";
				} else {
					drawLabel("FOV: unavailable");
					fovNotice = "Choose DLSS or FSR to enable foveated upscaling.";
				}
				if (fovNotice) {
					const float inlineWidth = ImGui::CalcTextSize(fovNotice).x + ImGui::CalcTextSize("Configure in").x +
					                          ImGui::CalcTextSize("VR > FOV").x + ImGui::GetStyle().ItemSpacing.x * 2;
					const bool linkFitsInline = ImGui::GetContentRegionAvail().x >= inlineWidth;
					ImGui::TextWrapped("%s", fovNotice);
					if (linkFitsInline)
						ImGui::SameLine();
				}
				DrawFovSettingsLink();
			}
		}
	}
	ImGui::Spacing();
	ImGui::Separator();
	ImGui::Spacing();
}

void Upscaling::DrawSettings()
{
	MenuUI::SettingsPage page("Upscaling", {
											   { "mode", "Mode", "Choose your upscaler, quality and render scale.", "Upscaler and image quality", true, true, "Choose the rendering foundation" },
											   { "tuning", "Tuning", "Refine FSR stability and detail.", "FSR stability and detail", GetUpscaleMethod() == UpscaleMethod::kFSR, true, "Refine image quality" },
											   { "look", "Sharpening", "Refine sharpening after choosing the rendering mode.", "Sharpening and clarity", true, true, nullptr },
											   { "motion", "Reflex", "Choose extra frames and latency controls.", "Frame generation and latency", !globals::game::isVR || streamline.reflexSupportedOnCurrentAdapter, true, "Refine motion" },
											   { "diagnostics", "Diagnostics", "Inspect upscaler status and diagnostic views.", "Backend status and views", true, false, nullptr },
										   });

	const uint64_t resourceSettingsKeyBefore = BuildUpscalingResourceMutationSettingsKey(settings);

	struct UpscaleUiChoice
	{
		UpscaleMethod method;
		bool useRuntimeFsr4;
		const char* label;
	};

	const bool runtimeUpscalerPresent = fidelityFX.IsRuntimeUpscalerPresent();
	const bool runtimeFsr4AutoEligible = fidelityFX.IsRuntimeFsr4AutoEligible();
	const bool featureDLSS = streamline.featureDLSS;
	ApplyOpenCompositeUpscalingBlocker();
	const auto openCompositeBlocker = GetOpenCompositeUpscalingBlocker();
	const bool openCompositeBlocksUpscaling = openCompositeBlocker.active;
	const bool renderDocBlocksUpscaling = IsRenderDocUpscalingBlocked();

	uint32_t* currentUpscaleMode = &settings.upscaleMethod;
	if (!featureDLSS)
		currentUpscaleMode = &settings.upscaleMethodNoDLSS;

	std::vector<UpscaleUiChoice> upscaleChoices = {
		{ UpscaleMethod::kNONE, false, "None" }
	};

	if (!openCompositeBlocksUpscaling) {
		upscaleChoices.push_back({ UpscaleMethod::kTAA, false, "TAA" });
		upscaleChoices.push_back({ UpscaleMethod::kFSR, false, FidelityFX::GetFsrSelectionLabel(false).c_str() });
		if (runtimeFsr4AutoEligible || settings.fsr4RuntimeEnable)
			upscaleChoices.push_back({ UpscaleMethod::kFSR, true, FidelityFX::GetFsrSelectionLabel(true).c_str() });
		if (featureDLSS)
			upscaleChoices.push_back({ UpscaleMethod::kDLSS, false, "NVIDIA DLSS" });
	}

	const auto pendingMethodSelection = GetPendingVRRenderScaleDesiredProfile();
	const bool usePendingMethodSelection =
		globals::game::isVR && pendingMethodSelection.HasPendingSettings();
	auto matchesCurrentChoice = [&](const UpscaleUiChoice& choice) {
		const auto effectiveMethod = usePendingMethodSelection ?
		                                 pendingMethodSelection.method :
		                                 static_cast<UpscaleMethod>(*currentUpscaleMode);
		if (choice.method != effectiveMethod)
			return false;
		if (choice.method == UpscaleMethod::kFSR) {
			const bool effectiveFSR4RuntimeEnable =
				usePendingMethodSelection ?
					pendingMethodSelection.fsr4RuntimeEnabled :
					settings.fsr4RuntimeEnable;
			return effectiveFSR4RuntimeEnable == choice.useRuntimeFsr4;
		}
		return true;
	};

	int methodUiIndex = 0;
	for (int i = 0; i < static_cast<int>(upscaleChoices.size()); ++i) {
		if (matchesCurrentChoice(upscaleChoices[i])) {
			methodUiIndex = i;
			break;
		}
	}
	if (methodUiIndex == 0 && !matchesCurrentChoice(upscaleChoices[0])) {
		for (int i = 0; i < static_cast<int>(upscaleChoices.size()); ++i) {
			if (static_cast<uint32_t>(upscaleChoices[i].method) == *currentUpscaleMode) {
				methodUiIndex = i;
				break;
			}
		}
	}

	if (openCompositeBlocksUpscaling)
		ImGui::BeginDisabled();
	const bool methodChanged = page.Is("mode") && DrawUpscalingMethodSelection("Method", methodUiIndex, upscaleChoices, *this);
	const bool methodEditCommitted = methodChanged;
	const auto methodEditDispatch =
		VRVendorRelatchPolicy::SelectMenuEditDispatch(
			methodChanged,
			methodEditCommitted);
	if (openCompositeBlocksUpscaling)
		ImGui::EndDisabled();
	if (auto _tt = Util::HoverTooltipWrapper()) {
		if (openCompositeBlocksUpscaling) {
			ImGui::Text("Locked to None while Open Composite has %s=true.", openCompositeBlocker.settingName.c_str());
		} else {
			ImGui::TextUnformatted("Selects the upscaling backend. Choices incompatible with enabled NR are unavailable.");
			DrawFsrMethodTooltip();
			if (renderDocBlocksUpscaling)
				ImGui::Text("Runtime is forced to None while %s.", GetRenderDocUpscalingBlockReason());
		}
	}
	methodUiIndex = std::clamp(methodUiIndex, 0, static_cast<int>(upscaleChoices.size() - 1));
	const auto& selectedUpscaleChoice = upscaleChoices[methodUiIndex];
	if (methodEditDispatch.publishRequest) {
		const bool targetRenderScaleMode = GetVRRenderScalePreferenceForSelection(selectedUpscaleChoice.method);
		const uint32_t targetQualityMode = GetEffectiveUpscalingQualityMode();
		const uint32_t targetDLSSPreset = GetEffectiveDLSSPreset();
		const std::optional<bool> targetFSR4RuntimeEnable =
			selectedUpscaleChoice.method == UpscaleMethod::kFSR ?
				std::optional<bool>{ selectedUpscaleChoice.useRuntimeFsr4 } :
				std::nullopt;
		ApplyCSMenuUpscalingTransition(
			selectedUpscaleChoice.method,
			targetRenderScaleMode,
			targetQualityMode,
			targetDLSSPreset,
			"upscaling menu method change",
			VRUpscalingTransitionOrigin::CSMenu,
			0,
			targetFSR4RuntimeEnable,
			VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
			methodEditDispatch.directMenuEdit);
	}
	if (openCompositeBlocksUpscaling) {
		ApplyOpenCompositeUpscalingBlocker();
		ImGui::PushStyleColor(ImGuiCol_Text, Util::Colors::GetWarning());
		if (openCompositeBlocker.configPath.empty()) {
			ImGui::TextWrapped(
				"CSX Upscaling is locked to None because Open Composite has %s=true.",
				openCompositeBlocker.settingName.c_str());
		} else {
			ImGui::TextWrapped(
				"CSX Upscaling is locked to None because Open Composite has %s=true in %s.",
				openCompositeBlocker.settingName.c_str(),
				openCompositeBlocker.configPath.c_str());
		}
		ImGui::PopStyleColor();
	}
	if (renderDocBlocksUpscaling) {
		ImGui::PushStyleColor(ImGuiCol_Text, Util::Colors::GetWarning());
		ImGui::TextWrapped(
			"CSX Upscaling runs as None while %s to avoid DLSS/FSR backend startup crashes.",
			GetRenderDocUpscalingBlockReason());
		ImGui::PopStyleColor();
	}

	// Check the current upscale method
	auto upscaleMethod = GetUpscaleMethod();
	const bool runtimeFsr4Requested =
		upscaleMethod == UpscaleMethod::kFSR &&
		settings.fsr4RuntimeEnable;
	const bool runtimeFsrPathRequested =
		upscaleMethod == UpscaleMethod::kFSR &&
		fidelityFX.ShouldUseRuntimeUpscalerForFSR();
	if (upscaleMethod == UpscaleMethod::kFSR) {
		const auto& hostFsrSdkLabel = FidelityFX::GetHostFsrSdkLabel();
		ImGui::TextDisabled("Active: %s", fidelityFX.GetActiveFsrLabel(GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR).c_str());
		if (fidelityFX.IsRuntimeUpscalerFailureLatched()) {
			MenuUI::AvailabilityNotice(std::format("Runtime FSR stopped after a failure; using {} fallback. Restart to retry.", hostFsrSdkLabel).c_str());
		} else if (fidelityFX.IsRuntimeFsr4FailureLatched()) {
			MenuUI::AvailabilityNotice(std::format("{} stopped after a failure; using {} fallback. Restart to retry.", FidelityFX::GetFsrSelectionLabel(true), hostFsrSdkLabel).c_str());
		} else if (fidelityFX.HasRuntimeUpscalerSupportCheckResult() &&
				   !fidelityFX.IsRuntimeUpscalerSupportConfirmed()) {
			MenuUI::AvailabilityNotice(std::format("Runtime FSR could not initialize; using {} fallback. Check CSX.log for the failure reason.", hostFsrSdkLabel).c_str());
		}
		if (!runtimeUpscalerPresent && runtimeFsr4Requested)
			MenuUI::AvailabilityNotice(std::format("{} is unavailable: install the bundled FidelityFX upscaler runtime and restart.", FidelityFX::GetFsrSelectionLabel(true)).c_str());
	}

	// Display warning for DLSS resolution limits (non-VR only; VR handles this automatically)
	if (!globals::game::isVR && upscaleMethod == UpscaleMethod::kDLSS) {
		auto screenSize = globals::state->screenSize;
		if (screenSize.x > streamline.MAX_RESOLUTION || screenSize.y > streamline.MAX_RESOLUTION) {
			Util::Text::Warning("Requested %.0f x %.0f exceeds DLSS's maximum %d x %d resolution.",
				screenSize.x, screenSize.y, streamline.MAX_RESOLUTION, streamline.MAX_RESOLUTION);
			Util::Text::Warning("DLSS cannot run. Lower resolution or choose another upscaling method.");
		}
	}

	auto drawRenderScaleSettings = [&]() {
		if (!page.Is("mode"))
			return;
		if (!globals::game::isVR)
			return;

		const auto renderScaleProfile = GetPendingVRRenderScaleDesiredProfile();
		const bool renderScaleMethodEligible = IsRenderScaleMethodEligible(renderScaleProfile.method);
		const bool startupNativeFallbackActive =
			IsVRStartupNativeFallbackRestartRequired();
		const bool startupMainMenuStateActive =
			IsVRStartupMainMenuRenderStateActive();
		const bool perfModeRelatchPending =
			pendingPerfModeRenderTargetRecreate.load(std::memory_order_relaxed) ||
			perfModeRenderTargetRecreateInProgress.load(std::memory_order_relaxed) ||
			postLoadRuntimeResetPending.load(std::memory_order_relaxed) ||
			HasPendingVRRenderScaleTransition();
		DrawVRRenderScaleModeSetting(*this, renderScaleProfile);
		DrawVRRenderScaleLinkSetting();
		if (IsNeuralRenderingRenderScaleRequired())
			ImGui::TextWrapped("NR Before DLSS needs below-native DLSS and, in VR, Render Scale. Turn NR off or select After upscaling to use other settings.");
		if (openCompositeBlocksUpscaling) {
			Util::Text::WrappedWarning("%s", kOpenCompositeRenderScaleBlockWarning);
		}
		DrawVRStartupNativeFallbackStatus(
			*this,
			renderScaleProfile.method,
			renderScaleProfile.qualityMode,
			renderScaleProfile.dlssPreset);
		// The startup MainMenu override deliberately presents a native None
		// contract while retaining the saved gameplay profile. PerfMode's legacy
		// restart flag compares that saved profile with the (intentionally absent)
		// Render Scale boot latch, so it is not a queued or scheduled relatch in
		// this context. Report lifecycle status only after startup presentation
		// relinquishes ownership to the gameplay profile.
		if (startupNativeFallbackActive) {
			// The dedicated status above reports the saved request and the exact
			// bounded retry condition. Do not mislabel this terminal native state as
			// an ordinary scheduled relatch.
		} else if (!startupMainMenuStateActive && perfModeRelatchPending) {
			Util::Text::Warning(
				"Relatch Pending: applying the upscaling change.");
		} else if (!startupMainMenuStateActive && perfMode.HasRestartRequiredChange()) {
			Util::Text::Warning(
				"VR Render Scale Mode relatch scheduled.");
		}

		if (!openCompositeBlocksUpscaling && !renderScaleMethodEligible)
			ImGui::TextDisabled("VR Render Scale Mode is available only with DLSS/FSR in VR.");

#ifdef DEVBENCH_BRIDGE_ENABLED
		if (globals::state && globals::state->IsDeveloperMode()) {
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Render Scale Stress Capture");
			const auto stressSession = GetVRRenderScaleStressSessionSnapshot();
			if (stressSession.active) {
				if (ImGui::Button("Stop Capture##VRRenderScaleStress"))
					StopVRRenderScaleStressSession();
			} else if (ImGui::Button("Start Capture##VRRenderScaleStress")) {
				StartVRRenderScaleStressSession();
			}
			ImGui::SameLine();
			if (ImGui::Button("Reset Capture##VRRenderScaleStress"))
				ResetVRRenderScaleStressSession();
			ImGui::TextDisabled(
				"Session %llu: %s, %u retained, %u overwritten, %u duplicate request(s) coalesced",
				static_cast<unsigned long long>(stressSession.sessionID),
				stressSession.active ? "recording" : "stopped",
				stressSession.count,
				stressSession.overwrittenEvents,
				stressSession.coalescedDuplicateCount);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Record request, applied, stable and failure events. Equivalent same-door retries are counted separately.");
				ImGui::TextUnformatted("Uses a fixed-size event ring. Capture does not change Render Scale settings.");
			}
		}
#endif
	};

	// Display upscaling settings if applicable
	if (upscaleMethod != UpscaleMethod::kNONE && upscaleMethod != UpscaleMethod::kTAA) {
		settings.qualityMode = ClampQualityModeUInt(settings.qualityMode);
		const bool usePendingVRUpscalingQuality = globals::game::isVR && IsRenderScaleMethodEligible(upscaleMethod);
		const uint32_t effectiveQualityMode = usePendingVRUpscalingQuality ? GetEffectiveUpscalingQualityMode() : settings.qualityMode;

		int qualityMode = static_cast<int>(effectiveQualityMode);
		const bool qualityChanged = page.Is("mode") && DrawUpscalingQualitySelection(qualityMode, upscaleMethod, IsNeuralRenderingRenderScaleRequired());
		const bool qualityEditCommitted = qualityChanged;
		const auto qualityEditDispatch =
			VRVendorRelatchPolicy::SelectMenuEditDispatch(
				qualityChanged,
				qualityEditCommitted);
		if (qualityEditDispatch.publishRequest) {
			const uint32_t requestedQualityMode = static_cast<uint32_t>(std::clamp(qualityMode, 0, static_cast<int>(kQualityModeMaxIndex)));
			const bool targetRenderScaleMode = GetVRRenderScalePreferenceForSelection(upscaleMethod);
			ApplyCSMenuUpscalingTransition(
				upscaleMethod,
				targetRenderScaleMode,
				requestedQualityMode,
				GetEffectiveDLSSPreset(),
				"upscaling menu preset change",
				VRUpscalingTransitionOrigin::CSMenu,
				0,
				std::nullopt,
				VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
				qualityEditDispatch.directMenuEdit);
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Controls the shared DLSS/FSR internal render scale / quality level.");
			ImGui::TextUnformatted("Choose a named preset; the resolution scale is shown beside each option.");
		}

		if (upscaleMethod == UpscaleMethod::kFSR) {
			drawRenderScaleSettings();
			if (page.Is("look")) {
				ImGui::Spacing();
				ImGui::Spacing();
				if (Util::Widgets::SliderFloat("Sharpness", &settings.sharpnessFSR, 0.0f, 1.0f, "%.1f"))
					InvalidateFrameScopedUpscalingState();
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::TextUnformatted("Adjusts post-upscale sharpness for FSR.");
					ImGui::TextUnformatted("Range: low 0.0 (softest) to high 1.0 (sharpest).");
				}
				if (globals::game::isVR) {
					const bool canChangeSharedGuides = CanChangeFSRSharedGuideInputs();
					bool sharedGuides = fidelityFX.AreRuntimeSharedGuideInputsEnabled();
					{
						ImGui::BeginDisabled(!canChangeSharedGuides);
						auto endDisabled = ScopeExit([]() { ImGui::EndDisabled(); });
						if (Util::Widgets::Checkbox("Share FSR guide textures", &sharedGuides))
							SetFSRSharedGuideInputsEnabled(sharedGuides);
					}
					if (auto _tt = Util::HoverTooltipWrapper()) {
						ImGui::TextUnformatted("Reuses graphics data to reduce FSR processing work. Off makes separate copies for FSR.");
						ImGui::TextUnformatted("Disable if you notice flickering, ghosting or differences between eyes.");
					}
					if (!canChangeSharedGuides)
						ImGui::TextDisabled("Stop GPU performance capture to change guide sharing.");
				}
			}
			if (page.Is("tuning")) {
				static FSRTemporalTuningPolicy::Settings draft{};
				static FSRTemporalTuningPolicy::Settings lastSettings{};
				if (lastSettings != settings.fsrTemporalTuning) {
					draft = settings.fsrTemporalTuning;
					lastSettings = settings.fsrTemporalTuning;
				}
				Util::Widgets::Checkbox("Enable reconstruction overrides", &draft.enabled);
				Util::AddTooltip("On: uses your custom FSR motion and stability settings. Off: restores standard FSR settings. Use Apply reconstruction tuning to apply edits together. A provider rejection restores the entire profile to vendor defaults.");
				Util::Widgets::SliderFloat("Velocity factor", &draft.velocityFactor, 0.0f, 1.0f);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Lower values can stabilize bright pixels in motion.");
				Util::Widgets::SliderFloat("Reactiveness scale", &draft.reactivenessScale, 0.0f, FSRTemporalTuningPolicy::kMaximumResponseScale);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Higher values respond sooner where effects change, reducing trails but potentially increasing flicker.");
				Util::Widgets::SliderFloat("Shading change scale", &draft.shadingChangeScale, 0.0f, FSRTemporalTuningPolicy::kMaximumResponseScale);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Higher values respond more strongly to lighting changes.");
				Util::Widgets::SliderFloat("Accumulation per frame", &draft.accumulationAddedPerFrame, 0.0f, 1.0f);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Lower values can reduce ghosting but increase thin-detail flicker.");
				Util::Widgets::SliderFloat("Minimum disocclusion accumulation", &draft.minimumDisocclusionAccumulation, -1.0f, 1.0f);
				if (auto _tt = Util::HoverTooltipWrapper())
					ImGui::TextUnformatted("Higher values can reduce flicker around moving thin objects but increase ghosting.");
				if (ImGui::Button("Apply reconstruction tuning"))
					SetFSRTemporalTuningSettings(draft);
				ImGui::SameLine();
				if (ImGui::Button("Restore vendor reconstruction")) {
					draft = {};
					SetFSRTemporalTuningSettings(draft);
				}
				const auto tuning = fidelityFX.GetTemporalTuningSnapshot();
				ImGui::Text("State: %s", FSRTemporalTuningPolicy::StatusLabel(tuning.status));
			}
		} else if (upscaleMethod == UpscaleMethod::kDLSS) {
			settings.dlssPreset = ClampDLSSPresetUInt(settings.dlssPreset);
			const uint32_t effectiveDLSSPreset = GetEffectiveDLSSPreset();

			int dlssProfileUiIndex = 0;
			for (int i = 0; i < static_cast<int>(kDLSSProfileDisplayOrder.size()); ++i) {
				if (kDLSSProfileDisplayOrder[i] == effectiveDLSSPreset) {
					dlssProfileUiIndex = i;
					break;
				}
			}

			const int dlssProfileUiMaxIndex = static_cast<int>(kDLSSProfileDisplayOrder.size()) - 1;
			uint32_t displayedDLSSPreset = kDLSSProfileDisplayOrder[dlssProfileUiIndex];
			const bool dlssProfileChanged = page.Is("mode") && DrawDLSSProfileSelection(dlssProfileUiIndex);
			const bool dlssProfileEditCommitted = dlssProfileChanged;
			const auto dlssProfileEditDispatch =
				VRVendorRelatchPolicy::SelectMenuEditDispatch(
					dlssProfileChanged,
					dlssProfileEditCommitted);
			if (dlssProfileEditDispatch.publishRequest) {
				dlssProfileUiIndex = std::clamp(dlssProfileUiIndex, 0, dlssProfileUiMaxIndex);
				displayedDLSSPreset = kDLSSProfileDisplayOrder[dlssProfileUiIndex];
				ApplyCSMenuUpscalingTransition(
					upscaleMethod,
					GetVRRenderScaleModePreference(),
					GetEffectiveUpscalingQualityMode(),
					displayedDLSSPreset,
					"upscaling menu DLSS profile change",
					VRUpscalingTransitionOrigin::CSMenu,
					0,
					std::nullopt,
					VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
					dlssProfileEditDispatch.directMenuEdit);
			}

			if (auto _tt = Util::HoverTooltipWrapper()) {
				DrawDLSSPresetTooltip(displayedDLSSPreset);
			}

			drawRenderScaleSettings();
			ImGui::Spacing();
			ImGui::Spacing();

			if (page.Is("look")) {
				int dlssSharpenerMode = static_cast<int>(ClampDLSSSharpenerModeUInt(settings.dlssSharpener));
				if (MenuUI::ChoiceSetting("Sharpener", &dlssSharpenerMode, kDLSSSharpenerModeNames.data(), static_cast<int>(kDLSSSharpenerModeNames.size()))) {
					settings.dlssSharpener = ClampDLSSSharpenerModeUInt(static_cast<uint>(std::max(dlssSharpenerMode, 0)));
				}
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::TextUnformatted("Selects the post-DLSS sharpening pass.");
					ImGui::TextUnformatted("RCAS gives stronger sharpening but may add shimmer or harsh edges.");
					ImGui::TextUnformatted("Luma Unsharp sharpens luminance while preserving color for a more natural result.");
				}

				if (GetDLSSSharpenerMode() != DLSSSharpenerMode::Off) {
					Util::Widgets::SliderFloat("Sharpness", &settings.sharpnessDLSS, 0.0f, 1.0f, "%.1f");
					if (auto _tt = Util::HoverTooltipWrapper()) {
						ImGui::TextUnformatted("Adjusts post-upscale sharpness for DLSS.");
						ImGui::TextUnformatted("Range: 0.0 off/softest to 1.0 strongest.");
					}
				}

				if (GetDLSSSharpenerMode() != DLSSSharpenerMode::Off) {
					Util::Widgets::Checkbox("Motion-adaptive sharpening", &settings.motionAdaptiveRCAS);
					if (auto _tt = Util::HoverTooltipWrapper()) {
						ImGui::TextUnformatted("Adjusts RCAS or Luma Unsharp strength in moving parts of the image.");
						ImGui::TextUnformatted("Negative adjustment may reduce shimmer during movement but soften detail.");
					}
					if (settings.motionAdaptiveRCAS) {
						Util::Widgets::SliderFloat("Motion adjustment", &settings.motionSharpnessAdjustment, -1.0f, 1.0f, "%.2f");
						Util::Widgets::SliderFloat("Motion threshold (pixels/frame)", &settings.motionSharpnessThreshold, 0.0f, 64.0f, "%.1f");
						Util::Widgets::SliderFloat("Motion sharpness cap", &settings.motionSharpnessCap, 0.0f, 1.0f, "%.2f");
						if (auto _tt = Util::HoverTooltipWrapper()) {
							ImGui::TextUnformatted("Caps adjusted sharpness on the same 0-1 scale as Sharpness.");
						}
					}
				}
			}
		}
		if (upscaleMethod == UpscaleMethod::kDLSS && globals::game::isVR)
			SanitizeFoveatedSettings(settings);
	} else {
		drawRenderScaleSettings();
	}

	const bool frameGenerationDx12PathActive = IsFrameGenerationDx12PathActive();

	if (!globals::game::isVR) {
		if (page.Is("motion")) {
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Frame generation", "AMD FSR Frame Generation interpolates real frames with generated ones for smoother motion. Requires a D3D11 to D3D12 proxy, which can create compatibility issues. Toggling requires a restart.");
			if (HasFrameGenModule())
				ImGui::Text("AMD FSR Frame Generation is available.");

			bool onlyRequiresRestart = true;

			if (!isWindowed) {
				Util::Text::Warning("Warning: Requires windowed mode");

				onlyRequiresRestart = false;
			}

			if (lowRefreshRate && !settings.frameGenerationForceEnable) {
				Util::Text::Warning("Warning: Requires a high refresh rate monitor or Force Enable Frame Generation");

				onlyRequiresRestart = false;
			}

			if (settings.frameGenerationMode && !HasFrameGenModule()) {
				Util::Text::Warning("Warning: FidelityFX DLLs are not loaded");

				onlyRequiresRestart = false;
			}

			if (onlyRequiresRestart && settings.frameGenerationMode && !frameGenerationDx12PathActive)
				Util::Text::Warning("Warning: Requires restart");

			if (!settings.frameGenerationMode && frameGenerationDx12PathActive)
				Util::Text::Warning("Warning: Requires restart");

			DrawFrameGenerationEnabledToggle(settings);

			if (!frameGenerationDx12PathActive)
				ImGui::BeginDisabled();

			Util::UIntCheckbox("Frame Limit (Variable Refresh Rate)", settings.frameLimitMode);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Applies VRR-aware frame limiting for smoother pacing with Frame Generation.");
				ImGui::TextUnformatted("Range: 0 Disabled, 1 Enabled.");
			}

			if (!frameGenerationDx12PathActive)
				ImGui::EndDisabled();

			DrawFrameGenerationForceEnableToggle(*this);

			const auto antiLagStatus = dx12SwapChain.GetAntiLag2Status();
			{
				const auto disabled = Util::DisableGuard(!settings.antiLag2Enabled && (!antiLagStatus.available || antiLagStatus.faulted || antiLagStatus.suspended));
				if (Util::Widgets::Checkbox("AMD Anti-Lag 2", &settings.antiLag2Enabled))
					dx12SwapChain.RequestAntiLag2(settings.antiLag2Enabled);
				if (auto tooltip = Util::HoverTooltipWrapper())
					ImGui::TextWrapped("Aims to make controls respond sooner with FSR Frame Generation on supported AMD hardware. Off uses normal timing. May affect FPS; benefits in CSX are not yet measured.");
			}
			ImGui::Text("Anti-Lag 2: %s", antiLagStatus.faulted    ? "Failed - restart required" :
										  antiLagStatus.suspended  ? "Suspended" :
										  !antiLagStatus.available ? "Unavailable" :
										  antiLagStatus.active     ? "Active" :
										  settings.antiLag2Enabled ? "Pending" :
																	 "Off");
			if (!antiLagStatus.available || antiLagStatus.faulted)
				ImGui::TextWrapped("%s (0x%08X)", antiLagStatus.operation, static_cast<unsigned>(antiLagStatus.result));

			Util::Widgets::Checkbox("Frame Generation in Menus", &settings.frameGenerationAllowInMenus);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Keeps frame generation active while game menus are open.");
				ImGui::TextUnformatted("May feel smoother, but increases menu input latency.");
			}
		}
	}

	if (streamline.reflexSupportedOnCurrentAdapter && page.Is("motion")) {
		const bool reflexAvailable = streamline.initialized && streamline.featureReflex;
		const bool reflexBlockedByFrameGeneration = IsFrameGenerationDx12PathActive();

		if (!reflexAvailable) {
			MenuUI::AvailabilityNotice("Reflex is not available. Ensure sl.reflex.dll is present and restart.");
		}

		if (reflexBlockedByFrameGeneration) {
			MenuUI::AvailabilityNotice("Reflex is disabled while Frame Generation is active on the DX12 swap chain.");
		}

		if (!reflexAvailable || reflexBlockedByFrameGeneration)
			ImGui::BeginDisabled();

		Util::Widgets::Checkbox("Low Latency Mode", &settings.reflexLowLatencyMode);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Cuts input delay by syncing CPU work closer to the GPU.");
			ImGui::TextUnformatted("May reduce max FPS a little, but usually feels much more responsive.");
		}

		if (!settings.reflexLowLatencyMode)
			ImGui::BeginDisabled();

		Util::Widgets::Checkbox("Low Latency Boost", &settings.reflexLowLatencyBoost);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Keeps GPU clocks higher to avoid latency spikes at low GPU load.");
			ImGui::TextUnformatted("Useful if frametime jumps and responsiveness feels inconsistent.");
			Util::Text::WrappedWarning("Increases power draw and heat, so leave Off unless needed.");
		}

		if (!settings.reflexLowLatencyMode)
			ImGui::EndDisabled();

		Util::Widgets::Checkbox("Use FPS Limit", &settings.reflexUseFPSLimit);
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Uses Reflex's internal FPS cap for steadier frametimes.");
			ImGui::TextUnformatted("Can lower latency versus uncapped rendering.");
		}

		if (!settings.reflexUseFPSLimit)
			ImGui::BeginDisabled();

		if (!std::isfinite(settings.reflexFPSLimit))
			settings.reflexFPSLimit = 60.0f;
		settings.reflexFPSLimit = std::clamp(settings.reflexFPSLimit, 20.0f, 240.0f);
		Util::Widgets::SliderFloat("FPS Limit", &settings.reflexFPSLimit, 20.0f, 240.0f, "%.0f");
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted("Set your frame cap target.");
			ImGui::TextUnformatted("Start about 2-3 FPS below refresh rate (e.g. 117 for 120 Hz).");
		}

		if (!settings.reflexUseFPSLimit)
			ImGui::EndDisabled();

		if (!reflexAvailable || reflexBlockedByFrameGeneration)
			ImGui::EndDisabled();
	}

	if (page.Is("diagnostics")) {
		if (globals::state && globals::state->IsDeveloperMode() && streamline.reflexSupportedOnCurrentAdapter) {
			MenuUI::SectionPanelScope sectionPanels;
			MenuUI::SectionHeading("Reflex Debug");
			const bool reflexAvailable = streamline.initialized && streamline.featureReflex;
			const auto markerOptimization = ReflexPolicy::ResolveCSXMarkerOptimization(
				reflexAvailable,
				streamline.featurePCL,
				settings.reflexUseMarkersToOptimize);
			const bool reflexBlockedByFrameGeneration = IsFrameGenerationDx12PathActive();
			const bool markersAvailable = markerOptimization.available && !reflexBlockedByFrameGeneration;
			{
				ImGui::BeginDisabled(!markersAvailable);
				auto restoreDisabled = ScopeExit([]() { ImGui::EndDisabled(); });
				bool markersToOptimize = markerOptimization.enabled;
				if (Util::Widgets::Checkbox("Use Markers To Optimize", &markersToOptimize) && markersAvailable)
					settings.reflexUseMarkersToOptimize = markersToOptimize;
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::TextUnformatted("Requests marker-based Reflex scheduling.");
					ImGui::TextUnformatted("Requires authoritative full-frame marker coverage.");
				}
			}
			if (reflexBlockedByFrameGeneration)
				MenuUI::AvailabilityNotice("Reflex is disabled while Frame Generation is active on the DX12 swap chain.");
			if (!markerOptimization.available)
				ImGui::TextDisabled(
					reflexAvailable && streamline.featurePCL ?
						"Marker optimization is disabled until authoritative full-frame marker coverage is available." :
						"Marker optimization unavailable (Reflex/PCL not loaded).");
			ImGui::Separator();
		}

#ifdef DEVBENCH_BRIDGE_ENABLED
		if (IsVRRuntimeActive()) {
			if (Util::Widgets::Checkbox("Pipeline Diagnostics", &settings.pipelineDiagnostics) &&
				!settings.pipelineDiagnostics) {
				settings.pipelineDiagnosticsStructured = false;
			}
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Logs VRPIPE environment metadata during VR startup. Changes require a restart.");
			}
			if (Util::Widgets::Checkbox("Pipeline Diagnostics JSONL", &settings.pipelineDiagnosticsStructured) &&
				settings.pipelineDiagnosticsStructured) {
				settings.pipelineDiagnostics = true;
			}
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Also writes structured JSON Lines records to VRPipeline-CS.jsonl in the SKSE log directory. Changes require a restart.");
				ImGui::TextUnformatted("Use this for automated comparison of CSX and OCU environment records.");
			}
			ImGui::Separator();
		}
#endif

		// Streamline log level selection
		const char* logLevels[] = { "Off", "Default", "Verbose" };
		const auto logLevelMax = static_cast<uint>(IM_ARRAYSIZE(logLevels) - 1);
		int logLevelIdx = static_cast<int>(std::clamp(settings.streamlineLogLevel, 0u, logLevelMax));
		if (Util::Widgets::Combo("Streamline Logging", &logLevelIdx, logLevels, IM_ARRAYSIZE(logLevels))) {
			settings.streamlineLogLevel = static_cast<uint>(logLevelIdx);
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::Text("Control NVIDIA Streamline log detail for DLSS/DLSS-G troubleshooting. Changes require a restart.");
		}

		if (upscaleMethod == UpscaleMethod::kFSR) {
			ImGui::Separator();
			const bool showRuntimeFsrDiagnostics =
				settings.fsr4RuntimeEnable ||
				runtimeFsrPathRequested ||
				fidelityFX.HasRuntimeUpscalerSupportCheckResult();
			ImGui::Text("Configured FSR Path: %s", fidelityFX.GetConfiguredFsrPathLabel().c_str());
			ImGui::Text("Current Frame Path: %s", fidelityFX.GetDisplayedFsrPathLabel().c_str());
			if (showRuntimeFsrDiagnostics) {
				const bool supportKnown = fidelityFX.HasRuntimeUpscalerSupportCheckResult();
				const bool supportConfirmed = fidelityFX.IsRuntimeUpscalerSupportConfirmed();
				const bool runtimeFailureLatched = fidelityFX.IsRuntimeUpscalerFailureLatched();
				const bool runtimeFsr4FailureLatched = fidelityFX.IsRuntimeFsr4FailureLatched();
				const std::string requestedVersion = fidelityFX.GetRuntimeUpscalerRequestedVersionString();
				const std::string providerName = fidelityFX.GetRuntimeUpscalerProviderName();
				const bool providerMismatch =
					supportKnown &&
					supportConfirmed &&
					!providerName.empty() &&
					!fidelityFX.IsRuntimeUpscalerProviderMatchingRequestedVersion();
				const auto getRuntimePathSupportLabel = [&]() -> const char* {
					if (!runtimeUpscalerPresent)
						return "Unavailable (missing runtime)";
					if (!runtimeFsrPathRequested && settings.fsr4RuntimeEnable)
						return "Runtime not selected";
					if (runtimeFailureLatched)
						return "Unavailable (latched fallback)";
					if (runtimeFsr4FailureLatched)
						return "Automatic runtime fallback latched";
					if (!supportKnown)
						return "Pending";
					if (supportConfirmed && providerMismatch)
						return "Available (provider fallback)";
					return supportConfirmed ? "Available" : "Unavailable";
				};
				std::string providerDisplay = providerName.empty() ? "(not reported by SDK)" : providerName;
				if (providerMismatch)
					providerDisplay += " (requested version unavailable)";
				ImGui::Text("Runtime Path Support: %s", getRuntimePathSupportLabel());
				ImGui::Text("Failure Latch: %s", runtimeFailureLatched ? "Active" : "Clear");
				ImGui::Text("Runtime Requested FSR Version: %s", requestedVersion.c_str());
				ImGui::Text("Runtime Provider: %s", providerDisplay.c_str());
			}
		}

		// VR Debug visualization -- per-eye buffers and native inputs
		if (globals::game::isVR) {
			ImGui::Separator();
			static float debugRescale = 0.15f;
			Util::Widgets::SliderFloat("View Resize", &debugRescale, 0.05f, 1.f);
			if (auto _tt = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Scales debug buffer previews in the diagnostics panel.");
				ImGui::TextUnformatted("Range: low 0.05 (small previews) to high 1.00 (full-size previews).");
			}

			if (ImGui::TreeNode("Upscaling Intermediates")) {
				if (vrIntermediateMotionVectors[0]) {
					bool isDLSS = GetRuntimeUpscaleMethod() == UpscaleMethod::kDLSS;
					if (vrIntermediateColorIn[0] && vrIntermediateColorOut[0]) {
						BUFFER_VIEWER_NODE_TITLE(vrIntermediateColorIn[0], "Left Eye In", debugRescale)
						BUFFER_VIEWER_NODE_TITLE(vrIntermediateColorIn[1], "Right Eye In", debugRescale)
						if (!isDLSS)
							BUFFER_VIEWER_NODE_TITLE(vrIntermediateColorOut[0], "Left Eye Out", debugRescale)
						BUFFER_VIEWER_NODE_TITLE(vrIntermediateColorOut[1], "Right Eye Out", debugRescale)
					}
					BUFFER_VIEWER_NODE_TITLE(vrIntermediateMotionVectors[0], "Left Eye MVec", debugRescale)
					BUFFER_VIEWER_NODE_TITLE(vrIntermediateMotionVectors[1], "Right Eye MVec", debugRescale)
					BUFFER_VIEWER_NODE_TITLE(vrIntermediateReactiveMask[0], "Left Eye Reactive", debugRescale)
					BUFFER_VIEWER_NODE_TITLE(vrIntermediateReactiveMask[1], "Right Eye Reactive", debugRescale)
					if (vrIntermediateTransparencyMask[0]) {
						BUFFER_VIEWER_NODE_TITLE(vrIntermediateTransparencyMask[0], "Left Eye Transparency", debugRescale)
						BUFFER_VIEWER_NODE_TITLE(vrIntermediateTransparencyMask[1], "Right Eye Transparency", debugRescale)
					}
				} else {
					ImGui::TextDisabled("VR intermediates not yet created (enter game world)");
				}
				ImGui::TreePop();
			}

			if (ImGui::TreeNode("Native Inputs")) {
				auto renderer = globals::game::renderer;
				auto& main = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMAIN];
				auto& mvec = renderer->GetRuntimeData().renderTargets[RE::RENDER_TARGETS::kMOTION_VECTOR];
				auto& depth = renderer->GetDepthStencilData().depthStencils[RE::RENDER_TARGETS_DEPTHSTENCIL::kMAIN];

				auto DisplayRT = [&](const char* label, ID3D11Texture2D* tex, ID3D11ShaderResourceView* srv) {
					if (srv && tex) {
						D3D11_TEXTURE2D_DESC desc;
						tex->GetDesc(&desc);
						char buf[128];
						snprintf(buf, sizeof(buf), "%s (%ux%u)", label, desc.Width, desc.Height);
						if (ImGui::TreeNode(buf)) {
							ImGui::Image(srv, { desc.Width * debugRescale, desc.Height * debugRescale });
							ImGui::TreePop();
						}
					}
				};

				DisplayRT("kMAIN (Color Input)", (ID3D11Texture2D*)main.texture, (ID3D11ShaderResourceView*)main.SRV);
				DisplayRT("Motion Vectors", (ID3D11Texture2D*)mvec.texture, (ID3D11ShaderResourceView*)mvec.SRV);
				DisplayRT("Depth", REX::W32::AsReal(depth.texture), REX::W32::AsReal(depth.depthSRV));

				if (reactiveMaskTexture)
					BUFFER_VIEWER_NODE_TITLE(reactiveMaskTexture, "Reactive Mask", debugRescale)
				if (transparencyCompositionMaskTexture)
					BUFFER_VIEWER_NODE_TITLE(transparencyCompositionMaskTexture, "Transparency Mask", debugRescale)

				ImGui::TreePop();
			}
		}

		ImGui::Separator();
		Util::DrawDllVersionTable("AMD FidelityFX DLLs (click to open folder)", FidelityFX::PluginDir, FidelityFX::dllVersions, "ffx_dll_versions");
		Util::DrawDllVersionTable("NVIDIA Streamline DLLs (click to open folder)", Streamline::PluginDir, Streamline::dllVersions, "sl_dll_versions");
	}

	if (resourceSettingsKeyBefore != BuildUpscalingResourceMutationSettingsKey(settings))
		InvalidateFrameScopedUpscalingState();
}

namespace UpscalingDetail
{
	void ApplyVRUpscalingDesiredProfileToSettings(
		Upscaling::Settings& a_settings,
		const Upscaling::VRRenderScaleDesiredProfile& a_profile)
	{
		auto& configuredMethod =
			(Upscaling::streamline.featureDLSS ||
				a_profile.method == Upscaling::UpscaleMethod::kDLSS) ?
				a_settings.upscaleMethod :
				a_settings.upscaleMethodNoDLSS;
		configuredMethod = static_cast<uint32_t>(a_profile.method);
		a_settings.qualityMode = a_profile.qualityMode;
		a_settings.dlssPreset = a_profile.dlssPreset;
		a_settings.renderScaleMode = a_profile.renderScaleModePreference ? 1u : 0u;
		a_settings.perfMode = a_profile.perfModeEnabled ? 1u : 0u;
		a_settings.fsr4RuntimeEnable = a_profile.fsr4RuntimeEnabled;
	}

	Upscaling::Settings CaptureEffectiveVRUpscalingSettings(
		const Upscaling& a_upscaling)
	{
		Upscaling::Settings capturedSettings = a_upscaling.settings;
		if (!globals::game::isVR)
			return capturedSettings;

		const auto desiredProfile =
			a_upscaling.GetPendingVRRenderScaleDesiredProfile();
		if (desiredProfile.HasPendingSettings()) {
			ApplyVRUpscalingDesiredProfileToSettings(
				capturedSettings,
				desiredProfile);
		}
		return capturedSettings;
	}
}

json Upscaling::CapturePerformanceSettingsState() const
{
	return CaptureEffectiveVRUpscalingSettings(*this);
}

void Upscaling::DrawPerformanceSettings(bool a_advanced)
{
	const uint64_t resourceSettingsKeyBefore = BuildUpscalingResourceMutationSettingsKey(settings);

	struct UpscaleUiChoice
	{
		UpscaleMethod method;
		bool useRuntimeFsr4;
		const char* label;
	};

	const bool runtimeFsr4AutoEligible = fidelityFX.IsRuntimeFsr4AutoEligible();
	const bool featureDLSS = streamline.featureDLSS;
	ApplyOpenCompositeUpscalingBlocker();
	const auto openCompositeBlocker = GetOpenCompositeUpscalingBlocker();
	const bool openCompositeBlocksUpscaling = openCompositeBlocker.active;

	uint32_t* currentUpscaleMode = &settings.upscaleMethod;
	if (!featureDLSS)
		currentUpscaleMode = &settings.upscaleMethodNoDLSS;

	std::vector<UpscaleUiChoice> upscaleChoices = {
		{ UpscaleMethod::kNONE, false, "None" }
	};
	if (!openCompositeBlocksUpscaling) {
		upscaleChoices.push_back({ UpscaleMethod::kTAA, false, "TAA" });
		upscaleChoices.push_back({ UpscaleMethod::kFSR, false, FidelityFX::GetFsrSelectionLabel(false).c_str() });
		if (runtimeFsr4AutoEligible || settings.fsr4RuntimeEnable)
			upscaleChoices.push_back({ UpscaleMethod::kFSR, true, FidelityFX::GetFsrSelectionLabel(true).c_str() });
		if (featureDLSS)
			upscaleChoices.push_back({ UpscaleMethod::kDLSS, false, "NVIDIA DLSS" });
	}

	const auto pendingMethodSelection = GetPendingVRRenderScaleDesiredProfile();
	const bool usePendingMethodSelection =
		globals::game::isVR && pendingMethodSelection.HasPendingSettings();
	auto matchesCurrentChoice = [&](const UpscaleUiChoice& choice) {
		const auto effectiveMethod = usePendingMethodSelection ?
		                                 pendingMethodSelection.method :
		                                 static_cast<UpscaleMethod>(*currentUpscaleMode);
		if (choice.method != effectiveMethod)
			return false;
		if (choice.method == UpscaleMethod::kFSR) {
			const bool effectiveFSR4RuntimeEnable =
				usePendingMethodSelection ?
					pendingMethodSelection.fsr4RuntimeEnabled :
					settings.fsr4RuntimeEnable;
			return effectiveFSR4RuntimeEnable == choice.useRuntimeFsr4;
		}
		return true;
	};

	int methodUiIndex = 0;
	for (int i = 0; i < static_cast<int>(upscaleChoices.size()); ++i) {
		if (matchesCurrentChoice(upscaleChoices[i])) {
			methodUiIndex = i;
			break;
		}
	}
	if (methodUiIndex == 0 && !matchesCurrentChoice(upscaleChoices[0])) {
		const auto effectiveMethod = usePendingMethodSelection ?
		                                 pendingMethodSelection.method :
		                                 static_cast<UpscaleMethod>(*currentUpscaleMode);
		for (int i = 0; i < static_cast<int>(upscaleChoices.size()); ++i) {
			if (upscaleChoices[i].method == effectiveMethod) {
				methodUiIndex = i;
				break;
			}
		}
	}

	if (openCompositeBlocksUpscaling)
		ImGui::BeginDisabled();
	const bool methodChanged = DrawUpscalingMethodSelection("Upscale Method", methodUiIndex, upscaleChoices, *this);
	if (auto tooltip = Util::HoverTooltipWrapper()) {
		ImGui::TextUnformatted("Selects the upscaling method. Choices incompatible with enabled NR are unavailable.");
		DrawFsrMethodTooltip();
	}
	const bool methodEditCommitted = methodChanged;
	const auto methodEditDispatch =
		VRVendorRelatchPolicy::SelectMenuEditDispatch(
			methodChanged,
			methodEditCommitted);
	if (openCompositeBlocksUpscaling)
		ImGui::EndDisabled();

	methodUiIndex = std::clamp(methodUiIndex, 0, static_cast<int>(upscaleChoices.size() - 1));
	const auto& selectedUpscaleChoice = upscaleChoices[methodUiIndex];
	if (methodEditDispatch.publishRequest) {
		const bool targetRenderScaleMode = GetVRRenderScalePreferenceForSelection(selectedUpscaleChoice.method);
		const uint32_t targetQualityMode = GetEffectiveUpscalingQualityMode();
		const uint32_t targetDLSSPreset = GetEffectiveDLSSPreset();
		const std::optional<bool> targetFSR4RuntimeEnable =
			selectedUpscaleChoice.method == UpscaleMethod::kFSR ?
				std::optional<bool>{ selectedUpscaleChoice.useRuntimeFsr4 } :
				std::nullopt;
		ApplyCSMenuUpscalingTransition(
			selectedUpscaleChoice.method,
			targetRenderScaleMode,
			targetQualityMode,
			targetDLSSPreset,
			"performance tuning method change",
			VRUpscalingTransitionOrigin::CSMenu,
			0,
			targetFSR4RuntimeEnable,
			VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
			methodEditDispatch.directMenuEdit);
	}
	if (openCompositeBlocksUpscaling) {
		Util::Text::Warning("Upscaling is locked to None while Open Composite has %s=true.", openCompositeBlocker.settingName.c_str());
	}

	const auto upscaleMethod = GetUpscaleMethod();
	if (upscaleMethod == UpscaleMethod::kFSR)
		ImGui::TextDisabled("Active: %s", fidelityFX.GetActiveFsrLabel(GetRuntimeUpscaleMethod() == UpscaleMethod::kFSR).c_str());
	if (upscaleMethod != UpscaleMethod::kNONE && upscaleMethod != UpscaleMethod::kTAA) {
		settings.qualityMode = ClampQualityModeUInt(settings.qualityMode);
		const bool usePendingVRUpscalingQuality = globals::game::isVR && IsRenderScaleMethodEligible(upscaleMethod);
		const uint32_t effectiveQualityMode = usePendingVRUpscalingQuality ? GetEffectiveUpscalingQualityMode() : settings.qualityMode;

		int qualityMode = static_cast<int>(effectiveQualityMode);
		const bool qualityChanged = DrawUpscalingQualitySelection(qualityMode, upscaleMethod, IsNeuralRenderingRenderScaleRequired());
		const bool qualityEditCommitted = qualityChanged;
		const auto qualityEditDispatch =
			VRVendorRelatchPolicy::SelectMenuEditDispatch(
				qualityChanged,
				qualityEditCommitted);
		if (qualityEditDispatch.publishRequest) {
			const uint32_t requestedQualityMode = static_cast<uint32_t>(std::clamp(qualityMode, 0, static_cast<int>(kQualityModeMaxIndex)));
			const bool targetRenderScaleMode = GetVRRenderScalePreferenceForSelection(upscaleMethod);
			ApplyCSMenuUpscalingTransition(
				upscaleMethod,
				targetRenderScaleMode,
				requestedQualityMode,
				GetEffectiveDLSSPreset(),
				"performance tuning preset change",
				VRUpscalingTransitionOrigin::CSMenu,
				0,
				std::nullopt,
				VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
				qualityEditDispatch.directMenuEdit);
		}

		if (upscaleMethod == UpscaleMethod::kDLSS) {
			settings.dlssPreset = ClampDLSSPresetUInt(settings.dlssPreset);
			const uint32_t effectiveDLSSPreset = GetEffectiveDLSSPreset();

			int dlssProfileUiIndex = 0;
			for (int i = 0; i < static_cast<int>(kDLSSProfileDisplayOrder.size()); ++i) {
				if (kDLSSProfileDisplayOrder[i] == effectiveDLSSPreset) {
					dlssProfileUiIndex = i;
					break;
				}
			}

			const int dlssProfileUiMaxIndex = static_cast<int>(kDLSSProfileDisplayOrder.size()) - 1;
			uint32_t displayedDLSSPreset = kDLSSProfileDisplayOrder[dlssProfileUiIndex];
			const bool dlssProfileChanged = DrawDLSSProfileSelection(dlssProfileUiIndex);
			const bool dlssProfileEditCommitted = dlssProfileChanged;
			const auto dlssProfileEditDispatch =
				VRVendorRelatchPolicy::SelectMenuEditDispatch(
					dlssProfileChanged,
					dlssProfileEditCommitted);
			if (dlssProfileEditDispatch.publishRequest) {
				dlssProfileUiIndex = std::clamp(dlssProfileUiIndex, 0, dlssProfileUiMaxIndex);
				displayedDLSSPreset = kDLSSProfileDisplayOrder[dlssProfileUiIndex];
				ApplyCSMenuUpscalingTransition(
					upscaleMethod,
					GetVRRenderScaleModePreference(),
					GetEffectiveUpscalingQualityMode(),
					displayedDLSSPreset,
					"performance tuning DLSS profile change",
					VRUpscalingTransitionOrigin::CSMenu,
					0,
					std::nullopt,
					VRVendorRelatchPolicy::StartupNativeFallbackControl::None,
					dlssProfileEditDispatch.directMenuEdit);
			}
			if (auto _tt = Util::HoverTooltipWrapper()) {
				DrawDLSSPresetTooltip(displayedDLSSPreset);
			}
		}
	}

	if (!globals::game::isVR) {
		MenuUI::SectionPanelScope sectionPanels;
		MenuUI::SectionHeading("Frame Generation");
		DrawFrameGenerationEnabledToggle(settings);
		if (!a_advanced && (settings.frameGenerationMode != 0) != IsFrameGenerationDx12PathActive())
			Util::Text::Warning("Warning: Requires restart");
		DrawFrameGenerationForceEnableToggle(*this);
	}

	if (globals::game::isVR) {
		DrawVRRenderScaleLinkSetting();
		if (IsNeuralRenderingRenderScaleRequired())
			ImGui::TextWrapped("NR Before DLSS needs below-native DLSS and, in VR, Render Scale. Turn NR off or select After upscaling to use other settings.");
		const auto renderScaleProfile = GetPendingVRRenderScaleDesiredProfile();
		DrawVRRenderScaleModeSetting(*this, renderScaleProfile);
		if (openCompositeBlocksUpscaling) {
			Util::Text::WrappedWarning("%s", kOpenCompositeRenderScaleBlockWarning);
		}
		DrawVRStartupNativeFallbackStatus(
			*this,
			renderScaleProfile.method,
			renderScaleProfile.qualityMode,
			renderScaleProfile.dlssPreset);

		MenuUI::SectionPanelScope sectionPanels;
		if (!a_advanced)
			MenuUI::SectionHeading("VR FOV");
		SanitizeFoveatedSettings(settings);
		const bool foveatedDispatchSupportedForMethod = SupportsFoveatedVendorDispatch(upscaleMethod);
		if (foveatedDispatchSupportedForMethod) {
			bool fovEnabled = settings.foveatedVendorDispatch;
			if (Util::Widgets::Checkbox("Foveated Upscaling (FOV)", &fovEnabled))
				SetFoveatedUpscalingEnabled(fovEnabled);
			if (auto tooltip = Util::HoverTooltipWrapper()) {
				ImGui::TextUnformatted("Upscale a smaller area around each eye's centre. Set the masks in VR > FOV.");
			}
		} else {
			ImGui::TextDisabled(kFoveatedUpscalingMethodAvailabilityText);
		}

		const bool foveatedDispatchRequestedForMethod = IsFoveatedVendorDispatchRequested(settings, upscaleMethod);
		auto foveatedGuard = Util::DisableGuard(!foveatedDispatchRequestedForMethod);
		DrawPeripheryTAAControl();
	}

	if (a_advanced && streamline.reflexSupportedOnCurrentAdapter) {
		const bool reflexAvailable = streamline.initialized && streamline.featureReflex;
		const bool reflexBlockedByFrameGeneration = IsFrameGenerationDx12PathActive();
		if (!reflexAvailable || reflexBlockedByFrameGeneration)
			ImGui::BeginDisabled();
		Util::Widgets::Checkbox("Low Latency Mode", &settings.reflexLowLatencyMode);
		if (!reflexAvailable || reflexBlockedByFrameGeneration)
			ImGui::EndDisabled();
	}

	if (resourceSettingsKeyBefore != BuildUpscalingResourceMutationSettingsKey(settings))
		InvalidateFrameScopedUpscalingState();
}
