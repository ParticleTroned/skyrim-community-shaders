#include "Features/Upscaling.h"
#include "Features/VR.h"
#include "Features/VR/WandMouseEventQueue.h"
#include "Features/VR/WandTriggerEdges.h"
#include "Menu.h"
#include "Menu/StartupMemoryWarning.h"
#include "RE/B/BSOpenVR.h"
#include "State.h"
#include "Utils/PerfUtils.h"
#include "Utils/VRUtils.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <unordered_map>

using AttachMode = VR::Settings::OverlayAttachMode;

namespace
{
	constexpr size_t kNumVRInputMappings = 6;
	constexpr size_t kNumVRTriggerMappings = 1;

	struct ScrollAccum
	{
		float x = 0.0f;
		float y = 0.0f;
		vr::TrackedDeviceIndex_t device = vr::k_unTrackedDeviceIndexInvalid;
	};

	enum class CursorOwner
	{
		Desktop,
		Wand
	};

	bool gPrevPrimaryVRInputStates[kNumVRInputMappings] = {};
	bool gPrevSecondaryVRInputStates[kNumVRInputMappings] = {};
	// Gameplay-held buttons are latched without becoming ImGui key owners.
	std::array<std::array<bool, kNumVRInputMappings>, 2> gMenuNavigationKeyOwners{};
	bool gVRMouseButtonDown[ImGuiMouseButton_COUNT] = {};
	bool gLastObservedMouseButtonDown[ImGuiMouseButton_COUNT] = {};
	std::array<ControllerDevice, ImGuiMouseButton_COUNT> gVRMouseButtonOwners = [] {
		std::array<ControllerDevice, ImGuiMouseButton_COUNT> owners{};
		owners.fill(ControllerDevice::Both);
		return owners;
	}();
	struct QueuedWandClickOwner
	{
		ControllerDevice controller = ControllerDevice::Both;
		int frame = -1;
	};
	std::array<QueuedWandClickOwner, ImGuiMouseButton_COUNT> gQueuedWandClickOwners{};
	struct WandMousePointer
	{
		ControllerDevice controller = ControllerDevice::Both;
		ImVec2 position{};
		VR::WandIntersectionState state{};
	};
	WandMouseEventQueue<WandMousePointer, ImGuiMouseButton_COUNT> gWandMouseEvents;
	std::array<WandMousePointer, ImGuiMouseButton_COUNT> gWandMousePressPointers{};
	bool gDispatchedWandMouseButtonDown[ImGuiMouseButton_COUNT] = {};
	std::array<ControllerDevice, ImGuiMouseButton_COUNT> gDispatchedWandMouseButtonOwners = [] {
		std::array<ControllerDevice, ImGuiMouseButton_COUNT> owners{};
		owners.fill(ControllerDevice::Both);
		return owners;
	}();
	WandMousePointer gLastPresentedWandPointer;
	std::unordered_map<size_t, ScrollAccum> gVRScrollAccums;

	CursorOwner gCursorOwner = CursorOwner::Desktop;
	ImVec2 gLastDesktopMousePos = ImVec2(0.0f, 0.0f);
	ImVec2 gLastControllerCursorPos = ImVec2(0.0f, 0.0f);
	ImVec2 gMouseNavigationCursorPos = ImVec2(0.0f, 0.0f);
	bool gHasLastDesktopMousePos = false;
	bool gHasLastControllerCursorPos = false;
	bool gHasMouseNavigationCursorPos = false;
	bool gHasLastMenuNavigationMode = false;
	bool gLastMenuNavigationUsesWand = false;
	bool gWandActivationPending = false;
	bool gWandClaimedCursorThisFrame = false;
	bool gWandInputCancelledThisFrame = false;
	bool gHasOCUPointerInputSource = false;
	bool gUsingOCUPointerInput = false;
	std::uint64_t gOCUPointerInputGeneration = 0;
	std::array<WandTriggerEdges, 2> gOCUTriggerEdges{};
	std::array<std::uint64_t, 2> gOCUInputHandGenerations{};
	std::array<bool, 2> gBlockRawTriggerUntilRelease{};
	constexpr float kDesktopCursorMotionThresholdSq = 2.0f * 2.0f;

	std::array<RE::ButtonMapping, kNumVRInputMappings> GetVRInputMappings(bool a_secondary)
	{
		return { {
			{ RE::BSOpenVRControllerDevice::Keys::kTrigger, ImGuiMouseButton_Left, false, ImGuiKey_None, false },
			{ RE::BSOpenVRControllerDevice::Keys::kGrip, ImGuiMouseButton_Right, false, ImGuiKey_None, false },
			{ RE::BSOpenVRControllerDevice::Keys::kTouchpadClick, ImGuiMouseButton_Middle, false, ImGuiKey_None, false },
			{ RE::BSOpenVRControllerDevice::Keys::kJoystickTrigger, ImGuiMouseButton_Middle, false, ImGuiKey_None, false },
			{ RE::BSOpenVRControllerDevice::Keys::kBY, -1, true, Util::Input::VirtualKeyToImGuiKey(VK_TAB), a_secondary },
			{ RE::BSOpenVRControllerDevice::Keys::kXA, -1, true, Util::Input::VirtualKeyToImGuiKey(VK_RETURN), false },
		} };
	}

	void UpdateMenuNavigationKey(bool a_secondary, size_t a_mappingIndex, bool a_pressed)
	{
		(a_secondary ? gPrevSecondaryVRInputStates : gPrevPrimaryVRInputStates)[a_mappingIndex] = a_pressed;
		auto& owner = gMenuNavigationKeyOwners[a_secondary ? 1 : 0][a_mappingIndex];
		// A gameplay latch owns no ImGui key, including a desktop keyboard's modifier.
		if (owner == a_pressed)
			return;
		owner = a_pressed;
		const auto mapping = GetVRInputMappings(a_secondary)[a_mappingIndex];
		const auto peerMappings = GetVRInputMappings(!a_secondary);
		const auto& peerOwners = gMenuNavigationKeyOwners[a_secondary ? 0 : 1];
		bool peerPressed = false;
		for (size_t index = 0; index < peerMappings.size(); ++index)
			peerPressed |= peerOwners[index] && peerMappings[index].isKeyEvent && peerMappings[index].key == mapping.key;
		auto& io = ImGui::GetIO();
		if (mapping.isShift)
			io.AddKeyEvent(ImGuiMod_Shift, a_pressed);
		io.AddKeyEvent(static_cast<ImGuiKey>(mapping.key), a_pressed || peerPressed);
	}

	void ResetMenuNavigationKeyState()
	{
		for (const bool secondary : { false, true }) {
			const auto& owners = gMenuNavigationKeyOwners[secondary ? 1 : 0];
			for (size_t index = 0; index < owners.size(); ++index)
				if (owners[index])
					UpdateMenuNavigationKey(secondary, index, false);
		}
		std::fill_n(gPrevPrimaryVRInputStates, kNumVRInputMappings, false);
		std::fill_n(gPrevSecondaryVRInputStates, kNumVRInputMappings, false);
	}

