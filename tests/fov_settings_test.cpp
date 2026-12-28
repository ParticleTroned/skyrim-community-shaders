#include "Features/FoveatedCommon.h"
#include "Features/ScreenSpaceGIFoveationPolicy.h"
#include "Features/Upscaling/FoveatedBlendPolicy.h"
#include "Features/Upscaling/FoveatedMaskCalibration.h"

#include <imgui.h>
#include <imgui_internal.h>
#include <nlohmann/json.hpp>

#include <array>
#include <atomic>
#include <iostream>
#include <limits>
#include <stdexcept>
#include <string>
#include <unordered_map>

using json = nlohmann::json;
using uint = unsigned;
struct float2
{
	float x = 0.0f, y = 0.0f;
};

namespace REL
{
	struct Module
	{
		static inline bool vr = true;
		static bool IsVR() { return vr; }
	};
}

#include "fov_defaults.h"

struct State
{
	std::unordered_map<std::string, bool> disabled;
	bool IsFeatureDisabled(const std::string& name) { return disabled[name]; }
};
struct Menu
{
	struct Theme
	{
		struct Palette
		{
			ImVec4 Warning{ 1.0f, 0.8f, 0.0f, 1.0f };
		} StatusPalette;
	} theme;
	const Theme& GetTheme() const { return theme; }
	int dirty = 0;
	void RequestSettingsDirtyCheck() { ++dirty; }
};
struct ScreenSpaceGI
{
#include "fov_ssgi_cache_types.h"
	void UpdateFoveatedBounds();
	struct Settings
	{
		bool Enabled = false, ExperimentalOCUEffectFoveation = false, EnableGI = false;
		bool EnableTemporalDenoiser = false, EnableStereoSync = false;
		int ResolutionMode = 0;
		float CenterFullResMaskScale = 0;
		bool EnableFoveated = ScreenSpaceGIFovDefault();
	} settings;
	bool loaded = true, recompileFlag = false;
	std::atomic<bool> queuedResetHistory{ false }, ocuEffectActive{ false };
	std::atomic<const char*> ocuEffectStatus{ "" };
	bool IsEnabledRequested() const { return settings.Enabled; }
	void DrawResourceStatus() const {}
	bool HasGIResources() { return true; }
	bool IsResourceProfileRestartPending() { return false; }
	bool IsRuntimeEnabled() const;
	ScreenSpaceGIFoveation::Status GetFoveationStatus() const;
	void SetFoveationEnabled(bool enabled);
	void SetOCUEffectFoveationEnabled(bool enabled);
	void DrawOCUEffectFoveationSettings();
	void DrawFoveationSettings();
};
struct ScreenSpaceShadows
{
	std::atomic<bool> shadowDispatchFailed{ false };
	struct BendSettings
	{
		unsigned Enable = 0;
		unsigned EnableFoveated = ScreenSpaceShadowsFovDefault();
	} bendSettings;
	bool loaded = true;
	bool enableStereoSync = false, useStereoReproject = false;
	bool IsEnabledRequested() const { return bendSettings.Enable != 0; }
	bool IsRuntimeEnabled() const;
	bool IsFoveationActive() const;
	void DrawFoveationSettings();
};
struct Upscaling
{
	struct Settings
	{
		bool foveatedVendorDispatch = false;
		bool foveatedBlendCurveEnabled = foveatedBlendCurveEnabledDefault();
		float foveatedBlendFalloff = foveatedBlendFalloffDefault();
		float foveatedCenterArea = .8f, foveatedCenterHorizontalScale = 1.0f;
		float foveatedLeftEyeMaskOffsetX = 0, foveatedLeftEyeMaskOffsetY = 0;
		float foveatedRightEyeMaskOffsetX = 0, foveatedRightEyeMaskOffsetY = 0;
		float foveatedOuterBlendFeather = FoveatedCommon::kCenterFeather;
		bool foveatedDisableOuterFeather = true;
		float periphery_taa_outer_scale = .8f, periphery_taa_center_blend_feather = .05f;
		float periphery_taa_center_area = .3f, foveatedAutomaticMaskScaling = 100;
		bool periphery_taa_enable = false;
		FoveatedMaskCalibration::Reference foveatedCalibrationReference;
		FoveatedMaskCalibration::SetupConfirmation foveatedMaskSetup;
		bool operator==(const Settings&) const = default;
	} settings;
	bool loaded = true, taaPathAvailable = true;
	struct Profile
	{
		bool available = true;
		float sharedVisibleScale = 0.8f;
		float sharedVisibleFeather = FoveatedCommon::kCenterFeather;
		float centerHorizontalScale = 1.0f;
		std::array<float2, 2> centerOffsets{};
	} testProfile;
	using ActiveUpscalingFoveatedProfile = Profile;
	mutable unsigned profileQueries = 0;
	Profile GetActiveUpscalingFoveatedProfile() const
	{
		++profileQueries;
		auto result = testProfile;
		result.available &= settings.foveatedVendorDispatch && SupportsFoveatedVendorDispatch(method);
		return result;
	}
	int method = 2, invalidations = 0;
	std::string GetShortName() const { return "Upscaling"; }
	int GetUpscaleMethod() const { return method; }
	mutable unsigned runtimeMethodQueries = 0;
	int GetRuntimeUpscaleMethod() const
	{
		++runtimeMethodQueries;
		return method;
	}
	bool IsPeripheryTAAPathActive(int) const { return loaded && taaPathAvailable && settings.foveatedVendorDispatch && settings.periphery_taa_enable; }
	static bool SupportsFoveatedVendorDispatch(int method) { return method == 2 || method == 3; }
	void InvalidateFrameScopedUpscalingState() { ++invalidations; }
	bool allowNeuralTransition = true;
	int neuralTransitions = 0;
	bool HandleNeuralRenderingSettingsTransition(const Settings&, const char*)
	{
		++neuralTransitions;
		return allowNeuralTransition;
	}
	bool SetFoveatedUpscalingEnabled(bool enabled);
	float GetFoveatedBlendFalloff() const;
	bool SetFoveatedBlendCurve(bool enabled, float falloff);
	void DrawFoveatedBlendSettings();
	void DrawFoveatedCalibration();
	std::optional<float> pendingFoveatedMaskScaling;
	std::string foveatedCalibrationMessage;
	bool foveatedCalibrationWarning = false, allowConfirmation = true;
	int calibrationCalls = 0, confirmationCalls = 0;
	FoveatedMaskCalibration::CaptureMode lastCalibration = FoveatedMaskCalibration::CaptureMode::Reuse;
	bool PrepareFoveatedMaskCalibration(Settings& candidate, FoveatedMaskCalibration::CaptureMode mode, float percent, std::string&)
	{
		++calibrationCalls;
		lastCalibration = mode;
		candidate.foveatedAutomaticMaskScaling = percent;
		candidate.foveatedCalibrationReference.version = FoveatedMaskCalibration::kReferenceVersion;
		candidate.foveatedCalibrationReference.leftToRight = { 1, 0, 0, 0, 1, 0, 0, 0, 1 };
		candidate.foveatedCenterArea = percent * .008f;
		return true;
	}
	bool ConfirmFoveatedMaskSetup(Settings& candidate, std::string& error)
	{
		++confirmationCalls;
		if (!allowConfirmation) {
			error = "Shared-view gap detected.";
			return false;
		}
		candidate.foveatedMaskSetup = FoveatedMaskCalibration::CaptureSetupConfirmation(candidate);
		return true;
	}
	static bool IsNeuralRenderingEnabled(const Settings&) { return false; }
	int historyResets = 0;
	void RequestHistoryReset() { ++historyResets; }
	bool IsSharedFoveatedMaskActive() const;
};
namespace globals
{
	inline State storage;
	inline Menu ui;
	inline State* state = &storage;
	inline Menu* menu = &ui;
	namespace game
	{
		inline bool isVR = false;
	}
	namespace features
	{
		inline Upscaling upscaling;
		inline ScreenSpaceGI screenSpaceGI;
		inline ScreenSpaceShadows screenSpaceShadows;
	}
}

