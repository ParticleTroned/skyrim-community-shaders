#include "Features/ScreenshotApiPolicy.h"
#include "Features/ScreenshotReadback.h"
#ifdef DEVBENCH_BRIDGE_ENABLED
#	include "Features/ScreenshotBurstPolicy.h"
#	include "Utils/CaptureRetention.h"
#endif
#include "Utils/StringUtils.h"
#include <Windows.h>
#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <iostream>
#include <nlohmann/json.hpp>
#include <stdexcept>
#include <string>
#include <string_view>
#include <unordered_set>

static std::array<SHORT, 256> shortcutKeyStates{};
static SHORT ScreenshotTestKeyState(int key) { return shortcutKeyStates.at(static_cast<size_t>(key)); }
#define GetAsyncKeyState ScreenshotTestKeyState
#include "Menu/RenderDocShortcut.h"
#include "Menu/ScreenshotShortcut.h"
#undef GetAsyncKeyState

using json = nlohmann::json;
namespace vr
{
	enum EVREye
	{
		Eye_Left,
		Eye_Right
	};
}
namespace globals::game
{
	inline bool isVR = true;
}
namespace logger
{
	template <class... T>
	void warn(T&&...)
	{}
	template <class... T>
	void info(T&&...)
	{}
}

struct Menu
{
#include "menu_hotkey_settings.h"
	Settings settings;
	const std::vector<InputCombo>* rejectedHotkeyBinding = nullptr;
	const char* GetHotkeyBindingError(const std::vector<InputCombo>&) const;
	bool HasReservedHotkeyBindings() const;
	void ClearHotkeyBindingError() { rejectedHotkeyBinding = nullptr; }
	void LoadHotkeys(json&);
	bool TryAssignHotkey(std::vector<InputCombo>&, std::vector<InputCombo>);
};

struct RenderDoc
{
	bool enableRenderDocCapture = false, available = false;
	unsigned captures = 0;
	bool IsAvailable() const { return available; }
	bool TriggerConfiguredCapture()
	{
		++captures;
		return true;
	}
	bool HandleCaptureHotkey(uint32_t);
};
#define GetAsyncKeyState ScreenshotTestKeyState
#include "menu_hotkeys_under_test.h"
#undef GetAsyncKeyState

// Only engine and filesystem dependencies are replaced; the settings methods
// and enums below are extracted from the production sources by CMake.
struct ScreenshotFeature
{
#include "screenshot_settings_types.h"
	SequenceDefaults sequenceDefaults{};
	bool runtimeEnabled = true, applyCropToScreenshot = true;
	bool sdrUsePng = true, frameCaptureUsePng = false, copyToClipboard = false;
	CaptureEye screenshotEye = CaptureEye::Left, frameCaptureEye = CaptureEye::Left;
	VRCaptureSource vrCaptureSource = VRCaptureSource::HMDSubmission;
	VRFramedView vrFramedView = VRFramedView::Left;
	bool vrFramedNativeResolution = false;
	vr::EVREye vrFramedDominantEye = vr::Eye_Left;
	std::string screenshotPath = "Pictures", frameCapturePath = "Videos";
	struct
	{
		void LoadSettings(json&) {}
	} subrect;
	void SetEnabled(bool value) { runtimeEnabled = value; }
	json BuildCaptureDescriptor(CaptureEye, bool, bool) const;
	void LoadSettings(json&);
};
bool IsFramedCapture(ScreenshotFeature::VRCaptureSource value)
{
	return value == ScreenshotFeature::VRCaptureSource::FramedEye || value == ScreenshotFeature::VRCaptureSource::FramedStereo;
}
std::filesystem::path ResolveCapturePath(const std::filesystem::path& path, bool) { return path; }
std::filesystem::path ResolveConfiguredCaptureDirectory(const std::filesystem::path& path, bool) { return path; }
constexpr uint32_t kMaximumSequenceFrames = 10000;
struct ScreenshotApi
{
	using json = nlohmann::json;
	json NormalizeCaptureDescriptor(const ScreenshotFeature&, const json&, bool = false) const;
	json ValidateSettingsPatch(const json&) const;
	json BuildCapabilities(const ScreenshotFeature&) const;
	json CheckSequenceBuildSupport(const json& a_request) const
	{
#include "screenshot_build_admission.h"
		return { { "ok", true } };
	}
	json MakeError(const json&, std::string_view code, std::string_view, std::string_view, bool retryable, std::string_view field) const
	{
		return { { "ok", false }, { "error", { { "code", code }, { "retryable", retryable }, { "field", field } } } };
	}

#include "screenshot_build_limits.h"
	void ApplySettingsPatch(ScreenshotFeature&, const json&) const;
	static std::filesystem::path ResolveDestinationDirectory(
		const json&, const std::filesystem::path& configuredDirectory, bool = false)
	{
		if (configuredDirectory == "unavailable")
			throw std::runtime_error("capture directory unavailable");
		return configuredDirectory;
	}
};
#include "screenshot_settings_under_test.h"