	void ObserveRawMenuNavigationReleases(VR& a_vr, bool a_secondary, const vr::VRControllerState_t& a_state)
	{
		const auto mappings = GetVRInputMappings(a_secondary);
		auto& controller = a_secondary ? a_vr.secondaryControllerState : a_vr.primaryControllerState;
		auto* previous = a_secondary ? gPrevSecondaryVRInputStates : gPrevPrimaryVRInputStates;
		bool released = false;
		for (size_t index = 0; index < mappings.size(); ++index) {
			const auto& mapping = mappings[index];
			if (!mapping.isKeyEvent ||
				(a_state.ulButtonPressed & vr::ButtonMaskFromId(static_cast<vr::EVRButtonId>(mapping.keyCode))) != 0)
				continue;
			auto& button = controller[mapping.keyCode];
			if (!button.isPressed && !previous[index])
				continue;
			// Other menu hooks can consume releases after CSX has forwarded the press.
			button.OnEvent(false, Util::GetNowSecs());
			released = true;
			if (previous[index])
				UpdateMenuNavigationKey(a_secondary, index, false);
		}
		if (released) {
			// Re-arm shortcut edges without activating a binding from a polled sample.
			a_vr.UpdateNeuralRenderingToggleFromInput(false);
			(void)a_vr.UpdateOverlayMenuStateFromInput(false);
		}
	}

	void ObserveRawTriggerReleases(VR& a_vr)
	{
		if (std::none_of(gBlockRawTriggerUntilRelease.begin(), gBlockRawTriggerUntilRelease.end(), [](bool blocked) { return blocked; }))
			return;
		auto* compositor = RE::BSOpenVR::GetIVRCompositor();
		if (!compositor)
			return;
		for (std::size_t slot = 0; slot < gBlockRawTriggerUntilRelease.size(); ++slot) {
			if (!gBlockRawTriggerUntilRelease[slot])
				continue;
			const auto controller = slot == 0 ? ControllerDevice::Primary : ControllerDevice::Secondary;
			const auto index = Util::GetControllerIndexForDevice(controller, a_vr.lastKnownLeftHandedMode);
			vr::TrackedDevicePose_t pose{};
			vr::VRControllerState_t state{};
			if (index >= vr::k_unMaxTrackedDeviceCount ||
				compositor->GetLastPoseForTrackedDeviceIndex(index, &pose, nullptr) != vr::VRCompositorError_None ||
				!pose.bPoseIsValid || !pose.bDeviceIsConnected || !Util::TryGetRuntimeControllerState(index, state) ||
				!std::isfinite(state.rAxis[1].x) || state.rAxis[1].x < 0.0f || state.rAxis[1].x >= 0.3f ||
				(state.ulButtonPressed & vr::ButtonMaskFromId(vr::k_EButton_SteamVR_Trigger)) != 0)
				continue;
			gBlockRawTriggerUntilRelease[slot] = false;
			(slot == 0 ? gPrevPrimaryVRInputStates : gPrevSecondaryVRInputStates)[0] = false;
			// A missing release event must not replay the cached press on another button's event.
			auto& controllerState = slot == 0 ? a_vr.primaryControllerState : a_vr.secondaryControllerState;
			controllerState[RE::BSOpenVRControllerDevice::Keys::kTrigger].OnEvent(false, Util::GetNowSecs());
		}
	}

	void ResetVRImGuiButtonState()
	{
		ResetMenuNavigationKeyState();
		auto& io = ImGui::GetIO();
		for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
			if (gDispatchedWandMouseButtonDown[button] || gVRMouseButtonDown[button])
				io.AddMouseButtonEvent(button, false);
		}
		std::fill_n(gDispatchedWandMouseButtonDown, ImGuiMouseButton_COUNT, false);
		gDispatchedWandMouseButtonOwners.fill(ControllerDevice::Both);
		gWandMouseEvents.Clear();
		gWandMousePressPointers = {};
		gLastPresentedWandPointer = {};
		std::fill_n(gVRMouseButtonDown, ImGuiMouseButton_COUNT, false);
		std::fill_n(gLastObservedMouseButtonDown, ImGuiMouseButton_COUNT, false);
		gVRMouseButtonOwners.fill(ControllerDevice::Both);
		gQueuedWandClickOwners.fill(QueuedWandClickOwner{});
	}

	void RecordQueuedWandClickOwner(int a_button, ControllerDevice a_controller)
	{
		if (a_button < 0 || a_button >= ImGuiMouseButton_COUNT)
			return;

		auto& click = gQueuedWandClickOwners[a_button];
		const int targetFrame = ImGui::GetFrameCount() + 1;
		if (click.frame != targetFrame) {
			click.controller = a_controller;
			click.frame = targetFrame;
		} else if (click.controller != a_controller) {
			click.controller = ControllerDevice::Both;
		}
	}

	bool IsThumbstickActive(const RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone)
	{
		return std::abs(controllerState.thumbsticks[thumbstickIndex].x) > deadzone ||
		       std::abs(controllerState.thumbsticks[thumbstickIndex].y) > deadzone;
	}

	bool HasUsableCursorPos(const ImVec2& pos)
	{
		return std::isfinite(pos.x) &&
		       std::isfinite(pos.y) &&
		       pos.x > -100000.0f &&
		       pos.y > -100000.0f;
	}

	ImVec2 ClampCursorToDisplay(const ImVec2& pos, const ImVec2& displaySize)
	{
		return ImVec2(
			std::clamp(pos.x, 0.0f, std::max(displaySize.x, 0.0f)),
			std::clamp(pos.y, 0.0f, std::max(displaySize.y, 0.0f)));
	}

	size_t GetThumbstickIndexForController(const RE::VRControllerState* controllerState, const RE::VRControllerState& primaryControllerState)
	{
		return controllerState == &primaryControllerState ?
		           static_cast<size_t>(RE::ControllerRole::Primary) :
		           static_cast<size_t>(RE::ControllerRole::Secondary);
	}

	void RefreshMenuThumbstickInput(VR& a_vr)
	{
		std::array<vr::TrackedDevicePose_t, vr::k_unMaxTrackedDeviceCount> poses{};
		const bool havePoses = Util::GetDeviceToAbsoluteTrackingPoseCompatible(
			vr::TrackingUniverseStanding, 0, poses.data(), static_cast<uint32_t>(poses.size()));
		const bool leftHanded = RE::BSOpenVRControllerDevice::IsLeftHandedMode();
		for (const auto hand : { ControllerDevice::Primary, ControllerDevice::Secondary }) {
			auto& controller = hand == ControllerDevice::Primary ? a_vr.primaryControllerState : a_vr.secondaryControllerState;
			const auto slot = GetThumbstickIndexForController(&controller, a_vr.primaryControllerState);
			controller.thumbsticks[slot] = {};
			const auto index = havePoses ? Util::GetControllerIndexForDevice(hand, leftHanded) : vr::k_unTrackedDeviceIndexInvalid;
			vr::VRControllerState_t state{};
			if (index < poses.size() && poses[index].bPoseIsValid && poses[index].bDeviceIsConnected &&
				Util::TryGetRuntimeControllerState(index, state)) {
				ObserveRawMenuNavigationReleases(a_vr, hand == ControllerDevice::Secondary, state);
				// Skyrim's thumbstick/trackpad is OpenVR axis 0; queued events may omit its neutral state.
				const auto& axis = state.rAxis[0];
				if (std::isfinite(axis.x) && std::isfinite(axis.y) && std::abs(axis.x) <= 1.0f && std::abs(axis.y) <= 1.0f)
					controller.thumbsticks[slot] = { axis.x, axis.y };
			}
			auto& accum = gVRScrollAccums[slot];
			// A handedness change or reconnect must not inherit another device's partial step.
			if (accum.device != index)
				accum = {};
			accum.device = index;
			const auto& axis = controller.thumbsticks[slot];
			if (std::abs(axis.x) <= a_vr.settings.mouseDeadzone || axis.x * accum.x < 0.0f)
				accum.x = 0.0f;
			if (std::abs(axis.y) <= a_vr.settings.mouseDeadzone || axis.y * accum.y < 0.0f)
				accum.y = 0.0f;
		}
	}

	bool ApplyThumbstickCursorDelta(RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone, float mouseSpeed, ImVec2& mousePos, const ImVec2& displaySize)
	{
		float thumbstickX = controllerState.thumbsticks[thumbstickIndex].x;
		float thumbstickY = controllerState.thumbsticks[thumbstickIndex].y;
		if (std::abs(thumbstickX) <= deadzone && std::abs(thumbstickY) <= deadzone)
			return false;

		mousePos.x += thumbstickX * mouseSpeed;
		mousePos.y -= thumbstickY * mouseSpeed;
		mousePos.x = std::clamp(mousePos.x, 0.0f, displaySize.x);
		mousePos.y = std::clamp(mousePos.y, 0.0f, displaySize.y);
		return true;
	}

	void ApplyThumbstickCursor(RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone, float mouseSpeed, ImGuiIO& io)
	{
		ImVec2 mousePos = HasUsableCursorPos(io.MousePos) ?
		                      io.MousePos :
		                      ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
		if (!ApplyThumbstickCursorDelta(controllerState, thumbstickIndex, deadzone, mouseSpeed, mousePos, io.DisplaySize))
			return;

		io.MousePos = mousePos;
		io.AddMousePosEvent(mousePos.x, mousePos.y);
		io.MouseDrawCursor = true;
		io.WantSetMousePos = true;
	}

	void ResetCursorOwnershipState()
	{
		gCursorOwner = CursorOwner::Desktop;
		gLastDesktopMousePos = ImVec2(0.0f, 0.0f);
		gLastControllerCursorPos = ImVec2(0.0f, 0.0f);
		gMouseNavigationCursorPos = ImVec2(0.0f, 0.0f);
		gHasLastDesktopMousePos = false;
		gHasLastControllerCursorPos = false;
		gHasMouseNavigationCursorPos = false;
		gWandClaimedCursorThisFrame = false;
	}

	void CancelWandMouseInput(VR& a_vr)
	{
		gWandInputCancelledThisFrame = gWandInputCancelledThisFrame || gCursorOwner == CursorOwner::Wand ||
		                               std::any_of(std::begin(gVRMouseButtonDown), std::end(gVRMouseButtonDown), [](bool down) { return down; }) ||
		                               std::any_of(std::begin(gDispatchedWandMouseButtonDown), std::end(gDispatchedWandMouseButtonDown), [](bool down) { return down; });
		// Cancel away from every widget so a lost lease cannot activate the old hover target.
		ImGui::GetIO().AddMousePosEvent(-FLT_MAX, -FLT_MAX);
		ResetVRImGuiButtonState();
		ResetCursorOwnershipState();
		a_vr.capturedWandController = ControllerDevice::Both;
		gOCUTriggerEdges = {};
	}

	auto PopCurrentWandMouseEvent(VR& a_vr, int a_frame)
	{
		auto event = gWandMouseEvents.PopForFrame(a_frame);
		if (!event)
			return event;
		const auto controller = event->pointer.controller;
		if (controller == ControllerDevice::Primary || controller == ControllerDevice::Secondary) {
			const auto& hand = a_vr.wandHandStates[controller == ControllerDevice::Primary ? 0u : 1u];
			if (hand.poseValid && hand.controllerIndex == event->pointer.state.controllerIndex)
				return event;
		}
		// Queued edges belong to the physical device that supplied the press.
		CancelWandMouseInput(a_vr);
		gBlockRawTriggerUntilRelease.fill(true);
		return decltype(event){};
	}

	bool UpdateMenuNavigationPathState(bool a_useWandNavigation)
	{
		const bool changed = !gHasLastMenuNavigationMode || gLastMenuNavigationUsesWand != a_useWandNavigation;
		if (changed) {
			gVRScrollAccums.clear();
			CancelWandMouseInput(globals::features::vr);
			gBlockRawTriggerUntilRelease.fill(true);
			gWandActivationPending = a_useWandNavigation && globals::features::vr.GetEffectiveMenuAttachMode() != AttachMode::None;
			if (gWandActivationPending)
				gCursorOwner = CursorOwner::Wand;
		}

		gHasLastMenuNavigationMode = true;
		gLastMenuNavigationUsesWand = a_useWandNavigation;
		return changed;
	}
}

