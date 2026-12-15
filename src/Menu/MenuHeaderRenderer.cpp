#include "MenuHeaderRenderer.h"
#include "FeatureListRenderer.h"
#include "Layout.h"
#include "PerformanceTuningRenderer.h"
#include "ProfilerRecordingUI.h"
#include "SettingsPage.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cfloat>
#include <cmath>

#include "Features/LightLimitFix.h"
#include "Features/LightLimitFix/ParticleLights.h"
#include "Features/ScreenshotFeature.h"
#include "Features/VR.h"
#include "Fonts.h"
#include "Globals.h"
#include "Plugin.h"
#include "ShaderCache.h"
#include "State.h"
#include "ThemeManager.h"
#include "Util.h"

namespace
{
	using RoleFontGuard = MenuFonts::FontRoleGuard;
	constexpr float kHeaderActionIconScale = 0.75f;
	constexpr const char* kShaderFailureTooltip =
		"Show/hide the shader failure message. Errors may appear in game. Check feature versions and load order, then CSX.log. Use the Nexus Mods page or Discord for help.";
	constexpr const char* kScreenshotTooltip =
		"Take one screenshot using the current Screenshot source, eye, crop, format and destination settings.";

	const char* GetScreenshotBlockReason()
	{
		if (!globals::features::screenshotFeature.IsRuntimeEnabled())
			return "Enable Screenshot to take a snapshot using its current capture settings.";
		if (PerformanceTuningRenderer::BlocksSettingsInteraction())
			return "Finish or cancel the performance comparison before taking a screenshot.";
		return nullptr;
	}

	struct HeaderContentAlignment
	{
		ImGuiID window = 0;
		int frame = -1;
		float right = 0;
	};
	HeaderContentAlignment headerContentAlignment;

	void DrawHeaderBacking(ImDrawList* draw, ImVec2 minimum, ImVec2 maximum, float rounding = 0)
	{
		const auto& theme = globals::menu->GetTheme();
		const float opacity = MenuUI::SurfaceOpacity::Resolve(theme.SurfaceOpacity.Header, 0.0f);
		if (opacity > 0)
			draw->AddRectFilled(minimum, maximum, ImGui::GetColorU32(Util::Color::WithAlpha(theme.Palette.Background, opacity)), rounding);
	}

	float GetHeaderIconSize()
	{
		return ImGui::GetFontSize() * ThemeManager::Constants::HEADER_BASE_ICON_MULTIPLIER;
	}

	float GetHeaderActionIconSize()
	{
		return GetHeaderIconSize() * 1.5f * kHeaderActionIconScale;
	}

	float GetDockedActionIconSize(float a_titleBarHeight)
	{
		const float desiredSize = ImGui::GetFontSize() * ThemeManager::Constants::DOCKED_ICON_SIZE_MULTIPLIER * 1.5f;
		const float maxSize = std::max(1.0f, a_titleBarHeight - 2.0f * std::max(1.0f, ImGui::GetStyle().FramePadding.y * 0.35f));
		return std::min(desiredSize, maxSize);
	}

	float GetSteamVRDockHandleSize()
	{
		return GetHeaderActionIconSize();
	}

	float GetSteamVRResizeHandleSize(float a_uiScale)
	{
		const float baseHandleSize = std::max(ImGui::GetFontSize() * 1.15f, 18.0f * a_uiScale);
		return baseHandleSize * 1.875f;
	}

	float GetSteamVRResizeHandleInset(float a_uiScale)
	{
		return std::max(ImGui::GetStyle().WindowBorderSize, 1.0f * a_uiScale);
	}

	struct MenuResizeDragState
	{
		ImGuiID activeId = 0;
		ImVec2 startMouse = ImVec2(0.0f, 0.0f);
		ImVec2 startPos = ImVec2(0.0f, 0.0f);
		ImVec2 startSize = ImVec2(0.0f, 0.0f);
	};

	MenuResizeDragState g_menuResizeDragState;

	bool HasValidMousePos(const ImVec2& a_pos)
	{
		return std::isfinite(a_pos.x) &&
		       std::isfinite(a_pos.y) &&
		       a_pos.x > -100000.0f &&
		       a_pos.y > -100000.0f;
	}

	float ClampResizeValue(float a_value, float a_min, float a_max)
	{
		if (a_max < a_min) {
			return a_min;
		}

		return std::clamp(a_value, a_min, a_max);
	}

	float GetSteamVRHeaderRightInset(float a_uiScale)
	{
		const auto& style = ImGui::GetStyle();
		return std::max(style.WindowBorderSize + style.CellPadding.x + style.FramePadding.x + 8.0f * a_uiScale, 8.0f * a_uiScale);
	}