int main()
{
	using Eye = ScreenshotFeature::CaptureEye;
	int failures = 0;
	auto check = [&](bool ok, std::string_view message) {
		if (!ok) {
			std::cerr << message << '\n';
			++failures;
		}
	};
	ScreenshotApi api;
	ScreenshotFeature feature;
	const std::vector<InputCombo> defaultShortcut{ InputCombo::Keyboard(VK_SNAPSHOT) };
	const std::vector<InputCombo> customShortcut{ InputCombo::Keyboard(VK_CONTROL), InputCombo::Keyboard(VK_F12) };
	for (const auto key : { VK_F12, VK_SNAPSHOT }) {
		const std::vector<InputCombo> binding{ InputCombo::Keyboard(key) };
		check(RenderDocShortcut::Conflicts(binding) == (key == VK_F12), "only plain F12 must be reserved");
		for (const auto modifier : { VK_CONTROL, VK_SHIFT, VK_MENU })
			check(!RenderDocShortcut::Conflicts({ InputCombo::Keyboard(modifier), InputCombo::Keyboard(key) }),
				"RenderDoc must not reserve modifier chords");
		for (const auto device : { InputDeviceType::Primary, InputDeviceType::Secondary, InputDeviceType::Mouse, InputDeviceType::Gamepad })
			check(!RenderDocShortcut::Conflicts({ InputCombo(device, key) }), "RenderDoc must not reserve other devices");
	}
	check(!RenderDocShortcut::Conflicts({}), "cleared shortcuts must not conflict with RenderDoc");
	check(!RenderDocShortcut::Conflicts({ InputCombo::Keyboard(VK_F11) }), "unrelated keys must remain available");
	check(std::string_view(ScreenshotShortcut::DisplayName(defaultShortcut)) == "Print Screen", "default screenshot label must not advertise F12");
	check(ScreenshotShortcut::DisplayName(customShortcut) == nullptr && ScreenshotShortcut::DisplayName({}) == nullptr,
		"custom and cleared shortcuts must retain their own display labels");
	for (unsigned modifiers = 0; modifiers < 8; ++modifiers) {
		shortcutKeyStates[VK_CONTROL] = (modifiers & 1) ? static_cast<SHORT>(0x8000) : 0;
		shortcutKeyStates[VK_SHIFT] = (modifiers & 2) ? static_cast<SHORT>(0x8000) : 0;
		shortcutKeyStates[VK_MENU] = (modifiers & 4) ? static_cast<SHORT>(0x8000) : 0;
		check(ScreenshotShortcut::Matches(defaultShortcut, VK_SNAPSHOT) == (modifiers == 0), "Print Screen must reject modifiers");
		check(!ScreenshotShortcut::Matches(defaultShortcut, VK_F12), "default screenshots must not inherit the removed F12 alias");
		check(!ScreenshotShortcut::Matches(defaultShortcut, VK_F11), "unrelated keys must not capture");
		check(ScreenshotShortcut::Matches(customShortcut, VK_F12) == (modifiers == 1), "custom chords must match exactly");
		check(!ScreenshotShortcut::Matches(customShortcut, VK_SNAPSHOT), "custom shortcuts must not inherit the default alias");
		check(!ScreenshotShortcut::Matches({}, VK_F12), "cleared shortcuts must not capture through an alias");
		check(!ScreenshotShortcut::Matches({ InputCombo::Primary(VK_SNAPSHOT) }, VK_F12), "controller bindings must not gain keyboard aliases");
		for (bool enabled : { false, true }) {
			for (bool available : { false, true }) {
				RenderDoc renderdoc{ enabled, available };
				check(!renderdoc.HandleCaptureHotkey(VK_SNAPSHOT), "RenderDoc must never intercept Print Screen");
				check(renderdoc.HandleCaptureHotkey(VK_F12) == (enabled && available && modifiers == 0), "RenderDoc must require ready, unmodified F12");
				check(renderdoc.captures == (enabled && available && modifiers == 0 ? 1u : 0u), "RenderDoc dispatched an unexpected capture");
			}
		}
	}
	shortcutKeyStates.fill(0);
	struct BindingCase
	{
		const char* name;
		std::vector<InputCombo> Menu::Settings::* member;
	};
	const BindingCase bindingCases[] = {
		{ "ToggleKey", &Menu::Settings::ToggleKey }, { "SkipCompilationKey", &Menu::Settings::SkipCompilationKey },
		{ "EffectToggleKey", &Menu::Settings::EffectToggleKey }, { "NeuralRenderingToggleKey", &Menu::Settings::NeuralRenderingToggleKey },
		{ "OverlayToggleKey", &Menu::Settings::OverlayToggleKey }, { "ShaderBlockPrevKey", &Menu::Settings::ShaderBlockPrevKey },
		{ "ShaderBlockNextKey", &Menu::Settings::ShaderBlockNextKey }, { "CSEditorToggleKey", &Menu::Settings::CSEditorToggleKey },
		{ "ScreenshotKey", &Menu::Settings::ScreenshotKey }
	};
	const auto packedF12 = json(InputCombo::Keyboard(VK_F12));
	for (const auto& legacy : { json(VK_F12), packedF12, json::array({ VK_F12 }), json::array({ packedF12 }) }) {
		for (const auto& [name, member] : bindingCases) {
			Menu menu;
			check(!menu.HasReservedHotkeyBindings(), "default settings must not need legacy repair");
			auto& binding = menu.settings.*member;
			json loaded = { { name, legacy } };
			menu.LoadHotkeys(loaded);
			const auto savedBinding = binding;
			check(menu.HasReservedHotkeyBindings() && menu.GetHotkeyBindingError(binding), "legacy F12 needs visible reassignment feedback");
			check(!RenderDocShortcut::MatchesAssignableBinding(binding, VK_F12) && !ScreenshotShortcut::Matches(binding, VK_F12),
				"saved F12 must not activate configurable actions");
			check(binding == savedBinding, "legacy feedback must preserve the user's stored binding");
			json serialized;
			InputCombo::ComboList::to_json(serialized, binding);
			loaded[name] = serialized;
			menu.LoadHotkeys(loaded);
			check(binding == savedBinding && menu.HasReservedHotkeyBindings(), "saved legacy bindings must retain their warning after reload");
			binding = defaultShortcut;
			check(!menu.HasReservedHotkeyBindings() && !menu.GetHotkeyBindingError(binding), "reassignment must clear legacy feedback");
		}
	}
	Menu rejectedMenu;
	check(!rejectedMenu.TryAssignHotkey(rejectedMenu.settings.ScreenshotKey, { InputCombo::Keyboard(VK_F12) }), "reserved assignment must be rejected");
	check(rejectedMenu.GetHotkeyBindingError(rejectedMenu.settings.ScreenshotKey) && !rejectedMenu.GetHotkeyBindingError(rejectedMenu.settings.ToggleKey),
		"assignment rejection must identify only the edited binding");
	check(rejectedMenu.settings.ScreenshotKey == defaultShortcut, "rejected assignment must retain the screenshot default");
	check(rejectedMenu.TryAssignHotkey(rejectedMenu.settings.ScreenshotKey, customShortcut) &&
			  rejectedMenu.settings.ScreenshotKey == customShortcut && !rejectedMenu.GetHotkeyBindingError(rejectedMenu.settings.ScreenshotKey),
		"valid reassignment must apply and clear stale feedback");
	(void)rejectedMenu.TryAssignHotkey(rejectedMenu.settings.ScreenshotKey, { InputCombo::Keyboard(VK_F12) });
	json restored = { { "ScreenshotKey", VK_SNAPSHOT } };
	rejectedMenu.LoadHotkeys(restored);
	check(rejectedMenu.settings.ScreenshotKey == defaultShortcut && !rejectedMenu.GetHotkeyBindingError(rejectedMenu.settings.ScreenshotKey),
		"loading saved settings must clear stale rejection feedback");
	for (const auto& [name, member] : bindingCases) {
		Menu menu;
		const auto controller = InputCombo::Secondary(VK_F12);
		json loaded = { { name, controller } };
		menu.LoadHotkeys(loaded);
		check(menu.settings.*member == std::vector{ controller } && !menu.HasReservedHotkeyBindings(),
			"packed controller bindings must not be reinterpreted as keyboard F12");
	}
	Menu migratedMenu;
	json editorLegacy = { { "WeatherEditorToggleKey", VK_F12 } };
	migratedMenu.LoadHotkeys(editorLegacy);
	check(migratedMenu.GetHotkeyBindingError(migratedMenu.settings.CSEditorToggleKey), "legacy editor aliases must be flagged for reassignment");
	for (const auto& invalid : { json("F12"), json::object() }) {
		json loaded = { { "ScreenshotKey", invalid } };
		rejectedMenu.LoadHotkeys(loaded);
		check(rejectedMenu.settings.ScreenshotKey == defaultShortcut, "invalid shortcut types must retain the prior binding");
	}
	for (unsigned modifiers = 0; modifiers < 8; ++modifiers) {
		shortcutKeyStates[VK_CONTROL] = (modifiers & 1) ? static_cast<SHORT>(0x8000) : 0;
		shortcutKeyStates[VK_SHIFT] = (modifiers & 2) ? static_cast<SHORT>(0x8000) : 0;
		shortcutKeyStates[VK_MENU] = (modifiers & 4) ? static_cast<SHORT>(0x8000) : 0;
		std::unordered_set<uint32_t> _comboFiredKeys;
		const uint32_t key = VK_F12;
		const auto dispatchHotkeyActions = [](bool) { return false; };
#include "menu_hotkey_keydown_under_test.h"
		shortcutKeyStates.fill(0);
		RenderDoc renderdoc{ true, true };
		if (_comboFiredKeys.erase(key) == 0)
			renderdoc.HandleCaptureHotkey(key);
		check(renderdoc.captures == (modifiers == 0 ? 1u : 0u), "releasing modifiers first must not turn an unbound chord into a RenderDoc capture");
	}
	for (const bool vr : { false, true }) {
		globals::game::isVR = vr;
		const auto capabilities = api.BuildCapabilities(feature);
		check(capabilities.at("sources").size() == (vr ? 2 : 1), "runtime capture sources changed");
		check(capabilities.at("formats") == json({ "png", "bmp" }), "ordinary image formats disappeared");
		check(api.CheckSequenceBuildSupport({ { "sequence", { { "frameCount", 2 } } } }).at("ok"), "ordinary sequences rejected");
		for (const auto burst : { json(nullptr), json::object(), json{ { "regions", json::array() } } }) {
			const auto admission = api.CheckSequenceBuildSupport({ { "sequence", { { "frameCount", 2 }, { "burst", burst } } } });
#ifdef DEVBENCH_BRIDGE_ENABLED
			check(capabilities.contains("burst") && capabilities.at("burst").at("deferredEncoding"), "DevBench lost burst capability");
			check(admission.at("ok"), "DevBench blocked burst before descriptor validation");
#else
			check(!capabilities.contains("burst"), "production advertised a diagnostic burst");
			check(!admission.at("ok").get<bool>() && admission.at("error").at("code") == "unsupported" &&
					  !admission.at("error").at("retryable").get<bool>() && admission.at("error").at("field") == "sequence.burst",
				"production did not explicitly reject diagnostic bursts");
#endif
		}
	}
	feature.frameCaptureEye = Eye::Right;
	json partial = { { "FrameCaptureUsePng", true } };
	feature.LoadSettings(partial);
	check(feature.frameCaptureEye == Eye::Right, "partial settings reset the canonical eye");
	for (bool separate : { false, true }) {
		json legacy = { { "Sequence", { { "Outputs", { { "SeparateEyes", separate } } } } } };
		feature.LoadSettings(legacy);
		check(feature.frameCaptureEye == (separate ? Eye::Both : Eye::Left), "nested legacy eye migration failed");
		json canonical = legacy;
		canonical["FrameCaptureEye"] = "Right";
		feature.LoadSettings(canonical);
		check(feature.frameCaptureEye == Eye::Right && !feature.sequenceDefaults.saveSeparateEyes, "canonical eye did not win on load");
		json flat = { { "SequenceSaveSeparateEyes", separate } };
		feature.LoadSettings(flat);
		check(feature.frameCaptureEye == (separate ? Eye::Both : Eye::Left), "flat legacy migration failed");
		api.ApplySettingsPatch(feature, { { "Sequence", { { "Eye", "right" }, { "Outputs", { { "SeparateEyes", separate } } } } } });
		check(feature.frameCaptureEye == Eye::Right && !feature.sequenceDefaults.saveSeparateEyes, "canonical eye did not win on patch");
	}
	for (const auto eye : { Eye::Left, Eye::Right, Eye::Both }) {
		feature.frameCaptureEye = eye;
		feature.frameCaptureUsePng = false;
		feature.screenshotEye = Eye::Right;
		feature.sdrUsePng = true;
		feature.copyToClipboard = true;
		const auto still = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true } });
		const auto sequence = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true } }, true);
		check(still["outputs"][0]["view"] == "right_eye" && still["outputs"][0]["encoding"]["format"] == "png", "still settings not used");
		check(sequence["outputs"].size() == (eye == Eye::Both ? 2 : 1), "sequence added unwanted outputs");
		check(sequence["outputs"][0]["view"] == (eye == Eye::Right ? "right_eye" : "left_eye"), "sequence eye not used");
		check(sequence["outputs"][0]["encoding"]["format"] == "bmp" && sequence["clipboard"] == "none", "sequence inherited still encoding/clipboard");
		const auto emptyOutputs = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true }, { "capture", { { "outputs", json::array() } } } }, true);
		check(emptyOutputs["outputs"] == sequence["outputs"], "empty outputs lost sequence eye or encoding settings");
		check(!sequence["destination"].contains("resolvedDirectory"), "sequence performed destination I/O during admission");
		check(sequence["source"]["fallback"] == "reject", "HMD capture allowed implicit desktop fallback");
	}
	feature.screenshotPath = "unavailable";
	try {
		(void)api.NormalizeCaptureDescriptor(feature, { { "useSettings", true } }, true);
	} catch (...) {
		check(false, "unavailable still folder rejected a valid sequence");
	}
	feature.screenshotPath = "Pictures";
	feature.vrCaptureSource = ScreenshotFeature::VRCaptureSource::FramedStereo;
	feature.frameCaptureEye = Eye::Both;
	feature.vrFramedDominantEye = vr::Eye_Right;
	const auto framed = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true } }, true);
	check(framed["outputs"].size() == 1 && framed["outputs"][0]["dominantEye"] == "right", "framed combined lost dominant eye");
	check(framed["outputs"][0]["width"] == 3840 && framed["outputs"][0]["height"] == 2160, "framed default is not 4K");
	json nativeSettings = { { "VRFramedNativeResolution", true } };
	feature.LoadSettings(nativeSettings);
	feature.LoadSettings(partial);
	check(feature.vrFramedNativeResolution, "partial load lost native framing");
	for (const auto eye : { Eye::Left, Eye::Right, Eye::Both }) {
		feature.frameCaptureEye = eye;
		const auto native = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true } }, true);
		check(native["outputs"][0]["resolution"] == "native" && !native["outputs"][0].contains("width"), "native dimensions resolved before acquisition");
		const auto emptyOutputs = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true }, { "capture", { { "outputs", json::array() } } } }, true);
		check(emptyOutputs["outputs"][0]["resolution"] == "native", "empty outputs lost native framing setting");
	}
	for (const auto resolution : { "4k", "native" }) {
		const json patch = { { "VR", { { "FramedResolution", resolution } } } };
		check(api.ValidateSettingsPatch(patch)["valid"], "valid framed settings rejected");
		api.ApplySettingsPatch(feature, patch);
		check(feature.vrFramedNativeResolution == (std::string_view(resolution) == "native"), "framed setting patch ignored");
	}
	for (const auto invalid : { json("8k"), json(42), json(nullptr) })
		check(!api.ValidateSettingsPatch({ { "VR", { { "FramedResolution", invalid } } } })["valid"].get<bool>(), "invalid framed setting accepted");
	auto explicitFrame = [&](const json& output) {
		return api.NormalizeCaptureDescriptor(feature, { { "capture", { { "source", { { "kind", "hmd_submission" } } }, { "outputs", json::array({ output }) } } } });
	};
	for (const auto view : { "framed_left", "framed_right", "framed_combined" }) {
		const auto current = explicitFrame({ { "view", view } });
		check(current["outputs"][0]["width"] == 3840 && current["outputs"][0]["height"] == 2160, "explicit frame default is not 4K");
		const auto legacy = explicitFrame({ { "view", view }, { "width", 2560 }, { "height", 1440 } });
		check(legacy["outputs"][0]["width"] == 2560 && legacy["outputs"][0]["height"] == 1440, "explicit legacy dimensions changed");
		const auto decimal4k = explicitFrame({ { "view", view }, { "resolution", "4k" }, { "width", 3840.0 }, { "height", 2160.0 } })["outputs"][0];
		check(decimal4k["width"].is_number_integer() && decimal4k["width"] == 3840 &&
				  decimal4k["height"].is_number_integer() && decimal4k["height"] == 2160,
			"integer-valued 4K dimensions were not normalized");
		const auto decimalLegacy = explicitFrame({ { "view", view }, { "width", 2560.0 }, { "height", 1440.0 } })["outputs"][0];
		check(decimalLegacy["width"].is_number_integer() && decimalLegacy["width"] == 2560 &&
				  decimalLegacy["height"].is_number_integer() && decimalLegacy["height"] == 1440,
			"integer-valued legacy dimensions were not normalized");
		for (const auto invalid : {
				 json{ { "view", view }, { "resolution", "native" }, { "width", 3840 } },
				 json{ { "view", view }, { "resolution", "4k" }, { "width", 2560 } },
				 json{ { "view", view }, { "resolution", "8k" } },
				 json{ { "view", view }, { "width", -1 } },
				 json{ { "view", view }, { "width", 4294971136ull } },
				 json{ { "view", view }, { "width", 3840.0 }, { "height", 1440.0 } },
				 json{ { "view", view }, { "width", 2560.0 }, { "height", 2160.0 } },
				 json{ { "view", view }, { "width", 3840.5 }, { "height", 2160.0 } },
				 json{ { "view", view }, { "width", 3840.0 }, { "height", "2160" } },
				 json{ { "view", "left_eye" }, { "resolution", "native" } } }) {
			bool rejected = false;
			try {
				(void)explicitFrame(invalid);
			} catch (const std::exception&) {
				rejected = true;
			}
			check(rejected, "invalid framed descriptor accepted");
		}
	}
	globals::game::isVR = false;
	const auto desktop = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true } }, true);
	check(desktop["source"]["kind"] == "desktop_mirror" && desktop["outputs"][0]["view"] == "source_native", "SE/AE generated HMD-only output");
	const auto desktopEmpty = api.NormalizeCaptureDescriptor(feature, { { "useSettings", true }, { "capture", { { "outputs", json::array() } } } });
	check(desktopEmpty["outputs"] == desktop["outputs"], "empty SE/AE outputs inherited HMD framing");
	globals::game::isVR = true;
	for (const auto patch : { json{ { "VR", { { "Eye", "bad" } } } }, json{ { "Sequence", { { "Eye", 9 } } } }, json{ { "Sequence", { { "Encoding", { { "Format", "jpeg" } } } } } } })
		check(!api.ValidateSettingsPatch(patch)["valid"].get<bool>(), "invalid eye/encoding accepted");
	json explicitRequest = { { "useSettings", false }, { "capture", { { "source", { { "kind", "hmd_submission" } } }, { "outputs", { { { "view", "left_eye" }, { "encoding", { { "format", "png" } } } } } } } } };
	const auto explicitResult = api.NormalizeCaptureDescriptor(feature, explicitRequest, true);
	check(explicitResult["outputs"].size() == 1 && explicitResult["outputs"][0]["view"] == "left_eye" && explicitResult["outputs"][0]["encoding"]["format"] == "png", "explicit descriptor changed");
	return failures ? 1 : 0;
}