bool VR::IsControllerComboPressed(const std::vector<ButtonCombo>& combos) const
{
	if (combos.empty())
		return false;

	for (size_t i = 0; i < combos.size(); ++i) {
		const auto& combo = combos[i];
		bool buttonPressed = false;

		switch (combo.GetDevice()) {
		case ControllerDevice::Both:
			buttonPressed = primaryControllerState[combo.GetKey()].isPressed &&
			                secondaryControllerState[combo.GetKey()].isPressed;
			break;
		case ControllerDevice::Primary:
			buttonPressed = primaryControllerState[combo.GetKey()].isPressed;
			break;
		case ControllerDevice::Secondary:
			buttonPressed = secondaryControllerState[combo.GetKey()].isPressed;
			break;
		}

		if (!buttonPressed) {
			return false;
		}
	}

	return true;
}

void VR::UpdateNeuralRenderingToggleFromInput(bool a_allowActivation)
{
	const bool pressed = IsControllerComboPressed(settings.VRNeuralRenderingToggleKeys);
	if (pressed && !neuralRenderingToggleHeld && a_allowActivation && globals::menu &&
		!isCapturingCombo && !settings.VRMenuControllerDiagnosticsTestMode)
		(void)globals::features::upscaling.ToggleNeuralRendering();
	neuralRenderingToggleHeld = pressed;
}

bool VR::UpdateOverlayMenuStateFromInput(bool a_allowActivation)
{
	const std::array<bool, 4> pressed{
		IsControllerComboPressed(settings.VRMenuOpenKeys),
		IsControllerComboPressed(settings.VRMenuCloseKeys),
		IsControllerComboPressed(settings.VROverlayOpenKeys),
		IsControllerComboPressed(settings.VROverlayCloseKeys)
	};
	const auto previous = menuBindingHeld;
	menuBindingHeld = pressed;
	if (!globals::menu || isCapturingCombo || settings.VRMenuControllerDiagnosticsTestMode || !a_allowActivation)
		return false;

	const auto newlyPressed = [&](size_t index) { return pressed[index] && !previous[index]; };
	const bool menuSessionOpen = globals::menu->IsMenuSessionOpen();
	const bool canOpen = CanOpenMenuFromWorld() || (globals::state && globals::state->isMainMenuOpen) ||
	                     (globals::game::ui && globals::game::ui->IsMenuOpen(RE::TweenMenu::MENU_NAME));
	// Shared open/close bindings fire once, even if several device events share a frame.
	if (newlyPressed(0) && !menuSessionOpen && canOpen) {
		globals::menu->OpenMenu(true);
		return true;
	}
	if (newlyPressed(1) && menuSessionOpen) {
		globals::menu->CloseMenu();
		return true;
	}
	if (newlyPressed(2) && !globals::menu->overlayVisible) {
		globals::menu->overlayVisible = true;
		return true;
	}
	if (newlyPressed(3) && globals::menu->overlayVisible) {
		globals::menu->overlayVisible = false;
		return true;
	}
	return false;
}