	ImGuiDockNode* GetDockSpaceTargetNode(ImGuiID a_dockSpaceId)
	{
		if (a_dockSpaceId == 0)
			return nullptr;

		if (auto* centralNode = ImGui::DockBuilderGetCentralNode(a_dockSpaceId))
			return centralNode;

		auto* rootNode = ImGui::DockBuilderGetNode(a_dockSpaceId);
		if (!rootNode) {
			rootNode = ImGui::DockContextFindNodeByID(ImGui::GetCurrentContext(), a_dockSpaceId);
		}
		if (!rootNode)
			return nullptr;

		return rootNode->CentralNode ? rootNode->CentralNode : rootNode;
	}

	bool DockWindowToDockSpace(ImGuiWindow* a_window, ImGuiID a_dockSpaceId)
	{
		if (!a_window || a_dockSpaceId == 0)
			return false;

		auto* targetNode = GetDockSpaceTargetNode(a_dockSpaceId);
		if (!targetNode)
			return false;

		ImGui::DockContextQueueDock(ImGui::GetCurrentContext(), nullptr, targetNode, a_window, ImGuiDir_None, 0.0f, false);
		return true;
	}
}

void MenuHeaderRenderer::RenderHeader(
	bool isDocked,
	bool canShowIcons,
	float uiScale,
	const Menu::UIIcons& uiIcons,
	bool forceStableHeader,
	bool showSteamVRDockHandle,
	ImGuiID steamVRDockSpaceId)
{
	if (!globals::menu) {
		logger::error("MenuHeaderRenderer::RenderHeader: globals::menu is null, cannot render header");
		return;
	}

	auto actionIcons = BuildActionIcons(canShowIcons, uiIcons);
	if (!isDocked || forceStableHeader)
		actionIcons.push_back({ "HeaderClose", nullptr, nullptr, "Close menu", [] { globals::menu->CloseMenu(); }, ActionIcon::Glyph::Close });

	if (forceStableHeader) {
		RenderStableHeader(actionIcons, uiScale);
	} else if (isDocked) {
		const auto navigation = NavigationIcons();
		actionIcons.insert(actionIcons.begin(), navigation.begin(), navigation.end());
		// Draw action icons in the title bar area
		RenderDockedIcons(actionIcons, uiScale);
	} else {
		RenderStableHeader(actionIcons, uiScale, showSteamVRDockHandle, steamVRDockSpaceId);
	}

	// Add separators - no separator needed for docked mode since icons are in title bar
	const bool renderedInlineHeader = !isDocked || forceStableHeader;
	if (renderedInlineHeader) {
		// First separator - always shown when not docked
		ImGui::SeparatorEx(ImGuiSeparatorFlags_Horizontal, ThemeManager::Constants::SEPARATOR_THICKNESS);
		ImGui::Spacing();
	}

	// If icons are disabled or missing, show action buttons as text between separators (only when not docked)
	auto shaderCache = globals::shaderCache;
	if (!canShowIcons && renderedInlineHeader) {
		if (ImGui::BeginTable("##ActionButtons", 3, ImGuiTableFlags_SizingStretchSame)) {
			// Save Settings Button
			ImGui::TableNextColumn();
			MenuUI::DrawGlobalSettingsButton(MenuUI::GlobalSettingsAction::Save, "Save CSX Settings", { -1, 0 });

			// Restore Saved Settings Button
			ImGui::TableNextColumn();
			MenuUI::DrawGlobalSettingsButton(MenuUI::GlobalSettingsAction::Load, "Restore Saved Settings", { -1, 0 });

			// Capture through the same settings-based action as the screenshot hotkey.
			ImGui::TableNextColumn();
			{
				const auto* reason = GetScreenshotBlockReason();
				const auto disabled = Util::DisableGuard(reason != nullptr);
				if (ImGui::Button("Take Screenshot", { -1, 0 }))
					globals::features::screenshotFeature.RequestUiCapture();
				Util::AddTooltip(reason ? reason : kScreenshotTooltip, ImGuiHoveredFlags_AllowWhenDisabled);
			}

			// Error message toggle if needed
			if (shaderCache->GetFailedTasks()) {
				ImGui::TableNextRow();
				ImGui::TableNextColumn();
				if (ImGui::Button("Toggle Error Message", { -1, 0 })) {
					shaderCache->ToggleErrorMessages();
				}
				if (auto _tt = Util::HoverTooltipWrapper()) {
					ImGui::TextUnformatted(kShaderFailureTooltip);
				}
			}

			ImGui::EndTable();
		}

		// Second separator - only shown if icons are disabled/missing or if there are failed tasks (and not docked)
		if (renderedInlineHeader) {
			ImGui::Spacing();
			ImGui::SeparatorEx(ImGuiSeparatorFlags_Horizontal, ThemeManager::Constants::SEPARATOR_THICKNESS);
			ImGui::Spacing();
		}
	} else if (shaderCache->GetFailedTasks() && renderedInlineHeader) {
		// If icons are enabled but there are failed tasks, show error toggle button
		// and add the second separator (only when not docked)
		if (ImGui::Button("Toggle Error Message", { -1, 0 })) {
			shaderCache->ToggleErrorMessages();
		}
		if (auto _tt = Util::HoverTooltipWrapper()) {
			ImGui::TextUnformatted(kShaderFailureTooltip);
		}

		// Add second separator when showing error button
		ImGui::Spacing();
		ImGui::SeparatorEx(ImGuiSeparatorFlags_Horizontal, ThemeManager::Constants::SEPARATOR_THICKNESS);
		ImGui::Spacing();
	}
	MenuUI::ProfilerRecordingUI::DrawBanner();
}