namespace Util
{
	inline int setupHighlights = 0;
	struct SetupButtonStyle
	{
		explicit SetupButtonStyle(const ImVec4& color)
		{
			++setupHighlights;
			ImGui::PushStyleColor(ImGuiCol_Button, color);
		}
		~SetupButtonStyle() { ImGui::PopStyleColor(); }
	};
	SetupButtonStyle StatusButtonStyle(const ImVec4& color) { return SetupButtonStyle(color); }
	struct DisableGuard
	{
		explicit DisableGuard(bool disabled) { ImGui::BeginDisabled(disabled); }
		~DisableGuard() { ImGui::EndDisabled(); }
	};
	inline std::unordered_map<ImGuiID, ImVec2> controlCenters;
	bool HoverTooltipWrapper()
	{
		const auto& item = ImGui::GetCurrentContext()->LastItemData;
		controlCenters[item.ID] = item.Rect.GetCenter();
		return false;
	}
	namespace Text
	{
		void Warning(const char*) {}
		void WrappedWarning(const char*, const char*) {}
	}
}
void ApplyPlatformSettingOverrides(ScreenSpaceGI::Settings&, bool = true) {}
void SyncResolvedSharedMaskScale(ScreenSpaceGI::Settings& settings);
void drawSection(const char*) { ImGui::Spacing(); }

namespace Util
{
	namespace Widgets = ImGui;
}

namespace MenuUI
{
	bool AvailabilityNotice(const char* text)
	{
		ImGui::TextWrapped("%s", text);
		return false;
	}
}

constexpr float kFoveatedMaskOffsetAdjustMin = FoveatedCommon::kMaskOffsetMin;
constexpr float kFoveatedMaskOffsetAdjustMax = FoveatedCommon::kMaskOffsetMax;
#include "fov_under_test.h"

void Require(bool condition, const char* message)
{
	if (!condition)
		throw std::runtime_error(message);
}