void VR::ProcessVREvents(std::vector<Menu::KeyEvent>& vrEvents)
{
	bool currentLeftHandedMode = RE::BSOpenVRControllerDevice::IsLeftHandedMode();
	static bool firstCall = true;
	if (firstCall || currentLeftHandedMode != lastKnownLeftHandedMode) {
		if (!firstCall) {
			logger::debug("VR handedness changed: {} -> {}", lastKnownLeftHandedMode ? "Left" : "Right", currentLeftHandedMode ? "Left" : "Right");
		}
		firstCall = false;
		lastKnownLeftHandedMode = currentLeftHandedMode;
		CancelWandMouseInput(*this);
		ResetWandPointingRuntimeState();
		gBlockRawTriggerUntilRelease.fill(true);
		neuralRenderingToggleHeld = false;
		menuBindingHeld = {};
		primaryControllerState = {};
		secondaryControllerState = {};
	}

	RefreshOCUPointerState();
	if (gUsingOCUPointerInput && !ocuPointerAvailable)
		gBlockRawTriggerUntilRelease.fill(true);
	if (!ocuPointerAvailable)
		ObserveRawTriggerReleases(*this);
	double nowSecs = Util::GetNowSecs();
	for (auto& event : vrEvents) {
		bool isPrimary = RE::BSOpenVRControllerDevice::IsPrimaryController(event.device);
		bool isSecondary = RE::BSOpenVRControllerDevice::IsSecondaryController(event.device);
		struct VRButtonDescriptor
		{
			const char* name;
			bool (*isButton)(std::uint32_t);
			std::uint32_t keyCode;
		};
		static const VRButtonDescriptor kVRButtons[] = {
			{ "Grip", RE::BSOpenVRControllerDevice::IsGripButton, RE::BSOpenVRControllerDevice::Keys::kGrip },
			{ "GripAlt", RE::BSOpenVRControllerDevice::IsGripButton, RE::BSOpenVRControllerDevice::Keys::kGripAlt },
			{ "Trigger", RE::BSOpenVRControllerDevice::IsTriggerButton, RE::BSOpenVRControllerDevice::Keys::kTrigger },
			{ "Stick Click", RE::BSOpenVRControllerDevice::IsStickClick, RE::BSOpenVRControllerDevice::Keys::kJoystickTrigger },
			{ "Touchpad Click", RE::BSOpenVRControllerDevice::IsTouchpadClick, RE::BSOpenVRControllerDevice::Keys::kTouchpadClick },
			{ "Touchpad Alt", RE::BSOpenVRControllerDevice::IsTouchpadClick, RE::BSOpenVRControllerDevice::Keys::kTouchpadAlt },
			{ "A/X", RE::BSOpenVRControllerDevice::IsAButton, RE::BSOpenVRControllerDevice::Keys::kXA },
			{ "B/Y", RE::BSOpenVRControllerDevice::IsBButton, RE::BSOpenVRControllerDevice::Keys::kBY },
		};
		if (event.eventType == RE::INPUT_EVENT_TYPE::kButton) {
			for (const auto& desc : kVRButtons) {
				if (event.keyCode == desc.keyCode) {
					RE::ButtonState* state = isPrimary ? &primaryControllerState[desc.keyCode] : isSecondary ? &secondaryControllerState[desc.keyCode] :
					                                                                                           nullptr;
					if (state) {
						state->OnEvent(event.IsPressed(), nowSecs);
					}
					break;
				}
			}
		}
		// Consume every edge before a later event in this queue can release it.
		const bool allowActivation = event.eventType == RE::INPUT_EVENT_TYPE::kButton && event.IsDown();
		const bool allowShortcuts = allowActivation && !StartupMemoryWarning::IsBlocking();
		UpdateNeuralRenderingToggleFromInput(allowShortcuts);
		if (UpdateOverlayMenuStateFromInput(allowShortcuts))
			continue;
		switch (event.eventType) {
		case RE::INPUT_EVENT_TYPE::kButton:
			ProcessVRButtonEvent(event);
			break;
		case RE::INPUT_EVENT_TYPE::kThumbstick:
			UpdateControllerState(event);
			break;
		default:
			break;
		}
	}
}

void VR::ProcessVRButtonEvent(const Menu::KeyEvent& event)
{
	if (this->isCapturingCombo) {
		return;
	}

	bool isPrimary = RE::BSOpenVRControllerDevice::IsPrimaryController(event.device);
	bool isSecondary = RE::BSOpenVRControllerDevice::IsSecondaryController(event.device);
	const ControllerDevice eventController = isPrimary ? ControllerDevice::Primary : ControllerDevice::Secondary;

	if (globals::menu && globals::menu->IsMenuSessionOpen() && (isPrimary || isSecondary)) {
		ImGuiIO& io = ImGui::GetIO();
		bool& testMode = settings.VRMenuControllerDiagnosticsTestMode;
		const auto mappings = GetVRInputMappings(isSecondary);

		bool* prevStates = isPrimary ? gPrevPrimaryVRInputStates : gPrevSecondaryVRInputStates;

		RE::InputDeviceState& controllerState = isPrimary ? primaryControllerState : secondaryControllerState;

		size_t limit = testMode ? kNumVRTriggerMappings : kNumVRInputMappings;

		for (size_t i = 0; i < limit; ++i) {
			// OCU masks its owned trigger from game input; its shared snapshot owns these edges.
			if (i == 0 && ocuPointerAvailable && !testMode && CanUseWandPointing())
				continue;
			RE::ButtonState* state = &controllerState[mappings[i].keyCode];
			bool curr = state ? state->isPressed : false;
			if (i == 0 && gBlockRawTriggerUntilRelease[isPrimary ? 0 : 1]) {
				prevStates[i] = curr;
				continue;
			}
			if (curr != prevStates[i]) {
				if (mappings[i].isKeyEvent) {
					UpdateMenuNavigationKey(isSecondary, i, curr);
				} else if (mappings[i].logicalButton >= 0 && mappings[i].logicalButton < ImGuiMouseButton_COUNT) {
					const int logicalButton = mappings[i].logicalButton;
					const bool useWandPointing = !testMode && CanUseWandPointing();
					if (useWandPointing)
						QueueWandMouseButton(eventController, logicalButton, curr);
					else {
						gVRMouseButtonDown[logicalButton] = curr;
						io.AddMouseButtonEvent(logicalButton, curr);
					}
				}
				prevStates[i] = curr;
			}
		}
	}

	VRControllerEventLog logEntry;
	logEntry.device = static_cast<int>(event.device);
	logEntry.keyCode = event.keyCode;
	logEntry.value = static_cast<int>(event.value);
	logEntry.pressed = event.IsPressed();
	logEntry.heldTime = 0.0;
	logEntry.heldSource = "button";
	logEntry.thumbstickX = 0.0f;
	logEntry.thumbstickY = 0.0f;
	logEntry.controllerRole = isPrimary ? "Primary" : isSecondary ? "Secondary" :
	                                                                "Unknown";
	vrControllerEventLog.push_back(logEntry);
	if (vrControllerEventLog.size() > 32) {
		vrControllerEventLog.erase(vrControllerEventLog.begin());
	}
}