std::array<MenuHeaderRenderer::ActionIcon, 3> MenuHeaderRenderer::NavigationIcons()
{
	return { ActionIcon{ "HeaderHome", nullptr, nullptr, "Home", [] {
							if (!PerformanceTuningRenderer::BlocksSettingsInteraction() && MenuUI::SettingsPage::Select("Home", "overview"))
								globals::menu->SelectFeatureMenu("builtin:Home");
						},
				 ActionIcon::Glyph::Home },
		ActionIcon{ "HeaderSearch", nullptr, nullptr, "Search features and settings", [] { FeatureListRenderer::ToggleSearch(); }, ActionIcon::Glyph::Search }, ActionIcon{ "HeaderSidebar", nullptr, nullptr, FeatureListRenderer::IsSidebarVisible() ? "Hide feature list" : "Show feature list", [] { FeatureListRenderer::SetSidebarVisible(!FeatureListRenderer::IsSidebarVisible()); }, ActionIcon::Glyph::Sidebar } };
}

std::vector<MenuHeaderRenderer::ActionIcon> MenuHeaderRenderer::BuildActionIcons(bool canShowIcons, const Menu::UIIcons& uiIcons)
{
	std::vector<ActionIcon> actionIcons;

	if (!canShowIcons) {
		return actionIcons;
	}

	// Build list of available action icons (in display order)
	{
		actionIcons.push_back({ "HeaderSaveSettings",
			"HeaderSaveSettings",
			uiIcons.saveSettings.texture,
			"Save CSX settings",
			[]() {
				MenuUI::InvokeGlobalSettingsAction(MenuUI::GlobalSettingsAction::Save);
			},
			ActionIcon::Glyph::SaveSettings, MenuUI::GlobalSettingsAction::Save });
	}
	{
		actionIcons.push_back({ "HeaderRestoreSavedSettings",
			"HeaderRestoreSavedSettings",
			uiIcons.loadSettings.texture,
			"Restore saved CSX settings",
			[]() {
				MenuUI::InvokeGlobalSettingsAction(MenuUI::GlobalSettingsAction::Load);
			},
			ActionIcon::Glyph::LoadSettings, MenuUI::GlobalSettingsAction::Load });
	}
	actionIcons.push_back({ "HeaderScreenshot", "HeaderScreenshot", nullptr, kScreenshotTooltip,
		[] { globals::features::screenshotFeature.RequestUiCapture(); }, ActionIcon::Glyph::Camera });

	return actionIcons;
}

void MenuHeaderRenderer::DrawActionIcon(ImDrawList* draw, const ActionIcon& icon, ImVec2 minimum, ImVec2 maximum, ImU32 tint)
{
	if (icon.glyph == ActionIcon::Glyph::Texture) {
		if (icon.texture)
			draw->AddImage(icon.texture, minimum, maximum, { 0, 0 }, { 1, 1 }, tint);
		return;
	}
	const int vertexStart = draw->VtxBuffer.Size;
	Util::DrawActionGlyph(draw, icon.glyph, minimum, maximum,
		tint, FeatureListRenderer::IsSidebarVisible());
	if (icon.glyph == ActionIcon::Glyph::Close) {
		float right = minimum.x;
		for (int vertex = vertexStart; vertex < draw->VtxBuffer.Size; ++vertex)
			right = std::max(right, draw->VtxBuffer[vertex].pos.x);
		headerContentAlignment = { ImGui::GetCurrentWindow()->ID, ImGui::GetFrameCount(), right };
	}
}