void TestTransitions()
{
	auto& up = globals::features::upscaling;
	auto& gi = globals::features::screenSpaceGI;
	auto& shadows = globals::features::screenSpaceShadows;
	Require(!globals::game::isVR && gi.settings.EnableFoveated && shadows.bendSettings.EnableFoveated, "Defaults must not depend on cached VR initialization");
	REL::Module::vr = false;
	Require(!ScreenSpaceGIFovDefault() && !ScreenSpaceShadowsFovDefault(), "Flat runtimes must not default to FOV");
	REL::Module::vr = globals::game::isVR = true;
	gi.settings.EnableFoveated = false;
	shadows.bendSettings.EnableFoveated = 0;
	Require(up.SetFoveatedUpscalingEnabled(true), "VR enable rejected");
	Require(gi.settings.EnableFoveated && shadows.bendSettings.EnableFoveated, "Master enable must select both children");
	Require(!gi.settings.Enabled && !shadows.bendSettings.Enable, "Master must preserve parent effects");
	Require(!gi.recompileFlag && gi.queuedResetHistory && gi.settings.CenterFullResMaskScale == 0.8f,
		"SSGI FOV transitions synchronize coverage and history without compiling existing shaders");
	Require(up.invalidations == 1 && globals::ui.dirty == 1, "Master must notify resources and dirty state");
	gi.SetFoveationEnabled(false);
	shadows.bendSettings.EnableFoveated = 0;
	gi.recompileFlag = false;
	Require(up.SetFoveatedUpscalingEnabled(true), "Repeated enable rejected");
	Require(!gi.settings.EnableFoveated && !shadows.bendSettings.EnableFoveated && !gi.recompileFlag, "Repeated enable must preserve opt-outs");
	Require(up.invalidations == 1 && globals::ui.dirty == 1, "No-op must not invalidate");
	Require(up.SetFoveatedUpscalingEnabled(false), "Disable rejected");
	Require(!gi.settings.EnableFoveated && !shadows.bendSettings.EnableFoveated, "Disable must preserve opt-outs");
	Require(up.SetFoveatedUpscalingEnabled(true), "Re-enable rejected");
	Require(gi.settings.EnableFoveated && shadows.bendSettings.EnableFoveated, "Re-enable must restore defaults");
	Require(up.SetFoveatedUpscalingEnabled(false), "Second disable rejected");
	Require(gi.settings.EnableFoveated && shadows.bendSettings.EnableFoveated, "Disable must preserve selections");
	for (int unavailable = 0; unavailable < 4; ++unavailable) {
		REL::Module::vr = globals::game::isVR = unavailable != 0;
		up.loaded = unavailable != 1;
		globals::state = unavailable == 2 ? nullptr : &globals::storage;
		up.method = unavailable == 3 ? 0 : 2;
		const int before = up.invalidations;
		Require(!up.SetFoveatedUpscalingEnabled(true), "Unavailable enable must fail");
		Require(!up.settings.foveatedVendorDispatch && gi.settings.EnableFoveated && shadows.bendSettings.EnableFoveated && up.invalidations == before, "Rejected enable must not mutate settings");
	}
	REL::Module::vr = globals::game::isVR = up.loaded = true;
	globals::state = &globals::storage;
	up.settings.foveatedVendorDispatch = true;
	Require(up.SetFoveatedUpscalingEnabled(false), "Must allow disabling after switching to None/TAA");
	up.method = 3;
	globals::storage.disabled["Upscaling"] = true;
	Require(up.SetFoveatedUpscalingEnabled(true), "Pending boot disable must not block loaded FSR");
	for (float scale : { 1.0f, std::numeric_limits<float>::quiet_NaN(), std::numeric_limits<float>::infinity() }) {
		up.testProfile.sharedVisibleScale = scale;
		Require(!up.IsSharedFoveatedMaskActive(), "Full or invalid coverage must be inactive");
	}
	up.testProfile.sharedVisibleScale = 0.8f;
}

void TestRejectedTransitions()
{
	auto& up = globals::features::upscaling;
	auto& gi = globals::features::screenSpaceGI;
	auto& shadows = globals::features::screenSpaceShadows;
	up.allowNeuralTransition = false;
	for (bool enabled : { false, true }) {
		up.settings.foveatedVendorDispatch = enabled;
		gi.settings.EnableFoveated = false;
		gi.recompileFlag = false;
		gi.queuedResetHistory = false;
		shadows.bendSettings.EnableFoveated = 1;
		const int invalidations = up.invalidations, dirty = globals::ui.dirty;
		const int transitions = up.neuralTransitions;
		Require(!up.SetFoveatedUpscalingEnabled(!enabled), "Rejected NR transition must reject the FOV change");
		Require(up.neuralTransitions == transitions + 1 && up.settings.foveatedVendorDispatch == enabled,
			"Rejected FOV transition must restore the master setting");
		Require(!gi.settings.EnableFoveated && !gi.recompileFlag && !gi.queuedResetHistory && shadows.bendSettings.EnableFoveated == 1,
			"Rejected FOV transition must preserve child selections and their histories");
		Require(up.invalidations == invalidations && globals::ui.dirty == dirty,
			"Rejected FOV transition must not publish resources or dirty settings");
	}
	up.allowNeuralTransition = true;
}

void Click(const char* label, bool blendControls = false, bool setupControls = false, bool manualOpen = false)
{
	auto& io = ImGui::GetIO();
	ImVec2 target{};
	for (int frame = 0; frame < 5; ++frame) {
		if (frame == 1)
			io.AddMousePosEvent(target.x, target.y);
		if (frame == 2)
			io.AddMouseButtonEvent(0, true);
		if (frame == 3)
			io.AddMouseButtonEvent(0, false);
		ImGui::NewFrame();
		ImGui::SetNextWindowPos({ 0, 0 });
		ImGui::SetNextWindowSize(io.DisplaySize);
		ImGui::Begin("FOV", nullptr, ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);
		Util::controlCenters.clear();
		Util::setupHighlights = 0;
		if (setupControls) {
			ImGui::GetStateStorage()->SetInt(ImGui::GetID("Manual adjustments"), manualOpen);
			globals::features::upscaling.DrawFoveatedCalibration();
		} else if (blendControls)
			globals::features::upscaling.DrawFoveatedBlendSettings();
		else
			DrawScreenSpaceControls();
		if (label)
			target = Util::controlCenters.at(ImGui::GetID(label));
		ImGui::End();
		ImGui::Render();
	}
}