void VR::QueueWandMouseButton(ControllerDevice a_controller, int a_button, bool a_down)
{
	if (a_button < 0 || a_button >= ImGuiMouseButton_COUNT ||
		(a_controller != ControllerDevice::Primary && a_controller != ControllerDevice::Secondary))
		return;
	auto& io = ImGui::GetIO();
	const auto matchesCurrentTarget = [&](const WandMousePointer& pointer) {
		return pointer.controller == a_controller && pointer.state.isIntersecting &&
		       pointer.state.controllerIndex == wandState.controllerIndex &&
		       pointer.state.overlayType == wandState.overlayType && HasUsableCursorPos(pointer.position);
	};
	if (a_down) {
		if (gVRMouseButtonDown[a_button])
			return;
		UpdateCursorFromWandPointing(true, a_controller);
		if (!IsWandControllerIntersecting(a_controller) || !io.WantSetMousePos ||
			!HasUsableCursorPos(io.MousePos) || !TryCaptureWandController(a_controller))
			return;
		gVRMouseButtonOwners[a_button] = a_controller;
		gWandMousePressPointers[a_button] = { a_controller, io.MousePos, wandState };
		if (!ocuPointerAvailable && gCursorOwner == CursorOwner::Wand && matchesCurrentTarget(gLastPresentedWandPointer))
			gWandMousePressPointers[a_button] = gLastPresentedWandPointer;
		TriggerWandHaptic(a_controller, 8.0f);
	} else if (gVRMouseButtonOwners[a_button] != a_controller) {
		return;
	}

	gVRMouseButtonDown[a_button] = a_down;
	auto pointer = gWandMousePressPointers[a_button];
	if (!a_down) {
		UpdateCursorFromWandPointing(false);
		const bool pendingPress = gWandMouseEvents.HasPendingPress(a_button);
		if (!IsWandControllerIntersecting(a_controller) || !matchesCurrentTarget(pointer) ||
			(!pendingPress && !matchesCurrentTarget(gLastPresentedWandPointer))) {
			pointer.position = ImVec2(-FLT_MAX, -FLT_MAX);
			pointer.state.isIntersecting = false;
			pointer.state.isActivelyDrivingCursor = false;
		} else if (!pendingPress) {
			pointer = gLastPresentedWandPointer;
		}
	}
	if (!gWandMouseEvents.Push({ a_button, a_down, pointer })) {
		CancelWandMouseInput(*this);
		gBlockRawTriggerUntilRelease.fill(true);
		return;
	}
	if (!a_down) {
		gVRMouseButtonOwners[a_button] = ControllerDevice::Both;
		if (std::none_of(std::begin(gVRMouseButtonDown), std::end(gVRMouseButtonDown), [](bool down) { return down; }))
			ReleaseWandControllerCapture(a_controller);
	}
}

void VR::ProcessOCUPointerInput()
{
	RefreshOCUPointerState();
	const bool sourceChanged = gHasOCUPointerInputSource &&
	                           (gUsingOCUPointerInput != ocuPointerAvailable || gOCUPointerInputGeneration != ocuPointerGeneration);
	gHasOCUPointerInputSource = true;
	gUsingOCUPointerInput = ocuPointerAvailable;
	gOCUPointerInputGeneration = ocuPointerGeneration;

	if (sourceChanged) {
		CancelWandMouseInput(*this);
		if (!ocuPointerAvailable)
			gBlockRawTriggerUntilRelease.fill(true);
	}
	auto& io = ImGui::GetIO();
	const ImVec2 desktopPosition = io.MousePos;
	const bool desktopWantPosition = io.WantSetMousePos;
	UpdateCursorFromWandPointing(false);
	if (!ocuPointerAvailable) {
		const auto hasTracking = [&](ControllerDevice controller) {
			return controller == ControllerDevice::Both ||
			       wandHandStates[controller == ControllerDevice::Primary ? 0 : 1].poseValid;
		};
		bool trackingLost = !hasTracking(capturedWandController);
		for (int button = 0; button < ImGuiMouseButton_COUNT; ++button)
			trackingLost = trackingLost || (gDispatchedWandMouseButtonDown[button] && !hasTracking(gDispatchedWandMouseButtonOwners[button])) ||
			               gWandMouseEvents.HasPendingPress(button, [&](const WandMousePointer& pointer) {
							   return !hasTracking(pointer.controller);
						   });
		if (trackingLost) {
			CancelWandMouseInput(*this);
			gBlockRawTriggerUntilRelease.fill(true);
		}
		io.MousePos = desktopPosition;
		io.WantSetMousePos = desktopWantPosition;
		return;
	}
	if (gOCUPointerInputGeneration != ocuPointerGeneration) {
		CancelWandMouseInput(*this);
		gOCUPointerInputGeneration = ocuPointerGeneration;
	}
	const auto capturedSlot = capturedWandController == ControllerDevice::Primary ? 0u : 1u;
	if (!ocuPointerValid || (capturedWandController != ControllerDevice::Both &&
								!wandHandStates[capturedSlot].ocuOwnsInput)) {
		CancelWandMouseInput(*this);
	} else {
		const std::array<std::size_t, 2> order = capturedWandController == ControllerDevice::Secondary ?
		                                             std::array<std::size_t, 2>{ 1, 0 } :
		                                             std::array<std::size_t, 2>{ 0, 1 };
		for (const auto slot : order) {
			const auto controller = slot == 0 ? ControllerDevice::Primary : ControllerDevice::Secondary;
			const auto& hand = wandHandStates[slot];
			const auto edges = gOCUTriggerEdges[slot].Update(hand.ocuTriggerSequence,
				hand.ocuTriggerDown, hand.ocuTriggerEligible, hand.ocuOwnershipGeneration);
			gOCUInputHandGenerations[slot] = hand.ocuOwnershipGeneration;
			if (edges.cancel) {
				bool hasOwnedInput = capturedWandController == controller;
				for (int button = 0; button < ImGuiMouseButton_COUNT; ++button)
					hasOwnedInput = hasOwnedInput || gVRMouseButtonOwners[button] == controller ||
					                (gDispatchedWandMouseButtonDown[button] && gDispatchedWandMouseButtonOwners[button] == controller) ||
					                gWandMouseEvents.HasPendingPress(button, [&](const WandMousePointer& pointer) {
										return pointer.controller == controller;
									});
				if (hasOwnedInput) {
					CancelWandMouseInput(*this);
					break;
				}
			}
			for (std::size_t edge = 0; edge < edges.count; ++edge)
				QueueWandMouseButton(controller, ImGuiMouseButton_Left, edges.states[edge]);
		}
	}
	io.MousePos = desktopPosition;
	io.WantSetMousePos = desktopWantPosition;
}

ControllerDevice VR::GetImGuiLeftClickWandController() const
{
	const auto& click = gQueuedWandClickOwners[ImGuiMouseButton_Left];
	if (!ImGui::IsMouseClicked(ImGuiMouseButton_Left) || click.frame != ImGui::GetFrameCount())
		return ControllerDevice::Both;
	return click.controller;
}

void VR::DiscardQueuedImGuiClickOwners()
{
	gQueuedWandClickOwners.fill(QueuedWandClickOwner{});
}

void VR::UpdateControllerState(const Menu::KeyEvent& event)
{
	bool isPrimary = RE::BSOpenVRControllerDevice::IsPrimaryController(event.device);
	bool isSecondary = RE::BSOpenVRControllerDevice::IsSecondaryController(event.device);

	if (isPrimary) {
		primaryControllerState.thumbsticks[static_cast<size_t>(RE::ControllerRole::Primary)].x = event.thumbstickX;
		primaryControllerState.thumbsticks[static_cast<size_t>(RE::ControllerRole::Primary)].y = event.thumbstickY;
	} else if (isSecondary) {
		secondaryControllerState.thumbsticks[static_cast<size_t>(RE::ControllerRole::Secondary)].x = event.thumbstickX;
		secondaryControllerState.thumbsticks[static_cast<size_t>(RE::ControllerRole::Secondary)].y = event.thumbstickY;
	}

	VRControllerEventLog logEntry;
	logEntry.device = static_cast<int>(event.device);
	logEntry.keyCode = event.keyCode;
	logEntry.value = static_cast<int>(event.value);
	logEntry.pressed = event.IsPressed();
	logEntry.heldTime = 0.0;
	logEntry.heldSource = "thumbstick";
	logEntry.thumbstickX = event.thumbstickX;
	logEntry.thumbstickY = event.thumbstickY;
	logEntry.controllerRole = isPrimary ? "Primary" : "Secondary";
	vrControllerEventLog.push_back(logEntry);
	if (vrControllerEventLog.size() > 32) {
		vrControllerEventLog.erase(vrControllerEventLog.begin());
	}
}