void MenuHeaderRenderer::DrawActionButton(const ActionIcon& icon, ImVec2 minimum, ImVec2 maximum, float iconInset)
{
	auto* window = ImGui::GetCurrentWindow();
	if (window->SkipItems || (!icon.texture && icon.glyph == ActionIcon::Glyph::Texture))
		return;
	const auto* reason = icon.glyph == ActionIcon::Glyph::Camera ? GetScreenshotBlockReason() : MenuUI::GetGlobalSettingsActionBlockReason(icon.action);
	const auto disabled = Util::DisableGuard(reason != nullptr);
	auto& context = *ImGui::GetCurrentContext();
	auto* hoveredWindow = context.HoveredWindow;
	// A docked title bar belongs to its host; popup and active-item checks still apply.
	if (window->DockNode && window->DockTabIsVisible && hoveredWindow == window->DockNode->HostWindow)
		context.HoveredWindow = window;
	const SKSE::stl::scope_exit restoreHovered([&] { context.HoveredWindow = hoveredWindow; });
	const ImRect bounds(minimum, maximum);
	const auto id = window->GetID(icon.id);
	if (!ImGui::ItemAdd(bounds, id))
		return;
	bool hovered = false, held = false;
	const bool clicked = ImGui::ButtonBehavior(bounds, id, &hovered, &held, ImGuiButtonFlags_MouseButtonLeft);
	auto* draw = window->DrawList;
	const bool flash = icon.flashId && Util::IsButtonFlashActive(icon.flashId);
	const bool dirty = icon.action == MenuUI::GlobalSettingsAction::Save && globals::menu->HasUnsavedSettings();
	if (hovered || held || flash) {
		auto color = ImGui::GetStyleColorVec4(held ? ImGuiCol_ButtonActive : ImGuiCol_ButtonHovered);
		if (flash)
			color = Util::GetButtonFlashColor(color);
		color.w *= held || flash ? .34f : .18f;
		draw->AddRectFilled(minimum, maximum, ImGui::GetColorU32(color));
	}
	const ImU32 tint = dirty ? ImGui::GetColorU32(globals::menu->GetTheme().StatusPalette.Warning) : ImGui::GetColorU32(IM_COL32_WHITE);
	DrawActionIcon(draw, icon, { minimum.x + iconInset, minimum.y + iconInset },
		{ maximum.x - iconInset, maximum.y - iconInset }, tint);
	ImGui::RenderNavCursor(bounds, id);
	if (clicked) {
		icon.callback();
		if (icon.flashId)
			Util::TriggerButtonFlash(icon.flashId);
	}
	const auto* help = icon.action == MenuUI::GlobalSettingsAction::None ? icon.tooltip : MenuUI::GetGlobalSettingsActionHelp(icon.action);
	Util::AddTooltip(reason ? reason : help, ImGuiHoveredFlags_AllowWhenDisabled);
}

void MenuHeaderRenderer::RenderDockedIcons(const std::vector<ActionIcon>& actionIcons, float uiScale)
{
	auto* window = ImGui::GetCurrentWindow();
	const auto* node = window->DockNode;
	if (actionIcons.empty() || window->SkipItems || !window->DockTabIsVisible || !node || !node->TabBar || node->IsHiddenTabBar() || node->IsNoTabBar())
		return;
	const auto titleBar = node->TabBar->BarRect;
	const float titleBarHeight = titleBar.GetHeight();
	const float iconSize = GetDockedActionIconSize(titleBarHeight);
	const float spacing = ThemeManager::Constants::DOCKED_ICON_SPACING * uiScale;
	float x = titleBar.Max.x - ThemeManager::Constants::DOCKED_RIGHT_MARGIN * uiScale;
	const float y = titleBar.Min.y + (titleBarHeight - iconSize) * .5f;
	ImGui::PushClipRect(titleBar.Min, titleBar.Max, false);
	const SKSE::stl::scope_exit restoreClip([] { ImGui::PopClipRect(); });
	DrawHeaderBacking(window->DrawList, { std::max(titleBar.Min.x, x - actionIcons.size() * (iconSize + spacing)), titleBar.Min.y }, { x, titleBar.Max.y });
	for (auto it = actionIcons.rbegin(); it != actionIcons.rend(); ++it) {
		x -= iconSize + spacing;
		DrawActionButton(*it, { x, y }, { x + iconSize, y + iconSize });
	}
}