void TestUi()
{
	ImGui::CreateContext();
	auto& io = ImGui::GetIO();
	io.IniFilename = io.LogFilename = nullptr;
	io.DisplaySize = { 1000, 900 };
	io.DeltaTime = 1.0f / 60.0f;
	unsigned char* pixels;
	int width, height;
	io.Fonts->GetTexDataAsRGBA32(&pixels, &width, &height);
	io.Fonts->SetTexID(ImTextureID{ 1 });
	auto& up = globals::features::upscaling;
	auto& gi = globals::features::screenSpaceGI;
	auto& shadows = globals::features::screenSpaceShadows;
	for (unsigned bits = 0; bits < 64; ++bits) {
		gi.loaded = shadows.loaded = (bits & 1) != 0;
		gi.settings.Enabled = (bits & 2) != 0;
		shadows.bendSettings.Enable = (bits & 2) ? 1u : 0u;
		globals::storage.disabled["ScreenSpaceGI"] = globals::storage.disabled["ScreenSpaceShadows"] = (bits & 4) != 0;
		up.testProfile.available = (bits & 8) != 0;
		up.testProfile.sharedVisibleScale = (bits & 16) ? 0.8f : 1.0f;
		up.loaded = (bits & 32) != 0;
		const bool available = (bits & 1) && (bits & 2) && (bits & 8) && (bits & 16) && (bits & 32);
		gi.settings.EnableFoveated = false;
		shadows.bendSettings.EnableFoveated = 0;
		Click("SSGI FOV");
		Click("Screen Space Shadows FOV");
		Require(gi.settings.EnableFoveated == available && (shadows.bendSettings.EnableFoveated != 0) == available, "UI availability mismatch");
		const auto status = FovSettingsStatus();
		Require(status.at("ssgiAvailable") == available && status.at("screenSpaceShadowsAvailable") == available, "DevBench availability must match clickable controls");
		Require(status.at("ssgiSelected") == gi.settings.EnableFoveated && status.at("ssgiActive") == available,
			"DevBench reports requested and effective SSGI FOV separately");
		Require(status.at("screenSpaceShadowsActive") == available,
			"Shadow FOV status must match effective coverage on the ordinary independent-eye route");
		Click("OCU peripheral sampling (experimental)");
		Require(gi.settings.ExperimentalOCUEffectFoveation == (gi.loaded && gi.settings.Enabled), "OCU requires SSGI, but not shared-mask upscaling");
		gi.SetOCUEffectFoveationEnabled(false);
	}
	up.loaded = gi.loaded = gi.settings.Enabled = true;
	up.testProfile = { true, 0.8f };
	shadows.loaded = true;
	shadows.bendSettings.Enable = shadows.bendSettings.EnableFoveated = 1;
	shadows.enableStereoSync = true;
	for (bool selected : { false, true }) {
		Click("Screen Space Shadows FOV");
		const auto status = FovSettingsStatus();
		Require((shadows.bendSettings.EnableFoveated != 0) == selected && shadows.enableStereoSync &&
					status.at("screenSpaceShadowsSelected") == selected && status.at("screenSpaceShadowsAvailable") == true &&
					status.at("screenSpaceShadowsActive") == false,
			"Shadow FOV remains editable during stereo processing without changing its full-coverage route");
	}
	shadows.enableStereoSync = false;
	const auto restoredShadowStatus = FovSettingsStatus();
	Require(shadows.bendSettings.EnableFoveated == 1 && restoredShadowStatus.at("screenSpaceShadowsSelected") == true &&
				restoredShadowStatus.at("screenSpaceShadowsActive") == true,
		"Clearing shadow stereo processing restores the retained FOV request");
	shadows.shadowDispatchFailed.store(true, std::memory_order_relaxed);
	Click("Screen Space Shadows FOV");
	const auto failedShadowStatus = FovSettingsStatus();
	Require(!shadows.IsRuntimeEnabled() && !shadows.IsFoveationActive() &&
				failedShadowStatus.at("screenSpaceShadowsAvailable") == false &&
				failedShadowStatus.at("screenSpaceShadowsActive") == false &&
				failedShadowStatus.at("screenSpaceShadowsSelected") == true && shadows.bendSettings.EnableFoveated == 1,
		"A rendering failure disables effective shadow FOV without changing its selected request");
	shadows.shadowDispatchFailed.store(false, std::memory_order_relaxed);
	gi.SetOCUEffectFoveationEnabled(true);
	gi.settings.EnableFoveated = false;
	Click("SSGI FOV");
	Require(!gi.settings.EnableFoveated && !FovSettingsStatus().at("ssgiAvailable").get<bool>(), "OCU must take priority over shared-mask SSGI");
	gi.SetOCUEffectFoveationEnabled(false);
	for (int mode = 0; mode < 4; ++mode) {
		gi.settings.EnableGI = mode == 0;
		gi.settings.EnableTemporalDenoiser = mode == 1;
		gi.settings.ResolutionMode = mode == 2 ? 1 : 0;
		gi.settings.EnableStereoSync = mode == 3;
		gi.settings.EnableFoveated = false;
		gi.recompileFlag = false;
		Click("SSGI FOV");
		const auto status = FovSettingsStatus();
		Require(gi.settings.EnableFoveated && status.at("ssgiSelected") == true &&
				status.at("ssgiAvailable") == false && status.at("ssgiActive") == false,
			"incompatible quality keeps an editable FOV request while reporting ordinary SSGI");
		Require(!SsgiBufferResolved(gi.settings) && gi.settings.CenterFullResMaskScale == 0.0f &&
				status.at("ssgiBlockReason") == ScreenSpaceGIFoveation::GetBlockReasonName(gi.GetFoveationStatus().blockReason),
			"shader output interpretation, coverage cache and bridge reason must follow the selected route");
		Require(gi.settings.EnableGI == (mode == 0) && gi.settings.EnableTemporalDenoiser == (mode == 1) &&
				gi.settings.ResolutionMode == (mode == 2 ? 1 : 0) && gi.settings.EnableStereoSync == (mode == 3) && !gi.recompileFlag,
			"FOV UI must preserve selected processing without shader recompilation");
		Click("SSGI FOV");
		Require(!gi.settings.EnableFoveated, "a bypassed FOV request remains switchable");
	}
	gi.settings.EnableGI = gi.settings.EnableTemporalDenoiser = gi.settings.EnableStereoSync = false;
	gi.settings.ResolutionMode = 0;
	Require(FovSettingsStatus().at("ssgiAvailable") == true && FovSettingsStatus().at("ssgiActive") == false,
		"compatible processing is available even when FOV is not selected");
	gi.SetFoveationEnabled(true);
	Require(SsgiBufferResolved(gi.settings) && FovSettingsStatus().at("ssgiActive") == true,
		"restored masked AO uses resolved output and reports the active route");
	up.SetFoveatedBlendCurve(false, 2.0f);
	up.settings.periphery_taa_enable = false;
	Click(nullptr, true);
	Require(Util::controlCenters.empty(), "FOV-only must not expose ineffective transition controls");
	up.settings.periphery_taa_enable = true;
	up.settings.foveatedVendorDispatch = true;
	Click("FOV Blend Curve", true);
	Require(up.settings.foveatedBlendCurveEnabled && up.GetFoveatedBlendFalloff() == 2.0f, "Checkbox must enable remembered curve");
	const int resets = up.historyResets;
	Click("FOV Blend Curve", true);
	Require(!up.settings.foveatedBlendCurveEnabled && up.GetFoveatedBlendFalloff() == 1.0f && up.settings.foveatedBlendFalloff == 2.0f, "Checkbox off must preserve saved falloff");
	Require(up.historyResets == resets + 1, "Checkbox off must reset history");
	Click("FOV Blend Falloff", true);
	Require(up.settings.foveatedBlendFalloff == 2.0f, "Disabled slider must preserve saved falloff");
	up = {};
	const auto untouched = up.settings;
	Click(nullptr, false, true);
	Require(up.settings == untouched && up.neuralTransitions == 0 && Util::setupHighlights == 1,
		"Collapsed setup must preserve settings and highlight the unconfirmed fit");
	Require(Util::controlCenters.size() == 3, "Collapsed setup must expose only automatic setup, coverage and confirmation");
	Click(nullptr, false, true, true);
	Require(up.settings == untouched && up.neuralTransitions == 0 && up.calibrationCalls == 0,
		"Opening manual adjustments must not apply or calibrate unchanged settings");
	Require(Util::controlCenters.size() == 10, "Manual adjustments must expose six sliders and Calibrate Masks");
	Click("Automatic Headset Setup", false, true);
	Require(up.calibrationCalls == 1 && up.lastCalibration == FoveatedMaskCalibration::CaptureMode::Headset,
		"Automatic setup must calibrate once without opening manual adjustments");
	Click("Outer Coverage", false, true);
	Require(up.calibrationCalls == 2 && up.lastCalibration == FoveatedMaskCalibration::CaptureMode::Reuse && !up.pendingFoveatedMaskScaling,
		"Coverage must refit exactly once on release without a manual calibration click");
	up.allowConfirmation = false;
	Click("Mask setup finished", false, true);
	Require(!FoveatedMaskCalibration::HasFovOnlySetup(up.settings) && Util::setupHighlights == 1 && up.foveatedCalibrationWarning,
		"Rejected confirmation must keep the yellow highlight and show its failure");
	up.allowConfirmation = true;
	Click("Mask setup finished", false, true);
	Require(FoveatedMaskCalibration::HasFovOnlySetup(up.settings) && Util::setupHighlights == 0,
		"Successful confirmation must remove the highlight");
	const int confirmations = up.confirmationCalls;
	Click("Mask setup finished", false, true);
	Require(up.confirmationCalls == confirmations, "Confirmed fit must disable repeated confirmation");
	up.settings.foveatedLeftEyeMaskOffsetX = .1f;
	Click(nullptr, false, true);
	Require(Util::setupHighlights == 1, "Changing a confirmed fit must restore the highlight even with manual controls collapsed");
	up.allowNeuralTransition = false;
	const auto beforeRejectedEdit = up.settings;
	const int transitions = up.neuralTransitions;
	Click("FOV Only Visible Scale", false, true, true);
	Require(up.settings == beforeRejectedEdit && up.neuralTransitions > transitions && up.foveatedCalibrationWarning,
		"Rejected manual edits must restore all settings and report failure");
	up.allowNeuralTransition = true;
	Click("FOV Only Visible Scale", false, true, true);
	Require(up.settings.foveatedCenterArea != beforeRejectedEdit.foveatedCenterArea,
		"Manual scale must apply through the existing transition handler");
	const int calibrations = up.calibrationCalls;
	Click("Calibrate Masks", false, true, true);
	Require(up.calibrationCalls == calibrations + 1 && up.lastCalibration == FoveatedMaskCalibration::CaptureMode::Manual,
		"Manual calibration must remain available inside its expanded section");
	Click("Mask setup finished", false, true, true);
	Require(FoveatedMaskCalibration::HasFovOnlySetup(up.settings) && Util::setupHighlights == 0,
		"Manual setup must finish through the same explicit confirmation");
	up.settings.foveatedCenterArea = 1.0f;
	const int fullCoverageConfirmations = up.confirmationCalls;
	Click("Mask setup finished", false, true);
	Require(up.confirmationCalls == fullCoverageConfirmations && Util::setupHighlights == 0 && !up.foveatedCalibrationWarning,
		"Full-eye coverage must not highlight or invoke an impossible confirmation");
	ImGui::DestroyContext();
}

