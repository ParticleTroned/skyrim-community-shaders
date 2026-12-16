#include <array>
#include <cstdint>
#include <stdexcept>
#include <vector>

namespace StartupMemoryWarning
{
	bool blocking = false;
	bool IsBlocking() { return blocking; }
}

enum class ControllerDevice
{
	Primary,
	Secondary,
	Both
};
struct ButtonCombo
{
	ControllerDevice device;
	unsigned key;
	auto GetDevice() const { return device; }
	auto GetKey() const { return key; }
};
namespace logger
{
	template <class... T>
	void debug(T&&...)
	{}
}
namespace Util
{
	double GetNowSecs() { return 0; }
}
struct Menu
{
	struct KeyEvent
	{
		unsigned device = 0, keyCode = 0, eventType = 0;
		bool pressed = false, down = false;
		bool IsPressed() const { return pressed; }
		bool IsDown() const { return down; }
	};
};
namespace RE
{
	namespace INPUT_EVENT_TYPE
	{
		constexpr unsigned kButton = 0, kThumbstick = 1;
	}
	struct TweenMenu
	{
		static constexpr const char* MENU_NAME = "TweenMenu";
	};
	struct BSOpenVRControllerDevice
	{
		struct Keys
		{
			static constexpr unsigned kGrip = 1, kGripAlt = 2, kTrigger = 3, kJoystickTrigger = 4,
									  kTouchpadClick = 5, kTouchpadAlt = 6, kXA = 7, kBY = 8;
		};
		static inline bool leftHanded = false;
		static bool IsLeftHandedMode() { return leftHanded; }
		static bool IsPrimaryController(unsigned device) { return device == 0; }
		static bool IsSecondaryController(unsigned device) { return device == 1; }
		static bool IsGripButton(unsigned) { return false; }
		static bool IsTriggerButton(unsigned) { return false; }
		static bool IsStickClick(unsigned) { return false; }
		static bool IsTouchpadClick(unsigned) { return false; }
		static bool IsAButton(unsigned) { return false; }
		static bool IsBButton(unsigned) { return false; }
	};
	struct ButtonState
	{
		bool isPressed = false;
		void OnEvent(bool pressed, double) { isPressed = pressed; }
	};
}
namespace globals
{
	struct Menu
	{
		bool IsEnabled = true, overlayVisible = false, editorOpen = false;
		unsigned opens = 0, closes = 0;
		bool IsMenuSessionOpen() { return IsEnabled || editorOpen; }
		void OpenMenu(bool)
		{
			IsEnabled = true;
			++opens;
		}
		void CloseMenu()
		{
			IsEnabled = editorOpen = false;
			++closes;
		}
	} menuInstance;
	auto* menu = &menuInstance;
	struct State
	{
		bool isMainMenuOpen = false;
	} stateInstance;
	auto* state = &stateInstance;
	namespace game
	{
		struct UI
		{
			bool tweenOpen = false;
			bool IsMenuOpen(const char*) { return tweenOpen; }
		} uiInstance;
		auto* ui = &uiInstance;
	}
	namespace features
	{
		struct Upscaling
		{
			unsigned toggles = 0;
			bool ToggleNeuralRendering()
			{
				++toggles;
				return true;
			}
		} upscaling;
	}
}
struct VR
{
	struct Settings
	{
		std::vector<ButtonCombo> VRNeuralRenderingToggleKeys, VRMenuOpenKeys, VRMenuCloseKeys, VROverlayOpenKeys, VROverlayCloseKeys;
		bool VRMenuControllerDiagnosticsTestMode = false;
	} settings;
	std::array<RE::ButtonState, 64> primaryControllerState{}, secondaryControllerState{};
	bool lastKnownLeftHandedMode = false;
	bool isCapturingCombo = false, neuralRenderingToggleHeld = false;
	std::array<bool, 4> menuBindingHeld{};
	bool canOpenFromWorld = true;
	bool CanOpenMenuFromWorld() const { return canOpenFromWorld; }
	bool UpdateOverlayMenuStateFromInput(bool);
	bool ocuPointerAvailable = false;
	unsigned pointerRefreshes = 0, wandResets = 0;
	void RefreshOCUPointerState() { ++pointerRefreshes; }
	void ResetWandPointingRuntimeState() { ++wandResets; }
	bool IsControllerComboPressed(const std::vector<ButtonCombo>&) const;
	void UpdateNeuralRenderingToggleFromInput(bool);
	void ProcessVREvents(std::vector<Menu::KeyEvent>&);
	void ProcessVRButtonEvent(const Menu::KeyEvent&) {}
	void UpdateControllerState(const Menu::KeyEvent&) {}
};
namespace
{
	std::array<bool, 2> gBlockRawTriggerUntilRelease{};
	bool gUsingOCUPointerInput = false;
	unsigned wandCancellations = 0, rawReleaseChecks = 0;
	void CancelWandMouseInput(VR&) { ++wandCancellations; }
	void ObserveRawTriggerReleases(const VR&) { ++rawReleaseChecks; }
}
#include "neural_controller_toggle_under_test.h"