void VR::ProcessThumbstickScroll(RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone, ImGuiIO& io)
{
	bool usingScrollStickY = (std::abs(controllerState.thumbsticks[thumbstickIndex].y) > deadzone);

	if (usingScrollStickY) {
		ScrollAccum& accum = gVRScrollAccums[thumbstickIndex];
		accum.x = 0.0f;
		accum.y += controllerState.thumbsticks[thumbstickIndex].y * 0.1f;
		float scrollEventY = 0.0f;

		if (std::abs(accum.y) > 0.3f) {
			scrollEventY = accum.y > 0 ? 1.0f : -1.0f;
			accum.y = 0.0f;
		}

		if (scrollEventY != 0.0f) {
			io.AddMouseWheelEvent(0.0f, scrollEventY);
		}
	} else {
		gVRScrollAccums[thumbstickIndex] = {};
	}
}

void VR::ProcessThumbstickScrollMouseNavigation(RE::VRControllerState& controllerState, size_t thumbstickIndex, float deadzone, ImGuiIO& io)
{
	bool usingScrollStickX = (std::abs(controllerState.thumbsticks[thumbstickIndex].x) > deadzone);
	bool usingScrollStickY = (std::abs(controllerState.thumbsticks[thumbstickIndex].y) > deadzone);

	if (usingScrollStickX || usingScrollStickY) {
		ScrollAccum& accum = gVRScrollAccums[thumbstickIndex];

		if (usingScrollStickX) {
			accum.x += controllerState.thumbsticks[thumbstickIndex].x * 0.1f;
		} else {
			accum.x = 0.0f;
		}

		if (usingScrollStickY) {
			accum.y += controllerState.thumbsticks[thumbstickIndex].y * 0.1f;
		} else {
			accum.y = 0.0f;
		}

		float scrollEventX = 0.0f;
		float scrollEventY = 0.0f;

		if (std::abs(accum.x) > 0.3f) {
			scrollEventX = accum.x > 0 ? 1.0f : -1.0f;
			accum.x = 0.0f;
		}
		if (std::abs(accum.y) > 0.3f) {
			scrollEventY = accum.y > 0 ? 1.0f : -1.0f;
			accum.y = 0.0f;
		}

		if (scrollEventX != 0.0f || scrollEventY != 0.0f) {
			io.AddMouseWheelEvent(-scrollEventX, scrollEventY);
		}
	} else {
		gVRScrollAccums[thumbstickIndex] = {};
	}
}

void VR::ResetComboRecordingState()
{
	isCapturingCombo = false;
	currentComboType = ComboType::None;
	currentComboName = nullptr;
	recordedCombo.clear();
	comboStartTime = 0.0;
	recordingButtonControllers.clear();
}

void VR::ReleaseMenuImGuiInputState()
{
	ReleaseOCUPointerState();
	gWandActivationPending = false;
	gHasOCUPointerInputSource = false;
	gUsingOCUPointerInput = false;
	CancelWandMouseInput(*this);
	gBlockRawTriggerUntilRelease.fill(true);
	gVRScrollAccums.clear();
	// Gameplay stick samples must not keep driving a newly opened menu.
	primaryControllerState.thumbsticks = {};
	secondaryControllerState.thumbsticks = {};
	gHasLastMenuNavigationMode = false;
	gLastMenuNavigationUsesWand = false;

	ImGuiIO& io = ImGui::GetIO();
	io.ClearInputKeys();
	for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
		io.AddMouseButtonEvent(button, false);
	}
	io.MouseDrawCursor = false;
	io.WantSetMousePos = false;
	customVRCursorVisible = false;
	customVRCursorPos = ImVec2(-FLT_MAX, -FLT_MAX);
	ResetCursorOwnershipState();
	// Held gameplay buttons must be released before they can become UI presses.
	for (const bool secondary : { false, true }) {
		const auto mappings = GetVRInputMappings(secondary);
		auto* previous = secondary ? gPrevSecondaryVRInputStates : gPrevPrimaryVRInputStates;
		const auto& physical = secondary ? secondaryControllerState : primaryControllerState;
		for (size_t index = 0; index < mappings.size(); ++index)
			previous[index] = physical[mappings[index].keyCode].isPressed;
	}
}

void VR::ResetMenuInputRuntimeState()
{
	ResetComboRecordingState();

	settings.VRMenuControllerDiagnosticsTestMode = false;
	overlayDragState = {};
	ResetWandPointingRuntimeState();
	// Physical chord state survives UI resets; only device events release held buttons.
	ReleaseMenuImGuiInputState();
}