void TestBlendCurve()
{
	auto& up = globals::features::upscaling;
	Require(!foveatedBlendCurveEnabledDefault() && foveatedBlendFalloffDefault() == 1.0f, "Old configs must keep legacy feathering");
	globals::game::isVR = true;
	globals::state = &globals::storage;
	up = {};
	up.loaded = true;
	up.settings.foveatedVendorDispatch = true;
	up.settings.periphery_taa_enable = true;
	up.settings.foveatedBlendCurveEnabled = false;
	up.settings.foveatedBlendFalloff = 1.0f;
	up.historyResets = up.invalidations = 0;
	Require(up.SetFoveatedBlendCurve(false, 2.0f), "Disabled curve must accept a saved value");
	Require(up.GetFoveatedBlendFalloff() == 1.0f && up.historyResets == 0 && up.runtimeMethodQueries == 0,
		"Editing a disabled curve must not query runtime state or change history");
	Require(up.SetFoveatedBlendCurve(true, 2.0f), "Enable rejected");
	Require(up.historyResets == 1 && up.invalidations == 1, "Effective change must invalidate frame and history state");
	up.SetFoveatedBlendCurve(true, 2.0f);
	Require(up.historyResets == 1, "No-op must not reset history");
	up.SetFoveatedBlendCurve(false, up.settings.foveatedBlendFalloff);
	Require(up.settings.foveatedBlendFalloff == 2.0f && up.GetFoveatedBlendFalloff() == 1.0f && up.historyResets == 2, "Off must restore neutral and retain saved exponent");
	for (float invalid : { std::numeric_limits<float>::infinity(), -std::numeric_limits<float>::infinity(), std::numeric_limits<float>::quiet_NaN() }) {
		up.SetFoveatedBlendCurve(true, invalid);
		Require(up.settings.foveatedBlendFalloff == 1.0f, "Nonfinite saved values must fall back to neutral");
	}
	up.SetFoveatedBlendCurve(true, -10.0f);
	Require(up.GetFoveatedBlendFalloff() == 0.5f, "Lower range must clamp");
	up.SetFoveatedBlendCurve(true, 10.0f);
	Require(up.GetFoveatedBlendFalloff() == 2.0f, "Upper range must clamp");
	Require(FovSettingsStatus().at("blendCurve").at("effectiveFalloff") == 2.0f, "DevBench must report effective value");
	for (unsigned inactive : { 0u, 1u, 2u, 3u }) {
		up.settings.periphery_taa_enable = inactive != 0u;
		up.settings.foveatedVendorDispatch = inactive != 1u;
		up.taaPathAvailable = inactive != 2u;
		up.settings.periphery_taa_center_area = inactive == 3u ? up.settings.foveatedCenterArea : .3f;
		const int resets = up.historyResets, invalidations = up.invalidations;
		const unsigned lookups = up.runtimeMethodQueries;
		Require(up.SetFoveatedBlendCurve(true, 0.5f) && up.SetFoveatedBlendCurve(true, 2.0f),
			"Dormant curve preference must remain editable");
		Require(up.GetFoveatedBlendFalloff() == 1.0f && up.historyResets == resets && up.invalidations == invalidations &&
					up.settings.foveatedBlendFalloff == 2.0f && FovSettingsStatus().at("blendCurve").at("effectiveFalloff") == 1.0f &&
					FovSettingsStatus().at("blendCurve").at("applicable") == false,
			"FOV-only, inactive TAA and zero-width transitions must save preferences without resetting history");
		if (inactive != 2u)
			Require(up.runtimeMethodQueries == lookups, "Dormant controls must bypass runtime resolution queries");
	}
	up.settings.periphery_taa_enable = up.settings.foveatedVendorDispatch = up.taaPathAvailable = true;
	up.settings.periphery_taa_center_area = .3f;
	Require(up.GetFoveatedBlendFalloff() == 2.0f, "Reactivating an inner transition must restore the remembered curve");
	globals::game::isVR = false;
	Require(!up.SetFoveatedBlendCurve(false, 0.5f) && up.GetFoveatedBlendFalloff() == 1.0f && up.settings.foveatedBlendFalloff == 2.0f, "SE/AE must remain neutral and reject mutation");
	globals::game::isVR = true;
	up.loaded = false;
	const unsigned unloadedLookups = up.runtimeMethodQueries;
	Require(!up.SetFoveatedBlendCurve(false, 0.5f) && up.GetFoveatedBlendFalloff() == 1.0f &&
				FovSettingsStatus().at("blendCurve").at("applicable") == false && up.runtimeMethodQueries == unloadedLookups,
		"Unloaded features must reject mutation and report neutral, inapplicable curves without runtime queries");
	up.loaded = true;
	for (float value : { 0.5f, 1.0f, 2.0f })
		Require(ValidateFovBlendCurve(json{ { "enabled", true }, { "falloff", value } }).empty(), "Valid DevBench range rejected");
	Require(ValidateFovBlendCurve(json{ { "enabled", false } }).empty(), "Omitted falloff must preserve value");
	for (const json& value : { json(nullptr), json(true), json("1"), json(0.49), json(2.01), json(std::numeric_limits<double>::infinity()), json(std::numeric_limits<double>::quiet_NaN()) })
		Require(!ValidateFovBlendCurve(json{ { "enabled", true }, { "falloff", value } }).empty(), "Invalid DevBench falloff accepted");
	Require(!ValidateFovBlendCurve(json::object()).empty() && !ValidateFovBlendCurve(json{ { "enabled", 1 } }).empty(), "Boolean enabled is required");
}

