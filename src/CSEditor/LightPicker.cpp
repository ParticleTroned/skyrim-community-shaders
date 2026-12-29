#include "LightPicker.h"
#include "EditorWindow.h"
#include "Features/VR.h"
#include "Globals.h"

#include "RE/C/CrosshairPickData.h"
#include "RE/P/PlayerCharacter.h"
#include "RE/T/TES.h"
#include "RE/T/TESBoundObject.h"
#include "RE/T/TESModel.h"
#include "RE/T/TESObjectREFR.h"
#include "RE/T/TESObjectSTAT.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <cmath>
#include <utility>

namespace
{
	bool IsEditorMarker(const RE::TESBoundObject* baseObj)
	{
		const auto* stat = baseObj ? baseObj->As<RE::TESObjectSTAT>() : nullptr;
		return stat && (stat->GetFormFlags() & RE::TESObjectSTAT::RecordFlags::kIsMarker) != 0;
	}

	bool IsIndividualController(ControllerDevice controller)
	{
		return controller == ControllerDevice::Primary || controller == ControllerDevice::Secondary;
	}

	bool IsPointerOverViewport()
	{
		const auto& viewport = EditorWindow::GetSingleton()->GetViewportImageRect();
		auto* viewportWindow = ImGui::FindWindowByName("Viewport");
		auto* context = ImGui::GetCurrentContext();
		const ImVec2 mouse = ImGui::GetMousePos();
		const ImVec2 imageSize(viewport.max.x - viewport.min.x, viewport.max.y - viewport.min.y);
		if (!viewport.valid || !viewportWindow || !context || context->HoveredWindow != viewportWindow ||
			!std::isfinite(viewport.min.x) || !std::isfinite(viewport.min.y) ||
			!std::isfinite(viewport.max.x) || !std::isfinite(viewport.max.y) ||
			!std::isfinite(viewport.renderSize.x) || !std::isfinite(viewport.renderSize.y) ||
			!std::isfinite(mouse.x) || !std::isfinite(mouse.y) ||
			imageSize.x <= 0.0f || imageSize.y <= 0.0f ||
			viewport.renderSize.x <= 0.0f || viewport.renderSize.y <= 0.0f ||
			mouse.x < viewport.min.x || mouse.y < viewport.min.y ||
			mouse.x >= viewport.max.x || mouse.y >= viewport.max.y) {
			return false;
		}

		const ImVec2 uv(
			(mouse.x - viewport.min.x) / imageSize.x,
			(mouse.y - viewport.min.y) / imageSize.y);
		return std::isfinite(uv.x * viewport.renderSize.x) && std::isfinite(uv.y * viewport.renderSize.y);
	}

}

void LightPicker::PopulateFromRef(PickedMesh& out, RE::TESObjectREFR* refr, RE::TESBoundObject* baseObj)
{
	if (!refr || !baseObj)
		return;

	const RE::ObjectRefHandle handle = refr->GetHandle();
	if (!handle)
		return;

	out.refrHandle = handle;
	out.baseFormId = baseObj->GetFormID();
	out.baseLocalFormId = baseObj->GetLocalFormID();
	out.editorId = clib_util::editorID::get_editorID(baseObj);
	if (auto* model = baseObj->As<RE::TESModel>()) {
		if (const char* path = model->GetModel())
			out.modelPath = path;
	}
	if (const auto* file = baseObj->GetFile(0))
		out.sourcePlugin = file->fileName;
	out.refFormEntry = FormatRefFormEntry(refr);
	out.valid = true;
}

std::string LightPicker::FormatFormEntry(RE::FormID localFormId, std::string_view ownerPlugin)
{
	if (ownerPlugin.empty())
		return {};
	return fmt::format("0x{:X}~{}", localFormId, ownerPlugin);
}

std::string LightPicker::FormatRefFormEntry(RE::TESObjectREFR* refr)
{
	if (!refr)
		return {};
	const auto* definingFile = refr->GetFile(0);
	if (!definingFile || !definingFile->fileName)
		return {};
	return FormatFormEntry(refr->GetLocalFormID(), definingFile->fileName);
}

LightPicker::PointerSource LightPicker::GetPointerSource(PickMode mode)
{
	if (!IsPointerOverViewport())
		return PointerSource::kUnavailable;


	if (mode == PickMode::kEffect)
		return PointerSource::kUnavailable;

	auto& vr = globals::features::vr;
	if (!vr.wandState.isIntersecting || !IsIndividualController(vr.activeWandController))
		return PointerSource::kUnavailable;

	ControllerDevice controller = vr.capturedWandController;
	if (IsIndividualController(controller)) {
		if (controller != vr.activeWandController)
			return PointerSource::kUnavailable;
	} else {
		controller = vr.activeWandController;
	}
	if (!IsIndividualController(controller) || !vr.IsWandControllerIntersecting(controller))
		return PointerSource::kUnavailable;

	return GetVRPointerSource(controller);
}

LightPicker::PointerSource LightPicker::GetVRPointerSource(InputDeviceType controller)
{
	if (!IsIndividualController(controller))
		return PointerSource::kUnavailable;

	const auto& vr = globals::features::vr;
	const bool physicalLeft = controller == ControllerDevice::Primary ?
	                              vr.lastKnownLeftHandedMode :
	                              !vr.lastKnownLeftHandedMode;
	return physicalLeft ? PointerSource::kVRLeftController : PointerSource::kVRRightController;
}