void VR::ProcessControllerInputForWandPointingPath(bool testMode, float mouseDeadzone, ImGuiIO& io)
{
	const auto attachMode = GetEffectiveMenuAttachMode();
	const auto attachController = GetEffectiveMenuAttachController();
	const ImVec2 desktopBaselineMousePos = io.MousePos;
	const bool desktopCursorUsable = HasUsableCursorPos(desktopBaselineMousePos);
	bool desktopMouseMoved = false;
	bool desktopMouseClicked = false;
	if (desktopCursorUsable) {
		if (gHasLastDesktopMousePos) {
			const float dx = desktopBaselineMousePos.x - gLastDesktopMousePos.x;
			const float dy = desktopBaselineMousePos.y - gLastDesktopMousePos.y;
			desktopMouseMoved = (dx * dx + dy * dy) > kDesktopCursorMotionThresholdSq;
		} else {
			desktopMouseMoved = gCursorOwner == CursorOwner::Desktop && !gWandActivationPending;
		}
	}
	for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
		const bool mouseButtonDown = io.MouseDown[button];
		if (desktopCursorUsable &&
			mouseButtonDown &&
			!gLastObservedMouseButtonDown[button] &&
			!gVRMouseButtonDown[button] &&
			!gDispatchedWandMouseButtonDown[button]) {
			desktopMouseClicked = true;
		}
		gLastObservedMouseButtonDown[button] = mouseButtonDown;
	}
	const bool wandOwnsDrag = !testMode && CanUseWandPointing() &&
	                          (capturedWandController != ControllerDevice::Both ||
								  std::any_of(std::begin(gDispatchedWandMouseButtonDown), std::end(gDispatchedWandMouseButtonDown), [](bool down) { return down; }));
	if (gWandClaimedCursorThisFrame || wandOwnsDrag) {
		// Cursor ownership lasts through the release frame, including queued short taps.
		desktopMouseMoved = false;
		desktopMouseClicked = false;
		gCursorOwner = CursorOwner::Wand;
	}

	if (desktopCursorUsable) {
		gLastDesktopMousePos = desktopBaselineMousePos;
		gHasLastDesktopMousePos = true;
	} else {
		gHasLastDesktopMousePos = false;
	}

	const bool thumbstickScrollActive =
		IsThumbstickActive(primaryControllerState, static_cast<size_t>(RE::ControllerRole::Primary), mouseDeadzone) ||
		IsThumbstickActive(secondaryControllerState, static_cast<size_t>(RE::ControllerRole::Secondary), mouseDeadzone);

	if (desktopMouseMoved || desktopMouseClicked) {
		gWandActivationPending = false;
		gCursorOwner = CursorOwner::Desktop;
	}

	const bool useWandPointing = CanUseWandPointing() && !testMode;
	const bool wandCursorStateActive =
		gCursorOwner == CursorOwner::Wand ||
		gHasLastControllerCursorPos ||
		wandState.isIntersecting ||
		wandState.isActivelyDrivingCursor;
	if (!useWandPointing && wandCursorStateActive) {
		ResetWandPointingRuntimeState();
		ResetCursorOwnershipState();
	}

	bool wandHandledCursor = false;
	if (useWandPointing) {
		if (gWandClaimedCursorThisFrame) {
			// A queued edge preserves the presented position, including a released miss.
			io.MousePos = gLastControllerCursorPos;
			io.AddMousePosEvent(io.MousePos.x, io.MousePos.y);
			io.WantSetMousePos = gHasLastControllerCursorPos && wandState.isIntersecting;
		} else {
			UpdateCursorFromWandPointing(false);
		}
		wandHandledCursor = wandState.isIntersecting;
		const bool wandMovedWithoutHit =
			!wandState.isIntersecting &&
			std::any_of(
				wandHandStates.begin(),
				wandHandStates.end(),
				[](const WandHandState& a_hand) { return a_hand.moved; });
		if (wandMovedWithoutHit && !desktopMouseMoved && !desktopMouseClicked) {
			// A moving wand that misses the displayed quad owns the cursor, but has
			// no drawable position. Do not leave the last desktop/wand dot behind
			// and make a failed intersection look stationary.
			gCursorOwner = CursorOwner::Wand;
			gHasLastControllerCursorPos = false;
			io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
			io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
			io.WantSetMousePos = false;
		}
		const bool wandCursorUsable = io.WantSetMousePos && HasUsableCursorPos(io.MousePos);
		const bool canAdoptWandCursor =
			wandCursorUsable &&
			(gWandClaimedCursorThisFrame ||
				(wandState.isActivelyDrivingCursor && !desktopMouseMoved && !desktopMouseClicked) ||
				gCursorOwner == CursorOwner::Wand || gWandActivationPending);
		if (canAdoptWandCursor) {
			gWandActivationPending = false;
			gCursorOwner = CursorOwner::Wand;
			gLastControllerCursorPos = io.MousePos;
			gHasLastControllerCursorPos = true;
		} else if (!wandState.isIntersecting && gCursorOwner == CursorOwner::Wand) {
			gHasLastControllerCursorPos = false;
			io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
			io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
			io.WantSetMousePos = false;
		}
	} else {
		wandState.isIntersecting = false;
		wandState.isActivelyDrivingCursor = false;
	}

	if (!testMode) {
		bool isDragging = overlayDragState.dragging;

		if (wandHandledCursor && !isDragging) {
			ProcessThumbstickScroll(primaryControllerState, static_cast<size_t>(RE::ControllerRole::Primary), mouseDeadzone, io);
			ProcessThumbstickScroll(secondaryControllerState, static_cast<size_t>(RE::ControllerRole::Secondary), mouseDeadzone, io);
		} else if (!isDragging && thumbstickScrollActive) {
			bool useAttachedControllerForCursor = (attachMode == VR::Settings::OverlayAttachMode::ControllerOnly ||
												   attachMode == VR::Settings::OverlayAttachMode::Both);

			RE::VRControllerState* scrollController = nullptr;

			if (useAttachedControllerForCursor) {
				if (attachController == ControllerDevice::Primary) {
					scrollController = &secondaryControllerState;
				} else {
					scrollController = &primaryControllerState;
				}
			} else {
				scrollController = &secondaryControllerState;
			}

			if (scrollController) {
				size_t thumbstickIndex = (scrollController == &primaryControllerState) ?
				                             static_cast<size_t>(RE::ControllerRole::Primary) :
				                             static_cast<size_t>(RE::ControllerRole::Secondary);
				ProcessThumbstickScroll(*scrollController, thumbstickIndex, mouseDeadzone, io);
			}
		}
	}

	if (desktopCursorUsable && gCursorOwner == CursorOwner::Desktop) {
		const ImVec2 desktopCursorPos = ClampCursorToDisplay(desktopBaselineMousePos, io.DisplaySize);
		wandState.isIntersecting = false;
		wandState.isActivelyDrivingCursor = false;
		io.MousePos = desktopCursorPos;
		io.AddMousePosEvent(desktopCursorPos.x, desktopCursorPos.y);
		io.WantSetMousePos = true;
		customVRCursorVisible = true;
		customVRCursorPos = desktopCursorPos;
		customVRCursorOverlayType = attachMode == AttachMode::ControllerOnly ? OverlayType::Controller : OverlayType::HMD;
	} else if (wandState.isIntersecting && gHasLastControllerCursorPos && gCursorOwner == CursorOwner::Wand) {
		io.MousePos = gLastControllerCursorPos;
		io.AddMousePosEvent(gLastControllerCursorPos.x, gLastControllerCursorPos.y);
		io.WantSetMousePos = true;
		customVRCursorVisible = true;
		customVRCursorPos = ClampCursorToDisplay(gLastControllerCursorPos, io.DisplaySize);
		customVRCursorOverlayType = wandState.overlayType;
	}
}