void TestSsgiMaskSnapshot()
{
	auto& up = globals::features::upscaling;
	auto& gi = globals::features::screenSpaceGI;
	REL::Module::vr = globals::game::isVR = true;
	up.loaded = true;
	up.settings.foveatedVendorDispatch = true;
	up.method = 2;
	up.testProfile = { true, .65f, .0f, 1.2f, { float2{ .03f, -.02f }, float2{ -.04f, .01f } } };
	gi.settings = {};
	gi.settings.EnableFoveated = true;
	up.profileQueries = 0;
	const auto mask = ResolveSharedMask(gi.settings);
	Require(up.profileQueries == 1 && mask.status.IsActive() && !mask.NeedsBlend(), "Hard masked AO must use one profile snapshot and direct output");
	Require(mask.scale == .65f && mask.horizontalScale == 1.2f && mask.offsets[0].x == .03f && mask.offsets[1].y == .01f,
		"One snapshot must retain the complete shared mask");
	up.testProfile.sharedVisibleScale = .8f;
	Require(mask.scale == .65f, "Captured coverage must not change after profile updates");
	up.profileQueries = 0;
	gi.UpdateFoveatedBounds();
	Require(up.profileQueries == 1, "AO dispatch bounds must reuse one profile snapshot");
	up.loaded = false;
	up.profileQueries = 0;
	Require(!ResolveSharedMask(gi.settings).status.IsActive() && up.profileQueries == 0,
		"Unloaded upscaling must reject before constructing a profile");
	Require(!ResolveSharedMask(gi.settings, up.testProfile).status.IsActive(),
		"An available cached profile must not activate unloaded upscaling");
	up.loaded = true;
	up.testProfile.sharedVisibleFeather = .05f;
	Require(ResolveSharedMask(gi.settings).NeedsBlend(), "Fractional AO coverage must retain its blend fallback");
	for (float scale : { .98f, .99f, .995f, .9989f }) {
		up.testProfile.sharedVisibleScale = scale;
		Require(ResolveActiveSharedMask(gi.settings).NeedsBlend(), "Every active fractional mask must retain its blend fallback");
	}
	for (float scale : { .999f, 1.0f }) {
		up.testProfile.sharedVisibleScale = scale;
		const auto fullMask = ResolveActiveSharedMask(gi.settings);
		Require(!fullMask.status.IsActive() && !fullMask.NeedsBlend(), "Full coverage must preserve the regular AO route");
	}
	up.testProfile.sharedVisibleScale = .8f;
	gi.settings.EnableFoveated = false;
	up.profileQueries = 0;
	gi.UpdateFoveatedBounds();
	SyncResolvedSharedMaskScale(gi.settings);
	Require(!ResolveActiveSharedMask(gi.settings).status.IsActive() && gi.settings.CenterFullResMaskScale == 0.0f && up.profileQueries == 0,
		"Unselected AO coverage must not construct render profiles");
	gi.settings.Enabled = true;
	for (bool available : { false, true }) {
		up.testProfile.available = available;
		Require(gi.GetFoveationStatus().IsAvailable() == available, "Unselected public FOV status must retain actual shared-mask availability");
	}
	gi.settings.EnableFoveated = true;
	for (auto field : { &ScreenSpaceGI::Settings::EnableGI, &ScreenSpaceGI::Settings::EnableTemporalDenoiser,
			 &ScreenSpaceGI::Settings::EnableStereoSync, &ScreenSpaceGI::Settings::ExperimentalOCUEffectFoveation }) {
		gi.settings.*field = true;
		up.profileQueries = 0;
		Require(!ResolveSharedMask(gi.settings).status.IsActive() && up.profileQueries == 0,
			"Incompatible AO processing must reject before constructing a profile");
		gi.settings.*field = false;
	}
}