LightPicker::PickedMesh LightPicker::ResolveVRCollisionTarget(PointerSource source, bool logResult)
{
	PickedMesh out;

	RE::VR_DEVICE device;
	switch (source) {
	case PointerSource::kVRLeftController:
		device = RE::VR_DEVICE::kLeftController;
		break;
	case PointerSource::kVRRightController:
		device = RE::VR_DEVICE::kRightController;
		break;
	default:
		return out;
	}

	auto* pickData = RE::CrosshairPickData::GetSingleton();
	if (!pickData)
		return out;

	const RE::ObjectRefHandle handle = pickData->target[device];
	const auto refr = handle.get();
	if (!refr || refr->IsDisabled() || refr->IsDeleted())
		return out;

	auto* baseObj = refr->GetObjectReference();
	if (!baseObj || IsEditorMarker(baseObj))
		return out;

	PopulateFromRef(out, refr.get(), baseObj);
	if (logResult && out.valid) {
		logger::info("[LightPicker] VR target ref 0x{:08X} '{}' model '{}' plugin '{}'",
			refr->GetFormID(), out.editorId, out.modelPath, out.sourcePlugin);
	}
	return out;
}

void LightPicker::BeginPick()
{
	picking = true;
	result = {};
	InvalidateHover();
	logger::info("[LightPicker] Pick mode started");
}

void LightPicker::Cancel()
{
	if (picking)
		logger::info("[LightPicker] Pick mode cancelled");
	picking = false;
}

void LightPicker::InvalidateHover()
{
	hoverMesh = {};
	hoverPointerSource = PointerSource::kUnavailable;
	lastMouseX = -1.0f;
	lastMouseY = -1.0f;
	hoverDirty = false;
}

void LightPicker::Update()
{
	if (!picking)
		return;

	const bool escapePressed = ImGui::IsKeyPressed(ImGuiKey_Escape);
	if (escapePressed || ImGui::IsMouseClicked(ImGuiMouseButton_Right)) {
		if (escapePressed && ImGui::IsKeyDown(ImGuiKey_Escape))
			EditorWindow::GetSingleton()->suppressNextEditorEscape = true;
		Cancel();
		return;
	}

	const bool cursorOverViewport = IsPointerOverViewport();
	if (ImGui::GetIO().WantCaptureMouse && !cursorOverViewport) {
		InvalidateHover();
		return;
	}

	const PointerSource pointerSource = GetPointerSource(pickMode);
	if (pointerSource != hoverPointerSource) {
		hoverMesh = {};
		lastMouseX = -1.0f;
		lastMouseY = -1.0f;
		hoverDirty = true;
		hoverPointerSource = pointerSource;
	}
	const bool leftClicked = ImGui::IsMouseClicked(ImGuiMouseButton_Left);
	PointerSource clickPointerSource = pointerSource;
	if (leftClicked) {
		const ControllerDevice clickController = globals::features::vr.GetImGuiLeftClickWandController();
		clickPointerSource = pickMode == PickMode::kCollision ?
		                         GetVRPointerSource(clickController) :
		                         PointerSource::kUnavailable;
	}

	if (pointerSource == PointerSource::kUnavailable) {
		const ImVec2 mouse = ImGui::GetMousePos();
		if (std::isfinite(mouse.x) && std::isfinite(mouse.y)) {
			ImGui::BeginTooltip();
			if (pickMode == PickMode::kEffect) {
				ImGui::TextUnformatted("Effect-mesh picking is unavailable in VR without a verified world ray.");
			} else {
				ImGui::TextUnformatted("World picking requires the active VR wand; overlay mouse and thumbstick cursors have no world ray.");
			}
			ImGui::EndTooltip();
		}
		if (clickPointerSource == PointerSource::kUnavailable)
			return;
	}

	constexpr double kHoverRefreshSeconds = 0.05;
	const ImVec2 mouse = ImGui::GetMousePos();
	const bool mouseMoved = mouse.x != lastMouseX || mouse.y != lastMouseY;
	const bool vrControllerSource =
		pointerSource == PointerSource::kVRLeftController ||
		pointerSource == PointerSource::kVRRightController;
	lastMouseX = mouse.x;
	lastMouseY = mouse.y;
	hoverDirty |= mouseMoved || vrControllerSource;
	const double now = ImGui::GetTime();
	if (hoverDirty && now - lastHoverTime >= kHoverRefreshSeconds) {
		lastHoverTime = now;
		hoverDirty = false;
		hoverMesh = ResolveVRCollisionTarget(pointerSource, false);
	}

	if (hoverMesh.valid) {
		ImGui::BeginTooltip();
		if (!hoverMesh.editorId.empty())
			ImGui::Text("EditorID: %s", hoverMesh.editorId.c_str());
		if (!hoverMesh.modelPath.empty())
			ImGui::Text("Mesh: %s", hoverMesh.modelPath.c_str());
		ImGui::Text("Base FormID: 0x%08X", hoverMesh.baseFormId);
		if (!hoverMesh.refFormEntry.empty())
			ImGui::Text("Reference FormID: %s", hoverMesh.refFormEntry.c_str());
		if (!hoverMesh.sourcePlugin.empty())
			ImGui::Text("Plugin: %s", hoverMesh.sourcePlugin.c_str());
		ImGui::EndTooltip();
	}

	if (leftClicked) {
		PickedMesh hit;
		if (clickPointerSource == PointerSource::kVRLeftController ||
				   clickPointerSource == PointerSource::kVRRightController) {
			hit = ResolveVRCollisionTarget(clickPointerSource, false);
		}
		if (hit.valid) {
			logger::info("[LightPicker] Picked base 0x{:08X} '{}' model '{}' ref '{}' plugin '{}'",
				hit.baseFormId, hit.editorId, hit.modelPath, hit.refFormEntry, hit.sourcePlugin);
			result = std::move(hit);
			picking = false;
			InvalidateHover();
		}
	}
}

LightPicker::PickedMesh LightPicker::TakeResult()
{
	PickedMesh out = std::move(result);
	result = {};
	return out;
}