void VR::ProcessControllerInputForMouseNavigationPath(bool testMode, float mouseDeadzone, float mouseSpeed, ImGuiIO& io)
{
	const auto attachMode = GetEffectiveMenuAttachMode();
	const auto attachController = GetEffectiveMenuAttachController();
	wandState.isIntersecting = false;
	wandState.isActivelyDrivingCursor = false;
	gLastControllerCursorPos = ImVec2(0.0f, 0.0f);
	gHasLastControllerCursorPos = false;
	gWandClaimedCursorThisFrame = false;
	io.MouseDrawCursor = false;

	const ImVec2 desktopBaselineMousePos = io.MousePos;
	const bool desktopCursorUsable = HasUsableCursorPos(desktopBaselineMousePos);
	bool desktopMouseMoved = false;
	bool desktopMouseClicked = false;
	bool controllerMouseClicked = false;
	if (desktopCursorUsable && gHasLastDesktopMousePos) {
		const float dx = desktopBaselineMousePos.x - gLastDesktopMousePos.x;
		const float dy = desktopBaselineMousePos.y - gLastDesktopMousePos.y;
		desktopMouseMoved = (dx * dx + dy * dy) > kDesktopCursorMotionThresholdSq;
	}
	for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
		const bool mouseButtonDown = io.MouseDown[button];
		if (desktopCursorUsable &&
			mouseButtonDown &&
			!gLastObservedMouseButtonDown[button] &&
			!gVRMouseButtonDown[button] &&
			!gDispatchedWandMouseButtonDown[button]) {
			desktopMouseClicked = true;
		}
		if (gVRMouseButtonDown[button]) {
			controllerMouseClicked = true;
		}
		gLastObservedMouseButtonDown[button] = mouseButtonDown;
	}
	if (desktopCursorUsable) {
		gLastDesktopMousePos = desktopBaselineMousePos;
		gHasLastDesktopMousePos = true;
	} else {
		gHasLastDesktopMousePos = false;
	}
	if (desktopMouseMoved || desktopMouseClicked) {
		gCursorOwner = CursorOwner::Desktop;
	}
	if ((!testMode && UpdateWandPoseOwnershipSignal()) || controllerMouseClicked) {
		gCursorOwner = CursorOwner::Wand;
	}

	if (!gHasMouseNavigationCursorPos || !HasUsableCursorPos(gMouseNavigationCursorPos)) {
		gMouseNavigationCursorPos = ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f);
		gHasMouseNavigationCursorPos = true;
		if (!desktopMouseMoved && !desktopMouseClicked) {
			gCursorOwner = CursorOwner::Wand;
		}
	} else {
		gMouseNavigationCursorPos = ClampCursorToDisplay(gMouseNavigationCursorPos, io.DisplaySize);
	}

	if (!testMode && !overlayDragState.dragging) {
		bool useAttachedControllerForCursor = (attachMode == VR::Settings::OverlayAttachMode::ControllerOnly ||
											   attachMode == VR::Settings::OverlayAttachMode::Both);

		RE::VRControllerState* cursorController = nullptr;
		RE::VRControllerState* scrollController = nullptr;

		if (useAttachedControllerForCursor) {
			if (attachController == ControllerDevice::Primary) {
				cursorController = &primaryControllerState;
				scrollController = &secondaryControllerState;
			} else {
				cursorController = &secondaryControllerState;
				scrollController = &primaryControllerState;
			}
		} else {
			cursorController = &primaryControllerState;
			scrollController = &secondaryControllerState;
		}

		if (cursorController) {
			const size_t thumbstickIndex = GetThumbstickIndexForController(cursorController, primaryControllerState);
			if (ApplyThumbstickCursorDelta(*cursorController, thumbstickIndex, mouseDeadzone, mouseSpeed, gMouseNavigationCursorPos, io.DisplaySize)) {
				gCursorOwner = CursorOwner::Wand;
			}
		}

		if (scrollController) {
			const size_t thumbstickIndex = GetThumbstickIndexForController(scrollController, primaryControllerState);
			if (IsThumbstickActive(*scrollController, thumbstickIndex, mouseDeadzone)) {
				gCursorOwner = CursorOwner::Wand;
			}
			ProcessThumbstickScrollMouseNavigation(*scrollController, thumbstickIndex, mouseDeadzone, io);
		}
	}

	if (gCursorOwner == CursorOwner::Desktop && desktopCursorUsable) {
		gMouseNavigationCursorPos = ClampCursorToDisplay(desktopBaselineMousePos, io.DisplaySize);
	}

	// The VR menu renderer suppresses ImGui's native mouse cursor in the HMD pass,
	// so the mouse-navigation path still needs to surface its resolved cursor position here.
	if (HasUsableCursorPos(gMouseNavigationCursorPos)) {
		const ImVec2 mouseCursorPos = ClampCursorToDisplay(gMouseNavigationCursorPos, io.DisplaySize);
		io.MousePos = mouseCursorPos;
		io.AddMousePosEvent(mouseCursorPos.x, mouseCursorPos.y);
		io.MouseDrawCursor = false;
		io.WantSetMousePos = false;
		gMouseNavigationCursorPos = mouseCursorPos;
		gHasMouseNavigationCursorPos = true;
		customVRCursorVisible = true;
		customVRCursorPos = mouseCursorPos;
		customVRCursorOverlayType = attachMode == AttachMode::ControllerOnly ? OverlayType::Controller : OverlayType::HMD;
	}
}

void VR::ProcessControllerInputForImGui()
{
	if (!globals::menu || !globals::menu->IsMenuSessionOpen())
		return;

	bool testMode = settings.VRMenuControllerDiagnosticsTestMode;
	float mouseDeadzone = settings.mouseDeadzone;
	float mouseSpeed = settings.mouseSpeed;
	ImGuiIO& io = ImGui::GetIO();
	io.ConfigFlags &= ~ImGuiConfigFlags_NoMouseCursorChange;
	io.MouseDrawCursor = false;
	io.WantSetMousePos = false;
	customVRCursorVisible = false;
	customVRCursorPos = ImVec2(-FLT_MAX, -FLT_MAX);
	customVRCursorOverlayType = OverlayType::HMD;

	const bool useWandNavigation = CanUseWandPointing();
	const bool navigationModeChanged = UpdateMenuNavigationPathState(useWandNavigation && !testMode);
	if (navigationModeChanged) {
		for (int button = 0; button < ImGuiMouseButton_COUNT; ++button) {
			io.AddMouseButtonEvent(button, false);
		}
		if (!useWandNavigation) {
			ResetWandPointingRuntimeState();
		}
	}

	RefreshMenuThumbstickInput(*this);
	// A neutral trigger may produce no queued event before the first menu click.
	if (!ocuPointerAvailable)
		ObserveRawTriggerReleases(*this);
	if (useWandNavigation) {
		if (!testMode)
			ProcessOCUPointerInput();
		else
			ReleaseOCUPointerState();
		const auto event = PopCurrentWandMouseEvent(*this, ImGui::GetFrameCount() + 1);
		if (gWandInputCancelledThisFrame) {
			// Keep the cancellation position last in the batch consumed by ImGui::NewFrame.
			io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
			io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
			io.WantSetMousePos = false;
			wandState = {};
			gLastPresentedWandPointer = {};
			gWandClaimedCursorThisFrame = false;
			UpdateOCUPointerOwnership();
			gWandInputCancelledThisFrame = false;
			return;
		}
		ControllerDevice dispatchedController = ControllerDevice::Both;
		if (event) {
			io.AddMouseButtonEvent(event->button, event->down);
			gDispatchedWandMouseButtonDown[event->button] = event->down;
			gDispatchedWandMouseButtonOwners[event->button] = event->down ? event->pointer.controller : ControllerDevice::Both;
			dispatchedController = event->pointer.controller;
			if (event->down)
				RecordQueuedWandClickOwner(event->button, event->pointer.controller);
			activeWandController = event->pointer.controller;
			wandState = event->pointer.state;
			gCursorOwner = CursorOwner::Wand;
			gLastControllerCursorPos = event->pointer.position;
			gHasLastControllerCursorPos = HasUsableCursorPos(event->pointer.position);
			gWandClaimedCursorThisFrame = true;
		}
		ProcessControllerInputForWandPointingPath(testMode, mouseDeadzone, io);
		gLastPresentedWandPointer = { activeWandController, io.MousePos, wandState };
		UpdateOCUPointerOwnership();
		if (ocuPointerAvailable) {
			const auto ownsController = [&](ControllerDevice controller) {
				if (controller == ControllerDevice::Both)
					return true;
				const auto slot = controller == ControllerDevice::Primary ? 0u : 1u;
				return wandHandStates[slot].ocuOwnsInput &&
				       wandHandStates[slot].ocuOwnershipGeneration == gOCUInputHandGenerations[slot];
			};
			bool lostInput = !ocuPointerValid || gOCUPointerInputGeneration != ocuPointerGeneration ||
			                 !ownsController(capturedWandController) || !ownsController(dispatchedController);
			for (int button = 0; button < ImGuiMouseButton_COUNT; ++button)
				lostInput = lostInput || (gDispatchedWandMouseButtonDown[button] &&
											 !ownsController(gDispatchedWandMouseButtonOwners[button]));
			if (lostInput) {
				CancelWandMouseInput(*this);
				io.MousePos = ImVec2(-FLT_MAX, -FLT_MAX);
				io.AddMousePosEvent(-FLT_MAX, -FLT_MAX);
				io.WantSetMousePos = false;
				customVRCursorVisible = false;
				wandState = {};
			}
		}
	} else {
		ProcessControllerInputForMouseNavigationPath(testMode, mouseDeadzone, mouseSpeed, io);
	}
	gWandClaimedCursorThisFrame = false;
	gWandInputCancelledThisFrame = false;
}

bool VR::IsMenuPointerInHeadset() const
{
	return gCursorOwner == CursorOwner::Wand;
}