void TestSharedFeather()
{
	auto& up = globals::features::upscaling;
	auto& gi = globals::features::screenSpaceGI;
	auto& shadows = globals::features::screenSpaceShadows;
	REL::Module::vr = globals::game::isVR = true;
	up.loaded = true;
	up.settings.foveatedVendorDispatch = true;
	up.testProfile = { true, .5f };
	gi.settings.EnableFoveated = true;
	gi.settings.ExperimentalOCUEffectFoveation = false;
	shadows.bendSettings.EnableFoveated = 1;
	for (float feather : { .05f, .0001f, .1f, .01f, .0100005f, .05f, .0f }) {
		up.testProfile.sharedVisibleFeather = feather;
		Require(ShaderDetailFeather(up.testProfile) == feather && SsgiBufferFeather() == feather,
			"Lighting and SSGI shader constants must follow the active shared outer feather");
		const auto state = ResolveFoveatedShadowState(shadows.bendSettings, shadows.enableStereoSync);
		Require(ShadowRaymarchFeather(state) == feather, "Shadow raymarch must use the active shared outer feather");
		gi.UpdateFoveatedBounds();
		Require(gi.centerRectCache.feather == feather, "SSGI cache must retain the exact selected feather");
		for (unsigned eye = 0; eye < 2; ++eye) {
			const auto expected = FoveatedCommon::BuildCenteredDispatchBounds(0, 1000, 1000, .5f, 0, 0, feather);
			const auto bounds = BuildFoveatedBounds(state, eye, 0, 1000, 1000);
			Require(bounds.minX == expected.minX && bounds.maxX == expected.maxX &&
						bounds.minY == expected.minY && bounds.maxY == expected.maxY,
				"Shadow dispatch bounds must expand and shrink with the current feather");
			const auto& rect = gi.centerRectCache.rects[eye];
			Require(static_cast<int>(rect.x) == static_cast<int>(eye * 1000) + expected.minX && static_cast<int>(rect.y) == expected.minY &&
						static_cast<int>(rect.width) == expected.maxX - expected.minX && static_cast<int>(rect.height) == expected.maxY - expected.minY,
				"SSGI must refresh cached dispatch bounds when only the feather changes");
		}
	}
	REL::Module::vr = globals::game::isVR = false;
	Require(!ResolveFoveatedShadowState(shadows.bendSettings, shadows.enableStereoSync).active && !ResolveSharedMask(gi.settings).status.IsActive(),
		"Shared FOV feather consumers must remain disabled on flat runtimes");
}