void MenuHeaderRenderer::RenderSteamVRDockHandle(ImGuiID dockSpaceId)
{
	ImGuiWindow* window = ImGui::GetCurrentWindow();
	if (!window)
		return;

	const float handleSize = GetSteamVRDockHandleSize();
	const ImVec2 buttonSize(handleSize, handleSize);

	const bool headsetPointer = globals::game::isVR && globals::features::vr.IsMenuPointerInHeadset();
	const auto disabled = Util::DisableGuard(headsetPointer);
	ImGui::InvisibleButton("##SteamVRDockHandle", buttonSize);
	const bool hovered = ImGui::IsItemHovered();
	const bool active = ImGui::IsItemActive();
	const bool activated = ImGui::IsItemActivated();
	const bool doubleClicked = hovered && ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left);
	if (hovered || active || activated) {
		ImGui::GetIO().ConfigDockingWithShift = false;
	}
	if (doubleClicked) {
		DockWindowToDockSpace(window, dockSpaceId);
	} else if (active && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
		ImGui::StartMouseMovingWindow(window);
	}
	Util::AddTooltip(headsetPointer ? "Use the desktop mouse to move, resize or dock. Use Menu Scale and grip dragging in VR." :
									  "Drag to move or dock\nDouble-click to dock",
		ImGuiHoveredFlags_AllowWhenDisabled);

	const ImVec2 min = ImGui::GetItemRectMin();
	const ImVec2 max = ImGui::GetItemRectMax();
	const ImVec2 center = ImVec2((min.x + max.x) * 0.5f, (min.y + max.y) * 0.5f);
	const float radius = handleSize * 0.32f;

	ImDrawList* drawList = ImGui::GetWindowDrawList();
	const ImU32 bgColor = ImGui::GetColorU32(active ? ImGuiCol_ButtonActive : hovered ? ImGuiCol_ButtonHovered :
																						ImGuiCol_Button);
	const ImU32 lineColor = ImGui::GetColorU32(ImGuiCol_Text);
	drawList->AddRectFilled(min, max, bgColor, handleSize * 0.18f);
	drawList->AddRect(ImVec2(center.x - radius, center.y - radius), ImVec2(center.x + radius, center.y + radius), lineColor, 1.0f, 0, 1.5f);
	drawList->AddLine(ImVec2(center.x - radius * 0.55f, center.y), ImVec2(center.x + radius * 0.55f, center.y), lineColor, 1.2f);
	drawList->AddLine(ImVec2(center.x, center.y - radius * 0.55f), ImVec2(center.x, center.y + radius * 0.55f), lineColor, 1.2f);
}

float MenuHeaderRenderer::GetFeaturePanelWidth()
{
	const float available = ImGui::GetContentRegionAvail().x;
	if (headerContentAlignment.frame != ImGui::GetFrameCount())
		return available;
	auto* window = ImGui::GetCurrentWindow();
	while (window && window->ID != headerContentAlignment.window)
		window = window->ParentWindow;
	if (!window)
		return available;
	const auto& style = ImGui::GetStyle();
	const float rightPadding = style.ChildBorderSize > 0 ? style.WindowPadding.x : 0;
	return std::clamp(headerContentAlignment.right + rightPadding - ImGui::GetCursorScreenPos().x, 1.0f, std::max(1.0f, available));
}

void MenuHeaderRenderer::RenderSteamVRResizeHandles(float uiScale, ImVec2 minimumSize)
{
	RenderResizeHandles(uiScale, minimumSize, true);
}

void MenuHeaderRenderer::RenderResizeGrip(float uiScale, ImVec2 minimumSize, bool customResizeControls)
{
	RenderResizeHandles(uiScale, minimumSize, false, customResizeControls);
}