int main()
{
	VR vr;
	auto& count = globals::features::upscaling.toggles;
	const auto require = [](bool value) { if (!value) throw std::runtime_error("NR controller toggle edge failed"); };
	vr.settings.VRNeuralRenderingToggleKeys = { { ControllerDevice::Both, 1 } };
	vr.primaryControllerState[1].isPressed = true;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	require(count == 0);
	vr.secondaryControllerState[1].isPressed = true;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	vr.UpdateNeuralRenderingToggleFromInput(true);
	require(count == 1);
	vr.primaryControllerState[1].isPressed = false;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	vr.isCapturingCombo = true;
	vr.primaryControllerState[1].isPressed = true;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	vr.isCapturingCombo = false;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	require(count == 1);
	vr.primaryControllerState[1].isPressed = false;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	vr.primaryControllerState[1].isPressed = true;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	require(count == 2);
	vr.isCapturingCombo = true;
	vr.primaryControllerState[1].isPressed = false;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	vr.isCapturingCombo = false;
	vr.primaryControllerState[1].isPressed = true;
	vr.UpdateNeuralRenderingToggleFromInput(true);
	require(count == 3);
	vr.settings.VRNeuralRenderingToggleKeys.clear();
	vr.UpdateNeuralRenderingToggleFromInput(true);
	require(count == 3);
	const auto events = [&](std::initializer_list<Menu::KeyEvent> input) {
		std::vector<Menu::KeyEvent> queue(input);
		vr.ProcessVREvents(queue);
	};
	vr.settings.VRNeuralRenderingToggleKeys = { { ControllerDevice::Primary, 1 } };
	events({ { 0, 1, 0, true, true }, { 0, 1, 0, false, false } });
	require(count == 4);
	events({ { 0, 1, 0, true, true }, { 0, 1, 0, true, false } });
	require(count == 5);
	// Menu state resets must not turn a held-button repeat into another toggle.
	vr.primaryControllerState = {};
	events({ { 0, 2, 0, true, true }, { 0, 1, 0, true, false } });
	require(count == 5);
	events({ { 0, 1, 0, false, false }, { 0, 1, 0, true, true } });
	require(count == 6);
	vr.settings.VRMenuControllerDiagnosticsTestMode = true;
	events({ { 0, 1, 0, false, false }, { 0, 1, 0, true, true } });
	vr.settings.VRMenuControllerDiagnosticsTestMode = false;
	events({ { 0, 1, 0, true, false } });
	require(count == 6);
	vr.isCapturingCombo = true;
	events({ { 0, 1, 0, false, false }, { 0, 1, 0, true, true } });
	vr.isCapturingCombo = false;
	events({ { 0, 1, 0, true, false } });
	require(count == 6);
	RE::BSOpenVRControllerDevice::leftHanded = true;
	events({ { 0, 1, 0, true, true } });
	require(count == 7);
	require(wandCancellations == 2 && vr.wandResets == 2);
	require(gBlockRawTriggerUntilRelease[0] && gBlockRawTriggerUntilRelease[1]);
	gBlockRawTriggerUntilRelease.fill(false);
	gUsingOCUPointerInput = true;
	const auto refreshes = vr.pointerRefreshes, releases = rawReleaseChecks;
	events({});
	require(count == 7 && vr.pointerRefreshes == refreshes + 1 && rawReleaseChecks == releases + 1);
	require(gBlockRawTriggerUntilRelease[0] && gBlockRawTriggerUntilRelease[1]);
	vr.ocuPointerAvailable = true;
	events({});
	require(count == 7 && vr.pointerRefreshes == refreshes + 2 && rawReleaseChecks == releases + 1);
	// Fast taps, shared open/close chords, and menu transitions are processed per edge.
	const auto grip = RE::BSOpenVRControllerDevice::Keys::kGrip;
	const auto xa = RE::BSOpenVRControllerDevice::Keys::kXA;
	const auto by = RE::BSOpenVRControllerDevice::Keys::kBY;
	auto& menu = globals::menuInstance;
	menu.IsEnabled = false;
	vr.settings.VRNeuralRenderingToggleKeys.clear();
	vr.settings.VRMenuOpenKeys = { { ControllerDevice::Primary, xa }, { ControllerDevice::Primary, by } };
	vr.settings.VRMenuCloseKeys = vr.settings.VRMenuOpenKeys;
	events({ { 0, xa, 0, true, true }, { 0, by, 0, true, true }, { 0, xa, 0, false, false }, { 0, by, 0, false, false } });
	require(menu.opens == 1 && menu.IsEnabled && menu.closes == 0);
	events({ { 0, xa, 0, true, true }, { 0, by, 0, true, true }, { 0, xa, 0, true, false }, { 0, by, 0, true, false } });
	require(menu.opens == 1 && !menu.IsEnabled && menu.closes == 1);
	events({ { 0, grip, 0, true, true }, { 0, xa, 0, true, false } });
	require(menu.opens == 1 && menu.closes == 1);
	events({ { 0, xa, 0, false, false }, { 0, by, 0, false, false } });
	vr.canOpenFromWorld = false;
	events({ { 0, xa, 0, true, true }, { 0, by, 0, true, true } });
	require(menu.opens == 1);
	globals::game::uiInstance.tweenOpen = true;
	events({ { 0, by, 0, false, false }, { 0, by, 0, true, true } });
	require(menu.opens == 2 && menu.IsEnabled);
	vr.isCapturingCombo = true;
	events({ { 0, by, 0, false, false }, { 0, by, 0, true, true } });
	vr.isCapturingCombo = false;
	events({ { 0, by, 0, true, false } });
	require(menu.closes == 1);
	events({ { 0, by, 0, false, false } });
	menu.IsEnabled = false;
	menu.editorOpen = true;
	events({ { 0, by, 0, true, true } });
	require(menu.closes == 2 && !menu.IsMenuSessionOpen());
	vr.canOpenFromWorld = true;
	vr.settings.VRNeuralRenderingToggleKeys = { { ControllerDevice::Primary, xa } };
	vr.settings.VRMenuOpenKeys = vr.settings.VRNeuralRenderingToggleKeys;
	vr.settings.VRMenuCloseKeys.clear();
	vr.settings.VROverlayOpenKeys = { { ControllerDevice::Primary, by } };
	events({ { 0, xa, 0, false, false }, { 0, by, 0, false, false } });
	const auto previousToggles = count, previousOpens = menu.opens;
	StartupMemoryWarning::blocking = true;
	events({ { 0, xa, 0, true, true }, { 0, by, 0, true, true } });
	require(count == previousToggles && menu.opens == previousOpens && !menu.overlayVisible);
	StartupMemoryWarning::blocking = false;
	events({ { 0, xa, 0, true, false }, { 0, by, 0, true, false } });
	require(count == previousToggles && menu.opens == previousOpens && !menu.overlayVisible);
	events({ { 0, xa, 0, false, false }, { 0, by, 0, false, false }, { 0, xa, 0, true, true }, { 0, by, 0, true, true } });
	require(count == previousToggles + 1 && menu.opens == previousOpens + 1 && menu.overlayVisible);
}