void TestShadowStereoCoverage()
{
	auto& up = globals::features::upscaling;
	auto& shadows = globals::features::screenSpaceShadows;
	up = {};
	shadows.bendSettings = {};
	shadows.loaded = true;
	shadows.enableStereoSync = shadows.useStereoReproject = false;
	shadows.shadowDispatchFailed.store(false, std::memory_order_relaxed);
	REL::Module::vr = globals::game::isVR = true;
	up.settings.foveatedVendorDispatch = true;
	up.testProfile = { true, .8f, 0.0f, 1.0f, { float2{ -.12f, .03f }, float2{ .12f, -.02f } } };
	shadows.bendSettings.Enable = 1;
	shadows.bendSettings.EnableFoveated = 1;
	for (bool taa : { false, true }) {
		up.settings.periphery_taa_enable = taa;
		for (bool stereo : { false, true }) {
			shadows.enableStereoSync = stereo;
			for (bool reproject : { false, true }) {
				shadows.useStereoReproject = reproject;
				const auto profileQueries = up.profileQueries;
				const auto state = ShadowRaymarchCoverage(shadows);
				Require(up.profileQueries == profileQueries + (stereo ? 0u : 1u),
					"Stereo source coverage must skip inactive mask resolution");
				Require(state.available == !stereo && state.active == !stereo,
					"Stereo requires ordinary source coverage; dormant reprojection must not disable independent-eye FOV");
				Require(shadows.bendSettings.EnableFoveated == 1,
					"Stereo source protection must preserve the saved FOV request");
				const auto status = FovSettingsStatus();
				Require(status.at("screenSpaceShadowsSelected") == true && status.at("screenSpaceShadowsAvailable") == true &&
						status.at("screenSpaceShadowsActive") == !stereo && shadows.IsFoveationActive() == !stereo,
					"Status must preserve selectable FOV requests while reporting the stereo coverage fallback");
				if (!stereo) {
					Require(state.centerScale == .8f && state.centerFeather == 0.0f &&
								state.centerOffsets[0].x == -.12f && state.centerOffsets[0].y == .03f &&
								state.centerOffsets[1].x == .12f && state.centerOffsets[1].y == -.02f,
						"Independent-eye FOV must preserve the resolved outer mask and eye offsets");
				}
				Require(ShadowRaymarchMode(state) == (stereo ? 0.0f : 1.0f),
					"Raymarch shader constants must retain ordinary source coverage for stereo");
			}
		}
	}
	for (const float2 resolution : { float2{ 2000, 1000 }, float2{ 1998, 997 } }) {
		const auto constants = ShadowStereoConstants(resolution);
		Require(constants.FrameDim[0] == resolution.x && constants.FrameDim[1] == resolution.y &&
					constants.RcpFrameDim[0] == 1.0f / resolution.x && constants.RcpFrameDim[1] == 1.0f / resolution.y,
			"Stereo coordinates must retain the active dynamic-resolution dimensions");
		const auto groups = ShadowStereoDispatch(resolution);
		for (size_t axis = 0; axis < groups.size(); ++axis) {
			const auto activeSize = static_cast<uint32_t>(constants.FrameDim[axis]);
			Require(groups[axis] * 8u >= activeSize && (groups[axis] - 1u) * 8u < activeSize,
				"Stereo dispatch must cover the entire active frame with only edge-group padding");
		}
	}

	up.testProfile = { true, .8f, 0.0f, 1.0f };
	const auto fitted = ResolveFoveatedShadowState(shadows.bendSettings, false);
	const auto complete = ResolveFoveatedShadowState(shadows.bendSettings, true);
	const auto produced = [](const FoveatedShadowState& state, float x, float y, unsigned eye = 0u) {
		const auto offset = state.centerOffsets[eye];
		return !state.active || FoveatedCommon::MaskDistanceUV(x, y, state.centerScale,
			state.centerHorizontalScale, offset.x, offset.y) <= 1.0f;
	};
	Require(produced(fitted, .4815f, .8995f), "Blur regression receiver must remain visible");
	// These legal rotated blur taps straddle the hard mask on a constant-depth surface.
	constexpr std::array<std::array<unsigned, 2>, 4> taps{ { { 482, 900 }, { 482, 899 }, { 483, 900 }, { 481, 899 } } };
	const auto localBlur = [&](const FoveatedShadowState& state) {
		float sum = 0.0f;
		for (const auto& tap : taps)
			sum += produced(state, (tap[0] + .5f) / 1000.0f, (tap[1] + .5f) / 1000.0f) ? .25f : 1.0f;
		return sum / taps.size();
	};
	Require(localBlur(fitted) == .625f && localBlur(complete) == .25f,
		"Stereo filtering must not replace required neighboring shadow values with white exterior");

	up.testProfile.centerOffsets = { float2{ -.12f, 0.0f }, float2{ .12f, 0.0f } };
	const auto asymmetricFitted = ResolveFoveatedShadowState(shadows.bendSettings, false);
	const auto asymmetricComplete = ResolveFoveatedShadowState(shadows.bendSettings, true);
	Require(produced(asymmetricFitted, .77f, .5f, 1u) && !produced(asymmetricFitted, .81f, .5f, 0u),
		"Cross-eye regression must retain the receiver while excluding its displaced peer donor");
	Require(produced(asymmetricComplete, .81f, .5f, 0u),
		"Stereo source protection must retain donors outside the peer eye's own visible mask");

	for (bool stereo : { false, true }) {
		up.testProfile.sharedVisibleScale = 1.0f;
		Require(!ResolveFoveatedShadowState(shadows.bendSettings, stereo).active,
			"Full coverage must remain ordinary regardless of stereo selection");
		up.testProfile.sharedVisibleScale = .8f;
		up.testProfile.available = false;
		Require(!ResolveFoveatedShadowState(shadows.bendSettings, stereo).active,
			"Unavailable shared masks must remain ordinary");
		up.testProfile.available = true;
		up.loaded = false;
		Require(!ResolveFoveatedShadowState(shadows.bendSettings, stereo).active,
			"An unloaded upscaler must not supply active shadow coverage");
		up.loaded = true;
		shadows.bendSettings.EnableFoveated = 0;
		Require(!ResolveFoveatedShadowState(shadows.bendSettings, stereo).active,
			"An opted-out shadow pass must remain ordinary");
		shadows.bendSettings.EnableFoveated = 1;
		REL::Module::vr = globals::game::isVR = false;
		Require(!ResolveFoveatedShadowState(shadows.bendSettings, stereo).active,
			"SE and AE must remain independent of shadow FOV and stereo preferences");
		REL::Module::vr = globals::game::isVR = true;
	}
}

int main()
{
	try {
		TestTransitions();
		TestRejectedTransitions();
		TestBlendCurve();
		TestUi();
		TestSsgiMaskSnapshot();
		TestSharedFeather();
		TestShadowStereoCoverage();
		std::cout << "PASS: FOV transitions, defaults, SSGI synchronization, 64 ImGui availability combinations, DevBench validation/status, FOV curve history/checkbox, and independent OCU controls\n";
	} catch (const std::exception& error) {
		std::cerr << error.what() << '\n';
		return 1;
	}
}