void MenuHeaderRenderer::RenderResizeHandles(float uiScale, ImVec2 minimumSize, bool steamVRControls, bool customResizeControls)
{
	if (globals::game::isVR && globals::features::vr.IsMenuPointerInHeadset()) {
		if (g_menuResizeDragState.activeId != 0 && ImGui::GetActiveID() == g_menuResizeDragState.activeId)
			ImGui::ClearActiveID();
		g_menuResizeDragState = {};
		return;
	}
	ImGuiWindow* window = ImGui::GetCurrentWindow();
	if (!window || window->DockIsActive || (!steamVRControls && ((window->Flags & ImGuiWindowFlags_AlwaysAutoResize) || (!customResizeControls && (window->Flags & ImGuiWindowFlags_NoResize)))))
		return;

	const ImVec2 windowPos = window->Pos;
	const ImVec2 windowSize = window->Size;
	const float topLeftSize = GetSteamVRResizeHandleSize(uiScale);
	const float bottomRightSize = steamVRControls ? topLeftSize * 1.2f : std::max(ImGui::GetFontSize() * 1.5f, 18.0f * uiScale);
	const float handleInset = GetSteamVRResizeHandleInset(uiScale);
	const ImGuiViewport* viewport = ImGui::GetMainViewport();
	const ImVec2 canvasOrigin = viewport ? viewport->WorkPos : ImVec2(0.0f, 0.0f);
	const ImVec2 canvasSize = viewport ? viewport->WorkSize : ImGui::GetIO().DisplaySize;
	const float padding = MenuUI::Layout::CanvasPadding;
	// Match canvas recovery so a held edge drag cannot fight the next frame's bounds repair.
	const ImVec2 resizeBoundsMin{ canvasOrigin.x + padding, canvasOrigin.y + padding };
	const ImVec2 resizeBoundsMax{ resizeBoundsMin.x + std::max(1.0f, canvasSize.x - padding * 2),
		resizeBoundsMin.y + std::max(1.0f, canvasSize.y - padding * 2) };
	auto drawResizeHandle = [&](const char* id, const ImVec2& min, bool topLeft, float handleSize) {
		// Direct SetWindowSize calls must honor the same usable minimum as native resizing.
		const ImVec2 available = topLeft ?
		                             ImVec2(windowPos.x + windowSize.x - resizeBoundsMin.x, windowPos.y + windowSize.y - resizeBoundsMin.y) :
		                             ImVec2(resizeBoundsMax.x - windowPos.x, resizeBoundsMax.y - windowPos.y);
		const float minWidth = std::min(minimumSize.x, available.x);
		const float minHeight = std::min(minimumSize.y, available.y);
		const ImGuiID itemId = window->GetID(id);
		const ImRect bounds(min, ImVec2(min.x + handleSize, min.y + handleSize));
		if (!ImGui::ItemAdd(bounds, itemId, nullptr, ImGuiItemFlags_NoNav))
			return;
		bool hovered = false, active = false;
		const auto mouse = ImGui::GetIO().MousePos;
		const float diagonal = mouse.x - min.x + mouse.y - min.y;
		const bool insideTriangle = bounds.Contains(mouse) && (topLeft ? diagonal <= handleSize : diagonal >= handleSize);
		if (insideTriangle || ImGui::GetActiveID() == itemId)
			ImGui::ButtonBehavior(bounds, itemId, &hovered, &active, ImGuiButtonFlags_MouseButtonLeft | static_cast<ImGuiButtonFlags>(ImGuiButtonFlags_FlattenChildren));
		const bool activated = ImGui::IsItemActivated();
		if (hovered || active) {
			ImGui::SetMouseCursor(ImGuiMouseCursor_ResizeNWSE);
		}

		if (activated) {
			g_menuResizeDragState.activeId = itemId;
			g_menuResizeDragState.startMouse = ImGui::GetIO().MousePos;
			g_menuResizeDragState.startPos = window->Pos;
			g_menuResizeDragState.startSize = window->Size;
		}

		if (!active && g_menuResizeDragState.activeId == itemId) {
			g_menuResizeDragState = {};
		}

		if (active && g_menuResizeDragState.activeId == itemId) {
			const ImVec2 mousePos = ImGui::GetIO().MousePos;
			if (HasValidMousePos(mousePos)) {
				const ImVec2 clampedMousePos(
					ClampResizeValue(mousePos.x, resizeBoundsMin.x, resizeBoundsMax.x),
					ClampResizeValue(mousePos.y, resizeBoundsMin.y, resizeBoundsMax.y));
				const ImVec2 delta(
					clampedMousePos.x - g_menuResizeDragState.startMouse.x,
					clampedMousePos.y - g_menuResizeDragState.startMouse.y);
				ImVec2 newPos = g_menuResizeDragState.startPos;
				ImVec2 newSize = g_menuResizeDragState.startSize;
				if (topLeft) {
					const ImVec2 fixedBottomRight(
						g_menuResizeDragState.startPos.x + g_menuResizeDragState.startSize.x,
						g_menuResizeDragState.startPos.y + g_menuResizeDragState.startSize.y);
					newPos.x = ClampResizeValue(g_menuResizeDragState.startPos.x + delta.x, resizeBoundsMin.x, fixedBottomRight.x - minWidth);
					newPos.y = ClampResizeValue(g_menuResizeDragState.startPos.y + delta.y, resizeBoundsMin.y, fixedBottomRight.y - minHeight);
					newSize.x = fixedBottomRight.x - newPos.x;
					newSize.y = fixedBottomRight.y - newPos.y;
					ImGui::SetWindowPos(window, newPos, ImGuiCond_Always);
				} else {
					const float rightEdge = ClampResizeValue(g_menuResizeDragState.startPos.x + g_menuResizeDragState.startSize.x + delta.x, g_menuResizeDragState.startPos.x + minWidth, resizeBoundsMax.x);
					const float bottomEdge = ClampResizeValue(g_menuResizeDragState.startPos.y + g_menuResizeDragState.startSize.y + delta.y, g_menuResizeDragState.startPos.y + minHeight, resizeBoundsMax.y);
					newSize.x = rightEdge - g_menuResizeDragState.startPos.x;
					newSize.y = bottomEdge - g_menuResizeDragState.startPos.y;
				}
				ImGui::SetWindowSize(window, newSize, ImGuiCond_Always);
			}
		}

		ImVec4 colorVec = ImGui::GetStyleColorVec4(active ? ImGuiCol_ResizeGripActive : hovered ? ImGuiCol_ResizeGripHovered :
																								  ImGuiCol_ResizeGrip);
		colorVec.w = std::max(colorVec.w, hovered || active ? 0.95f : 0.75f);
		const ImU32 color = ImGui::GetColorU32(colorVec);
		ImDrawList* drawList = ImGui::GetForegroundDrawList();
		drawList->PushClipRect(windowPos, ImVec2(windowPos.x + windowSize.x, windowPos.y + windowSize.y), true);
		if (topLeft) {
			drawList->AddTriangleFilled(min, ImVec2(min.x + handleSize, min.y), ImVec2(min.x, min.y + handleSize), color);
		} else {
			const ImVec2 br = ImVec2(min.x + handleSize, min.y + handleSize);
			drawList->AddTriangleFilled(br, ImVec2(br.x - handleSize, br.y), ImVec2(br.x, br.y - handleSize), color);
		}
		drawList->PopClipRect();
	};

	if (steamVRControls)
		drawResizeHandle("##SteamVRResizeTopLeft", ImVec2(windowPos.x + handleInset, windowPos.y + handleInset), true, topLeftSize);
	drawResizeHandle(steamVRControls ? "##SteamVRResizeBottomRight" : "##MenuResizeBottomRight",
		ImVec2(windowPos.x + windowSize.x - bottomRightSize - handleInset, windowPos.y + windowSize.y - bottomRightSize - handleInset), false, bottomRightSize);
}

void MenuHeaderRenderer::RenderStableHeader(const std::vector<ActionIcon>& actionIcons, float uiScale, bool showSteamVRDockHandle, ImGuiID steamVRDockSpaceId)
{
	auto* menu = globals::menu;
	if (!menu)
		return;

	ImGuiStyle& style = ImGui::GetStyle();
	const float currentFontSize = ImGui::GetFontSize();
	const float actionIconSize = GetHeaderActionIconSize();
	const float textScaleFactor = ThemeManager::Constants::HEADER_BASE_TEXT_SCALE;
	const float paddingX = currentFontSize;
	const float dockReserve = showSteamVRDockHandle ? GetSteamVRDockHandleSize() + GetSteamVRHeaderRightInset(uiScale) + style.ItemSpacing.x : 0;
	const float paddingY = style.FramePadding.y * 2.0f;
	const float iconSpacing = ThemeManager::Constants::UNDOCKED_ICON_ITEM_SPACING * uiScale;
	const float paddingReduction = ThemeManager::Constants::UNDOCKED_ICON_PADDING_REDUCTION * uiScale;

	ImFont* titleFont = menu->GetFont(Menu::FontRole::Body);
	if (!titleFont) {
		titleFont = ImGui::GetFont();
	}
	const float titleFontSize = currentFontSize * textScaleFactor * 1.3f;
	constexpr std::string_view brand = Plugin::DISPLAY_NAME;
	// Center the visible lettering rather than the font's ascent/descent padding.
	const auto glyphBounds = [&] {
		auto* font = titleFont->GetFontBaked(titleFontSize);
		const float scale = titleFontSize / font->Size;
		ImVec2 bounds{ FLT_MAX, -FLT_MAX };
		for (const char character : brand) {
			const auto* glyph = font->FindGlyph(static_cast<ImWchar>(character));
			if (glyph && glyph->Visible) {
				bounds.x = std::min(bounds.x, glyph->Y0 * scale);
				bounds.y = std::max(bounds.y, glyph->Y1 * scale);
			}
		}
		return bounds.y > bounds.x ? bounds : ImVec2{ 0, titleFontSize };
	}();
	const float availableWidth = ImGui::GetContentRegionAvail().x;
	const float wrapWidth = std::max(1.0f, availableWidth - paddingX * 2);
	struct TitleLine
	{
		std::string_view text;
		float width = 0;
	};
	std::array<TitleLine, brand.size()> titleLines{};
	size_t titleLineCount = 0;
	float brandWidth = 0;
	for (const char* start = brand.data(); start < brand.data() + brand.size();) {
		const char* end = titleFont->CalcWordWrapPosition(titleFontSize, start, brand.data() + brand.size(), wrapWidth);
		if (end == start)
			++end;
		const float width = titleFont->CalcTextSizeA(titleFontSize, FLT_MAX, 0, start, end).x;
		titleLines[titleLineCount++] = { { start, static_cast<size_t>(end - start) }, width };
		brandWidth = std::max(brandWidth, width);
		start = end;
		while (start < brand.data() + brand.size() && *start == ' ')
			++start;
	}
	const float brandBlockHeight = (titleLineCount - 1) * titleFontSize + glyphBounds.y - glyphBounds.x;
	const float iconsWidth = actionIcons.empty() ? 0.0f :
	                                               (static_cast<float>(actionIcons.size()) * actionIconSize) +
	                                                   (static_cast<float>(actionIcons.size() - 1) * iconSpacing);

	const float brandRowHeight = std::max(actionIconSize, brandBlockHeight) + paddingY * 2.0f;
	const ImVec2 cursorStart = ImGui::GetCursorPos();
	const ImVec2 screenStart = ImGui::GetCursorScreenPos();
	const auto navigation = NavigationIcons();
	const float navigationWidth = static_cast<float>(navigation.size()) * actionIconSize + static_cast<float>(navigation.size() - 1) * iconSpacing;
	const float rightLimit = screenStart.x + availableWidth;
	const float iconStartX = rightLimit - paddingX - iconsWidth - dockReserve;
	const float navigationStartX = screenStart.x + paddingX + (showSteamVRDockHandle ? GetSteamVRResizeHandleSize(uiScale) : 0);
	const float brandStartX = screenStart.x + (availableWidth - brandWidth) * .5f;
	// Keep branding centred; narrow headers put both control groups on the next row.
	const bool stackedActions = brandStartX < navigationStartX + navigationWidth + style.ItemSpacing.x ||
	                            brandStartX + brandWidth + style.ItemSpacing.x > iconStartX;
	const bool separateActionRows = stackedActions && navigationStartX + navigationWidth + style.ItemSpacing.x > iconStartX;
	const float headerHeight = brandRowHeight + (stackedActions ? (actionIconSize + paddingY) * (separateActionRows ? 2 : 1) : 0);
	DrawHeaderBacking(ImGui::GetWindowDrawList(), screenStart, { rightLimit, screenStart.y + headerHeight }, style.ChildRounding);
	const float centerY = screenStart.y + brandRowHeight * .5f;
	const float navigationY = stackedActions ? screenStart.y + brandRowHeight + actionIconSize * .5f : centerY;
	const float actionsY = navigationY + (separateActionRows ? actionIconSize + paddingY : 0);
	float navigationX = navigationStartX;
	for (const auto& icon : navigation) {
		const ImVec2 minimum{ navigationX, navigationY - actionIconSize * .5f };
		ImGui::SetCursorScreenPos(minimum);
		ImGui::ItemSize({ actionIconSize, actionIconSize });
		const auto disabled = Util::DisableGuard(icon.glyph != ActionIcon::Glyph::Sidebar && PerformanceTuningRenderer::BlocksSettingsInteraction());
		DrawActionButton(icon, minimum, { minimum.x + actionIconSize, minimum.y + actionIconSize }, paddingReduction * .5f);
		navigationX += actionIconSize + iconSpacing;
	}
	ImDrawList* drawList = ImGui::GetWindowDrawList();
	const ImU32 textColor = ImGui::GetColorU32(Util::Color::WithAlpha(menu->GetTheme().StatusPalette.InfoColor, 1.0f));
	const float centerX = screenStart.x + availableWidth * .5f;
	const float brandTop = centerY - brandBlockHeight * .5f - glyphBounds.x;
	drawList->PushClipRect(
		ImVec2(screenStart.x + paddingX, screenStart.y),
		ImVec2(rightLimit - paddingX, screenStart.y + brandRowHeight),
		true);
	for (size_t line = 0; line < titleLineCount; ++line) {
		const auto& text = titleLines[line];
		drawList->AddText(titleFont, titleFontSize, { centerX - text.width * .5f, brandTop + line * titleFontSize }, textColor, text.text.data(), text.text.data() + text.text.size());
	}
	drawList->PopClipRect();

	if (showSteamVRDockHandle) {
		ImGui::SetCursorScreenPos({ rightLimit - paddingX - GetSteamVRDockHandleSize() - GetSteamVRHeaderRightInset(uiScale), actionsY - GetSteamVRDockHandleSize() * .5f });
		RenderSteamVRDockHandle(steamVRDockSpaceId);
	}

	float iconX = iconStartX;
	for (size_t i = 0; i < actionIcons.size(); ++i) {
		const auto& icon = actionIcons[i];
		if (!icon.texture && icon.glyph == ActionIcon::Glyph::Texture)
			continue;

		const ImVec2 buttonMin(iconX, actionsY - actionIconSize * 0.5f);
		const ImVec2 buttonMax(buttonMin.x + actionIconSize, buttonMin.y + actionIconSize);
		ImGui::SetCursorScreenPos(buttonMin);
		ImGui::ItemSize(ImVec2(actionIconSize, actionIconSize));
		DrawActionButton(icon, buttonMin, buttonMax, paddingReduction * .5f);

		iconX += actionIconSize + iconSpacing;
	}

	ImGui::SetCursorPos(ImVec2(cursorStart.x, cursorStart.y + headerHeight));
}
